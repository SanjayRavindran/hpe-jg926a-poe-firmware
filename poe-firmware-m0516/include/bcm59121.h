#ifndef JG926A_BCM59121_H
#define JG926A_BCM59121_H

#include <stddef.h>
#include <stdint.h>

/* Broadcom BCM59121 B0 8-port PSE controller constants */
#define BCM59121_DEVICE_ID          0xE121u /* 57633 decimal */
#define BCM59121_PORTS_PER_CHIP     8u
#define BCM59121_MAX_CHIPS          12u
#define BCM59121_MAX_PORTS          (BCM59121_MAX_CHIPS * BCM59121_PORTS_PER_CHIP) /* 96 */
#define BCM59121_I2C_ADDR_MIN       0x20u
#define BCM59121_I2C_ADDR_MAX       0x3Eu
#define BCM59121_I2C_ADDR_STEP      0x02u
#define BCM59121_I2C_BROADCAST      0x7Fu

/* RAM firmware bootloader protocol (verified from M0516LDE1 0x2448 / 0x1908) */
#define BCM59121_BOOT_CMD           0x70u
#define BCM59121_BOOT_SUB_WRITE     0x80u
#define BCM59121_BOOT_SUB_EXEC      0x40u
#define BCM59121_FW_PAYLOAD_LEN     0x3E00u /* 15,872 B verbatim from 0x4B68..0x8967 */
#define BCM59121_FW_RAM_LEN         0x4000u /* 16 KiB total */
#define BCM59121_FW_CHUNK_SIZE      0x40u   /* 64 B per chunk */
#define BCM59121_FW_NUM_CHUNKS      (BCM59121_FW_RAM_LEN / BCM59121_FW_CHUNK_SIZE) /* 256 */
#define BCM59121_FW_CRC_HI          0x40u   /* CRC-16/BUYPASS BE over 0x0000..0x3FFD */
#define BCM59121_FW_CRC_LO          0x2Cu

/* Verified runtime I2C packet sizes (proven from BOTH M0516LDE1 0x1fd4/0x1d58 & BCM59121 0x43ea) */
#define BCM59121_CMD_CONFIG_PUSH    0x26u
#define BCM59121_CFG_TOTAL_LEN      0x47u   /* 71 bytes */
#define BCM59121_REG_TRIG_TELEM     0x8Bu
#define BCM59121_PKT_TELEMETRY      0x69u
#define BCM59121_STATUS_BYTES       0x20u   /* 8 ports * 4 bytes */
#define BCM59121_TELEM_BYTES        0x60u   /* 8 ports * 12 bytes */
#define BCM59121_EVENT_BYTES        0x08u   /* 8 ports * 1 event byte */
#define BCM59121_PKT_TOTAL_LEN      0x8Bu   /* 139 bytes total: 1 + 32 + 1 + 96 + 1 + 8 */
#define BCM59121_RESET_MAGIC        0xB3u   /* byte 0x42 of 0x26 triggers BCM hardware reset */

/* IEEE 802.3af/at port status codes (matching realtek-poe) */
typedef enum : uint8_t {
    PSE_STATUS_DISABLED    = 0u,
    PSE_STATUS_SEARCHING   = 1u,
    PSE_STATUS_DELIVERING  = 2u,
    PSE_STATUS_FAULT       = 3u,
    PSE_STATUS_TEST        = 4u,
    PSE_STATUS_OTHER_FAULT = 5u,
    PSE_STATUS_REQUESTING  = 6u,
} pse_status_t;

/* Verified OEM tables (0x8970 uint8_t[8] & 0x8978 uint16_t[4] in 0.1 W) */
extern const uint8_t  bcm59121_class_limit_dw[8];
extern const uint16_t bcm59121_mode_limit_dw[4];
/* Embedded BCM59121 B0 payload (15,872 B; provided by bcm59121_fw.S on target) */
extern const uint8_t  bcm59121_fw_payload[BCM59121_FW_PAYLOAD_LEN];

typedef struct {
    uint8_t status;         /* PSE_STATUS_* */
    uint8_t detected_class; /* IEEE class 0..4 */
    uint8_t fault_code;
    uint8_t raw_flags;
    uint16_t voltage_dv;    /* raw telemetry +0 (BE u16) */
    uint16_t current_ma;    /* raw telemetry +2 (BE u16) */
    uint16_t raw_temp;      /* raw telemetry +4 (BE u16) */
    uint16_t power_dw;      /* raw telemetry +6 (BE u16, 0.1 W) */
    uint8_t ext_bytes[4];   /* raw telemetry +8..+11 */
} bcm59121_port_telem_t;

typedef struct {
    uint8_t i2c_addr;       /* 7-bit address 0x20..0x3E */
    uint8_t base_port;      /* logical offset = chip_idx * 8 */
    bool present;
    bool fw_loaded;
    uint8_t reset_cause;    /* byte 0x21 of 0x69 packet (BCM 0x4000F01C, cleared on boot) */
    uint8_t power_bank;     /* byte 0x82 of 0x69 packet (BCM 0x4000600C & 7) */
    uint16_t reload_chunk;  /* non-blocking reload cursor (0..256; 0xFFFF = idle) */
    uint8_t reload_wait_ticks; /* non-blocking 50 ms steps after 0x70 0x40 exec */
    uint8_t reload_err_cnt; /* consecutive I2C NACK counter during reload */
    uint8_t port_events[BCM59121_PORTS_PER_CHIP]; /* bytes 0x83..0x8A */
} bcm59121_chip_t;

typedef struct {
    uint8_t enable;
    uint8_t priority;       /* 0=low, 1=normal, 2=high, 3=critical (realtek-poe) */
    uint8_t limit_type;     /* 0=none, 1=class-based, 2=user-defined */
    uint8_t poe_plus;       /* 1 = 802.3at (30 W), 0 = 802.3af (15.4 W) */
    uint8_t limit_w;        /* integer watts */
    uint8_t limit_02w;      /* budget in 0.2 W units (77 = 15.4 W, 150 = 30.0 W) */
    uint8_t pair_mode;      /* raw pair config bits */
    uint8_t action_flags;   /* per-port action byte (0x3A..0x41 in 0x26) */
    uint8_t proto_flags;    /* bits[1:0]=poe_mode, [4:2]=detect, [6:5]=disc, [7]=class_en */
} bcm59121_port_cfg_t;

/* Helpers for compact bcm59121_port_cfg_t.proto_flags */
#define PORT_CFG_MODE_MASK      0x03u
#define PORT_CFG_DETECT_SHIFT   2u
#define PORT_CFG_DETECT_MASK    0x07u
#define PORT_CFG_DISC_SHIFT     5u
#define PORT_CFG_DISC_MASK      0x03u
#define PORT_CFG_CLASS_EN_BIT   0x80u

static inline uint8_t port_cfg_get_mode(const bcm59121_port_cfg_t *c) {
    return (uint8_t)(c->proto_flags & PORT_CFG_MODE_MASK);
}
static inline void port_cfg_set_mode(bcm59121_port_cfg_t *c, uint8_t mode) {
    c->proto_flags = (uint8_t)((c->proto_flags & ~PORT_CFG_MODE_MASK) | (mode & PORT_CFG_MODE_MASK));
}
static inline uint8_t port_cfg_get_detect(const bcm59121_port_cfg_t *c) {
    return (uint8_t)((c->proto_flags >> PORT_CFG_DETECT_SHIFT) & PORT_CFG_DETECT_MASK);
}
static inline void port_cfg_set_detect(bcm59121_port_cfg_t *c, uint8_t det) {
    c->proto_flags = (uint8_t)((c->proto_flags & ~(PORT_CFG_DETECT_MASK << PORT_CFG_DETECT_SHIFT)) |
                               ((det & PORT_CFG_DETECT_MASK) << PORT_CFG_DETECT_SHIFT));
}
static inline uint8_t port_cfg_get_disc(const bcm59121_port_cfg_t *c) {
    return (uint8_t)((c->proto_flags >> PORT_CFG_DISC_SHIFT) & PORT_CFG_DISC_MASK);
}
static inline void port_cfg_set_disc(bcm59121_port_cfg_t *c, uint8_t disc) {
    c->proto_flags = (uint8_t)((c->proto_flags & ~(PORT_CFG_DISC_MASK << PORT_CFG_DISC_SHIFT)) |
                               ((disc & PORT_CFG_DISC_MASK) << PORT_CFG_DISC_SHIFT));
}
static inline uint8_t port_cfg_get_class_en(const bcm59121_port_cfg_t *c) {
    return (c->proto_flags & PORT_CFG_CLASS_EN_BIT) ? 1u : 0u;
}
static inline void port_cfg_set_class_en(bcm59121_port_cfg_t *c, uint8_t en) {
    if (en) {
        c->proto_flags |= PORT_CFG_CLASS_EN_BIT;
    } else {
        c->proto_flags &= (uint8_t)~PORT_CFG_CLASS_EN_BIT;
    }
}

/* Compile-time ABI and wire-protocol invariants */
static_assert(sizeof(bcm59121_port_cfg_t) == 9u, "bcm59121_port_cfg_t must stay 9 bytes");
static_assert(sizeof(bcm59121_port_telem_t) == 16u, "bcm59121_port_telem_t must stay 16 bytes");
static_assert(BCM59121_CFG_TOTAL_LEN == 71u, "0x26 config packet must be 71 bytes");
static_assert(BCM59121_PKT_TOTAL_LEN == 139u, "0x69 telemetry packet must be 139 bytes");

/* Exact BCM59121 die temperature conversion from OEM 0x329c */
[[nodiscard]] int16_t bcm59121_raw_temp_to_c(uint16_t raw_temp);

/* Exact BCM59121 B0 5-byte port_cfg pack/unpack (shared by 0x26 & 480 B DataFlash) */
void bcm59121_pack_port_cfg5(const bcm59121_port_cfg_t *c, uint8_t local_port,
                             bool force_off, uint8_t out[5]);
void bcm59121_unpack_port_cfg5(const uint8_t in[5], bcm59121_port_cfg_t *c);

/* Portable builders/parsers (tested on host with ASan/UBSan) */
[[nodiscard]] size_t bcm59121_build_fw_chunk(uint8_t out_buf[68], uint16_t chunk_idx, const uint8_t *payload_15872);
[[nodiscard]] size_t bcm59121_build_config_26(uint8_t out_buf[BCM59121_CFG_TOTAL_LEN],
                                              const uint16_t shed_masks[BCM59121_PORTS_PER_CHIP],
                                              uint8_t global_mode,
                                              const bcm59121_port_cfg_t cfg[BCM59121_PORTS_PER_CHIP],
                                              uint8_t reset_byte,
                                              uint8_t uvlo_off,
                                              uint8_t ovlo_off,
                                              uint8_t auto_disc,
                                              uint8_t global_flags,
                                              bool global_disable);
[[nodiscard]] bool bcm59121_parse_telemetry_69(bcm59121_chip_t *chip,
                                               bcm59121_port_telem_t ports_out[BCM59121_PORTS_PER_CHIP],
                                               const uint8_t *pkt, size_t len);

#ifndef HOST_TEST
[[nodiscard]] uint8_t bcm59121_probe_bus(bcm59121_chip_t chips[BCM59121_MAX_CHIPS]);
[[nodiscard]] bool bcm59121_load_firmware(uint8_t addr7);
void bcm59121_poll_step(bcm59121_chip_t *chips, uint8_t num_chips,
                        bcm59121_port_cfg_t *cfgs,
                        bcm59121_port_telem_t *telem_all,
                        const uint16_t *shed_masks,
                        uint16_t *chip_reset_mask,
                        uint8_t global_mode,
                        uint8_t uvlo_off,
                        uint8_t ovlo_off,
                        uint8_t auto_disc,
                        uint8_t global_flags,
                        bool global_disable,
                        uint8_t *state, uint8_t *chip_idx,
                        uint8_t *i2c_err_cnt, uint8_t *reload_cnt);
#endif

#endif /* JG926A_BCM59121_H */
