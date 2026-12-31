#include <stdint.h>
#include <string.h>
#include "m0516_regs.h"
#include "hal_m0516.h"
#include "bcm59121.h"
#include "poe_proto.h"

static_assert(sizeof(poe_state_t) <= 3200u, "poe_state_t exceeds safe 4 KiB SRAM budget");

static constexpr uint32_t UART_FRAME_TIMEOUT_MS = 50u;
static constexpr size_t DF_CFG_HDR_SIZE         = 10u; /* 8 B config + 2 B CRC-16/BUYPASS BE */
static constexpr uint32_t DF_DISC_CFG_ADDR      = 0x0001F010u; /* 24 B (96 x 2-bit disc) in 0x1F000 page */
static constexpr size_t DF_DISC_CFG_SIZE        = 24u;

static poe_state_t g_poe_state;
static bcm59121_chip_t g_chips[BCM59121_MAX_CHIPS];

static void rebuild_rev_map(poe_state_t *st)
{
    memset(st->rev_map, 0xFF, BCM59121_MAX_PORTS);
    for (uint8_t lport = 0u; lport < BCM59121_MAX_PORTS; lport++) {
        uint8_t phy = st->port_map[lport];
        if (phy < BCM59121_MAX_PORTS && st->rev_map[phy] == 0xFFu) {
            st->rev_map[phy] = lport;
        }
    }
}

static uint16_t crc16_buypass_step(uint16_t crc, const uint8_t *data, uint32_t len)
{
    uint32_t i;
    uint8_t b;
    for (i = 0u; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (b = 0u; b < 8u; b++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x8005u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static uint16_t crc16_buypass(const uint8_t *data, uint32_t len)
{
    return crc16_buypass_step(0u, data, len);
}

static uint16_t crc16_buypass_aprom(uint16_t *stored_out)
{
    const uint8_t *aprom = (const uint8_t *)0x00000000u;
    uint16_t crc = crc16_buypass(aprom, APROM_SIZE_BYTES - 2u);
    if (stored_out) {
        *stored_out = (uint16_t)(((uint16_t)aprom[APROM_SIZE_BYTES - 2u] << 8) | aprom[APROM_SIZE_BYTES - 1u]);
    }
    return crc;
}

static bool safe_mem_read8(uint32_t addr, uint8_t out[8])
{
    bool is_aprom = (addr <= (APROM_SIZE_BYTES - 8u));
    bool is_df    = (addr >= 0x0001F000u && addr <= 0x0001FFF8u);
    bool is_ldrom = (addr >= FMC_LDROM_BASE && addr <= (FMC_LDROM_BASE + FMC_LDROM_SIZE - 8u));
    bool is_cfg   = (addr == FMC_CONFIG0_ADDR);
    bool is_sram  = (addr >= 0x20000000u && addr <= 0x20000FF8u);

    if (is_aprom || is_sram) {
        memcpy(out, (const void *)(uintptr_t)addr, 8u);
        return true;
    }
    if (is_df || is_ldrom || is_cfg) {
        uint32_t w0 = 0u, w1 = 0u;
        if ((addr & 3u) != 0u) {
            return false;
        }
        if (!hal_fmc_read_word(addr, &w0) || !hal_fmc_read_word(addr + 4u, &w1)) {
            return false;
        }
        out[0] = (uint8_t)(w0 & 0xFFu);        out[1] = (uint8_t)((w0 >> 8) & 0xFFu);
        out[2] = (uint8_t)((w0 >> 16) & 0xFFu); out[3] = (uint8_t)((w0 >> 24) & 0xFFu);
        out[4] = (uint8_t)(w1 & 0xFFu);        out[5] = (uint8_t)((w1 >> 8) & 0xFFu);
        out[6] = (uint8_t)((w1 >> 16) & 0xFFu); out[7] = (uint8_t)((w1 >> 24) & 0xFFu);
        return true;
    }
    return false;
}

static bool bcm_slice_read(uint8_t chip_idx, uint8_t offset, uint8_t out[7])
{
    if (chip_idx >= g_poe_state.num_chips || offset > 24u) {
        return false;
    }
    /* Provide chip status + port telemetry bytes */
    out[0] = g_chips[chip_idx].i2c_addr;
    out[1] = g_chips[chip_idx].reset_cause;
    out[2] = g_chips[chip_idx].power_bank;
    if (offset < BCM59121_PORTS_PER_CHIP) {
        uint8_t idx = (uint8_t)(g_chips[chip_idx].base_port + offset);
        const bcm59121_port_telem_t *pt = &g_poe_state.port_telem[idx];
        out[3] = pt->status;
        out[4] = pt->detected_class;
        out[5] = (uint8_t)(pt->power_dw >> 8);
        out[6] = (uint8_t)(pt->power_dw & 0xFFu);
    } else {
        memset(&out[3], 0, 4u);
    }
    return true;
}

static void df_save_config(void)
{
    uint8_t hdr[DF_CFG_HDR_SIZE];
    uint8_t disc_packed[DF_DISC_CFG_SIZE];
    uint8_t chunk[20]; /* 4 ports x 5 B = 20 B (word-aligned, zero .bss cost) */
    uint16_t crc = 0u;
    uint8_t p, k;

    hdr[0] = 0x96u;
    hdr[1] = 7u; /* v7 includes 24-byte per-port disconnect_type table @ 0x1F010 */
    hdr[2] = g_poe_state.global_limit_mode;
    hdr[3] = g_poe_state.port_map_en;
    hdr[4] = (uint8_t)(g_poe_state.budget_dw[0] >> 8);
    hdr[5] = (uint8_t)(g_poe_state.budget_dw[0] & 0xFFu);
    hdr[6] = (uint8_t)(g_poe_state.guard_dw[0] >> 8);
    hdr[7] = (uint8_t)(g_poe_state.guard_dw[0] & 0xFFu);

    memset(disc_packed, 0, sizeof(disc_packed));
    for (p = 0u; p < BCM59121_MAX_PORTS; p++) {
        uint8_t d = (uint8_t)(port_cfg_get_disc(&g_poe_state.port_cfg[p]) & 0x03u);
        disc_packed[p >> 2u] |= (uint8_t)(d << ((p & 3u) * 2u));
    }

    crc = crc16_buypass_step(crc, hdr, 8u);
    crc = crc16_buypass_step(crc, disc_packed, sizeof(disc_packed));
    (void)hal_fmc_erase_page(DF_GLOBAL_CFG_ADDR);
    (void)hal_fmc_erase_page(DF_GLOBAL_CFG_ADDR + 0x200u);

    /* Persist all 96 x 5 B = 480 B per-port configs @ DF_PORT_CFG_ADDR (0x1F080) */
    for (p = 0u; p < BCM59121_MAX_PORTS; p = (uint8_t)(p + 4u)) {
        for (k = 0u; k < 4u; k++) {
            uint8_t idx = (uint8_t)(p + k);
            bcm59121_pack_port_cfg5(&g_poe_state.port_cfg[idx], (uint8_t)(idx & 7u), false, &chunk[k * 5u]);
        }
        crc = crc16_buypass_step(crc, chunk, sizeof(chunk));
        hal_fmc_write_bytes(DF_PORT_CFG_ADDR + (uint32_t)p * 5u, chunk, sizeof(chunk));
    }

    crc = crc16_buypass_step(crc, g_poe_state.port_map, DF_PORT_MAP_SIZE);
    hdr[8] = (uint8_t)(crc >> 8);
    hdr[9] = (uint8_t)(crc & 0xFFu);
    hal_fmc_write_bytes(DF_GLOBAL_CFG_ADDR, hdr, sizeof(hdr));
    hal_fmc_write_bytes(DF_DISC_CFG_ADDR, disc_packed, sizeof(disc_packed));
    hal_fmc_write_bytes(DF_PORT_MAP_ADDR, g_poe_state.port_map, DF_PORT_MAP_SIZE);
}

static void df_clear_config(void)
{
    (void)hal_fmc_erase_page(DF_GLOBAL_CFG_ADDR);
    (void)hal_fmc_erase_page(DF_GLOBAL_CFG_ADDR + 0x200u);
}

static void df_factory_reset(void)
{
    df_clear_config();
    (void)hal_fmc_erase_page(DF_FACTORY_MAP_ADDR);
    poe_proto_init(&g_poe_state, g_poe_state.num_ports);
}

static const poe_hal_ops_t g_hal_ops = {
    .mem_read8      = safe_mem_read8,
    .aprom_crc_calc = crc16_buypass_aprom,
    .read_pdid      = hal_read_pdid,
    .get_uptime_ms  = hal_get_ticks_ms,
    .bcm_slice_read = bcm_slice_read,
    .save_config    = df_save_config,
    .clear_config   = df_clear_config,
    .factory_reset  = df_factory_reset,
};

/* Cold-boot DataFlash loader kept noinline so its 160+ B scratch arrays are reclaimed
 * from the 4 KiB SRAM stack before main()'s superloop begins! */
static __attribute__((noinline)) void boot_load_dataflash(void)
{
    uint8_t factory_hdr[4];
    uint8_t gcfg_hdr[DF_CFG_HDR_SIZE];
    uint8_t saved_map[DF_PORT_MAP_SIZE];

    /* Load persisted global config + 480 B port configs + 96 B port map if magic/CRC match
     * (supports both v6 legacy and v7 with disconnect_type table). */
    hal_fmc_read_bytes(DF_GLOBAL_CFG_ADDR, gcfg_hdr, sizeof(gcfg_hdr));
    if (gcfg_hdr[0] == 0x96u && (gcfg_hdr[1] == 6u || gcfg_hdr[1] == 7u)) {
        uint16_t stored_crc = (uint16_t)(((uint16_t)gcfg_hdr[8] << 8) | gcfg_hdr[9]);
        uint16_t calc_crc = crc16_buypass_step(0u, gcfg_hdr, 8u);
        uint8_t disc_packed[DF_DISC_CFG_SIZE];
        uint8_t chunk[20];
        uint8_t p, k;
        if (gcfg_hdr[1] == 7u) {
            hal_fmc_read_bytes(DF_DISC_CFG_ADDR, disc_packed, sizeof(disc_packed));
            calc_crc = crc16_buypass_step(calc_crc, disc_packed, sizeof(disc_packed));
        }
        for (p = 0u; p < BCM59121_MAX_PORTS; p = (uint8_t)(p + 4u)) {
            hal_fmc_read_bytes(DF_PORT_CFG_ADDR + (uint32_t)p * 5u, chunk, sizeof(chunk));
            calc_crc = crc16_buypass_step(calc_crc, chunk, sizeof(chunk));
        }
        hal_fmc_read_bytes(DF_PORT_MAP_ADDR, saved_map, DF_PORT_MAP_SIZE);
        calc_crc = crc16_buypass_step(calc_crc, saved_map, DF_PORT_MAP_SIZE);
        if (calc_crc == stored_crc) {
            g_poe_state.global_limit_mode = gcfg_hdr[2] & 0x03u;
            g_poe_state.port_map_en = (gcfg_hdr[3] != 0u) ? 1u : 0u;
            g_poe_state.budget_dw[0] = (uint16_t)(((uint16_t)gcfg_hdr[4] << 8) | gcfg_hdr[5]);
            g_poe_state.guard_dw[0]  = (uint16_t)(((uint16_t)gcfg_hdr[6] << 8) | gcfg_hdr[7]);
            for (p = 0u; p < BCM59121_MAX_PORTS; p = (uint8_t)(p + 4u)) {
                hal_fmc_read_bytes(DF_PORT_CFG_ADDR + (uint32_t)p * 5u, chunk, sizeof(chunk));
                for (k = 0u; k < 4u; k++) {
                    uint8_t idx = (uint8_t)(p + k);
                    bcm59121_unpack_port_cfg5(&chunk[k * 5u], &g_poe_state.port_cfg[idx]);
                    if (gcfg_hdr[1] == 7u) {
                        uint8_t d = (uint8_t)((disc_packed[idx >> 2u] >> ((idx & 3u) * 2u)) & 0x03u);
                        port_cfg_set_disc(&g_poe_state.port_cfg[idx], d);
                    }
                    g_poe_state.port_telem[idx].status =
                        (idx < g_poe_state.num_ports && g_poe_state.port_cfg[idx].enable)
                        ? PSE_STATUS_SEARCHING : PSE_STATUS_DISABLED;
                }
            }
            bool map_valid = true;
            for (p = 0u; p < BCM59121_MAX_PORTS; p++) {
                if (saved_map[p] >= BCM59121_MAX_PORTS) {
                    map_valid = false;
                    break;
                }
            }
            if (map_valid) {
                memcpy(g_poe_state.port_map, saved_map, DF_PORT_MAP_SIZE);
                rebuild_rev_map(&g_poe_state);
            }
        }
    }

    /* Load factory board 196-byte port-map @ 0x1F800 (OEM 0x1cc8 + 0x37e8 + 0x35b4) */
    hal_fmc_read_bytes(DF_FACTORY_MAP_ADDR, factory_hdr, sizeof(factory_hdr));
    if (factory_hdr[0] == 0xADu && factory_hdr[1] == 0xDEu) {
        g_poe_state.factory_map_en = 1u;
        if (factory_hdr[3] > 0u && factory_hdr[3] <= BCM59121_MAX_PORTS) {
            g_poe_state.num_ports = factory_hdr[3];
        }
        uint8_t fmap_pair[8];
        for (uint8_t p = 0u; p < g_poe_state.num_ports; p = (uint8_t)(p + 4u)) {
            hal_fmc_read_bytes(DF_FACTORY_MAP_ADDR + 4u + (uint32_t)p * 2u, fmap_pair, sizeof(fmap_pair));
            for (uint8_t k = 0u; k < 4u && (uint8_t)(p + k) < g_poe_state.num_ports; k++) {
                uint8_t phy = (uint8_t)(fmap_pair[k * 2u] & 0x7Fu);
                if (phy < BCM59121_MAX_PORTS) {
                    g_poe_state.port_map[p + k] = phy;
                }
            }
        }
        rebuild_rev_map(&g_poe_state);
    }
}

int main(void)
{
    uint8_t rx_buf[POE_FRAME_LEN];
    uint8_t tx_buf[POE_FRAME_LEN];
    uint8_t rx_pos = 0u;
    uint8_t poll_state = 0u;
    uint8_t poll_chip = 0u;
    uint8_t num_chips;
    uint8_t i;
    uint32_t last_rx_ms = 0u;
    uint32_t last_poll_ms;
    uint32_t last_led_ms;

    hal_clock_init_48mhz();
    hal_gpio_init();
    hal_tmr0_init_1khz();
    /* Host UART1 (P1.2/P1.3) armed as early as possible for guaranteed recovery */
    hal_uart1_init_19200();
    hal_fmc_check_config0();
    hal_spi0_led_init();
    hal_i2c0_init_400khz();
    hal_wdt_init_enable();
    hal_pse_reset();

    num_chips = bcm59121_probe_bus(g_chips);
    g_poe_state.hal = &g_hal_ops;
    poe_proto_init(&g_poe_state, (uint8_t)(num_chips ? num_chips * BCM59121_PORTS_PER_CHIP : POE_DEFAULT_PORTS));
    g_poe_state.num_chips = num_chips;
    g_poe_state.mode_flags = hal_read_feature_strap() ? 0x02u : 0x00u;
    for (i = 0u; i < num_chips; i++) {
        g_poe_state.chip_addrs[i] = g_chips[i].i2c_addr;
    }

    boot_load_dataflash();

    /* G2 FIX: Broadcast-load 16 KiB BCM59121 B0 RAM firmware over I2C (0x7F) */
    if (num_chips > 0u) {
        if (bcm59121_load_firmware(BCM59121_I2C_BROADCAST)) {
            for (i = 0u; i < num_chips; i++) {
                g_chips[i].fw_loaded = true;
            }
            g_poe_state.bcm_reload_cnt = 1u;
        }
    }

    last_poll_ms = hal_get_ticks_ms();
    last_led_ms = last_poll_ms;

    for (;;) {
        uint8_t b;
        uint32_t now = hal_get_ticks_ms();

        hal_wdt_kick();
        g_poe_state.global_disable = hal_is_global_disabled() ? 1u : 0u;

        while (hal_uart1_getc(&b)) {
            rx_buf[rx_pos++] = b;
            last_rx_ms = now;
            if (rx_pos >= POE_FRAME_LEN) {
                poe_proto_handle_frame(&g_poe_state, rx_buf, rx_pos, tx_buf);
                hal_uart1_write(tx_buf, sizeof(tx_buf));
                rx_pos = 0u;
                if (g_poe_state.ldrom_requested) {
                    hal_jump_ldrom();
                }
                if (g_poe_state.reset_requested) {
                    hal_sys_reset();
                }
            }
        }

        if (rx_pos > 0u && (uint32_t)(now - last_rx_ms) >= UART_FRAME_TIMEOUT_MS) {
            poe_proto_handle_frame(&g_poe_state, rx_buf, rx_pos, tx_buf);
            hal_uart1_write(tx_buf, sizeof(tx_buf));
            rx_pos = 0u;
        }

        if ((uint32_t)(now - last_poll_ms) >= 50u) {
            last_poll_ms = now;
            if (num_chips > 0u) {
                bcm59121_poll_step(g_chips, num_chips,
                                   g_poe_state.port_cfg,
                                   g_poe_state.port_telem,
                                   g_poe_state.shed_masks,
                                   &g_poe_state.chip_reset_mask,
                                   g_poe_state.global_limit_mode,
                                   g_poe_state.uvlo_off,
                                   g_poe_state.ovlo_off,
                                   g_poe_state.margin_dw,
                                   g_poe_state.ext_flags[0],
                                   g_poe_state.global_disable != 0u,
                                   &poll_state, &poll_chip,
                                   &g_poe_state.i2c_err_cnt,
                                   &g_poe_state.bcm_reload_cnt);
                if (poll_state == 0u) {
                    uint8_t idx;
                    bool any_fault = false;
                    uint32_t led_bits = 0u;
                    for (idx = 0u; idx < g_poe_state.num_ports; idx++) {
                        uint8_t phy = ((g_poe_state.port_map_en || g_poe_state.factory_map_en) &&
                                       g_poe_state.port_map[idx] < BCM59121_MAX_PORTS)
                                      ? g_poe_state.port_map[idx] : idx;
                        uint8_t st = g_poe_state.port_telem[phy].status;
                        if (st == PSE_STATUS_FAULT || st == PSE_STATUS_OTHER_FAULT) {
                            any_fault = true;
                        }
                        if (idx < 32u && (st == PSE_STATUS_DELIVERING || st == PSE_STATUS_FAULT)) {
                            led_bits |= (1u << idx);
                        }
                    }
                    poe_budget_enforce(&g_poe_state);
                    g_poe_state.fault_alert = any_fault ? 1u : 0u;
                    hal_set_fault_alert(any_fault);
                    hal_spi0_led_shift(led_bits, num_chips);
                }
            }
        }

        if ((uint32_t)(now - last_led_ms) >= 500u) {
            last_led_ms = now;
            hal_led_toggle();
        }
    }
}
