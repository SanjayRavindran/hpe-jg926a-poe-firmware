#include "bcm59121.h"
#include <string.h>

/* Verified OEM 0x8970 table (uint8_t[8], units 0.1 W) */
const uint8_t bcm59121_class_limit_dw[8] = {
    162u, 42u, 74u, 162u, 162u, 162u, 162u, 162u
};

/* Verified OEM 0x8978 table (uint16_t[4] LE, units 0.1 W — used by 0x3b4c) */
const uint16_t bcm59121_mode_limit_dw[4] = {
    225u, 265u, 312u, 370u
};

int16_t bcm59121_raw_temp_to_c(uint16_t raw_temp)
{
    /* Exact formula from OEM M0516LDE1 0x329c (0x3358..0x336e):
     * temp_C = 120 - ((0x4AD - raw_temp) * 3) / 20 */
    int32_t diff = (int32_t)0x04AD - (int32_t)raw_temp;
    int32_t num = (int32_t)(int16_t)(diff * 3);
    return (int16_t)(120 - (num / 20));
}

static uint16_t bcm_fw_crc16_buypass(const uint8_t *payload_15872)
{
    uint16_t crc = 0x0000u;
    for (uint32_t pos = 0u; pos < (BCM59121_FW_NUM_CHUNKS * BCM59121_FW_CHUNK_SIZE - 2u); pos++) {
        uint8_t byte = (pos < BCM59121_FW_PAYLOAD_LEN && payload_15872 != nullptr)
                       ? payload_15872[pos] : 0u;
        crc ^= (uint16_t)((uint16_t)byte << 8u);
        for (uint8_t b = 0u; b < 8u; b++) {
            crc = (uint16_t)((crc & 0x8000u) ? (((uint16_t)(crc << 1u)) ^ 0x8005u)
                                             : ((uint16_t)(crc << 1u)));
        }
    }
    return crc;
}

size_t bcm59121_build_fw_chunk(uint8_t out_buf[68], uint16_t chunk_idx, const uint8_t *payload_15872)
{
    /* Exact protocol from OEM M0516LDE1 FUN_00002448:
     *   chunk 0..255 : 0x70 0x80 <hi> <lo> <64 B> (68 B total)
     *     bytes 0x0000..0x3DFF verbatim from embedded payload_15872
     *     bytes 0x3E00..0x3FFD zero-padded
     *     bytes 0x3FFE..0x3FFF dynamic BE16 CRC-16/BUYPASS (= 0x402C for OEM blob)
     *   chunk 256    : 0x70 0x40 (2 B total — execute loaded RAM image) */
    if (chunk_idx >= BCM59121_FW_NUM_CHUNKS) {
        out_buf[0] = BCM59121_BOOT_CMD;
        out_buf[1] = BCM59121_BOOT_SUB_EXEC;
        return 2u;
    }

    uint32_t addr = (uint32_t)chunk_idx * BCM59121_FW_CHUNK_SIZE;
    size_t i;
    out_buf[0] = BCM59121_BOOT_CMD;
    out_buf[1] = BCM59121_BOOT_SUB_WRITE;
    out_buf[2] = (uint8_t)((addr >> 8) & 0xFFu);
    out_buf[3] = (uint8_t)(addr & 0xFFu);
    for (i = 0u; i < BCM59121_FW_CHUNK_SIZE; i++) {
        uint32_t pos = addr + (uint32_t)i;
        if (pos < BCM59121_FW_PAYLOAD_LEN && payload_15872 != nullptr) {
            out_buf[4u + i] = payload_15872[pos];
        } else {
            out_buf[4u + i] = 0u;
        }
    }
    if (chunk_idx == (BCM59121_FW_NUM_CHUNKS - 1u)) {
        uint16_t crc = bcm_fw_crc16_buypass(payload_15872);
        out_buf[4u + 62u] = (uint8_t)((crc >> 8u) & 0xFFu);
        out_buf[4u + 63u] = (uint8_t)(crc & 0xFFu);
    }
    return 68u;
}

void bcm59121_pack_port_cfg5(const bcm59121_port_cfg_t *c, uint8_t local_port,
                             bool force_off, uint8_t out[5])
{
    /* Exact proven BCM59121 B0 5-byte port config (0x7b42 + live 0x20000180 = 59 9b 4d <p> <p>):
     *   b[0]: bit6=class_en, bits[5:3]=detect, bit2=0, bits[1:0]=enable
     *   b[1]: bits[7:6]=priority, bits[5:4]=limit_type, bits[3:2]=poe_mode, bits[1:0]=pair_mode
     *   b[2]: limit_02w (0.2 W units; 77 = 0x4D = 15.4 W, 150 = 30.0 W)
     *   b[3]: pair_a_partner (local_port & 7), bit7=4pair_en (0 on 2-pair JG926A)
     *   b[4]: pair_b_partner (local_port & 7), bt fields = 0 */
    uint8_t b0 = (uint8_t)((port_cfg_get_class_en(c) << 6) |
                           ((port_cfg_get_detect(c) & 0x07u) << 3) |
                           (c->enable & 0x03u));
    uint8_t b1 = (uint8_t)(((c->priority & 0x03u) << 6) |
                           ((c->limit_type & 0x03u) << 4) |
                           ((port_cfg_get_mode(c) & 0x03u) << 2) |
                           (c->pair_mode & 0x03u));
    if (force_off) {
        b0 &= 0xFCu; /* OEM 0x1fd4: P2.0 == 0 forces all ports off */
    }
    out[0] = b0;
    out[1] = b1;
    out[2] = c->limit_02w;
    out[3] = (uint8_t)(local_port & 0x07u);
    out[4] = (uint8_t)(local_port & 0x07u);
}

void bcm59121_unpack_port_cfg5(const uint8_t in[5], bcm59121_port_cfg_t *c)
{
    uint8_t mode = (uint8_t)((in[1] >> 2) & 0x03u);
    c->enable     = (uint8_t)(in[0] & 0x03u);
    c->pair_mode  = (uint8_t)(in[1] & 0x03u);
    c->limit_type = (uint8_t)((in[1] >> 4) & 0x03u);
    c->priority   = (uint8_t)((in[1] >> 6) & 0x03u);
    c->poe_plus   = (mode >= 2u) ? 1u : 0u;
    c->limit_02w  = in[2];
    c->limit_w    = (uint8_t)(in[2] / 5u);
    port_cfg_set_mode(c, mode);
    port_cfg_set_detect(c, (uint8_t)((in[0] >> 3) & 0x07u));
    port_cfg_set_class_en(c, (uint8_t)((in[0] >> 6) & 0x01u));
}

size_t bcm59121_build_config_26(uint8_t out_buf[BCM59121_CFG_TOTAL_LEN],
                                const uint16_t shed_masks[BCM59121_PORTS_PER_CHIP],
                                uint8_t global_mode,
                                const bcm59121_port_cfg_t cfg[BCM59121_PORTS_PER_CHIP],
                                uint8_t reset_byte,
                                uint8_t uvlo_off,
                                uint8_t ovlo_off,
                                uint8_t auto_disc,
                                uint8_t global_flags,
                                bool global_disable)
{
    size_t i;
    memset(out_buf, 0, BCM59121_CFG_TOTAL_LEN);

    /* 0x00: command opcode 0x26 */
    out_buf[0x00] = BCM59121_CMD_CONFIG_PUSH;

    /* 0x01..0x10: 8 x BE16 shed/group masks */
    for (i = 0u; i < BCM59121_PORTS_PER_CHIP; i++) {
        uint16_t m = shed_masks ? shed_masks[i] : 0u;
        out_buf[0x01u + i * 2u] = (uint8_t)(m >> 8);
        out_buf[0x02u + i * 2u] = (uint8_t)(m & 0xFFu);
    }

    /* 0x11: global power limit mode (DAT_200003b4) */
    out_buf[0x11] = global_mode;

    /* 0x12..0x39: 8 x 5-byte port configs (exact BCM59121 B0 0x8440 layout) */
    for (i = 0u; i < BCM59121_PORTS_PER_CHIP; i++) {
        bcm59121_pack_port_cfg5(&cfg[i], (uint8_t)i, global_disable, &out_buf[0x12u + i * 5u]);
    }

    /* 0x3A..0x41: 8 x per-port action bytes */
    for (i = 0u; i < BCM59121_PORTS_PER_CHIP; i++) {
        out_buf[0x3Au + i] = cfg[i].action_flags;
    }

    /* 0x42..0x46: reset (0xB3), UVLO, OVLO, auto_disc, global_flags */
    out_buf[0x42] = reset_byte;
    out_buf[0x43] = uvlo_off;
    out_buf[0x44] = ovlo_off;
    out_buf[0x45] = auto_disc;
    out_buf[0x46] = global_flags;
    return BCM59121_CFG_TOTAL_LEN;
}

bool bcm59121_parse_telemetry_69(bcm59121_chip_t *chip,
                                 bcm59121_port_telem_t ports_out[BCM59121_PORTS_PER_CHIP],
                                 const uint8_t *pkt, size_t len)
{
    size_t p;

    if (chip == nullptr || ports_out == nullptr || pkt == nullptr || len < BCM59121_PKT_TOTAL_LEN) {
        return false;
    }
    if (pkt[0] != BCM59121_PKT_TELEMETRY) {
        return false;
    }

    /* Exact proven BCM59121 B0 139-byte layout (0x43ea/0x7786 + live 192.168.1.20):
     *   0x00       : 0x69
     *   0x01..0x20 : 32 B (8 x 4 B status: s[0]=class/flags, s[1]=det_res/PG, s[2]=pair, s[3]=status)
     *   0x21       : reset_cause (BCM 0x4000F01C captured & cleared on boot)
     *   0x22..0x81 : 96 B (8 x 12 B telemetry — LITTLE-ENDIAN u16!)
     *   0x82       : power_bank (BCM 0x4000600C & 7)
     *   0x83..0x8A : 8 B port latched event flags */
    const uint8_t *status_raw = pkt + 0x01u;
    chip->reset_cause = pkt[0x21u];
    const uint8_t *telem_raw = pkt + 0x22u;
    chip->power_bank = pkt[0x82u];

    for (p = 0u; p < BCM59121_PORTS_PER_CHIP; p++) {
        const uint8_t *s = &status_raw[p * 4u];
        const uint8_t *t = &telem_raw[p * 12u];
        bcm59121_port_telem_t *pt = &ports_out[p];

        pt->status = (uint8_t)(s[3] & 0x07u);
        pt->detected_class = (uint8_t)((s[0] >> 3) & 0x07u);
        pt->fault_code = s[1];
        pt->raw_flags = s[2];
        pt->voltage_dv = (uint16_t)((uint16_t)t[0] | ((uint16_t)t[1] << 8));
        pt->current_ma = (uint16_t)((uint16_t)t[2] | ((uint16_t)t[3] << 8));
        pt->raw_temp   = (uint16_t)((uint16_t)t[4] | ((uint16_t)t[5] << 8));
        pt->power_dw   = (uint16_t)((uint16_t)t[6] | ((uint16_t)t[7] << 8));
        pt->ext_bytes[0] = t[8];
        pt->ext_bytes[1] = t[9];
        pt->ext_bytes[2] = t[10];
        pt->ext_bytes[3] = t[11];
        chip->port_events[p] = pkt[0x83u + p];
    }
    return true;
}

#ifndef HOST_TEST
#include "hal_m0516.h"

uint8_t bcm59121_probe_bus(bcm59121_chip_t chips[BCM59121_MAX_CHIPS])
{
    uint8_t count = 0u;
    uint8_t addr;

    memset(chips, 0, sizeof(bcm59121_chip_t) * BCM59121_MAX_CHIPS);
    for (addr = BCM59121_I2C_ADDR_MIN; addr <= BCM59121_I2C_ADDR_MAX; addr = (uint8_t)(addr + BCM59121_I2C_ADDR_STEP)) {
        if (count >= BCM59121_MAX_CHIPS) {
            break;
        }
        if (hal_i2c0_probe(addr)) {
            chips[count].i2c_addr = addr;
            chips[count].base_port = (uint8_t)(count * BCM59121_PORTS_PER_CHIP);
            chips[count].present = true;
            chips[count].reload_chunk = 0xFFFFu;
            count++;
        }
    }
    return count;
}

bool bcm59121_load_firmware(uint8_t addr7)
{
    uint8_t pkt[68];
    uint16_t chunk;
    uint8_t consec_fail = 0u;
    bool ok = true;

    for (chunk = 0u; chunk <= BCM59121_FW_NUM_CHUNKS; chunk++) {
        size_t len = bcm59121_build_fw_chunk(pkt, chunk, bcm59121_fw_payload);
        hal_wdt_kick();
        if (!hal_i2c0_write_read(addr7, pkt, len, nullptr, 0u)) {
            ok = false;
            consec_fail++;
            if (addr7 != BCM59121_I2C_BROADCAST || consec_fail >= 3u) {
                break;
            }
        } else {
            consec_fail = 0u;
        }
        if (addr7 == BCM59121_I2C_BROADCAST) {
            hal_delay_ms((chunk == BCM59121_FW_NUM_CHUNKS) ? 1600u : 1u);
        }
    }
    return ok;
}

void bcm59121_poll_step(bcm59121_chip_t *chips, uint8_t num_chips,
                        bcm59121_port_cfg_t *cfgs,
                        bcm59121_port_telem_t *telem_all,
                        const uint16_t *shed_masks,
                        uint16_t *chip_reset_mask,
                        uint8_t global_mode,
                        uint8_t uvlo_off,
                        uint8_t ovlo_off,
                        uint8_t auto_disc,
                        uint8_t global_flags,
                        bool global_disable,
                        uint8_t *state, uint8_t *chip_idx,
                        uint8_t *i2c_err_cnt, uint8_t *reload_cnt)
{
    uint8_t io_buf[BCM59121_PKT_TOTAL_LEN];
    bcm59121_chip_t *ch;
    uint8_t p;

    if (num_chips == 0u || *chip_idx >= num_chips) {
        *chip_idx = 0u;
        return;
    }

    /* Advance global 50 ms post-exec boot / backoff timers across all chips so healthy chips
     * continue round-robin polling while any reloading chip finishes its 1600 ms boot delay. */
    for (uint8_t ci = 0u; ci < num_chips; ci++) {
        bcm59121_chip_t *rc = &chips[ci];
        if (!rc->fw_loaded && rc->reload_chunk != 0xFFFFu && rc->reload_wait_ticks > 0u) {
            rc->reload_wait_ticks--;
            if (rc->reload_wait_ticks == 0u && rc->reload_chunk >= BCM59121_FW_NUM_CHUNKS) {
                rc->fw_loaded = true;
                rc->reload_chunk = 0xFFFFu;
                rc->reload_err_cnt = 0u;
                if (reload_cnt) {
                    (*reload_cnt)++;
                }
            }
        }
    }

    ch = &chips[*chip_idx];
    if (!ch->present) {
        *chip_idx = (uint8_t)((*chip_idx + 1u) % num_chips);
        return;
    }

    /* Non-blocking per-chip RAM firmware reload (up to 8 chunks = 12.2 ms @ 400 kHz per turn,
     * then advance *chip_idx so healthy chips are never starved!). */
    if (!ch->fw_loaded && ch->reload_chunk != 0xFFFFu) {
        if (ch->reload_wait_ticks == 0u) {
            for (uint8_t batch = 0u; batch < 8u; batch++) {
                size_t len = bcm59121_build_fw_chunk(io_buf, ch->reload_chunk, bcm59121_fw_payload);
                hal_wdt_kick();
                if (hal_i2c0_write_read(ch->i2c_addr, io_buf, len, nullptr, 0u)) {
                    ch->reload_err_cnt = 0u;
                    if (ch->reload_chunk >= BCM59121_FW_NUM_CHUNKS) {
                        ch->reload_wait_ticks = 32u; /* 32 * 50 ms = 1600 ms boot delay */
                        break;
                    }
                    ch->reload_chunk++;
                } else {
                    if (i2c_err_cnt) {
                        (*i2c_err_cnt)++;
                    }
                    if (++ch->reload_err_cnt >= 8u) {
                        /* Back off 2.0 s if chip is unresponsive so I2C0 is not spammed */
                        ch->reload_err_cnt = 0u;
                        ch->reload_wait_ticks = 40u;
                    }
                    break;
                }
            }
        }
        *state = 0u;
        *chip_idx = (uint8_t)((*chip_idx + 1u) % num_chips);
        return;
    }

    switch (*state) {
    case 0u:
        *state = 1u;
        break;
    case 1u: {
        uint8_t rst_byte = 0u;
        if (chip_reset_mask && ((*chip_reset_mask & (uint16_t)(1u << *chip_idx)) != 0u)) {
            rst_byte = BCM59121_RESET_MAGIC;
            *chip_reset_mask &= (uint16_t)~(1u << *chip_idx);
        }
        (void)bcm59121_build_config_26(io_buf,
                                       &shed_masks[ch->base_port],
                                       global_mode,
                                       &cfgs[ch->base_port],
                                       rst_byte, uvlo_off, ovlo_off, auto_disc, global_flags,
                                       global_disable);
        if (hal_i2c0_write_read(ch->i2c_addr, io_buf, BCM59121_CFG_TOTAL_LEN, nullptr, 0u)) {
            /* Clear one-shot action bits 0x7E after successful push (OEM 0x3c30),
             * preserving bit 0 (power grant) and bit 7. */
            for (p = 0u; p < BCM59121_PORTS_PER_CHIP; p++) {
                cfgs[ch->base_port + p].action_flags &= (uint8_t)~0x7Eu;
            }
        } else if (i2c_err_cnt) {
            (*i2c_err_cnt)++;
        }
        *state = 2u;
        break;
    }
    case 2u:
        io_buf[0] = BCM59121_REG_TRIG_TELEM;
        io_buf[1] = 0x01u;
        (void)hal_i2c0_write_read(ch->i2c_addr, io_buf, 2u, nullptr, 0u);
        *state = 3u;
        break;
    default:
        /* Direct SLA+R read (exact match to Stock OEM & BCM59121 B0 IRQ0_Handler 0x47C2) */
        if (hal_i2c0_write_read(ch->i2c_addr, nullptr, 0u, io_buf, BCM59121_PKT_TOTAL_LEN)) {
            /* Schedule non-blocking reload if BCM59121 reports BootROM:
             *   - Stock/legacy signature: (rx[0] & 0x8F) == 0x80
             *   - Live BCM59121 B0 BootROM SLA+R signature (observed on JG926A across all 3 chips):
             *     ch0 (0x20): 00 00 00 00 00 00 00 00 00 00 00 00 80 00 00 00
             *     ch1 (0x22): 00 00 00 00 00 00 08 00 00 00 00 00 80 00 00 00
             *     ch2 (0x24): 00 00 00 00 00 00 10 00 00 00 00 00 80 00 00 00
             *     (rx[6] = chip_idx << 3, rx[12] = 0x80) */
            const bool is_bootrom_legacy = ((io_buf[0] & 0x8Fu) == 0x80u);
            const bool is_bootrom_b0 = (io_buf[0] == 0x00u && io_buf[1] == 0x00u &&
                                        io_buf[12] == 0x80u && ((io_buf[6] & 0x07u) == 0u));
            if (is_bootrom_legacy || is_bootrom_b0) {
                ch->fw_loaded = false;
                ch->reload_chunk = 0u;
                ch->reload_wait_ticks = 0u;
                ch->reload_err_cnt = 0u;
            } else if (bcm59121_parse_telemetry_69(ch, &telem_all[ch->base_port], io_buf, BCM59121_PKT_TOTAL_LEN)) {
                /* Manage power-grant bit 0 (OEM 0x1d58 / 0x1f0a / 0x452c):
                 *   IMPORTANT: Stock BCM59121 B0 (0x54f2) signals power-request via s[1] |= 0x02
                 *   while keeping s[3] = 1 (SEARCHING < 2) unless action_flags & 0x80 is set!
                 *   Therefore MUST check (st == 6 || (fault_code & 0x02)) BEFORE (st < 2), and
                 *   clear 0x81 once FET is ON (st == 2 || (fault_code & 0x0C)). */
                for (p = 0u; p < BCM59121_PORTS_PER_CHIP; p++) {
                    uint8_t idx = (uint8_t)(ch->base_port + p);
                    uint8_t st = telem_all[idx].status;
                    if (st == PSE_STATUS_DELIVERING || (telem_all[idx].fault_code & 0x0Cu) != 0u) {
                        cfgs[idx].action_flags &= (uint8_t)~0x81u;
                    } else if ((st == PSE_STATUS_REQUESTING) || ((telem_all[idx].fault_code & 0x02u) != 0u)) {
                        if (shed_masks[idx] == 0u && cfgs[idx].enable != 0u && !global_disable) {
                            cfgs[idx].action_flags = (uint8_t)((cfgs[idx].action_flags & ~0x80u) | 0x01u);
                        } else {
                            cfgs[idx].action_flags = (uint8_t)((cfgs[idx].action_flags & ~0x01u) | 0x80u);
                        }
                    } else if (st < PSE_STATUS_DELIVERING) {
                        cfgs[idx].action_flags &= (uint8_t)~0x81u;
                    }
                }
            }
        } else if (i2c_err_cnt) {
            (*i2c_err_cnt)++;
        }
        *state = 0u;
        *chip_idx = (uint8_t)((*chip_idx + 1u) % num_chips);
        break;
    }
}
#endif
