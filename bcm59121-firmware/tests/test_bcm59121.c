/*
 * Host-side C23 ASan/UBSan unit tests for clean-room BCM59121 B0 core.
 */
#include "bcm59121_core.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t  g_fet_on[8];
static uint8_t  g_fet_4p[8];
static uint8_t  g_ilim[8];
static uint8_t  g_bank = 0u;
static uint8_t  g_reset_called = 0u;
static uint8_t  g_det[8];
static uint8_t  g_det_started[8];
static uint8_t  g_det_aborted[8];
static uint8_t  g_fet_pg[8];
static uint16_t g_cls_raw[8];
static uint8_t  g_gdis = 0u;
static uint8_t  g_cls_modes[2][16];
static uint8_t  g_cls_mode_cnt[2];

static void stub_set_fet(uint8_t p, uint8_t on, uint8_t fp) { g_fet_on[p] = on; g_fet_4p[p] = fp; }
static void stub_set_ilim(uint8_t p, uint8_t v)             { g_ilim[p] = v; }
static void stub_set_cls_pulse(uint8_t b, uint8_t p, uint8_t mode)
{
    (void)p;
    if (b < 2u && g_cls_mode_cnt[b] < 16u) {
        g_cls_modes[b][g_cls_mode_cnt[b]++] = mode;
    }
}
static void stub_hw_reset(void)                             { g_reset_called = 1u; }
static void stub_start_det(uint8_t p)                       { g_det_started[p]++; }
static void stub_abort_det(uint8_t p)                       { g_det_aborted[p]++; }
static void stub_init_idle(uint8_t p)                       { g_fet_on[p] = 0u; g_fet_4p[p] = 0u; }
static uint8_t  stub_read_fet_pg(uint8_t p)                 { return g_fet_pg[p]; }
static uint8_t  stub_read_bank(void)                        { return g_bank; }
static uint8_t  stub_read_gdis(void)                        { return g_gdis; }
static uint16_t stub_read_class(uint8_t p)                  { return g_cls_raw[p]; }
static uint8_t  stub_read_det(uint8_t p)                    { return g_det[p]; }

static const bcm_hal_ops_t k_stub_ops = {
    .set_fet             = stub_set_fet,
    .set_ilim            = stub_set_ilim,
    .set_class_pulse     = stub_set_cls_pulse,
    .hw_reset            = stub_hw_reset,
    .start_detect        = stub_start_det,
    .abort_detect        = stub_abort_det,
    .init_port_idle      = stub_init_idle,
    .read_fet_pg         = stub_read_fet_pg,
    .read_power_bank     = stub_read_bank,
    .read_global_disable = stub_read_gdis,
    .read_class_raw      = stub_read_class,
    .read_detect_result  = stub_read_det,
};

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static void reset_stubs(void)
{
    memset(g_fet_on, 0, sizeof(g_fet_on));
    memset(g_fet_4p, 0, sizeof(g_fet_4p));
    memset(g_ilim, 0, sizeof(g_ilim));
    memset(g_det, BCM_DET_OPEN, sizeof(g_det));
    memset(g_det_started, 0, sizeof(g_det_started));
    memset(g_det_aborted, 0, sizeof(g_det_aborted));
    memset(g_fet_pg, 1, sizeof(g_fet_pg));
    memset(g_cls_raw, 0, sizeof(g_cls_raw));
    memset(g_cls_modes, 0, sizeof(g_cls_modes));
    memset(g_cls_mode_cnt, 0, sizeof(g_cls_mode_cnt));
    g_bank = 0u;
    g_gdis = 0u;
    g_reset_called = 0u;
}

static void tick_ms(bcm_state_t *st, uint32_t ms)
{
    for (uint32_t t = 0u; t < ms; ++t) {
        bcm_telemetry_update(st); /* 1 kHz (1 ms) IRQ2 ADC + IEEE 802.3at class timer */
        if ((t % 10u) == 9u) {
            bcm_systick_10ms(st); /* 100 Hz (10 ms) SysTick */
        }
        bcm_fsm_step(st);
    }
}

static void test_init_and_69_layout(void)
{
    reset_stubs();
    bcm_state_t st;
    bcm_chip_init(&st, 0x0Fu, &k_stub_ops);
    uint8_t tx[BCM_TELEM_LEN];
    bcm_pack_telemetry_69(&st, tx);
    assert(tx[0] == 0x69u);
    assert(tx[0x21] == 0x0Fu); /* reset_cause */
    assert(tx[0x82] == 0x00u); /* power_bank */
    assert(read_le16(&tx[0x22 + 4]) == BCM_TEMP_PORT_REF);
    printf("  [PASS] 1. Init defaults & 0x69 layout (0x21=rst, 0x82=bank, LE u16)\n");
}

static void test_live_26_decode_and_detect_class(void)
{
    reset_stubs();
    bcm_state_t st;
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    uint8_t rx[BCM_CFG_LEN] = { 0 };
    rx[0] = BCM_CFG_CMD;
    rx[0x11] = 2u; /* global_limit_mode */
    for (uint8_t p = 0u; p < 8u; ++p) {
        const size_t off = 0x12u + (size_t)p * 5u;
        rx[off + 0] = 0x59u; /* live JG926A byte */
        rx[off + 1] = 0x9Bu;
        rx[off + 2] = 0x4Du; /* 15.4 W */
        rx[off + 3] = p;
        rx[off + 4] = p;
    }
    rx[0x43] = 0xAAu;
    rx[0x44] = 0x01u;
    g_det[0] = BCM_DET_VALID_PD;
    g_cls_raw[0] = 0x0700u; /* Class 4 */

    bcm_apply_config_26(&st, rx, sizeof(rx));
    assert(st.uvlo_thresh == 0x2AAu);
    assert(st.ovlo_thresh == 0x375u);
    assert(st.cfg[0].enable == 1u && st.cfg[0].class_en == 1u && st.cfg[0].limit_02w == 0x4Du);
    assert((st.status[0].s[3] & 7u) == BCM_ST_SEARCHING);
    assert(st.status[0].s[2] == 0x30u);
    assert(g_det_started[0] == 1u);
    assert(st.cb[0].fsm_state == FSM_DETECT_SAMPLE);

    /* Fire async IRQ3 bit 6 (0x40) completion -> 51 ms IEEE 802.3at 2-event Class 4 */
    bcm_handle_port_fault(&st, 0u, 0x40u);
    bcm_fsm_step(&st);
    tick_ms(&st, 60u);
    assert(st.cb[0].detected_class == 4u);
    assert(st.cb[0].class1 == 4u && st.cb[0].class2 == 4u);
    assert(st.status[0].s[0] == 0x61u); /* exact Stock 0x7724 byte parity */
    assert(st.cb[0].fsm_state == FSM_POWER_REQUEST);
    /* Verify exact IEEE 802.3at 2-event Mark sequence: 1 (Ev1) -> 2 (Mk1) -> 1 (Ev2) -> 2 (Mk2) -> 0 (Off) */
    assert(g_cls_mode_cnt[0] == 5u);
    assert(g_cls_modes[0][0] == 1u && g_cls_modes[0][1] == 2u &&
           g_cls_modes[0][2] == 1u && g_cls_modes[0][3] == 2u &&
           g_cls_modes[0][4] == 0u);

    /* Grant power via action_flags bit 0 -> s[1] |= 0x80 (PoE+ 31.2W) -> Ramp-Done -> 16x boxcar */
    rx[0x3A] = 0x01u;
    bcm_apply_config_26(&st, rx, sizeof(rx));
    assert(g_fet_on[0] == 1u && g_fet_4p[0] == 1u);
    assert((st.status[0].s[1] & 0x80u) == 0x80u);
    assert(bcm_is_high_power_mode(&st, 0u) == 1u);
    assert(bcm_calc_port_limit_dw(&st, 0u) == 312u);
    st.v_raw[0] = 0x0330u;
    st.i_raw[0] = 0x0650u; /* ~20 W (> 16.2 W 802.3af, < 31.2 W 802.3at!) */
    bcm_handle_port_fault(&st, 0u, 0x10u);
    bcm_fsm_step(&st);
    assert((st.status[0].s[3] & 7u) == BCM_ST_DELIVERING);
    tick_ms(&st, 40u);
    assert(st.avg[0].avg_mode == 1u);
    assert(st.telem[0].power_dw > 162u && st.cb[0].fsm_state == FSM_DELIVERING);
    printf("  [PASS] 2. Async detect, 2-event Class 4, ramp-done -> Delivering (16x boxcar)\n");
}

static void test_fault_irq_and_cooldown(void)
{
    reset_stubs();
    bcm_state_t st;
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    uint8_t rx[BCM_CFG_LEN] = { 0 };
    rx[0] = BCM_CFG_CMD;
    rx[0x12] = 0x59u; rx[0x13] = 0x9Bu; rx[0x14] = 0x4Du;
    bcm_apply_config_26(&st, rx, sizeof(rx));
    st.cb[0].fsm_state = FSM_DELIVERING;
    st.status[0].s[1] |= 0x08u;
    g_fet_on[0] = 1u;

    /* Short circuit bit 0 -> 0x8000 -> FET off -> 500 ms -> 2.01 s -> Searching */
    bcm_handle_port_fault(&st, 0u, 0x01u);
    bcm_fsm_step(&st);
    assert(g_fet_on[0] == 0u);
    assert((st.status[0].s[3] & 7u) == BCM_ST_OTHERFAULT);
    assert((st.port_events[0] & BCM_HEV_FAULT) != 0u);
    tick_ms(&st, 500u);
    assert(st.cb[0].fsm_state == FSM_FAULT_COOLDOWN2);
    tick_ms(&st, 2050u);
    assert((st.status[0].s[3] & 7u) == BCM_ST_SEARCHING);
    printf("  [PASS] 3. Fault IRQ map (0x01->short), 500 ms + 2.01 s cooldown recovery\n");
}

static void test_uvlo_ovlo_and_bank_shed(void)
{
    reset_stubs();
    bcm_state_t st;
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    st.cfg[0].enable = 1u;
    st.status[0].s[1] |= 0x08u;
    st.v48_raw = 0x0250u; /* < 0x2AA UVLO */
    bcm_check_rails(&st);
    assert(((st.status[0].s[1] >> 4u) & 7u) == BCM_DET_RAIL_LOCK);
    assert((st.status[0].s[3] & 7u) == BCM_ST_OTHERFAULT);

    /* Power bank fast-shed (SW mode) */
    st.v48_raw = BCM_V48_DEFAULT;
    st.global_flags = 0x08u;
    st.shed_masks_cfg[1] = 0x0004u; /* shed on bank 2 */
    st.shed_masks_hw[1] = 0x0004u;
    st.status[1].s[1] |= 0x08u;
    st.cfg[1].enable = 1u;
    g_bank = 2u;
    bcm_check_power_bank(&st);
    assert((st.status[1].s[1] & 0x08u) == 0u);
    printf("  [PASS] 4. UVLO rail lockout & power-bank fast-shed\n");
}

static void test_round32_edge_case_fixes(void)
{
    /* (a) E6a: HW mode asymmetric power-bank shed (P0 sheds on bank 3, P1 on bank 2) */
    reset_stubs();
    bcm_state_t st;
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    uint8_t rx[BCM_CFG_LEN] = { 0 };
    rx[0] = BCM_CFG_CMD;
    rx[0x01] = 0x00u; rx[0x02] = 0x08u; /* P0 -> bank 3 */
    rx[0x03] = 0x00u; rx[0x04] = 0x04u; /* P1 -> bank 2 */
    rx[0x12 + 0] = 0x5Au; /* P0 forced/test on */
    rx[0x12 + 5] = 0x5Au; /* P1 forced/test on */
    bcm_apply_config_26(&st, rx, sizeof(rx));
    assert(g_fet_on[0] == 1u && g_fet_on[1] == 1u);
    g_bank = 3u;
    bcm_check_power_bank(&st);
    assert(g_fet_on[0] == 0u && g_fet_on[1] == 1u);

    /* (b) E2b: 2-event C4 -> C7 overcurrent faults cleanly */
    reset_stubs();
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    memset(rx, 0, sizeof(rx));
    rx[0] = BCM_CFG_CMD;
    rx[0x12] = 0x59u; rx[0x13] = 0x9Bu; rx[0x14] = 0x4Du;
    g_det[0] = BCM_DET_VALID_PD;
    bcm_apply_config_26(&st, rx, sizeof(rx));
    bcm_handle_port_fault(&st, 0u, 0x40u);
    bcm_fsm_step(&st);
    g_cls_raw[0] = 0x0700u; /* Event 1: Class 4 */
    tick_ms(&st, 20u);      /* 20 ms: inside Mark 1 (15..27 ms) */
    g_cls_raw[0] = 0x0900u; /* Event 2: Class 7 overcurrent */
    tick_ms(&st, 40u);
    assert(st.cb[0].detected_class == 7u);
    assert((st.status[0].s[3] & 7u) == BCM_ST_OTHERFAULT);

    /* (c) E2d: FSM_CLASS_WAIT 250 ms watchdog timeout sets s[1]|=0x70, s[0]|=0x38, ev|=0x10 */
    reset_stubs();
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    st.cfg[0].enable = 1u;
    st.cb[0].fsm_state = FSM_CLASS_WAIT;
    st.cb[0].timer2 = 25u;
    st.cb[0].timer2_mask = BCM_EV_CLASS_TO;
    st.cbank[0].pending_mask = 0x01u;
    st.cbank[0].timer = 250u; /* stall class bank (no 1 kHz IRQ2 ticks) */
    for (int t = 0; t < 26; ++t) {
        bcm_systick_10ms(&st);
        bcm_fsm_step(&st);
    }
    assert((st.status[0].s[1] & 0x70u) == 0x70u);
    assert((st.status[0].s[0] & 0x38u) == 0x38u);
    assert((st.port_events[0] & BCM_HEV_CLASS_INV) != 0u);
    assert((st.status[0].s[3] & 7u) == BCM_ST_OTHERFAULT);

    /* (d) E4a: auto_powerup (b0 & 4) bypasses wait & turns FET ON */
    reset_stubs();
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    memset(rx, 0, sizeof(rx));
    rx[0] = BCM_CFG_CMD;
    rx[0x12] = 0x1Du; /* class_en=0, det=3, field1=1(auto_pwr), en=1 */
    g_det[0] = BCM_DET_VALID_PD;
    bcm_apply_config_26(&st, rx, sizeof(rx));
    bcm_handle_port_fault(&st, 0u, 0x40u);
    bcm_fsm_step(&st);
    assert(g_fet_on[0] == 1u && st.cb[0].fsm_state == FSM_INRUSH);

    /* (e) E4b: host grant never arrives -> 2.48 s backoff returns to Searching */
    reset_stubs();
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    memset(rx, 0, sizeof(rx));
    rx[0] = BCM_CFG_CMD;
    rx[0x12] = 0x19u; /* class_en=0, det=3, field1=0, en=1 */
    g_det[0] = BCM_DET_VALID_PD;
    bcm_apply_config_26(&st, rx, sizeof(rx));
    bcm_handle_port_fault(&st, 0u, 0x40u);
    bcm_fsm_step(&st);
    assert((st.status[0].s[3] & 7u) == BCM_ST_REQUESTING);
    tick_ms(&st, 2500u);
    assert((st.status[0].s[3] & 7u) == BCM_ST_SEARCHING);

    /* (f) E5b: SW power-limit overload cuts FET when power_dw > limit_dw */
    reset_stubs();
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    st.cfg[0].enable = 1u;
    st.cfg[0].limit_type = 2u;
    st.cfg[0].limit_02w = 25u; /* 5.0 W */
    st.cb[0].fsm_state = FSM_DELIVERING;
    st.status[0].s[1] |= 0x08u;
    st.v_raw[0] = 0x0330u;
    st.i_raw[0] = 0x0900u; /* ~30 W > 5.0 W */
    g_fet_on[0] = 1u;
    st.cb[0].timer2 = 2u;
    st.cb[0].timer2_mask = BCM_EV_DELIV_TICK;
    tick_ms(&st, 30u);
    assert(g_fet_on[0] == 0u && st.cb[0].fsm_state == FSM_FAULT_COOLDOWN1);
    assert((st.port_events[0] & BCM_HEV_FAULT) != 0u);
    printf("  [PASS] 11. Round 3.2 fixes (E6a asym bank, E2b C4->C7, E2d timeout, E4a/b, E5b SW ovld)\n");
}

static void test_telemetry_scaling_and_ilim(void)
{
    reset_stubs();
    bcm_state_t st;
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    st.cfg[0].limit_type = 2u;
    st.cfg[0].limit_02w  = 150u; /* 30.0 W -> 300 dW */
    st.status[0].s[1] |= 0x08u;
    st.v_raw[0] = 0x0330u; /* ~54 V */
    st.i_raw[0] = 0x0800u;
    st.t_raw[0] = 0x06E5u;
    bcm_telemetry_update(&st);
    assert(st.telem[0].voltage_raw == 0x0330u);
    assert(st.telem[0].port_temp_raw == 0x06E5u);
    assert(st.telem[0].current_ma > 0u);
    assert(st.telem[0].power_dw > 0u);
    assert(bcm_calc_port_limit_dw(&st, 0u) == 300u);
    assert(bcm_calc_ilim_reg(&st, 0u) == 0xFFu); /* clamped */
    printf("  [PASS] 5. Telemetry scaling (0xA920/0x1C21) & ILIM calculation\n");
}

static void test_reset_magic_b3(void)
{
    reset_stubs();
    bcm_state_t st;
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    uint8_t rx[BCM_CFG_LEN] = { 0 };
    rx[0] = BCM_CFG_CMD;
    rx[0x42] = BCM_RESET_MAGIC;
    bcm_apply_config_26(&st, rx, sizeof(rx));
    assert(g_reset_called == 1u);
    printf("  [PASS] 6. 0x26 offset 0x42 = 0xB3 hardware reset trigger\n");
}

static void test_caseD5e_poe_plus_limits_and_16x_boxcar(void)
{
    reset_stubs();
    bcm_state_t st;
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    st.global_limit_mode = 2u; /* 312 dW */
    st.margin_dw = 10u;
    st.cfg[0].pair_mode = 3u;
    st.cfg[0].class_en = 1u;
    st.cfg[0].limit_type = 1u;
    st.status[0].s[0] = (4u << 3u); /* Class 4 */
    assert(bcm_is_high_power_mode(&st, 0u) == 1u);
    assert(bcm_calc_port_limit_dw(&st, 0u) == 322u); /* 312 + 10 */
    st.status[0].s[0] = (2u << 3u); /* Class 2 */
    assert(bcm_is_high_power_mode(&st, 0u) == 0u);
    assert(bcm_calc_port_limit_dw(&st, 0u) == 84u);  /* 74 + 10 */

    /* 16x boxcar telemetry mode */
    st.avg[0].avg_mode = 1u;
    st.status[0].s[1] |= 0x08u;
    st.v_raw[0] = 0x0330u;
    st.i_raw[0] = 0x0400u;
    for (int i = 0; i < 15; ++i) {
        bcm_telemetry_update(&st);
        assert(st.telem[0].voltage_raw == 0u);
    }
    bcm_telemetry_update(&st);
    assert(st.telem[0].voltage_raw == 0x0330u);
    assert(st.telem[0].current_ma > 0u && st.telem[0].power_dw > 0u);
    printf("  [PASS] 7. 0x7c20 PoE+ Class-4 power limit & 16x boxcar averaging\n");
}

static void test_global_disable_and_4byte_clear(void)
{
    reset_stubs();
    bcm_state_t st;
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    uint8_t rx[BCM_CFG_LEN] = { 0 };
    rx[0] = BCM_CFG_CMD;
    rx[0x12] = 0x59u; rx[0x13] = 0x9Bu; rx[0x14] = 0x4Du;
    rx[0x46] = 0x20u; /* enable Global Disable enforcement */
    bcm_apply_config_26(&st, rx, sizeof(rx));
    st.telem[0].event_nibbles = 0x11u;
    st.telem[0].retry_cnt = 5u;
    st.telem[0].class_fault_cnt = 2u;
    st.telem[0].sample_cnt = 99u;
    rx[0x3A] = 0x04u; /* clear all 4 bytes matching 0x7a82 */
    bcm_apply_config_26(&st, rx, sizeof(rx));
    assert(st.telem[0].event_nibbles == 0u && st.telem[0].retry_cnt == 0u &&
           st.telem[0].class_fault_cnt == 0u && st.telem[0].sample_cnt == 0u);

    g_gdis = 1u;
    bcm_enforce_global_disable(&st);
    assert(st.cfg[0].enable == 0u && (st.status[0].s[3] & 7u) == BCM_ST_DISABLED);
    printf("  [PASS] 8. Global Disable pin enforcement & 4-byte 0x7a82 counter clear\n");
}

static void test_async_hw_detect_and_timeout_abort(void)
{
    reset_stubs();
    bcm_state_t st;
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    uint8_t rx[BCM_CFG_LEN] = { 0 };
    rx[0] = BCM_CFG_CMD;
    rx[0x11] = 2u;
    for (uint8_t p = 0u; p < 8u; ++p) {
        const size_t off = 0x12u + (size_t)p * 5u;
        rx[off + 0] = 0x59u; rx[off + 1] = 0x9Bu; rx[off + 2] = 0x4Du;
        rx[off + 3] = p;     rx[off + 4] = p;
    }
    g_det[0] = BCM_DET_OPEN;  /* 1 -> 01 10 30 01 */
    g_det[1] = BCM_DET_LOW_R; /* 3 -> 01 30 30 01 (matches live P01/lan23) */
    bcm_apply_config_26(&st, rx, sizeof(rx));
    assert(g_det_started[0] == 1u && g_det_started[1] == 1u && g_det_started[2] == 1u);

    bcm_handle_port_fault(&st, 0u, 0x40u);
    bcm_handle_port_fault(&st, 1u, 0x40u);
    bcm_fsm_step(&st);
    assert(st.status[0].s[0] == 0x01u && st.status[0].s[1] == 0x10u &&
           st.status[0].s[2] == 0x30u && st.status[0].s[3] == 0x01u);
    assert(st.status[1].s[0] == 0x01u && st.status[1].s[1] == 0x30u &&
           st.status[1].s[2] == 0x30u && st.status[1].s[3] == 0x01u);

    /* Port 2 gets NO 0x40 IRQ for 500 ms -> abort_detect(2) -> backoff -> retry */
    tick_ms(&st, 500u);
    assert(g_det_aborted[2] == 1u);
    assert(st.cb[2].fsm_state == FSM_SEARCHING);
    tick_ms(&st, 500u);
    assert(g_det_started[2] == 2u);
    printf("  [PASS] 9. Async 0x40000000 detect (Open/Low-R P01) & 500 ms abort/retry\n");
}

static void test_rc_sampler_and_fet_pg_dropout(void)
{
    reset_stubs();
    bcm_state_t st;
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    st.cfg[0].detect = 4u; /* legacy RC enabled */

    /* (a) Open saturation 0x3FF -> state 10 */
    st.rc[0].state = 1u;
    bcm_rc_sample_feed(&st, 0u, 0x3FFu);
    assert(st.rc[0].state == 10u);
    assert(bcm_eval_hw_detect(&st, 0u, 0x0Fu) == 0u);
    assert(((st.status[0].s[1] >> 4u) & 7u) == BCM_DET_OPEN);

    /* (b) Valid RC decay curve -> state 6 -> legacy PD code 4 */
    memset(&st.rc[0], 0, sizeof(st.rc[0]));
    st.rc[0].state = 1u;
    const uint16_t valid_seq[12] = { 100u, 120u, 140u, 160u, 180u, 200u, 240u, 270u, 290u, 310u, 320u, 325u };
    for (int i = 0; i < 12; ++i) {
        bcm_rc_sample_feed(&st, 0u, valid_seq[i]);
    }
    assert(st.rc[0].state == 6u);
    assert(bcm_eval_hw_detect(&st, 0u, 0x0Fu) == 1u);
    assert(((st.status[0].s[1] >> 4u) & 7u) == BCM_DET_VALID_PD);

    /* (c) High-cap saturation after win2 -> state 7 */
    memset(&st.rc[0], 0, sizeof(st.rc[0]));
    st.rc[0].state = 1u;
    for (int i = 0; i < 7; ++i) {
        bcm_rc_sample_feed(&st, 0u, (uint16_t)(100u + i * 20u));
    }
    bcm_rc_sample_feed(&st, 0u, 0x3FFu);
    assert(st.rc[0].state == 7u);
    assert(bcm_eval_hw_detect(&st, 0u, 0x0Fu) == 0u);
    assert(((st.status[0].s[1] >> 4u) & 7u) == BCM_DET_HIGH_CAP);

    /* (d) FET PG dropout while DELIVERING -> immediate FET off + cooldown */
    st.cb[0].fsm_state = FSM_DELIVERING;
    st.status[0].s[1] |= 0x08u;
    st.status[0].s[3] = BCM_ST_DELIVERING;
    g_fet_on[0] = 1u;
    g_fet_pg[0] = 0u;
    st.cb[0].timer2 = 2u;
    st.cb[0].timer2_mask = BCM_EV_DELIV_TICK;
    tick_ms(&st, 30u);
    assert(g_fet_on[0] == 0u);
    assert(st.cb[0].fsm_state == FSM_FAULT_COOLDOWN1);
    assert((st.status[0].s[3] & 7u) == BCM_ST_OTHERFAULT);
    printf("  [PASS] 10. 0x71ea RC sampler (Open/Valid/HighCap) & FET PG dropout\n");
}

static void test_audit_mark_voltage_and_trunc_cfg(void)
{
    /* (a) 1-event Class 2 emits exact [1, 0] pulse sequence (no Mark) */
    reset_stubs();
    bcm_state_t st;
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    uint8_t rx[BCM_CFG_LEN] = { 0 };
    rx[0] = BCM_CFG_CMD;
    rx[0x12] = 0x59u; rx[0x13] = 0x9Bu; rx[0x14] = 0x4Du;
    g_det[0] = BCM_DET_VALID_PD;
    g_cls_raw[0] = 0x0350u; /* Class 2 */
    bcm_apply_config_26(&st, rx, sizeof(rx));
    bcm_handle_port_fault(&st, 0u, 0x40u);
    bcm_fsm_step(&st);
    tick_ms(&st, 25u);
    assert(st.cb[0].detected_class == 2u);
    assert(g_cls_mode_cnt[0] == 2u && g_cls_modes[0][0] == 1u && g_cls_modes[0][1] == 0u);

    /* (b) 0xFFFF hardware overcurrent raw returns Class 7 fault */
    reset_stubs();
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    g_det[0] = BCM_DET_VALID_PD;
    g_cls_raw[0] = 0xFFFFu;
    bcm_apply_config_26(&st, rx, sizeof(rx));
    bcm_handle_port_fault(&st, 0u, 0x40u);
    bcm_fsm_step(&st);
    tick_ms(&st, 25u);
    assert(st.cb[0].detected_class == 7u);
    assert((st.status[0].s[3] & 7u) == BCM_ST_OTHERFAULT);

    /* (c) Truncated 0x26 frame (< 71 B) is safely rejected without triggering 0xB3 reset */
    reset_stubs();
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    rx[0x42] = BCM_RESET_MAGIC;
    bcm_apply_config_26(&st, rx, BCM_CFG_LEN - 1u);
    assert(g_reset_called == 0u);

    /* (d) inrush_trim_cnt arms on FET turn-on and clears on RAMP_DONE / FET turn-off */
    reset_stubs();
    bcm_chip_init(&st, 0x00u, &k_stub_ops);
    rx[0x42] = 0u;
    rx[0x12] = 0x1Du; /* auto_powerup */
    g_det[0] = BCM_DET_VALID_PD;
    bcm_apply_config_26(&st, rx, sizeof(rx));
    bcm_handle_port_fault(&st, 0u, 0x40u);
    bcm_fsm_step(&st);
    assert(st.cb[0].inrush_trim_cnt == 1u);
    bcm_handle_port_fault(&st, 0u, 0x10u);
    bcm_fsm_step(&st);
    assert(st.cb[0].inrush_trim_cnt == 0u);
    printf("  [PASS] 12. Audit fixes: IEEE 802.3at Mark [1,2,1,2,0]/[1,0], 0xFFFF OVC, trunc 0x26, droop cnt\n");
}

int main(void)
{
    printf("=================================================================\n");
    printf("CLEAN-ROOM C23 BCM59121 B0 HOST UNIT TESTS (ASan/UBSan)\n");
    printf("=================================================================\n");
    test_init_and_69_layout();
    test_live_26_decode_and_detect_class();
    test_fault_irq_and_cooldown();
    test_uvlo_ovlo_and_bank_shed();
    test_telemetry_scaling_and_ilim();
    test_reset_magic_b3();
    test_caseD5e_poe_plus_limits_and_16x_boxcar();
    test_global_disable_and_4byte_clear();
    test_async_hw_detect_and_timeout_abort();
    test_rc_sampler_and_fet_pg_dropout();
    test_round32_edge_case_fixes();
    test_audit_mark_voltage_and_trunc_cfg();
    printf("ALL 12/12 BCM59121 B0 HOST UNIT TESTS PASSED\n");
    return 0;
}
