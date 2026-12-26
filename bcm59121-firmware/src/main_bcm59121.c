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
static volatile uint8_t  g_bsc_tx_idx;
static volatile uint8_t  g_bsc_tx_len;
static volatile uint8_t  g_bsc_tx_active;
static uint8_t g_bsc_rx_buf[BCM_BSC_BUF_MAX];
static uint8_t g_bsc_tx_buf[BCM_BSC_BUF_MAX];
static uint32_t g_otp_word1;
static uint32_t g_otp_word30;

/* Hardware callbacks binding bcm59121_core to BCM59121 B0 MMIO */
static void hw_set_fet(uint8_t port, uint8_t on, uint8_t four_pair)
{
    uint32_t val = FET_PORT_CTRL(port);
    if (on != 0u) {
        val |= FET_EN_BIT;
        if (four_pair != 0u) {
            val |= FET_4PAIR_BIT;
        } else {
            val &= ~FET_4PAIR_BIT;
        }
    } else {
        val &= ~(FET_EN_BIT | FET_4PAIR_BIT);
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
    uint32_t val = DISC_PORT_CTRL(port);
    if (mode == 2u) {
        val |= (1u << 3u);
    } else {
        val &= ~(1u << 3u);
    }
    DISC_PORT_CTRL(port) = val;
}

static void hw_set_class_pulse(uint8_t bank, uint8_t port, uint8_t on)
{
    CLASS_BANK_CTRL(bank) = (on != 0u) ? ((((uint32_t)(port & 3u)) << 2u) | 1u) : 0u;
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
    WDT_CTRL = 0x100u;
    WDT_TRIG = 3u;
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
    return (uint16_t)(ADC_RAW_V(port) & 0xFFFFu);
}

static uint8_t hw_read_detect_result(uint8_t port)
{
    DET_PORT_CMD(port) = 1u;
    const uint16_t v1 = (uint16_t)(DET_RAW_SAMPLE & 0x3FFu);
    DET_PORT_CMD(port) = 2u;
    const uint16_t v2 = (uint16_t)(DET_RAW_SAMPLE & 0x3FFu);
    const uint16_t v3 = (uint16_t)((DET_PORT_CMD(port) >> 4u) & 0x3FFu);
    return bcm_rc_detect_eval(v1, v2, v3, g_state.global_flags);
}

static const bcm_hal_ops_t k_hw_ops = {
    .set_fet             = hw_set_fet,
    .set_ilim            = hw_set_ilim,
    .set_disc_mode       = hw_set_disc_mode,
    .set_class_pulse     = hw_set_class_pulse,
    .set_pbank_masks     = hw_set_pbank_masks,
    .hw_reset            = hw_reset,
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
    for (uint32_t i = 0u; i < 31u; ++i) {
        OTP_CMD = 2u;
        for (uint32_t guard = 0u; guard < 10000u && (OTP_STATUS & 1u) != 0u; ++guard) {
        }
        OTP_INDEX = i;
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
    ADC_TEMP_COMP  = 0u;

    /* Packed 4-bit signed offsets matching 0x48E4 */
    uint32_t packed = 0u;
    const int32_t base_off = (int32_t)BCM_REG32(BCM_OTP_BASE + 0xE0u);
    for (uint32_t p = 0u; p < BCM_PORTS; ++p) {
        int32_t diff = -(base_off + (int32_t)BCM_REG32(BCM_OTP_BASE + 0xE4u + p * 4u));
        int32_t off = diff / 16;
        if (off > 7) off = 7;
        if (off < -8) off = -8;
        packed |= ((uint32_t)off & 0xFu) << (p * 4u);
    }
    ADC_OFFSET_PACK = packed;
    (void)g_otp_word1;
    (void)g_otp_word30;

    NVIC_IPR0 &= 0xFF00FFFFu;
    NVIC_ISER  = (1u << 2u); /* Enable IRQ2 (ADC) */
}

static void bsc_init(void)
{
    BSC_IRQ_CLR   = 0u;
    g_bsc_rx_flag = 0u;
    g_bsc_rx_idx  = 0u;
    g_bsc_tx_idx  = 0u;
    g_bsc_tx_len  = 0u;
    g_bsc_tx_active = 0u;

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

static void handle_port_irq(uint8_t port)
{
    const uint32_t stat = PIRQ_PORT_STAT(port);
    if (stat != 0u) {
        bcm_handle_port_fault(&g_state, port, stat);
        /* W1C matching 0x4F40 */
        PIRQ_PORT_STAT(port) = stat & 0xFFu;
    }
}

void SysTick_Handler(void)
{
    bcm_systick_10ms(&g_state);
}

void IRQ0_BSC_Handler(void)
{
    const uint32_t stat = BSC_STAT & 0xFFu;
    uint8_t con = 0xC5u;
    if ((stat & 7u) == 0u) {
        switch (stat) {
        case 0x60u:
        case 0x68u:
        case 0x70u:
        case 0x78u:
            g_bsc_rx_idx    = 0u;
            g_bsc_tx_active = 0u;
            break;
        case 0x80u:
        case 0x88u:
        case 0x90u:
        case 0x98u:
            if (g_bsc_rx_idx < BCM_BSC_BUF_MAX) {
                g_bsc_rx_buf[g_bsc_rx_idx++] = (uint8_t)(BSC_DATA & 0xFFu);
            }
            break;
        case 0xA0u:
            if (g_bsc_rx_idx > 0u && g_bsc_tx_active == 0u) {
                if (g_bsc_rx_buf[0] == BCM_CFG_CMD || g_bsc_rx_buf[0] == BCM_TRIG_CMD) {
                    g_bsc_rx_flag = 1u;
                }
            }
            g_bsc_rx_idx = 0u;
            break;
        case 0xA8u:
        case 0xB0u:
        case 0xB8u:
            if (g_bsc_tx_active == 0u) {
                g_bsc_tx_active = 1u;
                g_bsc_tx_idx    = 0u;
                g_bsc_tx_len    = (uint8_t)BCM_TELEM_LEN;
                bcm_pack_telemetry_69(&g_state, g_bsc_tx_buf);
            }
            if (g_bsc_tx_idx < g_bsc_tx_len) {
                BSC_DATA = g_bsc_tx_buf[g_bsc_tx_idx++];
            } else {
                BSC_DATA = 0xFFu;
            }
            if (g_bsc_tx_idx >= g_bsc_tx_len) {
                con &= (uint8_t)~0x04u;
            }
            break;
        case 0xC0u:
        case 0xC8u:
        default:
            g_bsc_tx_active = 0u;
            g_bsc_tx_idx    = 0u;
            g_bsc_tx_len    = 0u;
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
    /* Die temp & thermal droop compensation matching 0x4A06 */
    const uint32_t raw_die = ADC_RAW_DIE_TEMP & 0xFFFFu;
    const uint32_t die_off = BCM_REG32(BCM_OTP_BASE + 0x124u);
    const uint32_t comp_die = (raw_die + die_off) & 0xFFFFu;
    ADC_COMP_DIE_TEMP = comp_die;
    g_state.die_temp_raw = (uint16_t)comp_die;

    uint32_t tcomp = 0u;
    if (comp_die < BCM_TEMP_DIE_KNEE) {
        int32_t s = ((int32_t)BCM_TEMP_DIE_REF - (int32_t)comp_die) / 4 + 0x27;
        if (s > 0x7F) s = 0x7F;
        if (s < 0)    s = 0;
        tcomp = (uint32_t)s & 0xFFu;
    }
    ADC_TEMP_COMP = tcomp << 8u;

    /* 48 V rail sample */
    const uint32_t raw_v48 = ADC_RAW_V48 & 0x3FFu;
    g_state.v48_raw = (raw_v48 > 0u) ? (uint16_t)raw_v48 : BCM_V48_DEFAULT;
    ADC_COMP_V48 = g_state.v48_raw;

    /* Sample all 8 ports */
    for (uint8_t p = 0u; p < BCM_PORTS; ++p) {
        g_state.v_raw[p] = (uint16_t)(ADC_RAW_V(p) & 0x3FFu);
        g_state.i_raw[p] = (uint16_t)(ADC_RAW_I(p) & 0xFFFu);
        g_state.t_raw[p] = (uint16_t)(ADC_RAW_TEMP(p) & 0xFFFFu);
        ADC_COMP_I(p) = g_state.i_raw[p];
    }

    bcm_class_step(&g_state);
    bcm_telemetry_update(&g_state);
    if ((g_state.global_flags & 0x08u) != 0u) {
        bcm_check_power_bank(&g_state);
    }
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

    /* Configure SysTick for 10 ms @ 8 MHz */
    SYST_RVR = 80000u - 1u;
    SYST_CVR = 0u;
    SYST_CSR = 7u;

    __asm__ volatile ("cpsie i");

    for (;;) {
        if (g_bsc_rx_flag != 0u) {
            g_bsc_rx_flag = 0u;
            if (g_bsc_rx_buf[0] == BCM_CFG_CMD) {
                bcm_apply_config_26(&g_state, g_bsc_rx_buf, BCM_CFG_LEN);
            }
            bcm_pack_telemetry_69(&g_state, g_bsc_tx_buf);
            g_bsc_tx_len = (uint8_t)BCM_TELEM_LEN;
            g_bsc_tx_idx = 0u;
        }
        bcm_fsm_step(&g_state);
    }
}
