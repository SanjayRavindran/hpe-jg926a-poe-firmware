#ifndef JG926A_HAL_M0516_H
#define JG926A_HAL_M0516_H

#include <stddef.h>
#include <stdint.h>

void hal_clock_init_48mhz(void);
void hal_gpio_init(void);
[[nodiscard]] bool hal_is_global_disabled(void);
void hal_set_fault_alert(bool fault_active);
[[nodiscard]] bool hal_read_feature_strap(void);
[[nodiscard]] bool hal_is_master_mode(void);

void hal_tmr0_init_1khz(void);
[[nodiscard]] uint32_t hal_get_ticks_ms(void);
void hal_delay_ms(uint32_t ms);

void hal_pse_reset(void);
void hal_led_toggle(void);

void hal_uart1_init_19200(void);
[[nodiscard]] bool hal_uart1_getc(uint8_t *out);
void hal_uart1_write(const uint8_t *buf, size_t len);

void hal_spi0_led_init(void);
void hal_spi0_led_shift(uint32_t bits, uint8_t num_chips);

void hal_i2c0_init_400khz(void);
[[nodiscard]] bool hal_i2c0_probe(uint8_t addr7);
[[nodiscard]] bool hal_i2c0_write_read(uint8_t addr7, const uint8_t *tx, size_t tx_len,
                                       uint8_t *rx, size_t rx_len);

[[nodiscard]] uint32_t hal_read_pdid(void);

[[nodiscard]] bool hal_fmc_read_word(uint32_t addr, uint32_t *out);
[[nodiscard]] bool hal_fmc_erase_page(uint32_t addr);
[[nodiscard]] bool hal_fmc_write_word(uint32_t addr, uint32_t val);
void hal_fmc_check_config0(void);
void hal_fmc_read_bytes(uint32_t addr, uint8_t *out, size_t len);
void hal_fmc_write_bytes(uint32_t addr, const uint8_t *in, size_t len);

void hal_wdt_init_enable(void);
void hal_wdt_kick(void);
[[noreturn]] void hal_jump_ldrom(void);
[[noreturn]] void hal_sys_reset(void);

#endif /* JG926A_HAL_M0516_H */
