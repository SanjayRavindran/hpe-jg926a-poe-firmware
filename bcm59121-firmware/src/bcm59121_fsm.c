/*
 * Clean-room C23 8-port PoE FSM, classification sequencer, fault handler,
 * power-bank fast-shedding, and 0x26/0x69 BSC wire codec for BCM59121 B0.
 */
#include "bcm59121_core.h"

static constexpr uint8_t  k_pbank_bit[8]   = { 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x80u };
static constexpr uint8_t  k_4pair_ilim[4]  = { 0x7Fu, 0x96u, 0xB2u, 0xD1u }; /* exact 0x7D88 */
static constexpr uint16_t k_pbank_mask[16] = {
    0x0001u, 0x0002u, 0x0004u, 0x0008u, 0x0010u, 0x0020u, 0x0040u, 0x0080u,
    0x0100u, 0x0200u, 0x0400u, 0x0800u, 0x1000u, 0x2000u, 0x4000u, 0x8000u,
};

static inline void write_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static inline uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8u) | (uint16_t)p[1]);
}

static void zero_mem(void *dst, size_t n)
{
    uint8_t *b = (uint8_t *)dst;
    for (size_t i = 0u; i < n; ++i) {
        b[i] = 0u;
    }
}

static void set_det_res(bcm_state_t *st, uint8_t port, uint8_t code)
{
    st->status[port].s[1] = (uint8_t)((st->status[port].s[1] & 0x8Fu) | (uint8_t)((code & 7u) << 4u));
}

static void set_pse_status(bcm_state_t *st, uint8_t port, uint8_t code)
{
    st->status[port].s[3] = (uint8_t)((st->status[port].s[3] & 0xF8u) | (code & 7u));
}

static inline void bcm_compiler_barrier(void)
{
#if defined(__GNUC__) || defined(__clang__)
    __asm__ volatile ("" ::: "memory");
#endif
}

static inline void bcm_irq_disable(void)
{
#if defined(__arm__) || defined(__thumb__)
    __asm__ volatile ("cpsid i" ::: "memory");
#endif
}

static inline void bcm_irq_enable(void)
{
#if defined(__arm__) || defined(__thumb__)
    __asm__ volatile ("cpsie i" ::: "memory");
#endif
}

static void fet_ctrl(bcm_state_t *st, uint8_t port, uint8_t on, uint8_t four_pair)
{
    if (st->ops != nullptr && st->ops->set_fet != nullptr) {
        st->ops->set_fet(port, on, four_pair);
    }
    if (on != 0u) {
        st->cb[port].inrush_trim_cnt = 1u;
        st->status[port].s[1] = (uint8_t)((st->status[port].s[1] & (uint8_t)~0x02u) | 0x08u);
        if (four_pair != 0u) {
            st->status[port].s[1] |= 0x04u;
        }
    } else {
        st->cb[port].inrush_trim_cnt = 0u;
        st->status[port].s[1] &= (uint8_t)~0x0Eu;
    }
}

static void arm_timer(bcm_port_cb_t *cb, uint8_t slot, uint8_t ticks, uint16_t ev_mask)
{
    /* Disarm counter before updating mask so SysTick ISR never fires with stale mask */
    if (slot == 1u) {
        cb->timer1 = 0u;
        bcm_compiler_barrier();
        cb->timer1_mask = ev_mask;
        bcm_compiler_barrier();
        cb->timer1 = ticks;
    } else {
        cb->timer2 = 0u;
        bcm_compiler_barrier();
        cb->timer2_mask = ev_mask;
        bcm_compiler_barrier();
        cb->timer2 = ticks;
    }
}

static void decode_port_cfg(bcm_port_cfg_t *c, const uint8_t raw[5])
{
    for (uint8_t i = 0u; i < 5u; ++i) {
        c->raw[i] = raw[i];
    }
    c->enable       = (uint8_t)(raw[0] & 0x03u);
    c->field1       = (uint8_t)((raw[0] >> 2u) & 0x01u);
    c->detect       = (uint8_t)((raw[0] >> 3u) & 0x07u);
    c->class_en     = (uint8_t)((raw[0] >> 6u) & 0x01u);
    c->field_a      = (uint8_t)((raw[0] >> 7u) & 0x01u);
    c->pair_mode    = (uint8_t)(raw[1] & 0x03u);
    c->poe_mode     = (uint8_t)((raw[1] >> 2u) & 0x03u);
    c->limit_type   = (uint8_t)((raw[1] >> 4u) & 0x03u);
    c->priority     = (uint8_t)((raw[1] >> 6u) & 0x03u);
    c->limit_02w    = raw[2];
    c->pair_a       = (uint8_t)(raw[3] & 0x07u);
    c->four_pair_en = (uint8_t)((raw[3] >> 7u) & 0x01u);
    c->pair_b       = (uint8_t)(raw[4] & 0x07u);
    c->bt_flags     = (uint8_t)((raw[4] >> 3u) & 0x1Fu);
}

void bcm_chip_init(bcm_state_t *st, uint8_t reset_cause, const bcm_hal_ops_t *ops)
{
    zero_mem(st, sizeof(*st));
    st->ops = ops;
    st->reset_cause = reset_cause;
    st->uvlo_thresh = BCM_UVLO_DEFAULT;
    st->ovlo_thresh = BCM_OVLO_DEFAULT;
    st->v48_raw     = BCM_V48_DEFAULT;

    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        /* Default port config matching 0x7B24: 50 08 4d <p> <p> */
        const uint8_t def[5] = { 0x50u, 0x08u, 0x4Du, p, p };
        decode_port_cfg(&st->cfg[p], def);
        st->status[p].s[0] = 0x00u;
        st->status[p].s[1] = 0x00u;
        st->status[p].s[2] = 0x00u; /* exact stock boot init */
        st->status[p].s[3] = BCM_ST_DISABLED;
        st->cb[p].fsm_state = FSM_DISABLED;
        st->cb[p].ilim_reg  = 0xF0u;
        st->t_raw[p]        = BCM_TEMP_PORT_REF;
        st->telem[p].port_temp_raw = BCM_TEMP_PORT_REF;
    }
    if (st->ops != nullptr && st->ops->read_power_bank != nullptr) {
        st->power_bank = st->ops->read_power_bank();
        st->last_power_bank = st->power_bank;
    }
    if (st->ops != nullptr && st->ops->set_pbank_mode != nullptr) {
        st->ops->set_pbank_mode(0u, st->power_bank);
    }
}

static void enter_searching(bcm_state_t *st, uint8_t port)
{
    if (st->ops != nullptr && st->ops->init_port_idle != nullptr) {
        st->ops->init_port_idle(port);
    } else {
        fet_ctrl(st, port, 0u, 0u);
    }
    st->status[port].s[1] &= (uint8_t)~0x0Eu;
    st->status[port].s[0] = (uint8_t)((st->status[port].s[0] & 0xC0u) | 0x01u);
    st->status[port].s[2] = (uint8_t)((st->status[port].s[2] & 0xF0u) | 0x30u);
    set_pse_status(st, port, BCM_ST_SEARCHING);
    st->avg[port].avg_mode = 0u;
    st->avg[port].avg_cnt  = 0u;
    st->avg[port].v_acc    = 0u;
    st->avg[port].i_acc    = 0u;
    st->telem[port].voltage_raw = 0u;
    st->telem[port].current_ma  = 0u;
    st->telem[port].power_dw    = 0u;
    st->cb[port].fsm_state = FSM_SEARCHING;
    st->cb[port].pending   = 1u;
}

static void start_inrush(bcm_state_t *st, uint8_t port)
{
    bcm_port_cb_t *cb = &st->cb[port];
    /* Exact Stock 0x6080 -> 0x5e5a PoE+ high-power gate:
     * sets FET bit 2, ILIM 2x shunt bit 7, s[1] |= 0x80, and k_4pair_ilim[gmode] */
    const uint8_t two_ev_ok = (uint8_t)(st->cfg[port].class_en == 0u ||
                                        (cb->class1 == 4u && cb->class2 == 4u));
    const uint8_t hi_pwr = (uint8_t)(bcm_is_high_power_mode(st, port) != 0u &&
                                     st->cfg[port].poe_mode >= 2u &&
                                     two_ev_ok != 0u);
    fet_ctrl(st, port, 1u, (uint8_t)(hi_pwr != 0u || st->cfg[port].four_pair_en != 0u));
    if (hi_pwr != 0u) {
        st->status[port].s[1] |= 0x80u;
        cb->ilim_reg = k_4pair_ilim[st->global_limit_mode & 3u];
    } else {
        st->status[port].s[1] &= 0x7Fu;
        cb->ilim_reg = 0xD4u;
    }
    if (st->ops != nullptr && st->ops->set_ilim != nullptr) {
        st->ops->set_ilim(port, cb->ilim_reg);
    }
    cb->fsm_state = FSM_INRUSH;
    set_pse_status(st, port, BCM_ST_DELIVERING);
    cb->timer2 = 0u;
    arm_timer(cb, 1u, 37u, BCM_EV_RAMP_DONE);
}

static void enter_power_request(bcm_state_t *st, uint8_t port)
{
    st->port_events[port] |= BCM_HEV_CLASS_REQ;
    /* Exact Stock 0x61ce / 0x74ce auto-powerup or pre-granted action_flags bit 0 */
    if ((st->cfg[port].field1 != 0u) || ((st->global_flags & 0x01u) != 0u) ||
        ((st->cb[port].last_action & 0x01u) != 0u)) {
        start_inrush(st, port);
        return;
    }
    st->cb[port].fsm_state = FSM_POWER_REQUEST;
    st->status[port].s[1] |= 0x02u; /* Exact Stock 0x54f2 power-request flag for M0516 0x1d58 */
    set_pse_status(st, port, BCM_ST_REQUESTING);
    /* Exact Stock 0x6182 2.48 s (0xF8 * 10 ms) grant timeout backoff */
    arm_timer(&st->cb[port], 2u, 248u, BCM_EV_GRANT_TO);
}

static void start_hw_detect(bcm_state_t *st, uint8_t port)
{
    zero_mem(&st->rc[port], sizeof(st->rc[port]));
    st->rc[port].state = 1u;
    st->rc[port].ratio = 0x400u;
    if (st->ops != nullptr && st->ops->start_detect != nullptr) {
        st->ops->start_detect(port);
    }
    st->cb[port].fsm_state = FSM_DETECT_SAMPLE;
    arm_timer(&st->cb[port], 1u, 50u, BCM_EV_DET_TO);
}

uint8_t bcm_eval_hw_detect(bcm_state_t *st, uint8_t port, uint8_t hw_det)
{
    if (st == nullptr || port >= BCM_PORTS) {
        return 0u;
    }
    const uint8_t det_cfg = st->cfg[port].detect;
    uint8_t valid = 0u;
    uint8_t code  = hw_det;

    if (det_cfg == 6u && hw_det != 1u && hw_det != 3u && hw_det != 9u) {
        code  = BCM_DET_VALID_PD;
        valid = 1u;
        st->status[port].s[0] |= 0xC0u;
    } else if (hw_det == BCM_DET_VALID_PD && (det_cfg >> 1u) != 0u) {
        code  = BCM_DET_VALID_PD;
        valid = 1u;
        st->status[port].s[0] = (uint8_t)((st->status[port].s[0] & 0x3Fu) | 0x40u);
    } else if (hw_det == 0x0Fu) {
        if ((det_cfg == 4u || det_cfg == 5u) && st->rc[port].state == 6u) {
            code  = BCM_DET_VALID_PD;
            valid = 1u;
            st->status[port].s[0] |= 0xC0u;
        } else if (st->rc[port].state == 7u) {
            code = BCM_DET_HIGH_CAP;
        } else if (st->rc[port].state == 10u) {
            code = BCM_DET_OPEN;
        } else {
            code = BCM_DET_FAULT;
        }
    }

    set_det_res(st, port, code & 7u);
    if (valid == 0u) {
        st->status[port].s[0] = (uint8_t)((st->status[port].s[0] & 0xF8u) | 0x01u);
    }
    return valid;
}

void bcm_soft_reset_port(bcm_state_t *st, uint8_t port)
{
    if (st == nullptr || port >= BCM_PORTS) {
        return;
    }
    fet_ctrl(st, port, 0u, 0u);
    st->status[port].s[0] = 0x00u;
    st->status[port].s[1] = 0x00u;
    st->cb[port].timer1 = 0u;
    st->cb[port].timer2 = 0u;
    bcm_compiler_barrier();
    st->cb[port].hw_events = 0u;
    st->cb[port].pending   = 0u;
    bcm_compiler_barrier();
    st->cb[port].detected_class = 0u;
    st->cb[port].class1 = 0u;
    st->cb[port].class2 = 0u;
    st->telem[port].voltage_raw = 0u;
    st->telem[port].current_ma  = 0u;
    st->telem[port].power_dw    = 0u;
    st->avg[port].avg_mode = 0u;
    st->avg[port].avg_cnt  = 0u;
    st->avg[port].v_acc    = 0u;
    st->avg[port].i_acc    = 0u;
    zero_mem(&st->rc[port], sizeof(st->rc[port]));
    if (st->cfg[port].enable == 0u) {
        st->status[port].s[2] &= 0xF0u;
        st->cb[port].fsm_state = FSM_DISABLED;
        set_pse_status(st, port, BCM_ST_DISABLED);
    } else if (st->cfg[port].enable >= 2u) {
        st->cb[port].fsm_state = FSM_FORCED_TEST;
        set_pse_status(st, port, BCM_ST_TEST);
    } else {
        enter_searching(st, port);
        arm_timer(&st->cb[port], 1u, 50u, BCM_EV_TRIG);
    }
}

static void update_pbank_masks(bcm_state_t *st)
{
    if ((st->global_flags & 0x08u) != 0u) {
        for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
            st->shed_masks_hw[p] = st->shed_masks_cfg[p];
        }
    } else {
        for (uint8_t i = 0u; i < BCM_PORTS; ++i) {
            for (uint8_t j = 0u; j < BCM_PORTS; ++j) {
                if ((st->shed_masks_cfg[i] & k_pbank_bit[j]) == 0u) {
                    st->shed_masks_hw[j] &= (uint16_t)(~k_pbank_bit[i]);
                } else {
                    st->shed_masks_hw[j] |= k_pbank_bit[i];
                }
            }
        }
    }
    if (st->ops != nullptr && st->ops->set_pbank_masks != nullptr) {
        st->ops->set_pbank_masks(st->shed_masks_hw);
    }
}

void bcm_apply_config_26(bcm_state_t *st, const uint8_t *rx, size_t len)
{
    if (st == nullptr || rx == nullptr || len < BCM_CFG_LEN || rx[0] != BCM_CFG_CMD) {
        return;
    }

    /* Reset magic 0xB3 @ offset 0x42 triggers hardware reset */
    if (rx[0x42] == BCM_RESET_MAGIC) {
        if (st->ops != nullptr && st->ops->hw_reset != nullptr) {
            st->ops->hw_reset();
        }
        return;
    }

    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        st->shed_masks_cfg[p] = read_be16(&rx[0x01u + (size_t)p * 2u]);
    }
    const uint8_t prev_gflags = st->global_flags;
    st->global_flags      = rx[0x46];
    if (((prev_gflags ^ st->global_flags) & 0x08u) != 0u &&
        st->ops != nullptr && st->ops->set_pbank_mode != nullptr) {
        st->ops->set_pbank_mode((uint8_t)((st->global_flags & 0x08u) != 0u), st->power_bank);
    }
    st->global_limit_mode = rx[0x11];
    st->uvlo_thresh       = (uint16_t)((st->uvlo_thresh & 0xFF00u) | (uint16_t)rx[0x43]);
    st->ovlo_thresh       = (uint16_t)(0x374u + (uint16_t)rx[0x44]);
    st->margin_dw         = rx[0x45];
    update_pbank_masks(st);

    const uint8_t gdis_active = (uint8_t)(st->ops != nullptr &&
                                          st->ops->read_global_disable != nullptr &&
                                          st->ops->read_global_disable() != 0u);
    const uint8_t gdis_gate = (uint8_t)(((st->global_flags & 0x10u) != 0u) && (gdis_active != 0u));

    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        const uint8_t prev_en   = st->cfg[p].enable;
        const uint8_t prev_mode = st->cfg[p].poe_mode;
        decode_port_cfg(&st->cfg[p], &rx[0x12u + (size_t)p * 5u]);

        if (st->ops != nullptr && st->ops->set_disc_mode != nullptr &&
            st->cfg[p].poe_mode != prev_mode) {
            st->ops->set_disc_mode(p, st->cfg[p].poe_mode);
        }

        if (gdis_gate == 0u && st->cfg[p].enable != prev_en) {
            if (st->cfg[p].enable == 0u) {
                bcm_soft_reset_port(st, p);
            } else if (st->cfg[p].enable >= 2u) {
                fet_ctrl(st, p, 1u, st->cfg[p].four_pair_en);
                st->cb[p].fsm_state = FSM_FORCED_TEST;
                set_pse_status(st, p, BCM_ST_TEST);
                arm_timer(&st->cb[p], 2u, 50u, 0x0020u);
            } else if (prev_en == 0u) {
                enter_searching(st, p);
                set_det_res(st, p, BCM_DET_OPEN);
                if (st->ops != nullptr && st->ops->set_disc_mode != nullptr) {
                    st->ops->set_disc_mode(p, st->cfg[p].poe_mode);
                }
                if ((st->shed_masks_cfg[p] & k_pbank_mask[st->power_bank & 0x0Fu]) != 0u) {
                    arm_timer(&st->cb[p], 1u, 50u, BCM_EV_TRIG);
                } else {
                    start_hw_detect(st, p);
                }
            }
        }

        const uint8_t act = rx[0x3Au + p];
        st->cb[p].last_action = act;
        if ((act & 0x02u) != 0u) {
            bcm_soft_reset_port(st, p);
        }
        if ((act & 0x04u) != 0u) {
            /* Clear all 4 counter bytes matching 0x7A82 */
            st->telem[p].event_nibbles   = 0u;
            st->telem[p].retry_cnt       = 0u;
            st->telem[p].class_fault_cnt = 0u;
            st->telem[p].sample_cnt      = 0u;
        }
        if ((act & 0x08u) != 0u) {
            /* 4-pair grant / high-current ILIM from 0x7D88 matching 0x5E5A */
            if (st->cfg[p].enable != 0u) {
                fet_ctrl(st, p, 1u, 1u);
                st->status[p].s[1] |= 0x80u;
                st->cb[p].ilim_reg = k_4pair_ilim[st->global_limit_mode & 3u];
                if (st->ops != nullptr && st->ops->set_ilim != nullptr) {
                    st->ops->set_ilim(p, st->cb[p].ilim_reg);
                }
                st->cb[p].fsm_state = FSM_INRUSH;
                set_pse_status(st, p, BCM_ST_DELIVERING);
                arm_timer(&st->cb[p], 1u, 37u, BCM_EV_RAMP_DONE);
            }
        }
        /* Power grant bit 0 in M0516 -> clear turn-off request */
        if ((act & 0x01u) != 0u && st->cb[p].fsm_state == FSM_POWER_REQUEST) {
            start_inrush(st, p);
        }
    }
}

void bcm_pack_telemetry_69(bcm_state_t *st, uint8_t *tx)
{
    if (st == nullptr || tx == nullptr) {
        return;
    }
    tx[0] = BCM_TELEM_HDR;
    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        const size_t off = 1u + (size_t)p * 4u;
        tx[off + 0u] = st->status[p].s[0];
        tx[off + 1u] = st->status[p].s[1];
        tx[off + 2u] = st->status[p].s[2];
        tx[off + 3u] = st->status[p].s[3];
    }
    tx[0x21] = st->reset_cause;
    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        const size_t off = 0x22u + (size_t)p * 12u;
        write_le16(&tx[off + 0u], st->telem[p].voltage_raw);
        write_le16(&tx[off + 2u], st->telem[p].current_ma);
        write_le16(&tx[off + 4u], st->telem[p].port_temp_raw);
        write_le16(&tx[off + 6u], st->telem[p].power_dw);
        tx[off + 8u]  = st->telem[p].event_nibbles;
        tx[off + 9u]  = st->telem[p].retry_cnt;
        tx[off + 10u] = st->telem[p].class_fault_cnt;
        tx[off + 11u] = st->telem[p].sample_cnt;
    }
    tx[0x82] = st->power_bank;
    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        tx[0x83u + p] = st->port_events[p];
        st->port_events[p] = 0u;
    }
}

void bcm_handle_port_fault(bcm_state_t *st, uint8_t port, uint32_t pirq_stat)
{
    if (st == nullptr || port >= BCM_PORTS) {
        return;
    }
    uint16_t ev = 0u;
    if ((pirq_stat & 0x80u) != 0u) ev |= BCM_EV_STARTUP_FLT;
    if ((pirq_stat & 0x40u) != 0u) ev |= BCM_EV_TRIG;
    if ((pirq_stat & 0x20u) != 0u) ev |= BCM_EV_INRUSH_TO;
    if ((pirq_stat & 0x10u) != 0u) ev |= BCM_EV_RAMP_DONE;
    if ((pirq_stat & 0x08u) != 0u) ev |= BCM_EV_OVERLOAD;
    if ((pirq_stat & 0x04u) != 0u) ev |= BCM_EV_MPS_DISC;
    if ((pirq_stat & 0x02u) != 0u) ev |= BCM_EV_THERMAL;
    if ((pirq_stat & 0x01u) != 0u) ev |= BCM_EV_SHORT_ILIM;
    st->cb[port].hw_events |= ev;
    st->cb[port].pending = 1u;
}

void bcm_check_rails(bcm_state_t *st)
{
    if (st == nullptr) {
        return;
    }
    const uint8_t uvlo = (uint8_t)(st->uvlo_thresh > 0x200u && st->v48_raw < st->uvlo_thresh);
    const uint8_t ovlo = (uint8_t)(st->ovlo_thresh > 0x374u && st->v48_raw > st->ovlo_thresh);
    if (uvlo == 0u && ovlo == 0u) {
        return;
    }
    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        if ((st->status[p].s[1] & 0x08u) != 0u) {
            fet_ctrl(st, p, 0u, 0u);
            st->cb[p].hw_events |= BCM_EV_UVLO_OVLO;
            if (uvlo != 0u) {
                set_det_res(st, p, BCM_DET_RAIL_LOCK);
            } else {
                st->status[p].s[1] &= 0x8Fu;
            }
            st->cb[p].fsm_state = FSM_FAULT_COOLDOWN1;
            set_pse_status(st, p, BCM_ST_OTHERFAULT);
            st->port_events[p] |= BCM_HEV_FAULT;
            arm_timer(&st->cb[p], 2u, 50u, 0x0020u);
        }
    }
}

void bcm_check_power_bank(bcm_state_t *st)
{
    if (st == nullptr) {
        return;
    }
    if (st->ops != nullptr && st->ops->read_power_bank != nullptr) {
        st->power_bank = st->ops->read_power_bank();
    }
    if (st->power_bank != st->last_power_bank) {
        st->last_power_bank = st->power_bank;
        const uint16_t bank_bit = k_pbank_mask[st->power_bank & 0x0Fu];
        for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
            /* shed_masks_cfg[p] is always port-indexed (unlike transposed shed_masks_hw) */
            if ((st->shed_masks_cfg[p] & bank_bit) != 0u && (st->status[p].s[1] & 0x08u) != 0u) {
                bcm_soft_reset_port(st, p);
            }
        }
    }
}

void bcm_systick_10ms(bcm_state_t *st)
{
    if (st == nullptr) {
        return;
    }
    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        bcm_port_cb_t *cb = &st->cb[p];
        if (cb->timer1 > 0u) {
            cb->timer1--;
            if (cb->timer1 == 0u) {
                cb->hw_events |= cb->timer1_mask;
                cb->pending = 1u;
            }
        }
        if (cb->timer2 > 0u) {
            cb->timer2--;
            if (cb->timer2 == 0u) {
                cb->hw_events |= cb->timer2_mask;
                cb->pending = 1u;
            }
        }
    }
}

static void bcm_class_finish(bcm_state_t *st, uint8_t b, bcm_class_bank_t *cb)
{
    const uint8_t p = cb->active_port;
    if (st->ops != nullptr && st->ops->set_class_pulse != nullptr) {
        st->ops->set_class_pulse(b, p, 0u);
    }
    const uint8_t cls = (cb->class1 == 7u || cb->class2 == 7u) ? 7u : cb->class1;
    st->cb[p].class1 = cb->class1;
    st->cb[p].class2 = cb->class2;
    st->cb[p].detected_class = cls;
    /* Exact Stock 0x7714..0x7724: preserve s[0][7:6] & s[0][2:0], insert cls in s[0][5:3] */
    st->status[p].s[0] = (uint8_t)((st->status[p].s[0] & 0xC7u) | ((cls & 7u) << 3u));
    if (cls == 7u) {
        st->port_events[p] |= BCM_HEV_CLASS_INV;
    }
    bcm_irq_disable();
    st->cb[p].hw_events |= BCM_EV_CLASS_DONE;
    st->cb[p].pending = 1u;
    bcm_irq_enable();
    cb->state = 0u;
}

void bcm_class_step(bcm_state_t *st)
{
    for (uint8_t b = 0u; b < 2u; ++b) {
        bcm_class_bank_t *cb = &st->cbank[b];
        if (cb->timer > 0u) {
            continue;
        }
        switch (cb->state) {
        case 0u: {
            if (cb->pending_mask == 0u) {
                break;
            }
            for (uint8_t i = 0u; i < 4u; ++i) {
                const uint8_t p = (uint8_t)(b * 4u + i);
                if ((cb->pending_mask & (1u << i)) != 0u) {
                    cb->active_port = p;
                    cb->pending_mask &= (uint8_t)(~(1u << i));
                    if (st->ops != nullptr && st->ops->set_class_pulse != nullptr) {
                        st->ops->set_class_pulse(b, p, 1u); /* Mode 1: 18 V Class Event 1 */
                    }
                    cb->timer = 15u; /* 150 ms Event 1 */
                    cb->state = 1u;
                    break;
                }
            }
            break;
        }
        case 1u: {
            const uint8_t p = cb->active_port;
            const uint16_t raw = (st->ops != nullptr && st->ops->read_class_raw != nullptr)
                                 ? st->ops->read_class_raw(p) : 0u;
            cb->class1 = bcm_classify_current(raw);
            const uint8_t two_ev_en = (uint8_t)(
                (st->cfg[p].poe_mode >= 2u && st->cfg[p].pair_mode >= 2u) ||
                (st->cfg[p].four_pair_en != 0u));
            if (cb->class1 >= 4u && cb->class1 != 7u && two_ev_en != 0u) {
                if (st->ops != nullptr && st->ops->set_class_pulse != nullptr) {
                    st->ops->set_class_pulse(b, p, 2u); /* Mode 2: 7-10 V Mark 1 (0x7340) */
                }
                cb->timer = 12u; /* +120 ms = 270 ms Mark 1 */
                cb->state = 2u;
            } else {
                cb->class2 = cb->class1;
                bcm_class_finish(st, b, cb);
            }
            break;
        }
        case 2u: {
            if (st->ops != nullptr && st->ops->set_class_pulse != nullptr) {
                st->ops->set_class_pulse(b, cb->active_port, 1u); /* Mode 1: 18 V Class Event 2 */
            }
            cb->timer = 15u; /* +150 ms = 420 ms Event 2 */
            cb->state = 3u;
            break;
        }
        case 3u: {
            const uint8_t p = cb->active_port;
            const uint16_t raw = (st->ops != nullptr && st->ops->read_class_raw != nullptr)
                                 ? st->ops->read_class_raw(p) : 0u;
            cb->class2 = bcm_classify_current(raw);
            if (cb->class2 == cb->class1) {
                if (st->ops != nullptr && st->ops->set_class_pulse != nullptr) {
                    st->ops->set_class_pulse(b, p, 2u); /* Mode 2: 7-10 V Mark 2 (0x7340) */
                }
                cb->timer = 9u; /* +90 ms = 510 ms Mark 2 */
                cb->state = 4u;
            } else {
                bcm_class_finish(st, b, cb);
            }
            break;
        }
        case 4u:
        default:
            bcm_class_finish(st, b, cb);
            break;
        }
    }
}

void bcm_enforce_global_disable(bcm_state_t *st)
{
    if (st == nullptr || ((st->global_flags & 0x20u) == 0u)) {
        return;
    }
    if (st->ops == nullptr || st->ops->read_global_disable == nullptr) {
        return;
    }
    if (st->ops->read_global_disable() != 0u) {
        for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
            if (st->cfg[p].enable != 0u || ((st->status[p].s[1] & 0x08u) != 0u)) {
                st->cfg[p].enable = 0u;
                bcm_soft_reset_port(st, p);
            }
        }
    }
}

void bcm_fsm_step(bcm_state_t *st)
{
    if (st == nullptr) {
        return;
    }
    bcm_enforce_global_disable(st);
    bcm_class_step(st);
    bcm_check_rails(st);
    bcm_check_power_bank(st);

    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        bcm_port_cb_t *cb = &st->cb[p];
        bcm_irq_disable();
        const uint8_t  pend = cb->pending;
        const uint16_t ev   = cb->hw_events;
        cb->pending   = 0u;
        cb->hw_events = 0u;
        bcm_irq_enable();
        if (pend == 0u && ev == 0u) {
            continue;
        }

        /* Handle severe fault / short / overload / MPS disconnect */
        if ((ev & (BCM_EV_SHORT_ILIM | BCM_EV_STARTUP_FLT | BCM_EV_OVERLOAD | BCM_EV_THERMAL)) != 0u) {
            fet_ctrl(st, p, 0u, 0u);
            if ((ev & BCM_EV_SHORT_ILIM) != 0u) {
                set_det_res(st, p, BCM_DET_FAULT);
            } else if ((ev & BCM_EV_OVERLOAD) != 0u) {
                set_det_res(st, p, BCM_DET_VALID_SIG);
            }
            st->telem[p].retry_cnt++;
            st->port_events[p] |= BCM_HEV_FAULT;
            cb->fsm_state = FSM_FAULT_COOLDOWN1;
            set_pse_status(st, p, BCM_ST_OTHERFAULT);
            arm_timer(cb, 2u, 50u, 0x0020u); /* 500 ms */
            continue;
        }
        if ((ev & BCM_EV_MPS_DISC) != 0u && cb->fsm_state == FSM_DELIVERING) {
            enter_searching(st, p);
            set_det_res(st, p, BCM_DET_OPEN);
            st->port_events[p] |= BCM_HEV_DISC;
            arm_timer(cb, 1u, 50u, BCM_EV_TRIG);
            continue;
        }

        switch (cb->fsm_state) {
        case FSM_DISABLED:
            break;
        case FSM_SEARCHING: {
            if ((ev & BCM_EV_TRIG) != 0u) {
                if ((st->shed_masks_cfg[p] & k_pbank_mask[st->power_bank & 0x0Fu]) != 0u) {
                    /* Suppress detect & 18V class pulses while shed on active power bank */
                    arm_timer(cb, 1u, 50u, BCM_EV_TRIG);
                } else {
                    start_hw_detect(st, p);
                }
            }
            break;
        }
        case FSM_DETECT_SAMPLE: {
            if ((ev & BCM_EV_TRIG) != 0u) {
                cb->timer1 = 0u;
                const uint8_t hw_det = (st->ops != nullptr && st->ops->read_detect_result != nullptr)
                                       ? st->ops->read_detect_result(p) : BCM_DET_OPEN;
                if (bcm_eval_hw_detect(st, p, hw_det) != 0u) {
                    if (st->cfg[p].class_en != 0u) {
                        const uint8_t b = (uint8_t)(p >> 2u);
                        st->cbank[b].pending_mask |= (uint8_t)(1u << (p & 3u));
                        cb->fsm_state = FSM_CLASS_WAIT;
                        /* 250 ms watchdog (> 4 x 51 ms worst-case bank queue, matching 0x63be) */
                        arm_timer(cb, 2u, 25u, BCM_EV_CLASS_TO);
                    } else {
                        enter_power_request(st, p);
                    }
                } else {
                    cb->fsm_state = FSM_SEARCHING;
                    set_pse_status(st, p, BCM_ST_SEARCHING);
                    arm_timer(cb, 1u, 50u, BCM_EV_TRIG); /* 500 ms backoff */
                }
            } else if ((ev & BCM_EV_DET_TO) != 0u) {
                /* Exact 0x6b98 500 ms detect timeout abort */
                if (st->ops != nullptr && st->ops->abort_detect != nullptr) {
                    st->ops->abort_detect(p);
                }
                st->status[p].s[0] &= 0x3Fu;
                st->status[p].s[1] &= 0xFCu;
                cb->fsm_state = FSM_SEARCHING;
                set_pse_status(st, p, BCM_ST_SEARCHING);
                arm_timer(cb, 1u, 50u, BCM_EV_TRIG);
            }
            break;
        }
        case FSM_CLASS_WAIT: {
            if ((ev & BCM_EV_CLASS_DONE) != 0u) {
                cb->timer2 = 0u;
                if (cb->detected_class == 7u) {
                    cb->fsm_state = FSM_FAULT_COOLDOWN1;
                    set_pse_status(st, p, BCM_ST_OTHERFAULT);
                    arm_timer(cb, 2u, 50u, 0x0020u);
                } else {
                    enter_power_request(st, p);
                }
            } else if ((ev & BCM_EV_CLASS_TO) != 0u) {
                /* Exact Stock 0x62f2 classification timeout fault */
                const uint8_t b = (uint8_t)(p >> 2u);
                st->cbank[b].pending_mask &= (uint8_t)(~(1u << (p & 3u)));
                st->status[p].s[1] = (uint8_t)((st->status[p].s[1] & 0xFDu) | 0x70u);
                st->status[p].s[0] |= 0x38u;
                st->port_events[p] |= BCM_HEV_CLASS_INV;
                cb->fsm_state = FSM_FAULT_COOLDOWN1;
                set_pse_status(st, p, BCM_ST_OTHERFAULT);
                arm_timer(cb, 2u, 50u, 0x0020u);
            }
            break;
        }
        case FSM_POWER_REQUEST: {
            if ((ev & BCM_EV_GRANT_TO) != 0u) {
                enter_searching(st, p);
                arm_timer(cb, 1u, 50u, BCM_EV_TRIG);
            }
            break;
        }
        case FSM_INRUSH: {
            if ((ev & BCM_EV_RAMP_DONE) != 0u) {
                if (st->ops != nullptr && st->ops->read_fet_pg != nullptr &&
                    st->ops->read_fet_pg(p) == 0u) {
                    fet_ctrl(st, p, 0u, 0u);
                    cb->fsm_state = FSM_FAULT_COOLDOWN1;
                    set_pse_status(st, p, BCM_ST_OTHERFAULT);
                    st->port_events[p] |= BCM_HEV_FAULT;
                    arm_timer(cb, 2u, 50u, 0x0020u);
                    break;
                }
                st->status[p].s[0] = (uint8_t)((st->status[p].s[0] & 0xF8u) | 0x02u);
                st->status[p].s[1] |= 0x0Cu;
                st->status[p].s[2] = (uint8_t)((st->status[p].s[2] & 0xFCu) | 0x01u);
                st->avg[p].avg_mode = 0u;
                st->avg[p].avg_cnt  = 0u;
                st->avg[p].v_acc    = 0u;
                st->avg[p].i_acc    = 0u;
                cb->inrush_trim_cnt = 0u;
                cb->fsm_state = FSM_DELIVERING;
                set_pse_status(st, p, BCM_ST_DELIVERING);
                arm_timer(cb, 2u, 2u, BCM_EV_DELIV_TICK); /* 20 ms settle -> 16x boxcar */
            } else if ((ev & BCM_EV_INRUSH_TO) != 0u) {
                fet_ctrl(st, p, 0u, 0u);
                cb->fsm_state = FSM_FAULT_COOLDOWN1;
                set_pse_status(st, p, BCM_ST_OTHERFAULT);
                st->port_events[p] |= BCM_HEV_FAULT;
                arm_timer(cb, 2u, 50u, 0x0020u);
            }
            break;
        }
        case FSM_DELIVERING:
            st->avg[p].avg_mode = 1u; /* Enable 16x boxcar matching 0x5902 */
            if (st->ops != nullptr && st->ops->read_fet_pg != nullptr &&
                st->ops->read_fet_pg(p) == 0u) {
                fet_ctrl(st, p, 0u, 0u);
                cb->fsm_state = FSM_FAULT_COOLDOWN1;
                set_pse_status(st, p, BCM_ST_OTHERFAULT);
                st->port_events[p] |= BCM_HEV_FAULT;
                arm_timer(cb, 2u, 50u, 0x0020u);
                break;
            }
            const uint16_t lim_dw = bcm_calc_port_limit_dw(st, p);
            if (lim_dw > 0u && st->telem[p].power_dw > lim_dw) {
                fet_ctrl(st, p, 0u, 0u);
                set_det_res(st, p, BCM_DET_VALID_SIG);
                st->telem[p].retry_cnt++;
                st->port_events[p] |= BCM_HEV_FAULT;
                cb->fsm_state = FSM_FAULT_COOLDOWN1;
                set_pse_status(st, p, BCM_ST_OTHERFAULT);
                arm_timer(cb, 2u, 50u, 0x0020u);
                break;
            }
            cb->ilim_reg = bcm_calc_ilim_reg(st, p);
            if (st->ops != nullptr && st->ops->set_ilim != nullptr) {
                st->ops->set_ilim(p, cb->ilim_reg);
            }
            arm_timer(cb, 2u, 2u, BCM_EV_DELIV_TICK);
            break;
        case FSM_FAULT_COOLDOWN1:
            if ((ev & 0x0020u) != 0u) {
                fet_ctrl(st, p, 0u, 0u);
                cb->fsm_state = FSM_FAULT_COOLDOWN2;
                arm_timer(cb, 2u, 201u, 0x0020u); /* 2.01 s */
            }
            break;
        case FSM_FAULT_COOLDOWN2:
            if ((ev & 0x0020u) != 0u) {
                if (st->cfg[p].enable == 0u) {
                    cb->fsm_state = FSM_DISABLED;
                    set_pse_status(st, p, BCM_ST_DISABLED);
                } else {
                    enter_searching(st, p);
                    start_hw_detect(st, p);
                }
            }
            break;
        case FSM_FORCED_TEST:
            if ((ev & 0x0020u) != 0u) {
                /* Periodic forced-mode health check */
                arm_timer(cb, 2u, 50u, 0x0020u);
            }
            break;
        default:
            break;
        }
    }
}
