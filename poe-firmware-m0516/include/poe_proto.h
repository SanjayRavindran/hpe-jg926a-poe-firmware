#ifndef JG926A_POE_PROTO_H
#define JG926A_POE_PROTO_H

#include <stddef.h>
#include <stdint.h>
#include "bcm59121.h"

#define POE_FRAME_LEN              12u
static_assert(POE_FRAME_LEN == 12u, "12-byte UART frame required");
#define POE_ERR_SHORT_FRAME        0xFDu
#define POE_ERR_BAD_CHECKSUM       0xFEu

/* Firmware identity matching JG926A M0516LDE1 1.4.0 B3 ("v20.3") */
#define POE_FW_VER_MAJOR           20u   /* 0x14 -> 1.4 */
#define POE_FW_VER_MINOR           3u    /* B3 */
#define POE_MCU_TYPE_M05XX         0x01u /* Nuvoton M05xx LAN Microcontroller */
#define POE_DEFAULT_PORTS          24u   /* JG926A: 3 * BCM59121 */
#define POE_MAX_BANKS              16u
#define POE_DEFAULT_BUDGET_W       370u
#define POE_DEFAULT_GUARD_W        37u   /* 10% guard band -> 333 W reported */
#define POE_PORT_DEFAULT_WATTS_AF  15u
#define POE_PORT_DEFAULT_WATTS_AT  30u

/* 12-byte host UART command opcodes (verified from M0516LDE1 0x1490/0x2514/0x2798/0x2c60/0x2ec8/0x3484) */
#define POE_CMD_PORT_ENABLE        0x00u
#define POE_CMD_PORT_MAP_EN        0x02u
#define POE_CMD_PORT_RESET         0x03u
#define POE_CMD_PORT_CLEAR_FAULT   0x05u
#define POE_CMD_ALL_PORTS_EN       0x06u
#define POE_CMD_GLOBAL_LIMIT_MODE  0x07u
#define POE_CMD_PSE_RESET_REQ      0x09u
#define POE_CMD_GLOBAL_THRESH      0x0Au
#define POE_CMD_GLOBAL_ALLOC_MODE  0x0Bu
#define POE_CMD_PORT_FAULT_MASK    0x0Du
#define POE_CMD_FACTORY_MAP_SET    0x0Eu
#define POE_CMD_PORT_DETECT        0x10u /* rx[2]=port or 0x7F (all), rx[3]=detection_type */
#define POE_CMD_PORT_CLASS         0x11u /* 4-port packed: (port, enable) x4 */
#define POE_CMD_PORT_DISCONNECT    0x13u /* rx[2]=port or 0x7F (all), rx[3]=disconnect_type */
#define POE_CMD_PORT_LIMIT_TYPE    0x15u /* 4-port packed: (port, limit_type) x4 */
#define POE_CMD_PORT_LIMIT_VAL     0x16u /* rx[2]=port, rx[3]=budget in 0.2 W units */
#define POE_CMD_GLOBAL_MGMT        0x17u
#define POE_CMD_GLOBAL_BUDGET      0x18u /* rx[2]=bank, rx[3..4]=budget BE, rx[5..6]=guard BE */
#define POE_CMD_PORT_PRIORITY      0x1Au /* 4-port packed: (port, priority) x4 */
#define POE_CMD_SAVE_CONFIG        0x1Bu
#define POE_CMD_PORT_POE_MODE      0x1Cu /* 4-port packed: (port, mode: 0=PoE,1=Leg,2=pre-AT,3=PoE+) */

#define POE_CMD_GET_SYS_INFO       0x20u
#define POE_CMD_GET_PORT_STATUS    0x21u
#define POE_CMD_GET_PORT_EXT       0x22u
#define POE_CMD_GET_SYS_POWER      0x23u
#define POE_CMD_GET_PORT_CFG       0x25u
#define POE_CMD_GET_PORT_DETAIL    0x26u /* realtek-poe PORT_GET_EXT_CONFIG */
#define POE_CMD_GET_BANK_POWER     0x27u
#define POE_CMD_GET_PORT_SHORT_ST  0x28u /* 4-port packed query -> (port, status) x4 */
#define POE_CMD_GET_PORT_WATT_INT  0x29u
#define POE_CMD_GET_GROUP_STATUS   0x2Au
#define POE_CMD_GET_MCU_EXT_CFG    0x2Bu /* realtek-poe MCU_GET_EXT_CONFIG */
#define POE_CMD_GET_PORT_MAP       0x2Eu
#define POE_CMD_GET_PORT_TELEM     0x30u /* returns (V, I, temp_C, P) */

#define POE_PORT_ID_ALL            0x7Fu
typedef enum : uint8_t {
    POE_MODE_POE          = 0u,
    POE_MODE_LEGACY       = 1u,
    POE_MODE_PRE_POE_PLUS = 2u,
    POE_MODE_POE_PLUS     = 3u,
} poe_mode_t;
#define POE_PORT_DEFAULT_02W_AF    77u   /* 77 * 0.2 W = 15.4 W */
#define POE_PORT_DEFAULT_02W_AT    150u  /* 150 * 0.2 W = 30.0 W */

#define POE_CMD_EXT_CHIP_LIST      0x40u
#define POE_CMD_EXT_LED_CFG_SET    0x41u
#define POE_CMD_EXT_LED_CFG_GET    0x42u
#define POE_CMD_EXT_ALERT_SET      0x43u
#define POE_CMD_EXT_ALERT_GET      0x44u
#define POE_CMD_EXT_FLAGS_SET      0x47u

#define POE_CMD_EXT_CHIP_RST_MASK  0x50u
#define POE_CMD_EXT_READ_PHY2LOG   0x51u
#define POE_CMD_EXT_READ_LOG2PHY   0x52u
#define POE_CMD_EXT_SET_MARGIN     0x53u
#define POE_CMD_EXT_READ_PORT_RAW  0x54u
#define POE_CMD_EXT_READ_PDID      0x55u

/* Safe 2-way diagnostic opcodes (strictly outside realtek-poe's 0x00..0x5F) */
#define POE_CMD_DIAG_MEM_READ      0x60u /* rx[2..5]=BE32 addr -> tx[2]=status, tx[3..10]=8 B */
#define POE_CMD_DIAG_CRC_INFO      0x61u /* tx[3..4]=calc CRC, tx[5..6]=stored, tx[7]=match, tx[8..9]='C','R' */
#define POE_CMD_DIAG_BCM_SLICE     0x62u /* rx[2]=chip, rx[3]=off -> tx[4..10]=7 B raw slice */
#define POE_CMD_DIAG_HEALTH        0x63u /* tx[3..6]=uptime_ms, tx[7]=i2c_err, tx[8]=reloads, tx[9]=pins */

#define POE_CMD_EXT_SYS_CTL        0xE0u
#define POE_EXT_SUB_CLEAR_IMAGE    0xC0u
#define POE_EXT_SUB_CLEAR_CFG      0xE0u
#define POE_EXT_SUB_FACTORY_RESET  0xF0u

/* Optional platform hooks for 2-way diagnostics & persistence */
typedef struct {
    bool     (*mem_read8)(uint32_t addr, uint8_t out[8]);
    uint16_t (*aprom_crc_calc)(uint16_t *stored_out);
    uint32_t (*read_pdid)(void);
    uint32_t (*get_uptime_ms)(void);
    bool     (*bcm_slice_read)(uint8_t chip_idx, uint8_t offset, uint8_t out[7]);
    void     (*save_config)(void);
    void     (*clear_config)(void);
    void     (*factory_reset)(void);
} poe_hal_ops_t;

typedef struct {
    const poe_hal_ops_t *hal;
    uint8_t num_ports;
    uint8_t num_chips;
    uint8_t port_map_en;
    uint8_t factory_map_en;
    uint8_t config_dirty;
    uint8_t reset_occurred;
    uint8_t mode_flags;      /* DAT_20000053 (bit 1 from P2.6) */
    uint8_t global_disable;  /* !P2.0 */
    uint8_t fault_alert;     /* P2.1 active when 1 */
    uint8_t global_limit_mode; /* DAT_200003b4 */
    uint8_t alloc_flags;     /* DAT_200003b6 */
    uint8_t fault_mask;      /* DAT_200003b1 */
    uint8_t margin_dw;       /* DAT_2000008e */
    uint8_t mgmt_mode;       /* DAT_200003af */
    uint8_t active_bank;     /* DAT_20000093 */
    uint8_t uvlo_off;        /* 0x26[0x43] UVLO offset (default 0xAA -> ~45.1 V) */
    uint8_t ovlo_off;        /* 0x26[0x44] OVLO offset (default 0x01 -> ~58.5 V) */
    uint8_t global_thresh[5];/* 0x0A: DAT_200003b5..0x200003b9 */
    uint8_t led_cfg[6];      /* 0x20000362..0x20000367 */
    uint8_t alert_cfg[3];    /* 0x20000368..0x2000036a */
    uint8_t ext_flags[3];    /* 0x200003ba..0x200003bc */
    uint8_t ldrom_requested;
    uint8_t save_requested;
    uint8_t reset_requested;
    uint8_t clear_cfg_requested;
    uint8_t factory_rst_requested;
    uint8_t i2c_err_cnt;
    uint8_t bcm_reload_cnt;
    uint8_t shed_recover_ticks;
    uint8_t chip_addrs[BCM59121_MAX_CHIPS];
    uint16_t chip_reset_mask;
    uint16_t budget_dw[POE_MAX_BANKS]; /* 0x20000370 (0.1 W units, matching OEM 0x23/0x27) */
    uint16_t guard_dw[POE_MAX_BANKS];  /* 0x20000390 (0.1 W units) */
    uint16_t consumption_dw;           /* total active power in 0.1 W */
    uint16_t shed_masks[BCM59121_MAX_PORTS];
    uint8_t port_map[BCM59121_MAX_PORTS];    /* logical -> physical */
    uint8_t rev_map[BCM59121_MAX_PORTS];     /* physical -> logical */
    bcm59121_port_cfg_t port_cfg[BCM59121_MAX_PORTS];
    bcm59121_port_telem_t port_telem[BCM59121_MAX_PORTS];
    uint8_t shed_active[BCM59121_MAX_PORTS];
} poe_state_t;

[[nodiscard]] uint8_t poe_frame_checksum(const uint8_t frame[POE_FRAME_LEN - 1u]);
void poe_proto_init(poe_state_t *st, uint8_t num_ports);
void poe_proto_handle_frame(poe_state_t *st, const uint8_t *rx, size_t rx_len, uint8_t tx[POE_FRAME_LEN]);
[[nodiscard]] uint16_t poe_reported_budget_dw(const poe_state_t *st);
void poe_budget_enforce(poe_state_t *st);

#endif /* JG926A_POE_PROTO_H */
