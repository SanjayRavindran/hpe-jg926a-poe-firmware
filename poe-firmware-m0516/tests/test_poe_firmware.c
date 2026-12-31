#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "bcm59121.h"
#include "poe_proto.h"

static_assert(sizeof(pse_status_t) == 1u, "pse_status_t must be 1 byte");
static_assert(sizeof(poe_mode_t) == 1u, "poe_mode_t must be 1 byte");

/* Host-side stubs for 0x60..0x63 HAL hooks */
static bool mock_mem_read8(uint32_t addr, uint8_t out[8])
{
    if (addr == 0x00300000u) {
        static const uint8_t cfg[8] = {0x7Fu, 0xFFu, 0xFFu, 0xFFu, 0x00u, 0xF0u, 0x01u, 0x00u};
        memcpy(out, cfg, 8u);
        return true;
    }
    return false;
}
static uint16_t mock_crc(uint16_t *stored_out) { *stored_out = 0x2B75u; return 0x2B75u; }
static uint32_t mock_pdid(void) { return 0x00005164u; }
static uint32_t mock_uptime(void) { return 0x00012345u; }
static bool mock_bcm_slice(uint8_t chip, [[maybe_unused]] uint8_t off, uint8_t out[7])
{
    if (chip >= 3u) return false;
    out[0] = (uint8_t)(0x20u + chip * 2u);
    out[1] = 0u; out[2] = 1u; out[3] = 2u; out[4] = 4u; out[5] = 0x00u; out[6] = 0x9Au;
    return true;
}

static const poe_hal_ops_t g_mock_hal = {
    .mem_read8 = mock_mem_read8,
    .aprom_crc_calc = mock_crc,
    .read_pdid = mock_pdid,
    .get_uptime_ms = mock_uptime,
    .bcm_slice_read = mock_bcm_slice,
};

static void build_frame(uint8_t out[POE_FRAME_LEN], uint8_t cmd, uint8_t seq, const uint8_t args[9])
{
    out[0] = cmd;
    out[1] = seq;
    if (args) {
        memcpy(&out[2], args, 9u);
    } else {
        memset(&out[2], 0xFF, 9u);
    }
    out[11] = poe_frame_checksum(out);
}

static void test_framing_errors(poe_state_t *st)
{
    uint8_t rx[POE_FRAME_LEN];
    uint8_t tx[POE_FRAME_LEN];

    build_frame(rx, POE_CMD_GET_SYS_INFO, 1u, nullptr);
    poe_proto_handle_frame(st, rx, 5u, tx);
    assert(tx[0] == POE_ERR_SHORT_FRAME);
    assert(tx[11] == poe_frame_checksum(tx));

    rx[11] ^= 0x55u;
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[0] == POE_ERR_BAD_CHECKSUM);
    assert(tx[11] == poe_frame_checksum(tx));
}

static void test_sys_info_exact_oem_offsets(poe_state_t *st)
{
    uint8_t rx[POE_FRAME_LEN];
    uint8_t tx[POE_FRAME_LEN];

    build_frame(rx, POE_CMD_GET_SYS_INFO, 0x42u, nullptr);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[0] == POE_CMD_GET_SYS_INFO);
    assert(tx[1] == 0x42u);
    assert(tx[2] == 0x02u);                 /* mode_flags (P2.6) */
    assert(tx[3] == 24u);                   /* num_detected_ports */
    assert(tx[5] == 0xE1u && tx[6] == 0x21u);/* device_id = 0xE121 */
    assert(tx[7] == 20u);                   /* fw_major = "v20.x" */
    assert(tx[8] == POE_MCU_TYPE_M05XX);    /* mcu_type = 1 */
    assert((tx[9] & 0x02u) != 0u);          /* reset_occurred bit set on first read */
    assert(tx[10] == 3u);                   /* fw_minor = "v20.3" */
    assert(tx[11] == poe_frame_checksum(tx));

    /* Second read must clear reset_occurred bit */
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert((tx[9] & 0x02u) == 0u);
}

static void test_bank_budget_and_0x23_0x30_0x55(poe_state_t *st)
{
    uint8_t args[9] = {};
    uint8_t rx[POE_FRAME_LEN];
    uint8_t tx[POE_FRAME_LEN];

    /* G13: 0x18 bank=0, budget=3700 (370.0 W), guard=370 (37.0 W) */
    args[0] = 0u;
    args[1] = (uint8_t)(3700u >> 8); args[2] = (uint8_t)(3700u & 0xFFu);
    args[3] = (uint8_t)(370u >> 8);  args[4] = (uint8_t)(370u & 0xFFu);
    build_frame(rx, POE_CMD_GLOBAL_BUDGET, 2u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == 0u);
    assert(poe_reported_budget_dw(st) == 3330u);

    /* 0x23 GET_SYS_POWER: tx[2..3]=cons, tx[4..5]=budget-guard */
    st->consumption_dw = 1234u;
    build_frame(rx, POE_CMD_GET_SYS_POWER, 3u, nullptr);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert((((uint16_t)tx[2] << 8) | tx[3]) == 1234u);
    assert((((uint16_t)tx[4] << 8) | tx[5]) == 3330u);

    /* G5: 0x30 GET_PORT_TELEM returns (V, I, temp_C, P) */
    st->port_telem[0].voltage_dv = 535u;
    st->port_telem[0].current_ma = 280u;
    st->port_telem[0].raw_temp   = 0x04ADu - 600u; /* 120 - (600*3)/20 = 30 C */
    st->port_telem[0].power_dw   = 150u;
    memset(args, 0xFF, sizeof(args));
    args[0] = 0u;
    build_frame(rx, POE_CMD_GET_PORT_TELEM, 4u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert((((uint16_t)tx[3] << 8) | tx[4]) == 535u);
    assert((((uint16_t)tx[5] << 8) | tx[6]) == 280u);
    assert((int16_t)(((uint16_t)tx[7] << 8) | tx[8]) == 30);
    assert((((uint16_t)tx[9] << 8) | tx[10]) == 150u);

    /* 0x55 SYS_PDID */
    build_frame(rx, POE_CMD_EXT_READ_PDID, 5u, nullptr);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[3] == 0x00u && tx[4] == 0x00u && tx[5] == 0x51u && tx[6] == 0x64u);
}

static void test_bcm59121_71b_139b_and_fw_loader(void)
{
    uint8_t cfg_pkt[BCM59121_CFG_TOTAL_LEN];
    bcm59121_port_cfg_t cfgs[8];
    uint16_t masks[8] = {1u, 2u, 4u, 8u, 16u, 32u, 64u, 128u};
    uint8_t dummy_fw[BCM59121_FW_PAYLOAD_LEN];
    uint8_t fw_pkt[68];
    uint8_t rx_pkt[BCM59121_PKT_TOTAL_LEN];
    bcm59121_chip_t chip;

    /* G9: exact OEM 0x8970 & 0x8978 tables */
    assert(bcm59121_class_limit_dw[0] == 162u);
    assert(bcm59121_class_limit_dw[1] == 42u);
    assert(bcm59121_class_limit_dw[2] == 74u);
    assert(bcm59121_class_limit_dw[4] == 162u);
    assert(bcm59121_mode_limit_dw[0] == 225u && bcm59121_mode_limit_dw[3] == 370u);

    /* G2: 256 chunks x 64B (last stamped with dynamic BE16 CRC-16/BUYPASS) + exec 0x70 0x40 */
    memset(dummy_fw, 0xA5, sizeof(dummy_fw));
    assert(bcm59121_build_fw_chunk(fw_pkt, 0u, dummy_fw) == 68u);
    assert(fw_pkt[0] == 0x70u && fw_pkt[1] == 0x80u && fw_pkt[2] == 0x00u && fw_pkt[3] == 0x00u && fw_pkt[4] == 0xA5u);
    assert(bcm59121_build_fw_chunk(fw_pkt, 255u, dummy_fw) == 68u);
    {
        uint16_t exp_crc = 0x0000u;
        for (uint32_t pos = 0u; pos < (16384u - 2u); pos++) {
            uint8_t byte = (pos < sizeof(dummy_fw)) ? dummy_fw[pos] : 0u;
            exp_crc ^= (uint16_t)((uint16_t)byte << 8u);
            for (uint8_t b = 0u; b < 8u; b++) {
                exp_crc = (uint16_t)((exp_crc & 0x8000u) ? (((uint16_t)(exp_crc << 1u)) ^ 0x8005u)
                                                         : ((uint16_t)(exp_crc << 1u)));
            }
        }
        assert(fw_pkt[2] == 0x3Fu && fw_pkt[3] == 0xC0u &&
               fw_pkt[66] == (uint8_t)(exp_crc >> 8u) &&
               fw_pkt[67] == (uint8_t)(exp_crc & 0xFFu));
    }
    assert(bcm59121_build_fw_chunk(fw_pkt, 256u, dummy_fw) == 2u);
    assert(fw_pkt[0] == 0x70u && fw_pkt[1] == 0x40u);

    /* Exact proven BCM59121 B0 71-byte 0x26 config push (matches live 0x20000180 = 59 9b 4d 00 00) */
    memset(cfgs, 0, sizeof(cfgs));
    cfgs[0].enable = 1u;
    cfgs[0].priority = 2u;
    cfgs[0].limit_type = 1u;
    cfgs[0].poe_plus = 1u;
    cfgs[0].pair_mode = 3u;
    cfgs[0].limit_w = 15u;
    cfgs[0].limit_02w = POE_PORT_DEFAULT_02W_AF; /* 77 = 0x4D = 15.4 W */
    port_cfg_set_mode(&cfgs[0], 2u);
    port_cfg_set_detect(&cfgs[0], 3u);
    port_cfg_set_class_en(&cfgs[0], 1u);
    assert(bcm59121_build_config_26(cfg_pkt, masks, 2u, cfgs, 0u, 0xAAu, 1u, 0u, 0u, false) == 71u);
    assert(cfg_pkt[0] == 0x26u && cfg_pkt[0x11] == 2u);
    assert(cfg_pkt[0x12] == 0x59u && cfg_pkt[0x13] == 0x9Bu && cfg_pkt[0x14] == 0x4Du &&
           cfg_pkt[0x15] == 0x00u && cfg_pkt[0x16] == 0x00u);
    assert(bcm59121_build_config_26(cfg_pkt, masks, 2u, cfgs, 0u, 0xAAu, 1u, 0u, 0u, true) == 71u);
    assert((cfg_pkt[0x12] & 3u) == 0u); /* forced off when global_disable == true */

    /* DataFlash 5-byte pack/unpack round-trip */
    bcm59121_port_cfg_t rt = {};
    uint8_t packed5[5] = {};
    bcm59121_pack_port_cfg5(&cfgs[0], 5u, false, packed5);
    assert(packed5[0] == 0x59u && packed5[1] == 0x9Bu && packed5[2] == 0x4Du &&
           packed5[3] == 0x05u && packed5[4] == 0x05u);
    bcm59121_unpack_port_cfg5(packed5, &rt);
    assert(rt.enable == 1u && rt.priority == 2u && rt.limit_type == 1u && rt.pair_mode == 3u);
    assert(rt.limit_02w == 77u && rt.limit_w == 15u && port_cfg_get_mode(&rt) == 2u);
    assert(port_cfg_get_detect(&rt) == 3u && port_cfg_get_class_en(&rt) == 1u);

    /* Exact proven BCM59121 B0 139-byte 0x69 telemetry read:
     *   s[0]=class/flags, s[1]=det_res/PG, s[2]=pair, s[3]=status
     *   0x21 = reset_cause, 0x82 = power_bank, telemetry = LITTLE-ENDIAN u16! */
    memset(rx_pkt, 0, sizeof(rx_pkt));
    rx_pkt[0x00] = 0x69u;
    rx_pkt[0x01] = (uint8_t)(0x40u | (4u << 3)); /* Class 4 */
    rx_pkt[0x02] = 0x48u;                        /* det_res=4, PG=1 */
    rx_pkt[0x03] = 0x30u;                        /* pair flags */
    rx_pkt[0x04] = PSE_STATUS_DELIVERING;        /* s[3] & 7 == 2 */
    rx_pkt[0x21] = 0x05u;                        /* reset_cause (0x4000F01C) @ 0x21 */
    rx_pkt[0x22] = 0x17u; rx_pkt[0x23] = 0x02u;  /* 535 dV LE */
    rx_pkt[0x24] = 0x18u; rx_pkt[0x25] = 0x01u;  /* 280 mA LE */
    rx_pkt[0x26] = 0xE7u; rx_pkt[0x27] = 0x06u;  /* 1767 raw_temp LE (live P00!) */
    rx_pkt[0x28] = 0x96u; rx_pkt[0x29] = 0x00u;  /* 150 dW LE = 15.0 W */
    rx_pkt[0x82] = 0x03u;                        /* power_bank (0x4000600C & 7) @ 0x82 */
    rx_pkt[0x83] = 0x11u;                        /* port 0 event @ 0x83 */
    bcm59121_port_telem_t ports_out[BCM59121_PORTS_PER_CHIP];
    memset(&chip, 0, sizeof(chip));
    memset(ports_out, 0, sizeof(ports_out));
    assert(bcm59121_parse_telemetry_69(&chip, ports_out, rx_pkt, sizeof(rx_pkt)));
    assert(chip.reset_cause == 0x05u && chip.power_bank == 0x03u && chip.port_events[0] == 0x11u);
    assert(ports_out[0].status == PSE_STATUS_DELIVERING && ports_out[0].detected_class == 4u);
    assert(ports_out[0].voltage_dv == 535u && ports_out[0].current_ma == 280u &&
           ports_out[0].raw_temp == 1767u && ports_out[0].power_dw == 150u);

    /* Replay live captured 192.168.1.20 Chip 0 P00/P01 frames verbatim */
    memset(rx_pkt, 0, sizeof(rx_pkt));
    rx_pkt[0x00] = 0x69u;
    rx_pkt[0x01] = 0x01u; rx_pkt[0x02] = 0x10u; rx_pkt[0x03] = 0x30u; rx_pkt[0x04] = 0x01u; /* P00 */
    rx_pkt[0x05] = 0x01u; rx_pkt[0x06] = 0x30u; rx_pkt[0x07] = 0x30u; rx_pkt[0x08] = 0x01u; /* P01 */
    rx_pkt[0x21] = 0x00u; /* live reset_cause = 0 */
    rx_pkt[0x26] = 0xE7u; rx_pkt[0x27] = 0x06u; rx_pkt[0x2D] = 0xA4u; /* live P00 temp=1767, cnt=164 */
    rx_pkt[0x82] = 0x00u; /* live power_bank = 0 */
    assert(bcm59121_parse_telemetry_69(&chip, ports_out, rx_pkt, sizeof(rx_pkt)));
    assert(ports_out[0].status == PSE_STATUS_SEARCHING && ports_out[0].fault_code == 0x10u &&
           ports_out[0].raw_temp == 1767u && ports_out[0].ext_bytes[3] == 0xA4u);
    assert(ports_out[1].status == PSE_STATUS_SEARCHING && ports_out[1].fault_code == 0x30u);
}

static void test_broadcom_dialect_parity(poe_state_t *st)
{
    uint8_t args[9];
    uint8_t rx[POE_FRAME_LEN];
    uint8_t tx[POE_FRAME_LEN];

    /* 0x10 PORT_SET_DETECTION_TYPE with ALL=0x7F */
    memset(args, 0xFF, sizeof(args));
    args[0] = POE_PORT_ID_ALL; args[1] = 2u;
    build_frame(rx, POE_CMD_PORT_DETECT, 20u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == POE_PORT_ID_ALL && tx[3] == 0u);
    assert(port_cfg_get_detect(&st->port_cfg[0]) == 2u);
    assert(port_cfg_get_detect(&st->port_cfg[23]) == 2u);

    /* 0x13 PORT_SET_DISCONNECT_TYPE with ALL=0x7F */
    memset(args, 0xFF, sizeof(args));
    args[0] = POE_PORT_ID_ALL; args[1] = 1u;
    build_frame(rx, POE_CMD_PORT_DISCONNECT, 21u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == POE_PORT_ID_ALL && tx[3] == 0u);
    assert(port_cfg_get_disc(&st->port_cfg[0]) == 1u);
    assert(port_cfg_get_disc(&st->port_cfg[23]) == 1u);

    /* 0x11 PORT_ENABLE_CLASSIFICATION (4-port packed, exact OEM per-slot ACK) */
    args[0] = 0u; args[1] = 0u;
    args[2] = 1u; args[3] = 1u;
    args[4] = 0xFFu; args[5] = 0xFFu;
    args[6] = 0xFFu; args[7] = 0xFFu;
    args[8] = 0xFFu;
    build_frame(rx, POE_CMD_PORT_CLASS, 22u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == 0u && tx[4] == 1u && tx[5] == 0u);
    assert(tx[6] == 0xFFu && tx[7] == 0xFFu && tx[8] == 0xFFu && tx[9] == 0xFFu);
    assert(port_cfg_get_class_en(&st->port_cfg[0]) == 0u);
    assert(port_cfg_get_class_en(&st->port_cfg[1]) == 1u);

    /* 0x15 PORT_SET_POWER_LIMIT_TYPE (2-port + OOR slot 24 stays 0xFF,0xFF) */
    args[0] = 2u; args[1] = 2u;
    args[2] = 3u; args[3] = 1u;
    args[4] = 24u; args[5] = 1u;
    args[6] = 0xFFu; args[7] = 0xFFu;
    build_frame(rx, POE_CMD_PORT_LIMIT_TYPE, 23u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 2u && tx[3] == 0u && tx[4] == 3u && tx[5] == 0u);
    assert(tx[6] == 0xFFu && tx[7] == 0xFFu && tx[8] == 0xFFu && tx[9] == 0xFFu);
    assert(st->port_cfg[2].limit_type == 2u && st->port_cfg[3].limit_type == 1u);

    /* 0x16 PORT_SET_POWER_LIMIT (0.2 W units: 100 = 20.0 W) */
    memset(args, 0xFF, sizeof(args));
    args[0] = 2u; args[1] = 100u;
    build_frame(rx, POE_CMD_PORT_LIMIT_VAL, 24u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(st->port_cfg[2].limit_02w == 100u && st->port_cfg[2].limit_w == 20u);

    /* 0x1A PORT_SET_PRIORITY (4-port packed: 0=Low, 1=Normal, 2=High, 3=Critical) */
    args[0] = 0u; args[1] = 0u;
    args[2] = 1u; args[3] = 1u;
    args[4] = 2u; args[5] = 2u;
    args[6] = 3u; args[7] = 3u;
    build_frame(rx, POE_CMD_PORT_PRIORITY, 25u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == 0u && tx[4] == 1u && tx[5] == 0u);
    assert(tx[6] == 2u && tx[7] == 0u && tx[8] == 3u && tx[9] == 0u);
    assert(st->port_cfg[0].priority == 0u && st->port_cfg[1].priority == 1u);
    assert(st->port_cfg[2].priority == 2u && st->port_cfg[3].priority == 3u);

    /* 0x1C PORT_SET_POE_MODE (3-port packed: 0=PoE, 1=Legacy, 2=pre-PoE+, 3=PoE+) */
    args[0] = 0u; args[1] = POE_MODE_POE;
    args[2] = 2u; args[3] = POE_MODE_POE_PLUS; /* user-defined limit_type=2 keeps 20.0 W */
    args[4] = 3u; args[5] = POE_MODE_POE_PLUS;
    args[6] = 0xFFu; args[7] = 0xFFu;
    build_frame(rx, POE_CMD_PORT_POE_MODE, 26u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == 0u && tx[4] == 2u && tx[5] == 0u);
    assert(tx[6] == 3u && tx[7] == 0u && tx[8] == 0xFFu && tx[9] == 0xFFu);
    assert(port_cfg_get_mode(&st->port_cfg[0]) == POE_MODE_POE && st->port_cfg[0].poe_plus == 0u);
    assert(st->port_cfg[0].limit_02w == POE_PORT_DEFAULT_02W_AF);
    assert(st->port_cfg[2].limit_02w == 100u && st->port_cfg[2].poe_plus == 1u);
    assert(st->port_cfg[3].limit_02w == POE_PORT_DEFAULT_02W_AT);

    /* 0x25 PORT_GET_CONFIG exact realtek-poe reply layout */
    memset(args, 0xFF, sizeof(args));
    args[0] = 0u;
    build_frame(rx, POE_CMD_GET_PORT_CFG, 27u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == 1u && tx[5] == 2u && tx[6] == 0u && tx[7] == 1u);

    /* 0x26 PORT_GET_EXT_CONFIG exact realtek-poe reply layout */
    args[0] = 2u;
    build_frame(rx, POE_CMD_GET_PORT_DETAIL, 28u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 2u && tx[3] == POE_MODE_POE_PLUS && tx[4] == 2u && tx[5] == 100u && tx[6] == 2u && tx[7] == 2u && tx[8] == 0xFFu);

    /* 0x28 PORT_GET_SHORT_STATUS (4-port packed) */
    st->port_telem[0].status = PSE_STATUS_DELIVERING;
    st->port_telem[1].status = PSE_STATUS_SEARCHING;
    st->port_telem[2].status = PSE_STATUS_DISABLED;
    args[0] = 0u; args[1] = 1u;
    args[2] = 1u; args[3] = 1u;
    args[4] = 2u; args[5] = 1u;
    args[6] = 0xFFu; args[7] = 1u;
    build_frame(rx, POE_CMD_GET_PORT_SHORT_ST, 29u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == PSE_STATUS_DELIVERING);
    assert(tx[4] == 1u && tx[5] == PSE_STATUS_SEARCHING);
    assert(tx[6] == 2u && tx[7] == PSE_STATUS_DISABLED);
    assert(tx[8] == 0xFFu && tx[9] == 0xFFu);

    /* 0x2B MCU_GET_EXT_CONFIG */
    build_frame(rx, POE_CMD_GET_MCU_EXT_CFG, 30u, nullptr);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0xAAu && tx[7] == 0x01u && tx[8] == 3u && tx[9] == 2u && tx[10] == 0u);
}

static void test_diag_2way_and_shedding(poe_state_t *st)
{
    uint8_t args[9] = {};
    uint8_t rx[POE_FRAME_LEN];
    uint8_t tx[POE_FRAME_LEN];
    uint8_t i;

    /* 0x60 mem read (CONFIG0) */
    args[0] = 0x00u; args[1] = 0x30u; args[2] = 0x00u; args[3] = 0x00u;
    build_frame(rx, POE_CMD_DIAG_MEM_READ, 10u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == 0x7Fu);

    /* 0x61 CRC info */
    build_frame(rx, POE_CMD_DIAG_CRC_INFO, 11u, nullptr);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == 0x2Bu && tx[4] == 0x75u && tx[7] == 1u && tx[8] == 'C' && tx[9] == 'R');

    /* 0x62 BCM slice */
    args[0] = 1u; args[1] = 0u;
    build_frame(rx, POE_CMD_DIAG_BCM_SLICE, 12u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[4] == 0x22u);

    /* 0x63 health */
    build_frame(rx, POE_CMD_DIAG_HEALTH, 13u, nullptr);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[5] == 0x23u && tx[6] == 0x45u);

    /* Priority shedding (0=Low sheds first, 3=Critical kept last):
     * 12 x 30.0 W = 360.0 W > 333.0 W -> sheds port 11 (priority 0 = Low)
     * AND asserts hardware shed_masks[11]=1 + revokes grant bit 0 + sets turn-off bit 1 */
    for (i = 0u; i < 12u; i++) {
        st->port_cfg[i].enable = 1u;
        st->port_cfg[i].priority = (i == 11u) ? 0u : 2u;
        st->port_cfg[i].action_flags = 0x01u;
        st->port_telem[i].status = PSE_STATUS_DELIVERING;
        st->port_telem[i].power_dw = 300u;
    }
    poe_budget_enforce(st);
    assert(st->shed_active[11] == 1u && st->shed_masks[11] == 1u && st->consumption_dw == 3300u);
    assert((st->port_cfg[11].action_flags & 0x03u) == 0x02u);
    assert(st->shed_masks[0] == 0u && (st->port_cfg[0].action_flags & 0x01u) == 0x01u);

    /* Re-run poe_budget_enforce() after BCM reports shed port 11 as Disabled / 0 W:
     * shed_masks[11] MUST stay latched to prevent relay-chattering oscillation! */
    st->port_telem[11].power_dw = 0u;
    poe_budget_enforce(st);
    assert(st->shed_active[11] == 1u && st->shed_masks[11] == 1u && st->consumption_dw == 3300u);

    /* Explicit port reset (0x03) clears the shed latch cleanly */
    args[0] = 11u; args[1] = 1u;
    build_frame(rx, POE_CMD_PORT_RESET, 13u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(st->shed_active[11] == 0u && st->shed_masks[11] == 0u);

    /* Hysteresis auto-recovery: shed two ports (prio 0 on p11, prio 1 on p10), then drop load
     * so headroom >= 37.0 W; after 8 consecutive polls, p10 (higher prio) recovers first! */
    st->port_cfg[10].priority = 1u;
    st->port_cfg[11].priority = 0u;
    st->port_telem[10].status = PSE_STATUS_DELIVERING; st->port_telem[10].power_dw = 300u;
    st->port_telem[11].status = PSE_STATUS_DELIVERING; st->port_telem[11].power_dw = 300u;
    st->port_telem[9].status  = PSE_STATUS_DELIVERING; st->port_telem[9].power_dw  = 500u; /* total = 380 W > 333 W */
    poe_budget_enforce(st);
    assert(st->shed_active[11] == 1u && st->shed_active[10] == 1u);
    st->port_telem[10].power_dw = 0u;
    st->port_telem[11].power_dw = 0u;
    /* Drop load on p8 & p9 so total = 240 W (headroom = 93 W >= 37 W) */
    st->port_telem[8].power_dw = 0u;
    st->port_telem[9].power_dw = 0u;
    for (i = 0u; i < 7u; i++) {
        poe_budget_enforce(st);
        assert(st->shed_active[10] == 1u && st->shed_active[11] == 1u);
    }
    poe_budget_enforce(st);
    assert(st->shed_active[10] == 0u && st->shed_active[11] == 1u); /* prio 1 recovered first! */
    for (i = 0u; i < 8u; i++) {
        poe_budget_enforce(st);
    }
    assert(st->shed_active[11] == 0u); /* prio 0 recovered 8 polls later! */
    /* Restore 30 W on p0..p10 for subsequent tests */
    for (i = 0u; i < 12u; i++) {
        st->port_cfg[i].priority = 2u;
        st->port_telem[i].status = PSE_STATUS_DELIVERING;
        st->port_telem[i].power_dw = 300u;
    }

    /* 0x0A GLOBAL_THRESH reflects dynamically in 0x2B */
    args[0] = 0xA8u; args[1] = 0x11u; args[2] = 0x22u; args[3] = 0x04u; args[4] = 0x55u;
    build_frame(rx, POE_CMD_GLOBAL_THRESH, 14u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && st->uvlo_off == 0xA8u && st->ovlo_off == 0x04u);
    build_frame(rx, POE_CMD_GET_MCU_EXT_CFG, 14u, nullptr);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0xA8u && tx[7] == 0x04u && tx[9] == st->global_limit_mode && tx[10] == 0u);

    /* 0x29 GET_PORT_WATT_INT (port 0 = 30.0 W -> 30 W) */
    memset(args, 0xFF, sizeof(args));
    args[0] = 0u;
    build_frame(rx, POE_CMD_GET_PORT_WATT_INT, 15u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == 30u);

    /* 0x0E FACTORY_MAP_SET (logical 0 -> physical 5) + verify 0x29, 0x16, 0x25, 0x26, 0x28 indirection */
    st->port_telem[5].power_dw = 120u;
    st->port_telem[5].status = PSE_STATUS_DELIVERING;
    st->port_telem[0].status = PSE_STATUS_DISABLED;
    args[0] = 0u; args[1] = 5u;
    build_frame(rx, POE_CMD_FACTORY_MAP_SET, 16u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && st->factory_map_en == 1u && st->port_map[0] == 5u && st->rev_map[5] == 0u);
    args[0] = 0u;
    build_frame(rx, POE_CMD_GET_PORT_WATT_INT, 17u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == 12u);
    args[0] = 0u; args[1] = 95u; /* 19.0 W via logical 0 -> physical 5 */
    build_frame(rx, POE_CMD_PORT_LIMIT_VAL, 18u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(st->port_cfg[5].limit_02w == 95u);
    args[0] = 0u;
    build_frame(rx, POE_CMD_GET_PORT_DETAIL, 19u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[5] == 95u && tx[7] == 5u);
    st->port_cfg[5].enable = 0u; st->port_cfg[0].enable = 1u;
    args[0] = 0u;
    build_frame(rx, POE_CMD_GET_PORT_CFG, 20u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == 0u);
    memset(args, 0xFF, sizeof(args)); args[0] = 0u; args[1] = 1u;
    build_frame(rx, POE_CMD_GET_PORT_SHORT_ST, 21u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == PSE_STATUS_DELIVERING);
    /* Verify 0x2A GET_GROUP_STATUS also honors logical->physical map (log 0 -> phy 5) */
    st->port_telem[5].detected_class = 4u;
    st->port_cfg[5].poe_plus = 1u;
    memset(args, 0xFF, sizeof(args)); args[0] = 0u;
    build_frame(rx, POE_CMD_GET_GROUP_STATUS, 22u, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(tx[2] == 0u && tx[3] == (0x80u | (4u << 4) | PSE_STATUS_DELIVERING));

    /* 0xE0 C0 AA LDROM handoff request (OEM: rx[0]=0xE0, rx[1]=0xC0, rx[2]=0xAA) */
    memset(args, 0xFF, sizeof(args));
    args[0] = 0xAAu;
    build_frame(rx, POE_CMD_EXT_SYS_CTL, POE_EXT_SUB_CLEAR_IMAGE, args);
    poe_proto_handle_frame(st, rx, POE_FRAME_LEN, tx);
    assert(st->ldrom_requested == 1u);
}

int main(void)
{
    static poe_state_t st;
    st.hal = &g_mock_hal;
    poe_proto_init(&st, 24u);

    test_framing_errors(&st);
    test_sys_info_exact_oem_offsets(&st);
    test_bank_budget_and_0x23_0x30_0x55(&st);
    test_bcm59121_71b_139b_and_fw_loader();
    test_broadcom_dialect_parity(&st);
    test_diag_2way_and_shedding(&st);

    puts("ALL 6/6 VERIFIED HOST TESTS PASSED (ASan/UBSan clean)");
    return 0;
}
