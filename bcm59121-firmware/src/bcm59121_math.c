/*
 * Clean-room math, scaling, classification & CRC helpers for BCM59121 B0.
 */
#include "bcm59121_core.h"

/* Exact tables recovered from BCM59121 B0 (0x7DB8 and 0x7DC0) */
static constexpr uint8_t  k_class_limits[8] = { 162u, 42u, 74u, 162u, 162u, 162u, 162u, 162u };
static constexpr uint16_t k_mode_limits[4]  = { 225u, 265u, 312u, 370u };

uint16_t bcm_crc16_buypass(const uint8_t *data, size_t len)
{
    uint16_t crc = 0x0000u;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8u);
        for (uint8_t b = 0u; b < 8u; ++b) {
            if ((crc & 0x8000u) != 0u) {
                crc = (uint16_t)((uint16_t)(crc << 1u) ^ 0x8005u);
            } else {
                crc = (uint16_t)(crc << 1u);
            }
        }
    }
    return crc;
}

uint8_t bcm_is_high_power_mode(const bcm_state_t *st, uint8_t port)
{
    if (st == nullptr || port >= BCM_PORTS) {
        return 0u;
    }
    const uint8_t s0 = st->status[port].s[0];
    const uint8_t s1 = st->status[port].s[1];
    /* Exact match to stock BCM59121 B0 caseD_5e (0x7c20) */
    if ((s1 & 0x08u) != 0u) {
        return (uint8_t)((s1 >> 7u) & 1u);
    }
    const bcm_port_cfg_t *c = &st->cfg[port];
    if ((c->pair_mode == 0u) ||
        ((c->class_en != 0u) && (((s0 >> 3u) & 7u) != 4u))) {
        return 0u;
    }
    return 1u;
}

uint16_t bcm_calc_port_limit_dw(const bcm_state_t *st, uint8_t port)
{
    if (st == nullptr || port >= BCM_PORTS) {
        return 0u;
    }
    const bcm_port_cfg_t *c = &st->cfg[port];
    const uint8_t ltype = c->limit_type & 3u;
    const uint8_t gmode = st->global_limit_mode & 3u;

    /* limit_type == 2: explicit user limit in 0.2 W units -> << 1 for 0.1 W */
    if (ltype == 2u) {
        return (uint16_t)((uint16_t)c->limit_02w << 1u);
    }
    /* limit_type == 0: fixed 16.2 W + margin unless high-power mode (0x7c20) */
    if (ltype == 0u) {
        if (bcm_is_high_power_mode(st, port) == 0u) {
            return (uint16_t)(162u + st->margin_dw);
        }
        return (uint16_t)(k_mode_limits[gmode] + st->margin_dw);
    }
    /* limit_type == 1: class-based limit (0x7DB8) or global mode table (0x7DC0) */
    if (bcm_is_high_power_mode(st, port) != 0u) {
        return (uint16_t)(k_mode_limits[gmode] + st->margin_dw);
    }
    const uint8_t cls = (uint8_t)((st->status[port].s[0] >> 3u) & 7u);
    return (uint16_t)(k_class_limits[cls] + st->margin_dw);
}

uint8_t bcm_calc_ilim_reg(const bcm_state_t *st, uint8_t port)
{
    if (st == nullptr || port >= BCM_PORTS) {
        return 0xFFu;
    }
    const uint16_t v_raw = st->telem[port].voltage_raw;
    if (v_raw == 0u) {
        return 0xFFu;
    }
    const uint8_t four_pair = (uint8_t)((st->status[port].s[2] & 3u) == 3u);
    if (four_pair != 0u && ((st->global_flags & 0x02u) == 0u)) {
        return 0xFFu;
    }

    uint32_t limit_dw = bcm_calc_port_limit_dw(st, port);
    if (four_pair != 0u && st->cfg[port].poe_mode == 2u) {
        limit_dw >>= 1u;
    }

    uint32_t val = (limit_dw * 0x36Fu) / (uint32_t)v_raw;
    if ((st->status[port].s[1] & 0x80u) != 0u) {
        val >>= 1u;
    }
    return (val < 0x100u) ? (uint8_t)val : 0xFFu;
}

uint8_t bcm_classify_current(uint16_t raw_i)
{
    if (raw_i < 0x127u) return 0u;
    if (raw_i < 0x294u) return 1u;
    if (raw_i < 0x417u) return 2u;
    if (raw_i < 0x5DEu) return 3u;
    if (raw_i < 0x889u) return 4u;
    return 7u;
}

uint8_t bcm_rc_detect_eval(uint16_t v1, uint16_t v2, uint16_t v3, uint8_t global_flags)
{
    /* Rail saturation or open circuit */
    if (v1 >= 0x3FFu || v2 >= 0x3FFu || v3 >= 0x3FFu) {
        return BCM_DET_OPEN;
    }
    if (v2 <= v1 && v3 <= v2) {
        return BCM_DET_OPEN;
    }
    const int32_t d1 = (int32_t)v2 - (int32_t)v1;
    const int32_t d2 = (int32_t)v3 - (int32_t)v2;
    if (d1 <= 8) {
        return BCM_DET_LOW_R;
    }
    /* Decay ratio scaled by 1024 matching 0x71EA */
    const int32_t ratio = (d2 * 1024) / d1;
    if (ratio >= 0x380) {
        /* Near-linear: very high capacitance */
        return ((global_flags & 0x40u) != 0u) ? BCM_DET_HIGH_CAP : BCM_DET_VALID_PD;
    }
    if (ratio >= 0x180 && ratio < 0x380 && d1 >= 40 && d1 <= 500) {
        return BCM_DET_VALID_PD;
    }
    if (d1 > 500) {
        return BCM_DET_LOW_R;
    }
    return BCM_DET_OPEN;
}

void bcm_rc_sample_feed(bcm_state_t *st, uint8_t port, uint16_t comp_v)
{
    if (st == nullptr || port >= BCM_PORTS) {
        return;
    }
    bcm_rc_sampler_t *rc = &st->rc[port];
    if (rc->state == 0u || rc->state > 4u) {
        return;
    }
    if (comp_v >= 0x3FFu) {
        rc->state = (rc->state > 2u) ? 7u : 10u;
        return;
    }
    rc->cnt++;
    rc->win_cnt++;
    switch (rc->state) {
    case 1u:
        if (rc->cnt < 4u) {
            rc->last_v = comp_v;
        } else {
            rc->state     = 2u;
            rc->s1        = comp_v;
            rc->doublings = 0u;
            rc->win_lim   = 3u;
            rc->win_cnt   = 1u;
        }
        break;
    case 2u:
        rc->s1 = (uint16_t)(rc->s1 + comp_v);
        if (rc->win_cnt == rc->win_lim) {
            rc->state   = 3u;
            rc->s2      = 0u;
            rc->win_cnt = 0u;
        }
        break;
    case 3u:
        rc->s2 = (uint16_t)(rc->s2 + comp_v);
        if (rc->win_cnt == rc->win_lim) {
            rc->state   = 4u;
            rc->s3      = 0u;
            rc->win_cnt = 0u;
        }
        break;
    case 4u:
        rc->s3 = (uint16_t)(rc->s3 + comp_v);
        if (rc->win_cnt == rc->win_lim) {
            const int32_t d1 = (int32_t)rc->s2 - (int32_t)rc->s1;
            const int32_t d2 = (int32_t)rc->s3 - (int32_t)rc->s2;
            if (d1 <= 0) {
                rc->state = 10u;
                rc->ratio = 0x400u;
                return;
            }
            int32_t ratio = (d2 * 1024) / d1;
            if (ratio < 0) ratio = 0;
            if (ratio > 0xFFFF) ratio = 0xFFFF;
            rc->ratio = (uint16_t)ratio;
            if (ratio > 0x2FF) {
                rc->doublings++;
                if (rc->doublings < 3u) {
                    rc->s1      = (uint16_t)(rc->s1 + rc->s2);
                    rc->s2      = rc->s3;
                    rc->state   = 3u;
                    rc->win_cnt = rc->win_lim;
                    rc->win_lim = (uint8_t)(rc->win_lim << 1u);
                    return;
                }
                if (ratio > 0x3CC) {
                    rc->state = 7u;
                    return;
                }
                rc->state = 10u;
            } else {
                rc->state = 6u;
            }
        }
        break;
    default:
        break;
    }
}

void bcm_telemetry_update(bcm_state_t *st)
{
    if (st == nullptr) {
        return;
    }
    /* Stock 0x4df6 -> 0x7340 clocks IEEE 802.3at classification off the 1 kHz (1 ms)
     * ADC conversion interrupt (15 ms Ev1 + 12 ms Mk1 + 15 ms Ev2 + 9 ms Mk2 = 51 ms). */
    for (uint8_t b = 0u; b < 2u; ++b) {
        if (st->cbank[b].timer > 0u) {
            st->cbank[b].timer--;
        }
    }
    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        bcm_port_telem_t *t = &st->telem[p];
        /* Always export per-port calibrated raw temp (0x856C) */
        t->port_temp_raw = st->t_raw[p];
        t->sample_cnt = (uint8_t)(t->sample_cnt + 1u);

        const uint8_t delivering = (uint8_t)((st->status[p].s[1] & 0x08u) != 0u);
        if (delivering == 0u) {
            t->voltage_raw = 0u;
            t->current_ma  = 0u;
            t->power_dw    = 0u;
            st->avg[p].avg_cnt = 0u;
            st->avg[p].v_acc   = 0u;
            st->avg[p].i_acc   = 0u;
            continue;
        }

        const uint8_t hi_curr = (uint8_t)((st->status[p].s[1] & 0x80u) != 0u);
        if (st->avg[p].avg_mode == 1u) {
            st->avg[p].avg_cnt++;
            st->avg[p].v_acc += st->v_raw[p];
            st->avg[p].i_acc += st->i_raw[p];
            if (st->avg[p].avg_cnt >= 16u) {
                t->voltage_raw = (uint16_t)(st->avg[p].v_acc >> 4u);
                const uint32_t v_scaled = ((uint32_t)t->voltage_raw * 0xA920u) >> 16u;
                const uint32_t i_scale = (hi_curr != 0u) ? 900u : 450u;
                t->current_ma = (uint16_t)((i_scale * st->avg[p].i_acc) >> 16u);
                t->power_dw   = (uint16_t)(((v_scaled * (uint32_t)t->current_ma) & 0x3FFFFFFu) >> 10u);
                st->avg[p].avg_cnt = 0u;
                st->avg[p].v_acc   = 0u;
                st->avg[p].i_acc   = 0u;
            }
        } else {
            t->voltage_raw = st->v_raw[p];
            const uint32_t v_scaled = ((uint32_t)t->voltage_raw * 0xA920u) >> 16u;
            const uint32_t i_scale = (hi_curr != 0u) ? 0x3843u : 0x1C21u;
            t->current_ma = (uint16_t)((i_scale * (uint32_t)st->i_raw[p]) >> 16u);
            t->power_dw   = (uint16_t)(((v_scaled * (uint32_t)t->current_ma) & 0x3FFFFFFu) >> 10u);
        }
    }
}
