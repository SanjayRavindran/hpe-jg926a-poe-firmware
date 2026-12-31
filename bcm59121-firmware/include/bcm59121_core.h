/*
 * Clean-room C23 core state machine & protocol logic for Broadcom BCM59121 B0.
 * Strictly host-testable (zero MMIO access; all hardware side effects via ops).
 */
#ifndef BCM59121_CORE_H
#define BCM59121_CORE_H

#include <stddef.h>
#include <stdint.h>

constexpr uint8_t  BCM_PORTS          = 8u;
constexpr uint8_t  BCM_CFG_CMD        = 0x26u;
constexpr uint8_t  BCM_TELEM_HDR      = 0x69u;
constexpr uint8_t  BCM_TRIG_CMD       = 0x8Bu;
constexpr uint8_t  BCM_RESET_MAGIC    = 0xB3u;
constexpr size_t   BCM_CFG_LEN        = 71u;
constexpr size_t   BCM_TELEM_LEN      = 139u;
constexpr size_t   BCM_BSC_BUF_MAX    = 0x98u; /* 152 B */

constexpr uint16_t BCM_UVLO_DEFAULT   = 0x02AAu;
constexpr uint16_t BCM_OVLO_DEFAULT   = 0x0375u;
constexpr uint16_t BCM_V48_DEFAULT    = 0x0308u;

constexpr uint16_t BCM_TEMP_DIE_REF   = 0x045Cu;
constexpr uint16_t BCM_TEMP_DIE_KNEE  = 0x04FAu;
constexpr uint16_t BCM_TEMP_PORT_REF  = 0x06A5u;
constexpr uint16_t BCM_TEMP_PORT_KNEE = 0x0744u;

/* IEEE/Broadcom PSE_STATUS_* reported in port_status.s[3] & 7 */
enum bcm_pse_status : uint8_t {
    BCM_ST_DISABLED   = 0u,
    BCM_ST_SEARCHING  = 1u,
    BCM_ST_DELIVERING = 2u,
    BCM_ST_FAULT      = 3u,
    BCM_ST_TEST       = 4u,
    BCM_ST_OTHERFAULT = 5u,
    BCM_ST_REQUESTING = 6u,
};

/* Internal per-port FSM states (matching 21-state Broadcom lifecycle) */
enum bcm_fsm_state : uint8_t {
    FSM_DISABLED        = 0u,
    FSM_SEARCHING       = 1u,
    FSM_DETECT_SAMPLE   = 2u,
    FSM_CLASS_WAIT      = 3u,
    FSM_POWER_REQUEST   = 4u,
    FSM_INRUSH          = 5u,
    FSM_DELIVERING      = 6u,
    FSM_FAULT_COOLDOWN1 = 7u, /* 500 ms OtherFault */
    FSM_FAULT_COOLDOWN2 = 8u, /* 2.01 s FET-off recovery */
    FSM_FORCED_TEST     = 9u,
    FSM_FORCED_FAULT    = 10u,
};

/* hw_events bitmasks (matching IRQ3..10 @ 0x4F40) */
constexpr uint16_t BCM_EV_TRIG        = 0x0001u;
constexpr uint16_t BCM_EV_CLASS_DONE  = 0x0002u;
constexpr uint16_t BCM_EV_RAMP_DONE   = 0x0004u;
constexpr uint16_t BCM_EV_DET_TO      = 0x0008u; /* 500 ms hardware detect timeout */
constexpr uint16_t BCM_EV_DELIV_TICK  = 0x0010u; /* 20 ms delivering supervision tick */
constexpr uint16_t BCM_EV_CLASS_TO    = 0x0040u; /* classification watchdog timeout */
constexpr uint16_t BCM_EV_GRANT_TO    = 0x0080u; /* 2.48 s host-grant backoff (0x6182) */
constexpr uint16_t BCM_EV_THERMAL     = 0x0100u;
constexpr uint16_t BCM_EV_INRUSH_TO   = 0x0200u;
constexpr uint16_t BCM_EV_MPS_DISC    = 0x0800u;
constexpr uint16_t BCM_EV_OVERLOAD    = 0x1000u;
constexpr uint16_t BCM_EV_UVLO_OVLO   = 0x2000u;
constexpr uint16_t BCM_EV_STARTUP_FLT = 0x4000u;
constexpr uint16_t BCM_EV_SHORT_ILIM  = 0x8000u;

/* Host event bits exported in 0x69[0x83..0x8A] (cleared on read) */
constexpr uint8_t BCM_HEV_DISC        = 0x02u;
constexpr uint8_t BCM_HEV_FAULT       = 0x04u;
constexpr uint8_t BCM_HEV_CLASS_REQ   = 0x08u;
constexpr uint8_t BCM_HEV_CLASS_INV   = 0x10u;

/* Detection result codes (s[1][6:4]) */
constexpr uint8_t BCM_DET_NONE        = 0u;
constexpr uint8_t BCM_DET_OPEN        = 1u;
constexpr uint8_t BCM_DET_VALID_SIG   = 2u;
constexpr uint8_t BCM_DET_LOW_R       = 3u;
constexpr uint8_t BCM_DET_VALID_PD    = 4u;
constexpr uint8_t BCM_DET_HIGH_CAP    = 5u;
constexpr uint8_t BCM_DET_FAULT       = 6u;
constexpr uint8_t BCM_DET_RAIL_LOCK   = 7u;

typedef struct {
    uint8_t enable;       /* b[0][1:0]: 0=off, 1=auto, 2/3=forced */
    uint8_t field1;       /* b[0][2] */
    uint8_t detect;       /* b[0][5:3] */
    uint8_t class_en;     /* b[0][6] */
    uint8_t field_a;      /* b[0][7] */
    uint8_t pair_mode;    /* b[1][1:0] */
    uint8_t poe_mode;     /* b[1][3:2] */
    uint8_t limit_type;   /* b[1][5:4]: 0=global, 1=class, 2=user */
    uint8_t priority;     /* b[1][7:6] */
    uint8_t limit_02w;    /* b[2]: 0.2 W units */
    uint8_t pair_a;       /* b[3][2:0] */
    uint8_t four_pair_en; /* b[3][7] */
    uint8_t pair_b;       /* b[4][2:0] */
    uint8_t bt_flags;     /* b[4][7:3] */
    uint8_t raw[5];
} bcm_port_cfg_t;

typedef struct {
    uint8_t s[4];         /* Exact 4-byte wire format matching 0x81E0 */
} bcm_port_status_t;

typedef struct {
    uint16_t voltage_raw;
    uint16_t current_ma;
    uint16_t port_temp_raw;
    uint16_t power_dw;
    uint8_t  event_nibbles;
    uint8_t  retry_cnt;
    uint8_t  class_fault_cnt;
    uint8_t  sample_cnt;
} bcm_port_telem_t;

typedef struct {
    uint8_t  avg_mode;    /* 1 = 16x boxcar, 0 = instant */
    uint8_t  avg_cnt;
    uint32_t v_acc;
    uint32_t i_acc;
} bcm_avg_t;

typedef struct {
    uint8_t  fsm_state;
    uint8_t  timer1;      /* 10 ms ticks */
    uint8_t  timer2;      /* 10 ms ticks */
    uint16_t timer1_mask;
    uint16_t timer2_mask;
    uint16_t hw_events;
    uint8_t  pending;
    uint8_t  detected_class;
    uint8_t  class1;
    uint8_t  class2;
    uint8_t  ilim_reg;
    uint8_t  last_action;
    uint8_t  inrush_trim_cnt;
} bcm_port_cb_t;

typedef struct {
    uint8_t  state;       /* 0..5 matching 0x7340 */
    uint8_t  active_port;
    uint8_t  pending_mask;
    uint8_t  timer;       /* 1 ms IRQ2 ADC ticks (15/12/15/9 ms IEEE 802.3at) */
    uint8_t  class1;
    uint8_t  class2;
} bcm_class_bank_t;

typedef struct {
    uint8_t  state;       /* 0=idle, 1=init(4), 2=win1, 3=win2, 4=win3, 6=valid, 7=high_cap, 10=open */
    uint8_t  doublings;
    uint8_t  cnt;
    uint8_t  win_cnt;
    uint8_t  win_lim;
    uint16_t s1;
    uint16_t s2;
    uint16_t s3;
    uint16_t last_v;
    uint16_t ratio;
} bcm_rc_sampler_t;

typedef struct {
    void (*set_fet)(uint8_t port, uint8_t on, uint8_t four_pair);
    void (*set_ilim)(uint8_t port, uint8_t ilim_reg);
    void (*set_disc_mode)(uint8_t port, uint8_t mode);
    void (*set_class_pulse)(uint8_t bank, uint8_t port, uint8_t mode);
    void (*set_pbank_masks)(const uint16_t shed_hw[BCM_PORTS]);
    void (*set_pbank_mode)(uint8_t sw_mode, uint8_t bank);
    void (*hw_reset)(void);
    void (*start_detect)(uint8_t port);
    void (*abort_detect)(uint8_t port);
    void (*init_port_idle)(uint8_t port);
    uint8_t (*read_fet_pg)(uint8_t port);
    uint8_t (*read_power_bank)(void);
    uint8_t (*read_global_disable)(void);
    uint16_t (*read_v_raw)(uint8_t port);
    uint16_t (*read_i_raw)(uint8_t port);
    uint16_t (*read_temp_raw)(uint8_t port);
    uint16_t (*read_class_raw)(uint8_t port);
    uint8_t (*read_detect_result)(uint8_t port);
} bcm_hal_ops_t;

typedef struct {
    uint16_t shed_masks_cfg[BCM_PORTS];
    uint16_t shed_masks_hw[BCM_PORTS];
    uint8_t  global_limit_mode;
    uint8_t  margin_dw;
    uint8_t  global_flags;
    uint8_t  reset_cause;
    uint8_t  power_bank;
    uint8_t  last_power_bank;
    uint16_t uvlo_thresh;
    uint16_t ovlo_thresh;
    uint16_t v48_raw;
    uint16_t die_temp_raw;
    uint16_t v_raw[BCM_PORTS];
    uint16_t i_raw[BCM_PORTS];
    uint16_t t_raw[BCM_PORTS];
    bcm_port_cfg_t    cfg[BCM_PORTS];
    bcm_port_status_t status[BCM_PORTS];
    bcm_port_telem_t  telem[BCM_PORTS];
    bcm_avg_t         avg[BCM_PORTS];
    bcm_port_cb_t     cb[BCM_PORTS];
    bcm_rc_sampler_t  rc[BCM_PORTS];
    bcm_class_bank_t  cbank[2];
    uint8_t           port_events[BCM_PORTS];
    const bcm_hal_ops_t *ops;
} bcm_state_t;

/* Math helpers (src/bcm59121_math.c) */
[[nodiscard]] uint16_t bcm_crc16_buypass(const uint8_t *data, size_t len);
[[nodiscard]] uint8_t  bcm_is_high_power_mode(const bcm_state_t *st, uint8_t port);
[[nodiscard]] uint16_t bcm_calc_port_limit_dw(const bcm_state_t *st, uint8_t port);
[[nodiscard]] uint8_t  bcm_calc_ilim_reg(const bcm_state_t *st, uint8_t port);
[[nodiscard]] uint8_t  bcm_classify_current(uint16_t raw_i);
[[nodiscard]] uint8_t  bcm_rc_detect_eval(uint16_t v1, uint16_t v2, uint16_t v3,
                                          uint8_t global_flags);
void bcm_rc_sample_feed(bcm_state_t *st, uint8_t port, uint16_t comp_v);
[[nodiscard]] uint8_t  bcm_eval_hw_detect(bcm_state_t *st, uint8_t port, uint8_t hw_det);
void bcm_telemetry_update(bcm_state_t *st);

/* FSM & protocol helpers (src/bcm59121_fsm.c) */
void bcm_chip_init(bcm_state_t *st, uint8_t reset_cause, const bcm_hal_ops_t *ops);
void bcm_apply_config_26(bcm_state_t *st, const uint8_t *rx, size_t len);
void bcm_pack_telemetry_69(bcm_state_t *st, uint8_t *tx);
void bcm_handle_port_fault(bcm_state_t *st, uint8_t port, uint32_t pirq_stat);
void bcm_check_rails(bcm_state_t *st);
void bcm_check_power_bank(bcm_state_t *st);
void bcm_enforce_global_disable(bcm_state_t *st);
void bcm_soft_reset_port(bcm_state_t *st, uint8_t port);
void bcm_systick_10ms(bcm_state_t *st);
void bcm_fsm_step(bcm_state_t *st);
void bcm_class_step(bcm_state_t *st);

#endif /* BCM59121_CORE_H */
