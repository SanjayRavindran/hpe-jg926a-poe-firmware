/*
 * Clean-room C23 hardware main, OTP trim loader, BSC slave IRQ0,
 * ADC/thermal/droop loop IRQ2, port fault IRQ3..10, and WDT IRQ11
 * for Broadcom BCM59121 B0 (ARM Cortex-M0 @ 8 MHz).
 */
#include "bcm59121_core.h"
#include "bcm59121_hw.h"

extern uint32_t g_otp_mirror[30];

static bcm_state_t g_state;
static volatile uint8_t  g_bsc_rx_flag;
static volatile uint8_t  g_bsc_rx_idx;
static volatile uint8_t  g_bsc_rx_len;
static volatile uint8_t  g_bsc_tx_idx;
static volatile uint8_t  g_bsc_tx_len;
static volatile uint8_t  g_bsc_tx_active;
static volatile uint8_t  g_tx_events_unread[BCM_PORTS];
static uint8_t g_bsc_rx_buf[BCM_BSC_BUF_MAX];
static uint8_t g_bsc_tx_buf[BCM_BSC_BUF_MAX];
static uint8_t g_cfg_snap[BCM_CFG_LEN];
static uint32_t g_otp_word1;
static uint32_t g_otp_word30;
static int8_t   g_port_trim_base[BCM_PORTS];
static int8_t   g_port_trim_curr[BCM_PORTS];
static uint16_t g_port_v_trim_adj[BCM_PORTS];

static inline int32_t otp_s32(uint32_t off)
{
    return (int32_t)BCM_REG32(BCM_OTP_BASE + off);
}

static inline int32_t clamp_s32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* Hardware callbacks binding bcm59121_core to BCM59121 B0 MMIO */
static void hw_set_fet(uint8_t port, uint8_t on, uint8_t four_pair)
{
    uint32_t val = FET_PORT_CTRL(port);
    if (on != 0u) {
        val |= FET_EN_BIT;
        if (four_pair != 0u) {
            val |= FET_4PAIR_BIT;
            ILIM_PORT_CTRL(port) |= 0x80u; /* 0x5e42: 2x PoE+ current-sense shunt range */
        } else {
            val &= ~FET_4PAIR_BIT;
            ILIM_PORT_CTRL(port) &= ~0x80u;
        }
    } else {
        val &= ~(FET_EN_BIT | FET_4PAIR_BIT);
        ILIM_PORT_CTRL(port) &= ~0x80u;
    }
    FET_PORT_CTRL(port) = val;
}

static void hw_set_ilim(uint8_t port, uint8_t ilim_reg)
{
    uint32_t val = ILIM_PORT_CTRL(port);
    ILIM_PORT_CTRL(port) = (val & 0xFFFF00FFu) | ((uint32_t)ilim_reg << 8u);
}

static void hw_set_disc_mode(uint8_t port, uint8_t mode)
{
    /* Exact polarity from stock BCM59121 B0 0x57ba.c */
    uint32_t val = DISC_PORT_CTRL(port);
    if (mode == 0u) {
        val |= (1u << 3u);
    } else {
        val &= ~(1u << 3u);
    }
    DISC_PORT_CTRL(port) = val;
}

static void hw_set_class_pulse(uint8_t bank, uint8_t port, uint8_t mode)
{
    /* Exact 3-mode register encoding from stock 0x7340.c:
     *   mode 0 = off (0 V), mode 1 = class pulse (15.5-20.5 V), mode 2 = mark (7-10 V) */
    CLASS_BANK_CTRL(bank) = (((uint32_t)(port & 3u)) << 2u) | (uint32_t)(mode & 3u);
}

static void hw_set_pbank_mode(uint8_t sw_mode, uint8_t bank)
{
    /* Exact register behavior from stock BCM59121 B0 0x4e9c.c */
    if (sw_mode != 0u) {
        PBANK_CTRL    = 0u;
        PBANK_SHED_LO = 0u;
        PBANK_SHED_HI = 0u;
        NVIC_ICER     = (1u << 1u);
    } else {
        PBANK_CTRL = (uint32_t)(bank & 7u) | 0x228u;
        NVIC_ISER  = (1u << 1u);
    }
}

static void hw_set_pbank_masks(const uint16_t shed_hw[BCM_PORTS])
{
    if ((g_state.global_flags & 0x08u) != 0u) {
        return;
    }
    PBANK_SHED_LO = (uint32_t)(shed_hw[0] & 0xFFu) |
                    ((uint32_t)(shed_hw[1] & 0xFFu) << 8u) |
                    ((uint32_t)(shed_hw[2] & 0xFFu) << 16u) |
                    ((uint32_t)(shed_hw[3] & 0xFFu) << 24u);
    PBANK_SHED_HI = (uint32_t)(shed_hw[4] & 0xFFu) |
                    ((uint32_t)(shed_hw[5] & 0xFFu) << 8u) |
                    ((uint32_t)(shed_hw[6] & 0xFFu) << 16u) |
                    ((uint32_t)(shed_hw[7] & 0xFFu) << 24u);
}

static void hw_reset(void)
{
    /* Mask IRQ11 so IRQ11_WDT_Handler cannot swallow the SP805 timeout #2 reset pulse */
    NVIC_ICER = (1u << 11u);
    WDT_CTRL  = 0x100u;
    WDT_TRIG  = 3u;
}

static uint8_t hw_read_power_bank(void)
{
    uint8_t bank = (uint8_t)(PBANK_STATUS & 7u);
    if (((g_state.global_flags & 0x08u) != 0u) && ((SYS_STRAPS & 1u) != 0u)) {
        bank = (uint8_t)(bank + 8u);
    }
    return bank;
}

static uint8_t hw_read_global_disable(void)
{
    return (uint8_t)((SYS_STRAPS & 0x04u) == 0u);
}

static uint16_t hw_read_v_raw(uint8_t port)
{
    return (uint16_t)(ADC_RAW_V(port) & 0x3FFu);
}

static uint16_t hw_read_i_raw(uint8_t port)
{
    return (uint16_t)(ADC_RAW_I(port) & 0xFFFu);
}

static uint16_t hw_read_temp_raw(uint8_t port)
{
    return (uint16_t)(ADC_RAW_TEMP(port) & 0xFFFFu);
}

static uint16_t hw_read_class_raw(uint8_t port)
{
    /* Exact stock 0x7340.c (caseD_30..3b / caseD_6f..7a):
     *   bit 7 of CLASS_BANK_CTRL(bank) signals hardware class overcurrent (>51 mA -> 0xFFFF -> Class 7);
     *   otherwise use 12-bit OTP-calibrated mode_i==3 current (ADC_COMP_I / g_state.i_raw). */
    if ((CLASS_BANK_CTRL(port >> 2u) & 0x80u) != 0u) {
        return 0xFFFFu;
    }
    return g_state.i_raw[port];
}

static void hw_start_detect(uint8_t port)
{
    DET_PORT_CMD(port) = 1u;
}

static void hw_abort_detect(uint8_t port)
{
    DET_PORT_CMD(port) = 2u;
}

static void hw_init_port_idle(uint8_t port)
{
    PIRQ_PORT_STAT(port) = 0xFFu;
    FET_PORT_CTRL(port)  = 0x60u; /* 0x40 | 0x20 (0x6f96(p,0)) */
    uint32_t il = ILIM_PORT_CTRL(port);
    il = (il & 0xFFFF004Bu) | 0x0000D404u; /* ILIM=0xD4, clr bit7/5/4, set bit2 */
    ILIM_PORT_CTRL(port) = il;
}

static uint8_t hw_read_fet_pg(uint8_t port)
{
    return (uint8_t)((FET_PORT_CTRL(port) & 0x1FFu) >> 8u);
}

static uint8_t hw_read_detect_result(uint8_t port)
{
    /* Exact 0x6b54 + 0x6726: read async HW detect code from (DET_PORT_CMD & 0xFF) >> 4 */
    const uint8_t hw_det = (uint8_t)((DET_PORT_CMD(port) & 0xFFu) >> 4u);
    (void)DET_RAW_SAMPLE;
    DET_MUX_CTRL = ((DET_MUX_CTRL & 0xFFFFFFE0u) | (((uint32_t)(port & 7u)) << 2u)) | 3u;
    return hw_det;
}

static const bcm_hal_ops_t k_hw_ops = {
    .set_fet             = hw_set_fet,
    .set_ilim            = hw_set_ilim,
    .set_disc_mode       = hw_set_disc_mode,
    .set_class_pulse     = hw_set_class_pulse,
    .set_pbank_masks     = hw_set_pbank_masks,
    .set_pbank_mode      = hw_set_pbank_mode,
    .hw_reset            = hw_reset,
    .start_detect        = hw_start_detect,
    .abort_detect        = hw_abort_detect,
    .init_port_idle      = hw_init_port_idle,
    .read_fet_pg         = hw_read_fet_pg,
    .read_power_bank     = hw_read_power_bank,
    .read_global_disable = hw_read_global_disable,
    .read_v_raw          = hw_read_v_raw,
    .read_i_raw          = hw_read_i_raw,
    .read_temp_raw       = hw_read_temp_raw,
    .read_class_raw      = hw_read_class_raw,
    .read_detect_result  = hw_read_detect_result,
};

static void otp_load_trim(void)
{
    /* Bounded wait for OTP idle so offline simulation never hangs */
    for (uint32_t guard = 0u; guard < 10000u && (OTP_STATUS & 1u) != 0u; ++guard) {
    }
    /* Match stock 0x48a0..0x48aa order: OTP_INDEX first, then OTP_CMD=2, then poll, then read */
    for (uint32_t i = 0u; i < 31u; ++i) {
        OTP_INDEX = i;
        OTP_CMD   = 2u;
        for (uint32_t guard = 0u; guard < 10000u && (OTP_STATUS & 1u) != 0u; ++guard) {
        }
        const uint32_t d = OTP_DATA;
        if (i == 0u) {
            OTP_WR0 = d;
        } else if (i == 1u) {
            g_otp_word1 = d;
        } else if (i == 0x1Eu) {
            g_otp_word30 = d;
        } else if (i >= 2u && i < 30u) {
            g_otp_mirror[i - 2u] = d;
        }
    }
    SYS_ANALOG_CFG = 0x45800000u;

    /* Per-port OTP trim bytes & adjustment table matching 0x48e4 (ports 4..7 use word 22 = g_otp_mirror[20]) */
    static constexpr uint16_t k_trim_adj[4] = { 0x0000u, 0xFCECu, 0x0521u, 0xFDCEu };
    const uint32_t otp_word_hi = g_otp_mirror[20];
    uint32_t w30 = g_otp_word30;
    for (uint32_t p = 0u; p < BCM_PORTS; ++p) {
        uint32_t w = (p < 4u) ? g_otp_word1 : otp_word_hi;
        uint32_t f = (w >> (((p & 3u) * 5u) + 12u)) & 0x1Fu;
        int32_t sf = (f > 15u) ? ((int32_t)f - 32) : (int32_t)f;
        int8_t t = (int8_t)(sf * 2 + 0x5C);
        g_port_trim_base[p]  = t;
        g_port_trim_curr[p]  = t;
        g_port_v_trim_adj[p] = k_trim_adj[w30 & 3u];
        w30 >>= 2u;
    }

    /* Exact BCM59121 B0 rev >= 3 analog bandgap/ADC trim calibration matching 0x4950..0x499c */
    if ((g_otp_mirror[27] >> 24u) >= 3u) {
        constexpr uint32_t k_cal_bit = (1u << 30u);
        OTP_WR0 |= k_cal_bit;
        uint32_t cal7 = ((OTP_CAL_STATUS << 2u) >> 25u) & 0x7Fu;
        OTP_WR0 = (OTP_WR0 & ~0x7Fu) | cal7;
        uint32_t cur = OTP_WR0;
        uint32_t inc = (cur + 0x200u) & (0x3Fu << 7u);
        OTP_WR0 = (cur & ~(0x3Fu << 7u)) | inc;
        OTP_WR0 &= ~k_cal_bit;
        OTP_WR0 &= ~(3u << 27u);
    }

    ADC_TEMP_COMP  = 0u;

    /* Packed 4-bit signed offsets matching 0x48E4 */
    uint32_t packed = 0u;
    const int32_t base_off = otp_s32(0xE0u);
    for (uint32_t p = 0u; p < BCM_PORTS; ++p) {
        int32_t diff = -(base_off + otp_s32(0xE4u + p * 4u));
        int32_t off = clamp_s32(diff / 16, -8, 7);
        packed |= ((uint32_t)off & 0xFu) << (p * 4u);
    }
    ADC_OFFSET_PACK = packed;

    NVIC_IPR0 &= 0xFF00FFFFu;
    NVIC_ISER  = (1u << 2u); /* Enable IRQ2 (ADC) */
}

static void bsc_init(void)
{
    BSC_IRQ_CLR   = 0u;
    g_bsc_rx_flag = 0u;
    g_bsc_rx_idx  = 0u;
    g_bsc_rx_len  = 0u;
    g_bsc_tx_idx  = 0u;
    g_bsc_tx_len  = 0u;
    g_bsc_tx_active = 0u;
    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        g_tx_events_unread[p] = 0u;
    }

    /* Dynamic 7-bit slave address from SYS_ADDR_STRAP (0x4000F010) */
    BSC_ADDR = (((SYS_ADDR_STRAP & 0x1FFFu) >> 8u) + 0x20u) * 2u;
    BSC_CLK  = 2u;
    BSC_TOC  = 0u;
    BSC_CON  = 0xC5u;
    BSC_FIFO = 0x10u;
    BSC_CTRL = 8u;

    NVIC_IPR0 = (NVIC_IPR0 & 0xFFFFFF00u) | 0xC0u;
    NVIC_ISER = (1u << 0u); /* Enable IRQ0 (BSC) */
}

static void port_hw_init(void)
{
    ILIM_GLOBAL_CTRL = 0u;
    PIRQ_GLOBAL_EN   = 0xFFu;
    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        FET_PORT_CTRL(p)  = FET_INIT_BIT;
        ILIM_PORT_CTRL(p) = ILIM_INIT_VAL;
        DISC_PORT_CTRL(p) = 0u;
        NVIC_ISER         = (1u << (uint32_t)(p + 3u));
    }
    NVIC_ISER = (1u << 11u); /* WDT IRQ11 */
}

static inline __attribute__((always_inline)) void handle_port_irq(uint8_t port)
{
    uint32_t s = PIRQ_PORT_STAT(port);
    if (s == 0u) {
        return;
    }
    PIRQ_PORT_STAT(port) = s & 0xFFu;
    uint32_t ev = g_state.cb[port].hw_events;
    if (s & 0x80u) ev |= BCM_EV_STARTUP_FLT;
    if (s & 0x40u) ev |= BCM_EV_TRIG;
    if (s & 0x20u) ev |= BCM_EV_INRUSH_TO;
    if (s & 0x10u) ev |= BCM_EV_RAMP_DONE;
    if (s & 0x08u) ev |= BCM_EV_OVERLOAD;
    if (s & 0x04u) ev |= BCM_EV_MPS_DISC;
    if (s & 0x02u) ev |= BCM_EV_THERMAL;
    if (s & 0x01u) ev |= BCM_EV_SHORT_ILIM;
    g_state.cb[port].hw_events = (uint16_t)ev;
    g_state.cb[port].pending   = 1u;
}

void SysTick_Handler(void)
{
    bcm_systick_10ms(&g_state);
}

void IRQ0_BSC_Handler(void)
{
    /* Exact silicon parity with stock BCM59121 B0 0x47C2:
     * - never pack 0x69 inside IRQ0 (packed by main loop after 0x26/0x8B)
     * - keep AA set (tx_len = 0x98 = 152 B) throughout 139 B 0x69 reads */
    const uint32_t stat = BSC_STAT & 0xFFu;
    uint8_t con = 0xC5u;
    if ((stat & 7u) == 0u) {
        switch (stat) {
        case 0x60u:
            g_bsc_tx_active = 0u;
            g_bsc_rx_idx    = 0u;
            break;
        case 0x80u:
            if (g_bsc_rx_idx < BCM_BSC_BUF_MAX) {
                g_bsc_rx_buf[g_bsc_rx_idx++] = (uint8_t)(BSC_DATA & 0xFFu);
            }
            break;
        case 0xA0u:
            if (g_bsc_tx_active == 0u && g_bsc_rx_idx > 0u) {
                g_bsc_rx_len  = g_bsc_rx_idx;
                g_bsc_rx_flag = 1u;
            }
            g_bsc_rx_idx = 0u;
            break;
        case 0xA8u:
            if (g_bsc_tx_active == 0u && g_bsc_rx_idx > 0u) {
                g_bsc_rx_len  = g_bsc_rx_idx;
                g_bsc_rx_flag = 1u;
                g_bsc_rx_idx  = 0u;
            }
            g_bsc_tx_active = 1u;
            g_bsc_tx_idx    = 0u;
            g_bsc_tx_len    = (uint8_t)BCM_BSC_BUF_MAX;
            [[fallthrough]];
        case 0xB8u:
            if (g_bsc_tx_idx < g_bsc_tx_len) {
                const uint8_t idx = g_bsc_tx_idx++;
                BSC_DATA = g_bsc_tx_buf[idx];
                const uint8_t ev_i = (uint8_t)(idx - 0x83u);
                if (ev_i < BCM_PORTS) {
                    g_tx_events_unread[ev_i] = 0u;
                    g_bsc_tx_buf[idx]        = 0u;
                }
                if (g_bsc_tx_idx == g_bsc_tx_len) {
                    g_bsc_tx_len = 0u;
                }
            } else {
                BSC_DATA = 0xFFu;
            }
            if (g_bsc_tx_len == 0u) {
                g_bsc_tx_idx = 0u;
                con &= (uint8_t)~0x04u;
            }
            break;
        case 0xC0u:
        case 0xC8u:
        case 0xD0u:
            g_bsc_tx_active = 0u;
            g_bsc_tx_len    = 0u;
            g_bsc_tx_idx    = 0u;
            break;
        default:
            break;
        }
    }
    BSC_CON = con;
}

void IRQ1_PBank_Handler(void)
{
    if ((g_state.global_flags & 0x08u) != 0u) {
        PBANK_CTRL = 0u;
    } else {
        PBANK_CTRL = (uint32_t)hw_read_power_bank() | 0x238u;
    }
}

void IRQ2_ADC_Handler(void)
{
    /* Full OTP-calibrated die temp, V48, per-port T/V/I & droop loop matching 0x4a06.c */
    const uint32_t raw_die  = ADC_RAW_DIE_TEMP & 0xFFFFu;
    const uint32_t comp_die = (raw_die + (uint32_t)otp_s32(0x124u)) & 0xFFFFu;
    ADC_COMP_DIE_TEMP = comp_die;
    g_state.die_temp_raw = (uint16_t)comp_die;
    const int32_t dt_die = (int32_t)comp_die - (int32_t)BCM_TEMP_DIE_REF;

    uint32_t tcomp = 0u;
    if (comp_die < BCM_TEMP_DIE_KNEE) {
        const int32_t s = clamp_s32(((int32_t)BCM_TEMP_DIE_REF - (int32_t)comp_die) / 4 + 0x27, 0, 0x7F);
        tcomp = (uint32_t)s & 0xFFu;
    }
    ADC_TEMP_COMP = tcomp << 8u;

    /* 48 V rail OTP calibration with graceful fallback when OTP is uncalibrated */
    const int32_t otp_v48_g  = otp_s32(0x188u);
    const int32_t otp_v48_tc = otp_s32(0x18Cu);
    const int32_t otp_v48_o  = otp_s32(0x190u);
    const int32_t otp_1c0    = otp_s32(0x1C0u);
    const int32_t raw_v48    = (int32_t)(ADC_RAW_V48 & 0xFFFFu);
    int32_t v48;
    if (otp_v48_g != 0 || otp_v48_o != 0 || otp_1c0 != 0) {
        v48 = (((raw_v48 - 0x2F) * (otp_v48_g * 0x200 + dt_die * otp_v48_tc)) >> 16) +
              otp_v48_o + otp_1c0;
        v48 = clamp_s32(v48, 0, 0x3FF);
    } else {
        v48 = (raw_v48 > 0) ? clamp_s32(raw_v48, 0, 0x3FF) : (int32_t)BCM_V48_DEFAULT;
    }
    g_state.v48_raw = (uint16_t)v48;
    ADC_COMP_V48    = (uint32_t)v48;

    const int32_t otp_e0  = otp_s32(0xE0u);
    const int32_t otp_1c4 = (int16_t)otp_s32(0x1C4u);
    const int32_t otp_1c8 = (int16_t)otp_s32(0x1C8u);
    const int32_t otp_1cc = otp_s32(0x1CCu);
    const uint32_t adc_stat = ADC_STAT_PACK;

    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        const uint32_t off4 = (uint32_t)p * 4u;
        const uint32_t u = (adc_stat >> (p * 3u)) & 7u;
        const uint32_t mode_i = u >> 1u;
        const int32_t raw_t = (int32_t)(ADC_RAW_TEMP(p) & 0xFFFFu);
        const int32_t raw_v = (int32_t)(ADC_RAW_V(p) & 0xFFFFu);
        const int32_t raw_i = (int32_t)(ADC_RAW_I(p) & 0xFFFFu);

        /* Per-port temperature calibration (0x4a06) */
        const int32_t comp_t = (((raw_t * (otp_s32(0x104u + off4) + 0x80)) >> 7) +
                                otp_e0 + otp_s32(0xE4u + off4)) & 0xFFFF;
        ADC_COMP_TEMP(p) = (uint32_t)comp_t;
        g_state.t_raw[p] = (uint16_t)comp_t;
        const int32_t dt_port = comp_t - (int32_t)BCM_TEMP_PORT_REF;

        /* Per-port voltage calibration (0x4a06) */
        const int32_t otp_vg = otp_s32(0x80u + off4);
        const int32_t otp_vo = otp_s32(0xA0u + off4);
        const int32_t otp_vc = otp_s32(0xC0u + off4);
        int32_t comp_v;
        if (otp_vg != 0 || otp_vo != 0 || otp_1c0 != 0) {
            int32_t gv = ((raw_v - 0x2F) * (otp_vg * 0x200 + dt_die * otp_vc)) >> 16;
            comp_v = ((u & 1u) == 0u) ? (otp_1c0 + otp_vo + gv)
                                      : (otp_1cc + otp_vo * 0x16 + gv);
            comp_v = clamp_s32(comp_v, 0, 0x3FF);
        } else {
            comp_v = clamp_s32(raw_v, 0, 0x3FF);
        }
        ADC_COMP_V(p)    = (uint32_t)comp_v;
        g_state.v_raw[p] = (uint16_t)comp_v;
        if ((u & 1u) != 0u) {
            bcm_rc_sample_feed(&g_state, p, (uint16_t)comp_v);
        }

        /* Dynamic inrush voltage-droop trim loop matching stock 0x4a06.c (lines 113-138) */
        g_port_trim_curr[p] = g_port_trim_base[p];
        uint8_t next_trim_cnt = 0u;
        if (g_state.cb[p].inrush_trim_cnt != 0u) {
            const uint32_t fctrl = FET_PORT_CTRL(p);
            if ((fctrl & FET_RAMP_DONE) == 0u) {
                int32_t v_droop = v48 - comp_v;
                if (v_droop < 0) {
                    v_droop = -v_droop;
                }
                if (v_droop > 0x1A3) {
                    v_droop = 0x1A3;
                }
                next_trim_cnt = (uint8_t)(g_state.cb[p].inrush_trim_cnt + 1u);
                const int16_t v_adj = (int16_t)g_port_v_trim_adj[p];
                if (next_trim_cnt > 6u && v_droop > 0x145 && v_adj != 0) {
                    const int32_t delta = ((int32_t)(next_trim_cnt - 6u) * (v_droop - 0x145)) /
                                          (int32_t)v_adj;
                    g_port_trim_curr[p] = (int8_t)((int32_t)g_port_trim_base[p] + delta);
                }
                if (next_trim_cnt > 0u && v_droop < 0x0F) {
                    next_trim_cnt = 0u;
                    FET_PORT_CTRL(p) = fctrl | FET_RAMP_DONE;
                }
            }
        }
        g_state.cb[p].inrush_trim_cnt = next_trim_cnt;

        /* Per-port current calibration + V48 droop + hot-knee (0x4a06) */
        int32_t comp_i = 0;
        if (mode_i != 0u) {
            int32_t off_i = otp_s32(0x20u + off4) + ((dt_port * otp_s32(0x60u + off4)) >> 8);
            int32_t gain_i = otp_s32(0x00u + off4) * 0x200 + 0x10000 + dt_port * otp_s32(0x40u + off4);
            int32_t droop = 0x8000;
            if (mode_i == 1u) {
                droop = (v48 - 0x326) * otp_s32(0x1A0u + off4) * 2 + 0x8000;
            } else if (mode_i == 3u) {
                off_i  += otp_s32(0x128u + off4);
                gain_i += otp_s32(0x148u + off4) * 0x200;
            }
            const int32_t i_off = (p < 4u) ? otp_1c4 : otp_1c8;
            const int32_t i_in  = raw_i + i_off - 0x6E;
            comp_i = (droop * (((gain_i * i_in) >> 16) + off_i)) >> 15;
            if (mode_i == 1u && v48 > 0x2D8 && comp_t > (int32_t)BCM_TEMP_PORT_KNEE) {
                const int32_t hk = (((comp_t - (int32_t)BCM_TEMP_PORT_KNEE) * (v48 - 0x2D8)) >> 11) + 0x100;
                comp_i = (comp_i * hk) >> 8;
            }
            comp_i = clamp_s32(comp_i, 0, 0xFFF);
        }
        ADC_COMP_I(p)    = (uint32_t)comp_i;
        g_state.i_raw[p] = (uint16_t)comp_i;
    }

    /* Write packed per-port trim bytes matching 0x4a06 */
    ADC_TRIM     = (uint32_t)(int32_t)g_port_trim_curr[0] |
                   ((uint32_t)(int32_t)g_port_trim_curr[1] << 8u) |
                   ((uint32_t)(int32_t)g_port_trim_curr[4] << 16u) |
                   ((uint32_t)(uint8_t)g_port_trim_curr[5] << 24u);
    OTP_TRIM_OUT = (uint32_t)(int32_t)g_port_trim_curr[2] |
                   ((uint32_t)(int32_t)g_port_trim_curr[3] << 8u) |
                   ((uint32_t)(int32_t)g_port_trim_curr[6] << 16u) |
                   ((uint32_t)(uint8_t)g_port_trim_curr[7] << 24u);

    /* bcm_class_step() and bcm_check_power_bank() run in main loop (bcm_fsm_step)
     * to keep IRQ2 latency and peak stack minimal. */
    bcm_telemetry_update(&g_state);
}

void IRQ3_Port0_Handler(void)  { handle_port_irq(0u); }
void IRQ4_Port1_Handler(void)  { handle_port_irq(1u); }
void IRQ5_Port2_Handler(void)  { handle_port_irq(2u); }
void IRQ6_Port3_Handler(void)  { handle_port_irq(3u); }
void IRQ7_Port4_Handler(void)  { handle_port_irq(4u); }
void IRQ8_Port5_Handler(void)  { handle_port_irq(5u); }
void IRQ9_Port6_Handler(void)  { handle_port_irq(6u); }
void IRQ10_Port7_Handler(void) { handle_port_irq(7u); }

void IRQ11_WDT_Handler(void)
{
    WDT_IRQ_CLR = 1u;
}

int main(void)
{
    PIRQ_GLOBAL_CLR = 1u;

    /* Capture and W1C-clear reset cause (0x4E38) */
    const uint8_t rst_cause = (uint8_t)(SYS_RESET_CAUSE & 0xFFu);
    SYS_RESET_CAUSE = 0x1Fu;

    bcm_chip_init(&g_state, rst_cause, &k_hw_ops);
    otp_load_trim();
    bsc_init();
    port_hw_init();

    /* Initial 0x69 snapshot ready in TX buffer */
    bcm_pack_telemetry_69(&g_state, g_bsc_tx_buf);

    /* Configure SysTick for 10 ms @ 8 MHz (priority 0xC0 matching 0x544e.c) */
    SYST_RVR  = 80000u - 1u;
    SCB_SHPR3 = (SCB_SHPR3 & 0x00FFFFFFu) | 0xC0000000u;
    SYST_CVR  = 0u;
    SYST_CSR  = 7u;

    __asm__ volatile ("cpsie i");

    for (;;) {
        if (g_bsc_rx_flag != 0u) {
            __asm__ volatile ("cpsid i" ::: "memory");
            g_bsc_rx_flag = 0u;
            const uint8_t rx_len = g_bsc_rx_len;
            const uint8_t rx_cmd = g_bsc_rx_buf[0];
            if (rx_cmd == BCM_CFG_CMD && rx_len >= BCM_CFG_LEN) {
                for (size_t i = 0u; i < BCM_CFG_LEN; ++i) {
                    g_cfg_snap[i] = g_bsc_rx_buf[i];
                }
            }
            __asm__ volatile ("cpsie i" ::: "memory");

            if (rx_cmd == BCM_CFG_CMD && rx_len >= BCM_CFG_LEN) {
                bcm_apply_config_26(&g_state, g_cfg_snap, BCM_CFG_LEN);
            }
            if (g_bsc_tx_active == 0u) {
                bcm_pack_telemetry_69(&g_state, g_bsc_tx_buf);
                __asm__ volatile ("cpsid i" ::: "memory");
                for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
                    const uint8_t merged = (uint8_t)(g_tx_events_unread[p] | g_bsc_tx_buf[0x83u + p]);
                    g_tx_events_unread[p]    = merged;
                    g_bsc_tx_buf[0x83u + p] = merged;
                }
                __asm__ volatile ("cpsie i" ::: "memory");
            }
        }
        bcm_fsm_step(&g_state);
    }
}
