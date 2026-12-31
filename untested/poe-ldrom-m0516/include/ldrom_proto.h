#ifndef LDROM_PROTO_H
#define LDROM_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Clean-room M0516LDE LDROM v17.1-compatible constants (SPDX: GPL-3.0-or-later) */
constexpr uint32_t LDROM_APROM_SIZE    = 40960u;      /* 80 x 512 B = 0xA000 */
constexpr uint32_t LDROM_APROM_PAGES   = 80u;
constexpr uint32_t LDROM_PAGE_SIZE     = 512u;
constexpr uint32_t LDROM_IAP_FLAG_ADDR = 0x0001FC00u;
constexpr uint32_t LDROM_IAP_MAGIC     = 0xDEADBEEFu;
constexpr uint32_t LDROM_CONFIG0_ADDR  = 0x00300000u;
constexpr uint32_t LDROM_CONFIG1_ADDR  = 0x00300004u;
constexpr uint32_t LDROM_CONFIG0_CBS   = (1u << 7);   /* 0 = boot LDROM w/ IAP, 1 = APROM */
constexpr size_t   LDROM_RX_BUF_SIZE   = 64u;
constexpr size_t   LDROM_FRAME_LEN     = 12u;
constexpr size_t   LDROM_MAX_WRITE_LEN = 60u;

typedef struct {
    bool (*fmc_read_word)(uint32_t addr, uint32_t *out);
    bool (*fmc_write_word)(uint32_t addr, uint32_t val);
    bool (*fmc_erase_page)(uint32_t addr);
    void (*fmc_cfg_enable)(bool enable);
    void (*reboot_aprom)(void);
    void (*reboot_ldrom)(void);
} ldrom_hal_t;

typedef struct {
    const ldrom_hal_t *hal;
    uint8_t  write_pending;
    uint8_t  erase_pending;
    uint8_t  commit_pending;
    uint8_t  exit_pending;
    uint32_t write_addr;
    uint8_t  write_len;
    uint8_t  write_data[LDROM_MAX_WRITE_LEN];
} ldrom_ctx_t;

[[nodiscard]] uint16_t ldrom_crc16_buypass_step(uint16_t crc, const uint8_t *data, size_t len);
[[nodiscard]] bool     ldrom_verify_aprom(const ldrom_hal_t *hal);
[[nodiscard]] uint8_t  ldrom_frame_csum(const uint8_t frame[LDROM_FRAME_LEN]);
bool                   ldrom_check_config0(const ldrom_hal_t *hal);
bool                   ldrom_boot_or_enter_iap(const ldrom_hal_t *hal);
void                   ldrom_erase_all_aprom(const ldrom_hal_t *hal);
void                   ldrom_dispatch_packet(ldrom_ctx_t *ctx,
                                             const uint8_t *rx, size_t rx_len,
                                             uint8_t tx12[LDROM_FRAME_LEN]);
void                   ldrom_exec_deferred(ldrom_ctx_t *ctx);

#endif /* LDROM_PROTO_H */
