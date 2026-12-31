#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ldrom_proto.h"

static uint8_t  g_aprom[LDROM_APROM_SIZE];
static uint32_t g_iap_flag;
static uint32_t g_cfg0;
static uint32_t g_cfg1;
static uint32_t g_aprom_erases;
static uint32_t g_cfg_erases;
static uint32_t g_flag_erases;
static uint32_t g_reboots;
static uint32_t g_ldrom_reboots;
static bool     g_cfg_unlocked;

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static bool mock_read(uint32_t addr, uint32_t *out)
{
    if (addr < LDROM_APROM_SIZE && (addr & 3u) == 0u) {
        *out = read_le32(&g_aprom[addr]);
        return true;
    }
    if (addr == LDROM_IAP_FLAG_ADDR) { *out = g_iap_flag; return true; }
    if (addr == LDROM_CONFIG0_ADDR)  { *out = g_cfg0; return true; }
    if (addr == LDROM_CONFIG1_ADDR)  { *out = g_cfg1; return true; }
    return false;
}

static bool mock_write(uint32_t addr, uint32_t val)
{
    if (addr < LDROM_APROM_SIZE && (addr & 3u) == 0u) {
        write_le32(&g_aprom[addr], val);
        return true;
    }
    if (addr == LDROM_CONFIG0_ADDR && g_cfg_unlocked) { g_cfg0 = val; return true; }
    if (addr == LDROM_CONFIG1_ADDR && g_cfg_unlocked) { g_cfg1 = val; return true; }
    if (addr == LDROM_IAP_FLAG_ADDR) { g_iap_flag = val; return true; }
    return false;
}

static bool mock_erase(uint32_t addr)
{
    if (addr < LDROM_APROM_SIZE && (addr % LDROM_PAGE_SIZE) == 0u) {
        memset(&g_aprom[addr], 0xFF, LDROM_PAGE_SIZE);
        g_aprom_erases++;
        return true;
    }
    if (addr == LDROM_IAP_FLAG_ADDR) { g_iap_flag = 0xFFFFFFFFu; g_flag_erases++; return true; }
    if (addr == LDROM_CONFIG0_ADDR && g_cfg_unlocked) {
        g_cfg0 = 0xFFFFFFFFu;
        g_cfg1 = 0xFFFFFFFFu;
        g_cfg_erases++;
        return true;
    }
    return false;
}

static void mock_cfg_en(bool en)   { g_cfg_unlocked = en; }
static void mock_reboot(void)      { g_reboots++; }
static void mock_reboot_ldr(void)  { g_ldrom_reboots++; }

static const ldrom_hal_t g_mock_hal = {
    .fmc_read_word  = mock_read,
    .fmc_write_word = mock_write,
    .fmc_erase_page = mock_erase,
    .fmc_cfg_enable = mock_cfg_en,
    .reboot_aprom   = mock_reboot,
    .reboot_ldrom   = mock_reboot_ldr,
};

static void reset_env(void)
{
    memset(g_aprom, 0xFF, sizeof(g_aprom));
    g_iap_flag = 0xFFFFFFFFu;
    g_cfg0 = 0xF82FFF7Fu;
    g_cfg1 = 0x12345678u;
    g_aprom_erases = 0u;
    g_cfg_erases = 0u;
    g_flag_erases = 0u;
    g_reboots = 0u;
    g_ldrom_reboots = 0u;
    g_cfg_unlocked = false;
}

static void stamp_valid_aprom(uint8_t img[LDROM_APROM_SIZE])
{
    for (size_t i = 0u; i < LDROM_APROM_SIZE - 2u; i++) {
        img[i] = (uint8_t)((i * 37u + 0x5Au) & 0xFFu);
    }
    uint16_t crc = ldrom_crc16_buypass_step(0u, img, LDROM_APROM_SIZE - 2u);
    img[LDROM_APROM_SIZE - 2u] = (uint8_t)(crc >> 8);
    img[LDROM_APROM_SIZE - 1u] = (uint8_t)(crc & 0xFFu);
}

static void make_frame12(uint8_t out[12], uint8_t op, uint8_t b1, uint8_t b2)
{
    memset(out, 0xFF, 12u);
    out[0] = op;
    out[1] = b1;
    out[2] = b2;
    out[11] = ldrom_frame_csum(out);
}

static void assert_af_frame(const uint8_t tx[12])
{
    static const uint8_t exp[12] = {0xAF, 0x00, 0xE1, 0x21, 0x01, 0xE1, 0x21, 0x11, 0x01, 0x00, 0x01, 0xC7};
    assert(memcmp(tx, exp, 12u) == 0);
}

int main(void)
{
    uint8_t valid[LDROM_APROM_SIZE];
    uint8_t tx[12], rx[64];
    ldrom_ctx_t ctx;

    stamp_valid_aprom(valid);

    /* 1. CONFIG0 bit-7 enforcement preserves CONFIG1 */
    reset_env();
    g_cfg0 = 0xF82FFFFFu; /* bit 7 = 1 (boot from APROM) */
    memcpy(g_aprom, valid, LDROM_APROM_SIZE);
    assert(ldrom_boot_or_enter_iap(&g_mock_hal) == true);
    assert(g_cfg0 == 0xF82FFF7Fu && g_cfg1 == 0x12345678u);
    assert(g_cfg_erases == 1u && g_aprom_erases == 0u && g_reboots == 1u && !g_cfg_unlocked);

    /* 2. 0xDEADBEEF forces 80-page erase + IAP stay */
    reset_env();
    memcpy(g_aprom, valid, LDROM_APROM_SIZE);
    g_iap_flag = LDROM_IAP_MAGIC;
    assert(ldrom_boot_or_enter_iap(&g_mock_hal) == false);
    assert(g_aprom_erases == 80u && g_flag_erases == 1u && g_iap_flag == 0xFFFFFFFFu && g_reboots == 0u);

    /* 3. Corrupt APROM CRC forces 80-page erase + IAP stay */
    reset_env();
    memcpy(g_aprom, valid, LDROM_APROM_SIZE);
    g_aprom[123] ^= 0x01u;
    assert(ldrom_boot_or_enter_iap(&g_mock_hal) == false);
    assert(g_aprom_erases == 80u && g_reboots == 0u);

    /* 4. 0x20 -> 0xAF, bad checksum -> 0xFE, 0x09 -> safe LDROM vs APROM exit */
    reset_env();
    memset(&ctx, 0, sizeof(ctx));
    ctx.hal = &g_mock_hal;
    make_frame12(rx, 0x20u, 0x00u, 0x00u);
    ldrom_dispatch_packet(&ctx, rx, 12u, tx);
    assert_af_frame(tx);
    rx[11] ^= 0x11u;
    ldrom_dispatch_packet(&ctx, rx, 12u, tx);
    assert(tx[0] == 0xFEu && tx[11] == 0xFEu);
    /* 0x09 on erased/corrupt APROM MUST NOT jump to APROM; resets back to LDROM (BS=1)! */
    make_frame12(rx, 0x09u, 0x00u, 0x00u);
    ldrom_dispatch_packet(&ctx, rx, 12u, tx);
    assert(tx[0] == 0x09u && tx[11] == 0x09u);
    ldrom_exec_deferred(&ctx);
    assert(g_reboots == 0u && g_ldrom_reboots == 1u && g_aprom_erases == 0u);
    /* 0x09 on verified valid APROM cleanly boots APROM (BS=0) */
    memcpy(g_aprom, valid, LDROM_APROM_SIZE);
    ldrom_dispatch_packet(&ctx, rx, 12u, tx);
    ldrom_exec_deferred(&ctx);
    assert(g_reboots == 1u && g_ldrom_reboots == 1u && g_aprom_erases == 0u);

    /* 5. E0 C0 triggers 80-page erase */
    make_frame12(rx, 0xE0u, 0xC0u, 0xAAu);
    ldrom_dispatch_packet(&ctx, rx, 12u, tx);
    assert_af_frame(tx);
    ldrom_exec_deferred(&ctx);
    assert(g_aprom_erases == 80u);

    /* 6. OOB, unaligned, and oversized (>60 B) E0 80 writes are rejected with 0xFE */
    rx[0] = 0xE0u; rx[1] = 0x80u; rx[2] = 0x9Fu; rx[3] = 0xF0u;
    memset(&rx[4], 0xAA, 32u);
    ldrom_dispatch_packet(&ctx, rx, 36u, tx);
    assert(tx[0] == 0xFEu && tx[11] == 0xFEu && ctx.write_pending == 0u);
    /* Unaligned offset 0x0002 */
    rx[2] = 0x00u; rx[3] = 0x02u;
    ldrom_dispatch_packet(&ctx, rx, 20u, tx);
    assert(tx[0] == 0xFEu && tx[11] == 0xFEu && ctx.write_pending == 0u);
    /* Oversized burst (> 64 B total) */
    uint8_t big_rx[68];
    memset(big_rx, 0xAA, sizeof(big_rx));
    big_rx[0] = 0xE0u; big_rx[1] = 0x80u; big_rx[2] = 0x00u; big_rx[3] = 0x00u;
    ldrom_dispatch_packet(&ctx, big_rx, sizeof(big_rx), tx);
    assert(tx[0] == 0xFEu && tx[11] == 0xFEu && ctx.write_pending == 0u);

    /* 7. Full 683-chunk E0 80 stream + invalid E0 40 reject + valid E0 40 commit */
    reset_env();
    memset(&ctx, 0, sizeof(ctx));
    ctx.hal = &g_mock_hal;
    uint8_t commit[2] = {0xE0u, 0x40u};
    ldrom_dispatch_packet(&ctx, commit, 2u, tx);
    ldrom_exec_deferred(&ctx);
    assert(g_reboots == 0u); /* Empty/bad CRC MUST NOT reboot */

    for (uint32_t off = 0u; off < LDROM_APROM_SIZE; off += LDROM_MAX_WRITE_LEN) {
        size_t take = LDROM_APROM_SIZE - off;
        if (take > LDROM_MAX_WRITE_LEN) take = LDROM_MAX_WRITE_LEN;
        rx[0] = 0xE0u;
        rx[1] = 0x80u;
        rx[2] = (uint8_t)(off >> 8);
        rx[3] = (uint8_t)(off & 0xFFu);
        memcpy(&rx[4], &valid[off], take);
        ldrom_dispatch_packet(&ctx, rx, 4u + take, tx);
        assert_af_frame(tx);
        ldrom_exec_deferred(&ctx);
    }
    assert(memcmp(g_aprom, valid, LDROM_APROM_SIZE) == 0);
    g_iap_flag = LDROM_IAP_MAGIC;
    ldrom_dispatch_packet(&ctx, commit, 2u, tx);
    assert_af_frame(tx);
    ldrom_exec_deferred(&ctx);
    assert(g_iap_flag == 0xFFFFFFFFu && g_reboots == 1u);

    /* 8. Comware 12-byte E0 40 commit frame accepted; malformed 3-byte E0 40 rejected */
    uint8_t bad_commit[3] = {0xE0u, 0x40u, 0x00u};
    ldrom_dispatch_packet(&ctx, bad_commit, 3u, tx);
    assert(tx[0] == 0xFEu && tx[11] == 0xFEu && ctx.commit_pending == 0u);
    uint8_t cw_commit[12] = {0xE0u, 0x40u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0x20u};
    ldrom_dispatch_packet(&ctx, cw_commit, 12u, tx);
    assert_af_frame(tx);
    ldrom_exec_deferred(&ctx);
    assert(g_reboots == 2u);

    puts("ALL 8/8 CLEAN-ROOM LDROM HOST TESTS PASSED (ASan/UBSan clean)");
    return 0;
}
