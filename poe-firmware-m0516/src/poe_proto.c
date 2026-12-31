#include "poe_proto.h"
#include <string.h>

static_assert(sizeof(poe_state_t) <= 3200u, "poe_state_t exceeds safe 4 KiB SRAM budget");

uint8_t poe_frame_checksum(const uint8_t frame[POE_FRAME_LEN - 1u])
{
    uint32_t sum = 0u;
    size_t i;
    for (i = 0u; i < POE_FRAME_LEN - 1u; i++) {
        sum += frame[i];
    }
    return (uint8_t)(sum & 0xFFu);
}

static inline uint8_t log_to_phy(const poe_state_t *st, uint8_t port)
{
    if ((st->port_map_en || st->factory_map_en) && port < BCM59121_MAX_PORTS) {
        uint8_t phy = st->port_map[port];
        if (phy < BCM59121_MAX_PORTS) {
            return phy;
        }
    }
    return port;
}

void poe_proto_init(poe_state_t *st, uint8_t num_ports)
{
    uint8_t i;
    const poe_hal_ops_t *saved_hal = st->hal;
    memset(st, 0, sizeof(*st));
    st->hal = saved_hal;

    if (num_ports == 0u || num_ports > BCM59121_MAX_PORTS) {
        num_ports = POE_DEFAULT_PORTS;
    }
    st->num_ports = num_ports;
    st->num_chips = (uint8_t)((num_ports + BCM59121_PORTS_PER_CHIP - 1u) / BCM59121_PORTS_PER_CHIP);
    st->mode_flags = 0x02u; /* P2.6 default feature flag */
    st->reset_occurred = 1u;
    st->global_limit_mode = 2u; /* OEM 0x4800 default */
    st->uvlo_off = 0xAAu;       /* ~45.1 V */
    st->ovlo_off = 0x01u;       /* ~58.5 V */
    st->budget_dw[0] = (uint16_t)(POE_DEFAULT_BUDGET_W * 10u); /* 3700 = 370.0 W */
    st->guard_dw[0]  = (uint16_t)(POE_DEFAULT_GUARD_W * 10u);  /*  370 =  37.0 W */

    for (i = 0u; i < BCM59121_MAX_PORTS; i++) {
        st->port_map[i] = i;
        st->rev_map[i] = i;
        st->port_cfg[i].enable = (i < num_ports) ? 1u : 0u;
        st->port_cfg[i].priority = 2u; /* High */
        st->port_cfg[i].limit_type = 1u; /* Class-based */
        st->port_cfg[i].poe_plus = 1u;
        st->port_cfg[i].pair_mode = 3u; /* Live JG926A 59 9b 4d default */
        st->port_cfg[i].limit_w = POE_PORT_DEFAULT_WATTS_AT;
        st->port_cfg[i].limit_02w = POE_PORT_DEFAULT_02W_AT;
        port_cfg_set_mode(&st->port_cfg[i], POE_MODE_POE_PLUS);
        port_cfg_set_detect(&st->port_cfg[i], 3u); /* 4-pt + Legacy */
        port_cfg_set_disc(&st->port_cfg[i], 2u);   /* DC-disconnect */
        port_cfg_set_class_en(&st->port_cfg[i], 1u);
        st->port_telem[i].status = (i < num_ports) ? PSE_STATUS_SEARCHING : PSE_STATUS_DISABLED;
    }
}

uint16_t poe_reported_budget_dw(const poe_state_t *st)
{
    uint8_t b = (st->active_bank < POE_MAX_BANKS) ? st->active_bank : 0u;
    if (st->guard_dw[b] >= st->budget_dw[b]) {
        return 0u;
    }
    return (uint16_t)(st->budget_dw[b] - st->guard_dw[b]);
}

void poe_budget_enforce(poe_state_t *st)
{
    uint32_t total_dw = 0u;
    uint32_t limit_dw = (uint32_t)poe_reported_budget_dw(st);
    const uint16_t bank_bit = (uint16_t)(1u << (st->active_bank & 0x0Fu));
    bool any_shed = false;
    uint8_t prio;
    uint8_t i;

    for (i = 0u; i < st->num_ports; i++) {
        uint8_t phy = log_to_phy(st, i);
        if (!st->port_cfg[phy].enable) {
            st->shed_active[phy] = 0u;
            st->shed_masks[phy] = 0u;
        } else if (st->shed_active[phy]) {
            any_shed = true;
        } else if (st->port_telem[phy].status == PSE_STATUS_DELIVERING) {
            total_dw += st->port_telem[phy].power_dw;
        }
    }

    /* Shed lowest priority first: 0=Low -> 1=Normal -> 2=High -> 3=Critical
     * (exact match to Stock OEM 0x3fe8.c and OpenWrt realtek-poe). */
    if (total_dw > limit_dw) {
        st->shed_recover_ticks = 0u;
        for (prio = 0u; prio <= 3u && total_dw > limit_dw; prio++) {
            for (i = st->num_ports; i > 0u && total_dw > limit_dw; i--) {
                uint8_t lport = (uint8_t)(i - 1u);
                uint8_t idx = log_to_phy(st, lport);
                if (st->port_cfg[idx].enable &&
                    !st->shed_active[idx] &&
                    st->port_cfg[idx].priority == prio &&
                    st->port_telem[idx].status == PSE_STATUS_DELIVERING) {
                    total_dw -= st->port_telem[idx].power_dw;
                    st->shed_active[idx] = 1u;
                    st->shed_masks[idx] = bank_bit;
                    st->port_cfg[idx].action_flags = (uint8_t)((st->port_cfg[idx].action_flags & ~0x01u) | 0x02u);
                    st->port_telem[idx].status = PSE_STATUS_DISABLED;
                }
            }
        }
    } else if (any_shed && (limit_dw - total_dw) >= 370u) {
        /* Safe hysteresis auto-recovery: require >= 37.0 W (full PoE+ guardband) of sustained
         * headroom for 8 consecutive poll cycles (~5-10 s) before re-enabling ONE highest-priority
         * shed port, preventing relay chatter while self-healing after transient overload clears. */
        if (++st->shed_recover_ticks >= 8u) {
            st->shed_recover_ticks = 0u;
            bool recovered = false;
            for (uint8_t rprio = 4u; rprio > 0u && !recovered; rprio--) {
                uint8_t want_prio = (uint8_t)(rprio - 1u);
                for (i = 0u; i < st->num_ports; i++) {
                    uint8_t idx = log_to_phy(st, i);
                    if (st->port_cfg[idx].enable &&
                        st->shed_active[idx] &&
                        st->port_cfg[idx].priority == want_prio) {
                        st->shed_active[idx] = 0u;
                        st->shed_masks[idx] = 0u;
                        st->port_telem[idx].status = PSE_STATUS_SEARCHING;
                        recovered = true;
                        break;
                    }
                }
            }
        }
    } else {
        st->shed_recover_ticks = 0u;
    }

    st->consumption_dw = (uint16_t)((total_dw > 0xFFFFu) ? 0xFFFFu : total_dw);
}

void poe_proto_handle_frame(poe_state_t *st, const uint8_t *rx, size_t rx_len, uint8_t tx[POE_FRAME_LEN])
{
    uint8_t cmd;
    uint8_t port;

    memset(tx, 0xFF, POE_FRAME_LEN);
    if (rx_len < POE_FRAME_LEN) {
        tx[0] = POE_ERR_SHORT_FRAME;
        tx[POE_FRAME_LEN - 1u] = poe_frame_checksum(tx);
        return;
    }
    if (poe_frame_checksum(rx) != rx[POE_FRAME_LEN - 1u]) {
        tx[0] = POE_ERR_BAD_CHECKSUM;
        tx[POE_FRAME_LEN - 1u] = poe_frame_checksum(tx);
        return;
    }

    cmd = rx[0];
    port = rx[2];
    tx[0] = cmd;
    tx[1] = rx[1];

    switch (cmd) {
    /* ===== Write commands (0x00..0x1F) ===== */
    case POE_CMD_PORT_ENABLE:
        if (port < st->num_ports) {
            uint8_t phy = log_to_phy(st, port);
            st->port_cfg[phy].enable = (rx[3] != 0u) ? 1u : 0u;
            st->shed_active[phy] = 0u;
            st->shed_masks[phy] = 0u;
            st->port_telem[phy].status = st->port_cfg[phy].enable ? PSE_STATUS_SEARCHING : PSE_STATUS_DISABLED;
            st->config_dirty = 1u;
            tx[2] = port;
            tx[3] = 0u;
        }
        break;

    case POE_CMD_PORT_MAP_EN:
        if (rx[2] == 2u) {
            st->factory_map_en = 0u;
            st->factory_rst_requested = 1u;
        } else {
            st->port_map_en = (rx[2] != 0u) ? 1u : 0u;
        }
        st->config_dirty = 1u;
        tx[2] = 0u;
        break;

    case POE_CMD_PORT_RESET:
        if (port < st->num_ports && rx[3] == 1u) {
            uint8_t phy = log_to_phy(st, port);
            st->shed_active[phy] = 0u;
            st->shed_masks[phy] = 0u;
            st->port_cfg[phy].action_flags |= 0x02u;
            tx[2] = port;
            tx[3] = 0u;
        }
        break;

    case POE_CMD_PORT_CLEAR_FAULT:
        if (port < st->num_ports && rx[3] == 1u) {
            uint8_t phy = log_to_phy(st, port);
            st->shed_active[phy] = 0u;
            st->shed_masks[phy] = 0u;
            st->port_cfg[phy].action_flags |= 0x04u;
            tx[2] = port;
            tx[3] = 0u;
        }
        break;

    case POE_CMD_ALL_PORTS_EN: {
        uint8_t i;
        uint8_t en = (rx[2] != 0u) ? 1u : 0u;
        for (i = 0u; i < st->num_ports; i++) {
            uint8_t phy = log_to_phy(st, i);
            st->port_cfg[phy].enable = en;
            st->shed_active[phy] = 0u;
            st->shed_masks[phy] = 0u;
            st->port_telem[phy].status = en ? PSE_STATUS_SEARCHING : PSE_STATUS_DISABLED;
        }
        st->shed_recover_ticks = 0u;
        st->config_dirty = 1u;
        tx[2] = 0u;
        break;
    }

    case POE_CMD_GLOBAL_LIMIT_MODE:
        st->global_limit_mode = (uint8_t)(rx[2] & 0x03u);
        st->config_dirty = 1u;
        tx[2] = 0u;
        break;

    case POE_CMD_PSE_RESET_REQ:
        if (rx[2] == 1u) {
            st->reset_requested = 1u;
        }
        tx[2] = 0u;
        break;

    case POE_CMD_GLOBAL_THRESH:
        /* OEM 0x2514 (0x0A): 0x200003b5..0x200003b9 */
        memcpy(st->global_thresh, &rx[2], sizeof(st->global_thresh));
        st->uvlo_off = rx[2];
        st->ovlo_off = rx[5];
        st->config_dirty = 1u;
        tx[2] = 0u;
        break;

    case POE_CMD_GLOBAL_ALLOC_MODE:
        st->alloc_flags = rx[2];
        st->config_dirty = 1u;
        tx[2] = 0u;
        break;

    case POE_CMD_PORT_FAULT_MASK:
        st->fault_mask = rx[2];
        st->config_dirty = 1u;
        tx[2] = 0u;
        break;

    case POE_CMD_FACTORY_MAP_SET:
        /* OEM 0x2514 (0x0E): set logical->physical factory map entry */
        if (port < st->num_ports && rx[3] < BCM59121_MAX_PORTS) {
            st->port_map[port] = rx[3];
            st->rev_map[rx[3]] = port;
            st->factory_map_en = 1u;
            st->config_dirty = 1u;
        }
        tx[2] = 0u;
        break;

    case POE_CMD_PORT_DETECT: {
        /* Broadcom dialect 0x10: rx[2]=port or 0x7F (ALL), rx[3]=detection_type */
        uint8_t i;
        if (port == POE_PORT_ID_ALL) {
            for (i = 0u; i < st->num_ports; i++) {
                uint8_t phy = log_to_phy(st, i);
                port_cfg_set_detect(&st->port_cfg[phy], rx[3]);
            }
            st->config_dirty = 1u;
            tx[2] = port;
            tx[3] = 0u;
        } else if (port < st->num_ports) {
            uint8_t phy = log_to_phy(st, port);
            port_cfg_set_detect(&st->port_cfg[phy], rx[3]);
            st->config_dirty = 1u;
            tx[2] = port;
            tx[3] = 0u;
        }
        break;
    }

    case POE_CMD_PORT_CLASS: {
        /* Broadcom dialect 0x11: 4-port packed (port, enable) pairs */
        uint8_t k;
        for (k = 0u; k < 4u; k++) {
            uint8_t p = rx[2u + k * 2u];
            uint8_t en = rx[3u + k * 2u];
            if (p != 0xFFu && p < st->num_ports) {
                uint8_t phy = log_to_phy(st, p);
                port_cfg_set_class_en(&st->port_cfg[phy], en);
                tx[2u + k * 2u] = p;
                tx[3u + k * 2u] = 0u;
                st->config_dirty = 1u;
            }
        }
        break;
    }

    case POE_CMD_PORT_DISCONNECT: {
        /* Broadcom dialect 0x13: rx[2]=port or 0x7F (ALL), rx[3]=disconnect_type */
        uint8_t i;
        if (port == POE_PORT_ID_ALL) {
            for (i = 0u; i < st->num_ports; i++) {
                uint8_t phy = log_to_phy(st, i);
                port_cfg_set_disc(&st->port_cfg[phy], rx[3]);
            }
            st->config_dirty = 1u;
            tx[2] = port;
            tx[3] = 0u;
        } else if (port < st->num_ports) {
            uint8_t phy = log_to_phy(st, port);
            port_cfg_set_disc(&st->port_cfg[phy], rx[3]);
            st->config_dirty = 1u;
            tx[2] = port;
            tx[3] = 0u;
        }
        break;
    }

    case POE_CMD_PORT_LIMIT_TYPE: {
        /* Broadcom dialect 0x15: 4-port packed (port, limit_type) pairs */
        uint8_t k;
        for (k = 0u; k < 4u; k++) {
            uint8_t p = rx[2u + k * 2u];
            uint8_t ltype = rx[3u + k * 2u];
            if (p != 0xFFu && p < st->num_ports) {
                uint8_t phy = log_to_phy(st, p);
                st->port_cfg[phy].limit_type = (uint8_t)(ltype & 0x03u);
                tx[2u + k * 2u] = p;
                tx[3u + k * 2u] = 0u;
                st->config_dirty = 1u;
            }
        }
        break;
    }

    case POE_CMD_PORT_LIMIT_VAL:
        /* Broadcom dialect 0x16: rx[2]=port, rx[3]=budget in 0.2 W units */
        if (port < st->num_ports) {
            uint8_t phy = log_to_phy(st, port);
            st->port_cfg[phy].limit_02w = rx[3];
            st->port_cfg[phy].limit_w = (uint8_t)(rx[3] / 5u);
            st->config_dirty = 1u;
            tx[2] = port;
            tx[3] = 0u;
        }
        break;

    case POE_CMD_GLOBAL_MGMT:
        st->mgmt_mode = (uint8_t)(rx[2] & 0x07u);
        st->config_dirty = 1u;
        tx[2] = 0u;
        break;

    case POE_CMD_GLOBAL_BUDGET: {
        /* G13 FIX: OEM 0x2514 indexes bank by rx[2]; budget=BE16(rx[3..4]), guard=BE16(rx[5..6]) */
        uint8_t bank = rx[2];
        if (bank < POE_MAX_BANKS) {
            uint8_t i;
            st->budget_dw[bank] = (uint16_t)(((uint16_t)rx[3] << 8) | rx[4]);
            st->guard_dw[bank]  = (uint16_t)(((uint16_t)rx[5] << 8) | rx[6]);
            for (i = 0u; i < BCM59121_MAX_PORTS; i++) {
                st->shed_active[i] = 0u;
                st->shed_masks[i] = 0u;
            }
            st->shed_recover_ticks = 0u;
            st->config_dirty = 1u;
        }
        tx[2] = bank;
        tx[3] = 0u;
        break;
    }

    case POE_CMD_PORT_PRIORITY: {
        /* Broadcom dialect 0x1A: 4-port packed (port, priority: 0=Low..3=Crit) */
        uint8_t k;
        for (k = 0u; k < 4u; k++) {
            uint8_t p = rx[2u + k * 2u];
            uint8_t prio = rx[3u + k * 2u];
            if (p != 0xFFu && p < st->num_ports) {
                uint8_t phy = log_to_phy(st, p);
                st->port_cfg[phy].priority = (uint8_t)(prio & 0x03u);
                tx[2u + k * 2u] = p;
                tx[3u + k * 2u] = 0u;
                st->config_dirty = 1u;
            }
        }
        break;
    }

    case POE_CMD_PORT_POE_MODE: {
        /* Broadcom dialect 0x1C: 4-port packed (port, mode: 0=PoE,1=Leg,2=pre-AT,3=PoE+) */
        uint8_t k;
        for (k = 0u; k < 4u; k++) {
            uint8_t p = rx[2u + k * 2u];
            uint8_t mode = (uint8_t)(rx[3u + k * 2u] & 0x03u);
            if (p != 0xFFu && p < st->num_ports) {
                uint8_t phy = log_to_phy(st, p);
                port_cfg_set_mode(&st->port_cfg[phy], mode);
                st->port_cfg[phy].poe_plus = (mode >= POE_MODE_PRE_POE_PLUS) ? 1u : 0u;
                if (st->port_cfg[phy].limit_type != 2u) {
                    st->port_cfg[phy].limit_w = st->port_cfg[phy].poe_plus
                                                    ? POE_PORT_DEFAULT_WATTS_AT
                                                    : POE_PORT_DEFAULT_WATTS_AF;
                    st->port_cfg[phy].limit_02w = st->port_cfg[phy].poe_plus
                                                      ? POE_PORT_DEFAULT_02W_AT
                                                      : POE_PORT_DEFAULT_02W_AF;
                }
                tx[2u + k * 2u] = p;
                tx[3u + k * 2u] = 0u;
                st->config_dirty = 1u;
            }
        }
        break;
    }

    case POE_CMD_SAVE_CONFIG:
        st->config_dirty = 0u;
        st->save_requested = 1u;
        if (st->hal && st->hal->save_config) {
            st->hal->save_config();
        }
        tx[2] = 0u;
        break;

    /* ===== Read commands (0x20..0x30) — EXACT OEM 0x2ec8 OFFSETS ===== */
    case POE_CMD_GET_SYS_INFO:
        /* G5 FIX: exact match to OEM 0x2f62..0x2fca & live realtek-poe "v20.3" */
        tx[2] = st->mode_flags;
        tx[3] = st->num_ports;
        tx[4] = st->factory_map_en ? 0u : st->port_map_en;
        tx[5] = (uint8_t)(BCM59121_DEVICE_ID >> 8);   /* 0xE1 */
        tx[6] = (uint8_t)(BCM59121_DEVICE_ID & 0xFFu);/* 0x21 */
        tx[7] = POE_FW_VER_MAJOR;                     /* 20 -> "v20.3" */
        tx[8] = POE_MCU_TYPE_M05XX;                   /* 1 -> Nuvoton M05xx */
        tx[9] = (uint8_t)((st->config_dirty ? 0x01u : 0x00u) |
                          (st->reset_occurred ? 0x02u : 0x00u) |
                          (st->global_disable ? 0x04u : 0x00u) |
                          (st->factory_map_en ? 0x08u : 0x00u));
        tx[10] = POE_FW_VER_MINOR;                    /* 3 -> B3 */
        st->reset_occurred = 0u;                      /* OEM clears on read */
        break;

    case POE_CMD_GET_PORT_STATUS:
        /* OEM 0x308e */
        if (port < st->num_ports) {
            uint8_t phy = log_to_phy(st, port);
            const bcm59121_port_telem_t *pt = &st->port_telem[phy];
            tx[2] = port;
            tx[3] = pt->status;
            tx[4] = pt->detected_class;
            tx[5] = pt->fault_code;
            tx[6] = st->port_cfg[phy].poe_plus;
            tx[7] = st->port_cfg[phy].limit_w;
            tx[8] = (uint8_t)((pt->raw_flags >> 2) & 0x03u);
            tx[9] = (uint8_t)(pt->raw_flags & 0x03u);
            tx[10] = (uint8_t)((pt->raw_flags >> 4) & 0x03u);
        }
        break;

    case POE_CMD_GET_PORT_EXT:
        /* OEM 0x3100 */
        if (port < st->num_ports) {
            uint8_t phy = log_to_phy(st, port);
            const bcm59121_port_telem_t *pt = &st->port_telem[phy];
            tx[2] = port;
            tx[3] = pt->ext_bytes[1];
            tx[4] = (uint8_t)(pt->ext_bytes[0] >> 4);
            tx[5] = (uint8_t)(pt->ext_bytes[0] & 0x0Fu);
            tx[6] = pt->ext_bytes[2];
            tx[7] = pt->ext_bytes[3];
        }
        break;

    case POE_CMD_GET_SYS_POWER: {
        /* OEM 0x318a */
        uint16_t rep = poe_reported_budget_dw(st);
        tx[2] = (uint8_t)(st->consumption_dw >> 8);
        tx[3] = (uint8_t)(st->consumption_dw & 0xFFu);
        tx[4] = (uint8_t)(rep >> 8);
        tx[5] = (uint8_t)(rep & 0xFFu);
        tx[6] = st->active_bank;
        tx[7] = st->global_limit_mode;
        break;
    }

    case POE_CMD_GET_PORT_CFG:
        /* Aligned to realtek-poe poe_reply_port_config (0x25) */
        if (port < st->num_ports) {
            uint8_t phy = log_to_phy(st, port);
            const bcm59121_port_cfg_t *c = &st->port_cfg[phy];
            tx[2] = port;
            tx[3] = (uint8_t)(c->enable & 0x03u);
            tx[4] = (uint8_t)(c->action_flags & 0x01u); /* auto_powerup */
            tx[5] = port_cfg_get_detect(c);
            tx[6] = port_cfg_get_class_en(c);
            tx[7] = port_cfg_get_disc(c);
            tx[8] = (uint8_t)(c->pair_mode & 0x03u);
        }
        break;

    case POE_CMD_GET_PORT_DETAIL:
        /* Aligned to realtek-poe poe_reply_port_ext_config (0x26) */
        if (port < st->num_ports) {
            uint8_t phy = log_to_phy(st, port);
            const bcm59121_port_cfg_t *c = &st->port_cfg[phy];
            tx[2] = port;
            tx[3] = port_cfg_get_mode(c);
            tx[4] = (uint8_t)(c->limit_type & 0x03u);
            tx[5] = c->limit_02w;
            tx[6] = (uint8_t)(c->priority & 0x03u);
            tx[7] = st->port_map[port];
            tx[8] = 0xFFu; /* Broadcom dialect: primary_pse_output == mapping */
        }
        break;

    case POE_CMD_GET_PORT_SHORT_ST: {
        /* Broadcom dialect 0x28: 4-port packed short status query */
        uint8_t k;
        for (k = 0u; k < 4u; k++) {
            uint8_t p = rx[2u + k * 2u];
            if (p != 0xFFu && p < st->num_ports) {
                uint8_t phy = log_to_phy(st, p);
                tx[2u + k * 2u] = p;
                tx[3u + k * 2u] = (uint8_t)(st->port_telem[phy].status & 0x0Fu);
            } else {
                tx[2u + k * 2u] = 0xFFu;
                tx[3u + k * 2u] = 0xFFu;
            }
        }
        break;
    }

    case POE_CMD_GET_MCU_EXT_CFG:
        /* Broadcom dialect 0x2B + Stock OEM parity: live UVLO/OVLO + global_limit_mode */
        tx[2] = st->uvlo_off;
        tx[3] = st->alloc_flags;
        tx[4] = st->mgmt_mode;
        tx[5] = (st->num_ports > 0u) ? port_cfg_get_disc(&st->port_cfg[0]) : 2u;
        tx[6] = st->fault_mask; /* ddflag */
        tx[7] = st->ovlo_off;
        tx[8] = st->num_chips;
        tx[9] = st->global_limit_mode;
        tx[10] = 0u;
        break;

    case POE_CMD_GET_BANK_POWER: {
        /* OEM 0x302c */
        uint8_t b = (port < POE_MAX_BANKS) ? port : 0u;
        tx[2] = st->active_bank;
        tx[3] = (uint8_t)(st->budget_dw[b] >> 8);
        tx[4] = (uint8_t)(st->budget_dw[b] & 0xFFu);
        tx[5] = (uint8_t)(st->guard_dw[b] >> 8);
        tx[6] = (uint8_t)(st->guard_dw[b] & 0xFFu);
        tx[7] = 0u;
        tx[8] = 0u;
        tx[9] = 0u;
        tx[10] = 0u;
        break;
    }

    case POE_CMD_GET_PORT_WATT_INT:
        /* OEM 0x2c60 (0x29): integer watts (power_dw / 10) */
        if (port < st->num_ports) {
            uint8_t phy = log_to_phy(st, port);
            tx[2] = port;
            tx[3] = (uint8_t)(st->port_telem[phy].power_dw / 10u);
        }
        break;

    case POE_CMD_GET_GROUP_STATUS: {
        /* OEM 0x3136 */
        uint8_t i;
        uint8_t base = (uint8_t)(port * BCM59121_PORTS_PER_CHIP);
        tx[2] = port;
        for (i = 0u; i < BCM59121_PORTS_PER_CHIP; i++) {
            uint8_t idx = (uint8_t)(base + i);
            if (idx < st->num_ports) {
                uint8_t phy = log_to_phy(st, idx);
                const bcm59121_port_telem_t *pt = &st->port_telem[phy];
                tx[3u + i] = (uint8_t)((st->port_cfg[phy].poe_plus ? 0x80u : 0x00u) |
                                       ((pt->detected_class & 0x07u) << 4) |
                                       (pt->status & 0x07u));
            }
        }
        break;
    }

    case POE_CMD_GET_PORT_MAP: {
        /* OEM 0x2fd0 */
        uint8_t i;
        tx[2] = port;
        for (i = 0u; i < 8u && (uint8_t)(port + i) < st->num_ports; i++) {
            tx[3u + i] = st->port_map[port + i];
        }
        break;
    }

    case POE_CMD_GET_PORT_TELEM:
        /* G5 FIX: OEM 0x329c returns (voltage, current, temp_C, power) BE u16 */
        if (port < st->num_ports) {
            uint8_t phy = log_to_phy(st, port);
            const bcm59121_port_telem_t *pt = &st->port_telem[phy];
            int16_t temp_c = bcm59121_raw_temp_to_c(pt->raw_temp);
            tx[2]  = port;
            tx[3]  = (uint8_t)(pt->voltage_dv >> 8);
            tx[4]  = (uint8_t)(pt->voltage_dv & 0xFFu);
            tx[5]  = (uint8_t)(pt->current_ma >> 8);
            tx[6]  = (uint8_t)(pt->current_ma & 0xFFu);
            tx[7]  = (uint8_t)(((uint16_t)temp_c) >> 8);
            tx[8]  = (uint8_t)(((uint16_t)temp_c) & 0xFFu);
            tx[9]  = (uint8_t)(pt->power_dw >> 8);
            tx[10] = (uint8_t)(pt->power_dw & 0xFFu);
        }
        break;

    /* ===== Extended 0x40..0x47 (OEM 0x2798) ===== */
    case POE_CMD_EXT_CHIP_LIST: {
        uint8_t i;
        tx[2] = 0u;
        for (i = 0u; i < 6u && (uint8_t)(port + i) < st->num_chips; i++) {
            tx[3u + i] = st->chip_addrs[port + i];
        }
        break;
    }
    case POE_CMD_EXT_LED_CFG_SET:
        memcpy(st->led_cfg, &rx[2], sizeof(st->led_cfg));
        st->config_dirty = 1u;
        tx[2] = 0u;
        break;
    case POE_CMD_EXT_LED_CFG_GET:
        memcpy(&tx[2], st->led_cfg, sizeof(st->led_cfg));
        break;
    case POE_CMD_EXT_ALERT_SET:
        memcpy(st->alert_cfg, &rx[2], sizeof(st->alert_cfg));
        st->config_dirty = 1u;
        tx[2] = 0u;
        break;
    case POE_CMD_EXT_ALERT_GET:
        memcpy(&tx[2], st->alert_cfg, sizeof(st->alert_cfg));
        break;
    case POE_CMD_EXT_FLAGS_SET:
        st->ext_flags[0] = (rx[2] != 0u) ? 1u : 0u;
        st->ext_flags[1] = (rx[3] != 0u) ? 1u : 0u;
        st->ext_flags[2] = (rx[4] != 0u) ? 1u : 0u;
        tx[2] = 0u;
        break;

    /* ===== Extended 0x50..0x55 (OEM 0x3484) ===== */
    case POE_CMD_EXT_CHIP_RST_MASK:
        st->chip_reset_mask = (uint16_t)(((uint16_t)rx[2] << 8) | rx[3]);
        tx[2] = 0u;
        break;
    case POE_CMD_EXT_READ_PHY2LOG: {
        uint8_t i;
        for (i = 0u; i < 8u && (uint8_t)(port + i) < BCM59121_MAX_PORTS; i++) {
            tx[2u + i] = st->rev_map[port + i];
        }
        break;
    }
    case POE_CMD_EXT_READ_LOG2PHY: {
        uint8_t i;
        for (i = 0u; i < 8u && (uint8_t)(port + i) < BCM59121_MAX_PORTS; i++) {
            tx[2u + i] = st->port_map[port + i];
        }
        break;
    }
    case POE_CMD_EXT_SET_MARGIN:
        st->margin_dw = rx[2];
        tx[2] = 0u;
        break;
    case POE_CMD_EXT_READ_PORT_RAW:
        if (port < st->num_ports) {
            const bcm59121_port_telem_t *pt = &st->port_telem[port];
            tx[2] = port;
            tx[3] = pt->status;
            tx[4] = pt->detected_class;
            tx[5] = (uint8_t)(pt->fault_code & 1u);
            tx[6] = (uint8_t)((pt->fault_code >> 1) & 1u);
            tx[7] = (uint8_t)((pt->fault_code >> 2) & 1u);
            tx[8] = (uint8_t)((pt->fault_code >> 3) & 1u);
            tx[9] = st->shed_active[port];
        }
        break;
    case POE_CMD_EXT_READ_PDID: {
        uint32_t pdid = (st->hal && st->hal->read_pdid) ? st->hal->read_pdid() : 0x00005164u;
        tx[2] = 0u;
        tx[3] = (uint8_t)(pdid >> 24);
        tx[4] = (uint8_t)(pdid >> 16);
        tx[5] = (uint8_t)(pdid >> 8);
        tx[6] = (uint8_t)(pdid & 0xFFu);
        tx[7] = st->num_chips;
        break;
    }

    /* ===== Safe 2-way diagnostic opcodes (0x60..0x63) ===== */
    case POE_CMD_DIAG_MEM_READ: {
        uint32_t addr = ((uint32_t)rx[2] << 24) | ((uint32_t)rx[3] << 16) |
                        ((uint32_t)rx[4] << 8)  |  (uint32_t)rx[5];
        uint8_t buf[8] = {};
        if (st->hal && st->hal->mem_read8 && st->hal->mem_read8(addr, buf)) {
            tx[2] = 0u;
            memcpy(&tx[3], buf, 8u);
        } else {
            tx[2] = 0xFFu;
        }
        break;
    }
    case POE_CMD_DIAG_CRC_INFO: {
        uint16_t stored = 0u;
        uint16_t calc = (st->hal && st->hal->aprom_crc_calc) ? st->hal->aprom_crc_calc(&stored) : 0u;
        tx[2] = 0u;
        tx[3] = (uint8_t)(calc >> 8);
        tx[4] = (uint8_t)(calc & 0xFFu);
        tx[5] = (uint8_t)(stored >> 8);
        tx[6] = (uint8_t)(stored & 0xFFu);
        tx[7] = (calc == stored) ? 1u : 0u;
        tx[8] = 'C';
        tx[9] = 'R';
        tx[10] = POE_FW_VER_MINOR;
        break;
    }
    case POE_CMD_DIAG_BCM_SLICE: {
        uint8_t buf[7] = {};
        if (st->hal && st->hal->bcm_slice_read && st->hal->bcm_slice_read(rx[2], rx[3], buf)) {
            tx[2] = 0u;
            tx[3] = rx[2];
            memcpy(&tx[4], buf, 7u);
        } else {
            tx[2] = 0xFFu;
        }
        break;
    }
    case POE_CMD_DIAG_HEALTH: {
        uint32_t up = (st->hal && st->hal->get_uptime_ms) ? st->hal->get_uptime_ms() : 0u;
        tx[2] = 0u;
        tx[3] = (uint8_t)(up >> 24);
        tx[4] = (uint8_t)(up >> 16);
        tx[5] = (uint8_t)(up >> 8);
        tx[6] = (uint8_t)(up & 0xFFu);
        tx[7] = st->i2c_err_cnt;
        tx[8] = st->bcm_reload_cnt;
        tx[9] = (uint8_t)((st->global_disable ? 0x01u : 0x00u) |
                          (st->fault_alert ? 0x02u : 0x00u) |
                          (st->config_dirty ? 0x04u : 0x00u));
        tx[10] = st->num_chips;
        break;
    }

    /* ===== System / LDROM IAP (0xE0): OEM 0x2ec8 checks subcommand in rx[1] (0xC0/0xE0/0xF0), key rx[2]=0xAA ===== */
    case POE_CMD_EXT_SYS_CTL:
        tx[2] = 0u;
        if (rx[1] == POE_EXT_SUB_CLEAR_IMAGE && rx[2] == 0xAAu) {
            st->ldrom_requested = 1u;
        } else if (rx[1] == POE_EXT_SUB_CLEAR_CFG && rx[2] == 0xAAu) {
            st->clear_cfg_requested = 1u;
            if (st->hal && st->hal->clear_config) {
                st->hal->clear_config();
            }
        } else if (rx[1] == POE_EXT_SUB_FACTORY_RESET && rx[2] == 0xAAu) {
            st->factory_rst_requested = 1u;
            if (st->hal && st->hal->factory_reset) {
                st->hal->factory_reset();
            }
        } else {
            tx[3] = st->config_dirty;
        }
        break;

    default:
        tx[2] = 0u;
        break;
    }

    tx[POE_FRAME_LEN - 1u] = poe_frame_checksum(tx);
}
