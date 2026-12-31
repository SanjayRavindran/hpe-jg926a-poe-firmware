#include "ldrom_proto.h"

static void fill_status_af(uint8_t tx[LDROM_FRAME_LEN])
{
    /* Exact LDROM v17.1 status frame: af 00 e1 21 01 e1 21 11 01 00 01 c7 */
    tx[0]  = 0xAFu;
    tx[1]  = 0x00u;
    tx[2]  = 0xE1u;
    tx[3]  = 0x21u;
    tx[4]  = 0x01u;
    tx[5]  = 0xE1u;
    tx[6]  = 0x21u;
    tx[7]  = 0x11u;
    tx[8]  = 0x01u;
    tx[9]  = 0x00u;
    tx[10] = 0x01u;
    tx[11] = ldrom_frame_csum(tx);
}

static void fill_simple12(uint8_t tx[LDROM_FRAME_LEN], uint8_t op)
{
    for (size_t i = 0u; i < LDROM_FRAME_LEN; i++) {
        tx[i] = 0u;
    }
    tx[0]  = op;
    tx[11] = op;
}

uint16_t ldrom_crc16_buypass_step(uint16_t crc, const uint8_t *data, size_t len)
{
    for (size_t i = 0u; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (uint8_t b = 0u; b < 8u; b++) {
            if ((crc & 0x8000u) != 0u) {
                crc = (uint16_t)((crc << 1) ^ 0x8005u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

uint8_t ldrom_frame_csum(const uint8_t frame[LDROM_FRAME_LEN])
{
    uint8_t sum = 0u;
    for (size_t i = 0u; i < LDROM_FRAME_LEN - 1u; i++) {
        sum = (uint8_t)(sum + frame[i]);
    }
    return sum;
}

bool ldrom_verify_aprom(const ldrom_hal_t *hal)
{
    uint16_t crc = 0u;
    uint32_t word = 0u;
    uint8_t  b[4];

    if (hal == nullptr || hal->fmc_read_word == nullptr) {
        return false;
    }
    /* Read 40,960 B = 10,240 words; compute CRC-16/BUYPASS over bytes 0..40,957 */
    for (uint32_t addr = 0u; addr < LDROM_APROM_SIZE; addr += 4u) {
        if (!hal->fmc_read_word(addr, &word)) {
            return false;
        }
        b[0] = (uint8_t)(word & 0xFFu);
        b[1] = (uint8_t)((word >> 8) & 0xFFu);
        b[2] = (uint8_t)((word >> 16) & 0xFFu);
        b[3] = (uint8_t)((word >> 24) & 0xFFu);

        if (addr == LDROM_APROM_SIZE - 4u) {
            crc = ldrom_crc16_buypass_step(crc, b, 2u);
            uint16_t stored = (uint16_t)(((uint16_t)b[2] << 8) | b[3]);
            return (crc == stored);
        }
        crc = ldrom_crc16_buypass_step(crc, b, 4u);
    }
    return false;
}

bool ldrom_check_config0(const ldrom_hal_t *hal)
{
    uint32_t cfg0 = 0xFFFFFFFFu;
    uint32_t cfg1 = 0xFFFFFFFFu;

    if (hal == nullptr || hal->fmc_read_word == nullptr ||
        hal->fmc_write_word == nullptr || hal->fmc_erase_page == nullptr) {
        return false;
    }
    if (!hal->fmc_read_word(LDROM_CONFIG0_ADDR, &cfg0)) {
        return false;
    }
    if ((cfg0 & LDROM_CONFIG0_CBS) != 0u) {
        /* Preserve CONFIG1 when erasing the shared 512 B config page */
        (void)hal->fmc_read_word(LDROM_CONFIG1_ADDR, &cfg1);
        cfg0 &= ~LDROM_CONFIG0_CBS;
        if (hal->fmc_cfg_enable != nullptr) {
            hal->fmc_cfg_enable(true);
        }
        bool ok = hal->fmc_erase_page(LDROM_CONFIG0_ADDR) &&
                  hal->fmc_write_word(LDROM_CONFIG0_ADDR, cfg0) &&
                  hal->fmc_write_word(LDROM_CONFIG1_ADDR, cfg1);
        if (hal->fmc_cfg_enable != nullptr) {
            hal->fmc_cfg_enable(false);
        }
        return ok;
    }
    return true;
}

void ldrom_erase_all_aprom(const ldrom_hal_t *hal)
{
    if (hal == nullptr || hal->fmc_erase_page == nullptr) {
        return;
    }
    for (uint32_t page = 0u; page < LDROM_APROM_PAGES; page++) {
        (void)hal->fmc_erase_page(page * LDROM_PAGE_SIZE);
    }
}

bool ldrom_boot_or_enter_iap(const ldrom_hal_t *hal)
{
    uint32_t flag = LDROM_IAP_MAGIC;

    (void)ldrom_check_config0(hal);
    if (hal != nullptr && hal->fmc_read_word != nullptr &&
        hal->fmc_read_word(LDROM_IAP_FLAG_ADDR, &flag) &&
        flag != LDROM_IAP_MAGIC &&
        ldrom_verify_aprom(hal)) {
        if (hal->reboot_aprom != nullptr) {
            hal->reboot_aprom();
        }
        return true;
    }

    ldrom_erase_all_aprom(hal);
    if (hal != nullptr && hal->fmc_erase_page != nullptr) {
        (void)hal->fmc_erase_page(LDROM_IAP_FLAG_ADDR);
    }
    return false;
}

void ldrom_dispatch_packet(ldrom_ctx_t *ctx,
                           const uint8_t *rx, size_t rx_len,
                           uint8_t tx12[LDROM_FRAME_LEN])
{
    if (ctx == nullptr || rx == nullptr || tx12 == nullptr) {
        return;
    }

    /* Variable-length IAP commands (no trailing checksum): E0 80 <hi> <lo> <data...>, E0 40 */
    if (rx_len >= 2u && rx[0] == 0xE0u && (rx[1] == 0x80u || rx[1] == 0x40u)) {
        if (rx[1] == 0x80u) {
            if (rx_len < 5u || rx_len > (4u + LDROM_MAX_WRITE_LEN)) {
                fill_simple12(tx12, 0xFEu);
                return;
            }
            uint32_t off = ((uint32_t)rx[2] << 8) | rx[3];
            size_t data_len = rx_len - 4u;
            if ((off & 3u) != 0u || off > LDROM_APROM_SIZE ||
                data_len > (LDROM_APROM_SIZE - off) ||
                (((data_len & 3u) != 0u) && ((off + data_len) != LDROM_APROM_SIZE))) {
                fill_simple12(tx12, 0xFEu);
                return;
            }
            ctx->write_addr = off;
            ctx->write_len  = (uint8_t)data_len;
            for (size_t i = 0u; i < data_len; i++) {
                ctx->write_data[i] = rx[4u + i];
            }
            ctx->write_pending = 1u;
            fill_status_af(tx12);
            return;
        }
        /* rx[1] == 0x40u: accept both 2-byte (poe_tool) and 12-byte (Comware) commit frames */
        if (rx_len != 2u && rx_len != LDROM_FRAME_LEN) {
            fill_simple12(tx12, 0xFEu);
            return;
        }
        ctx->commit_pending = 1u;
        fill_status_af(tx12);
        return;
    }

    /* Fixed 12-byte checksummed frames */
    if (rx_len < LDROM_FRAME_LEN || ldrom_frame_csum(rx) != rx[LDROM_FRAME_LEN - 1u]) {
        fill_simple12(tx12, 0xFEu);
        return;
    }
    if (rx[0] == 0x09u) {
        ctx->exit_pending = 1u;
        fill_simple12(tx12, 0x09u);
        return;
    }
    if (rx[0] == 0xE0u && rx[1] == 0xC0u) {
        ctx->erase_pending = 1u;
    }
    fill_status_af(tx12);
}

void ldrom_exec_deferred(ldrom_ctx_t *ctx)
{
    if (ctx == nullptr || ctx->hal == nullptr) {
        return;
    }
    if (ctx->write_pending != 0u) {
        ctx->write_pending = 0u;
        for (uint32_t i = 0u; i < ctx->write_len; i += 4u) {
            uint32_t w = 0xFFFFFFFFu;
            for (uint32_t b = 0u; b < 4u && (i + b) < ctx->write_len; b++) {
                uint32_t shift = b * 8u;
                w = (w & ~(0xFFu << shift)) | ((uint32_t)ctx->write_data[i + b] << shift);
            }
            if (ctx->hal->fmc_write_word != nullptr) {
                (void)ctx->hal->fmc_write_word(ctx->write_addr + i, w);
            }
        }
    }
    if (ctx->erase_pending != 0u) {
        ctx->erase_pending = 0u;
        ldrom_erase_all_aprom(ctx->hal);
        if (ctx->hal->fmc_erase_page != nullptr) {
            (void)ctx->hal->fmc_erase_page(LDROM_IAP_FLAG_ADDR);
        }
    }
    if (ctx->commit_pending != 0u) {
        ctx->commit_pending = 0u;
        if (ctx->hal->fmc_erase_page != nullptr) {
            (void)ctx->hal->fmc_erase_page(LDROM_IAP_FLAG_ADDR);
        }
        if (ldrom_verify_aprom(ctx->hal) && ctx->hal->reboot_aprom != nullptr) {
            ctx->hal->reboot_aprom();
        }
    }
    if (ctx->exit_pending != 0u) {
        ctx->exit_pending = 0u;
        if (ldrom_verify_aprom(ctx->hal)) {
            if (ctx->hal->reboot_aprom != nullptr) {
                ctx->hal->reboot_aprom();
            }
        } else if (ctx->hal->reboot_ldrom != nullptr) {
            /* Match OEM LDROM v17.1 0xf1a..0xf1e: reset into LDROM (BS=1), NEVER erased APROM */
            ctx->hal->reboot_ldrom();
        }
    }
}
