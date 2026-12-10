/*
 * quakestop.h — shared contract for every QuakeStop component.
 *
 * Contains: UDP wire formats (host <-> QNX), QNX message-passing formats,
 * state names, and the shared-memory layout (/qs_state).
 *
 * RULE: change this file only with both teammates' agreement, and bump
 * QS_PROTO_VERSION. The Python side lives in tools/qs_wire.py and must match.
 *
 * This header has no QNX-only includes, so libquakestop and the host unit
 * tests can use it with plain gcc.
 */
#ifndef QUAKESTOP_H
#define QUAKESTOP_H

#include <stdint.h>

#define QS_PROTO_VERSION      1

/* ---------- Network (host WSL2 <-> QNX guest) ---------- */
#define QS_PORT_ALERT         47001   /* host -> alertd   : struct qs_alert   */
#define QS_PORT_SHAKE         47002   /* host -> sensord  : struct qs_shake   */
#define QS_PORT_TELEM         47010   /* telemd -> host   : JSON lines        */
#define QS_PORT_FLEET         47011   /* aid -> other cars: peer warning (a struct qs_alert);
                                         in the demo the host dashboard listens here */

/* ---------- QNX names ---------- */
#define QS_NAME_SMRMD         "quakestop/smrmd"     /* name_attach() names */
#define QS_NAME_VEHICLED      "quakestop/vehicled"
#define QS_SHM_NAME           "/qs_state"
#define QS_DEV_PATH           "/dev/quakestop"

/* ---------- Timing ---------- */
#define QS_TICK_MS            10      /* 100 Hz control tick                  */
#define QS_CMD_TIMEOUT_MS     200     /* vehicled: no command -> safe braking  */
#define QS_HEARTBEAT_LIMIT_MS 50      /* superd: frozen-process detection      */
#define QS_ALERT_MAX_AGE_MS   2000    /* alertd: older warning = stale         */
#define QS_VOTE_WINDOW_MS     10000   /* a vote stays valid this long          */
#define QS_CANCEL_MARGIN_MS   5000    /* no confirmation by ETA + margin -> cancel */
#define QS_PEER_ETA_MS        3000    /* peer warning: assume shaking can arrive this soon */
#define QS_PEER_HOLD_MS       15000   /* peer warning: stay in WARN this long without confirmation */

/* ---------- Driving limits (design §7.3) ---------- */
#define QS_DECEL_GENTLE       2.0f    /* m/s^2                                 */
#define QS_DECEL_FIRM         3.5f    /* m/s^2, only if follower gap > 2 s     */
#define QS_FOLLOWER_GAP_S     2.0f
#define QS_WARN_SPEED_MPS     (30.0f / 3.6f)   /* WARN target: 30 km/h         */
#define QS_CRAWL_MPS          (10.0f / 3.6f)   /* crawl speed                  */
#define QS_S_WAVE_KMPS        3.5f

/* JMA-style intensity thresholds (0..7 scale, 5- = 4.5, 5+ = 5.0 here) */
#define QS_INTENSITY_WARN     4.0f
#define QS_INTENSITY_STOP     4.5f    /* "5-lower"                            */

/* =====================================================================
 * 1. UDP wire formats — packed, little-endian, fixed size.
 * ===================================================================== */
#define QS_ALERT_MAGIC        0x31415351u     /* bytes 'Q','S','A','1'     */
#define QS_SHAKE_MAGIC        0x31485351u     /* bytes 'Q','S','H','1'     */

struct __attribute__((packed)) qs_alert {
    uint32_t magic;          /* QS_ALERT_MAGIC                              */
    uint16_t source_id;      /* must be on the approved list; 1 = official,
                                QS_PEER_ID_MIN.. = another QuakeStop car     */
    uint8_t  cancel;         /* 1 = official cancel of event_id             */
    uint8_t  reserved;
    uint32_t seq;            /* must increase per source; repeat = replay   */
    uint32_t event_id;
    uint64_t issued_ms;      /* sender time, QNX clock (CLOCK_REALTIME ms)  */
    uint64_t origin_ms;      /* when the quake started                      */
    double   epi_lat;
    double   epi_lon;
    float    depth_km;
    float    magnitude;
    float    pred_intensity; /* predicted shaking at the car's area (0..7)  */
    uint32_t s_arrival_ms;   /* predicted S-wave arrival, ms after origin   */
    uint8_t  mac[16];        /* optional signature (Could)                  */
};
_Static_assert(sizeof(struct qs_alert) == 80, "qs_alert wire format changed");
/* Peer warning (W2): a QuakeStop car whose AI confirmed an earthquake from its
 * own sensor sends a qs_alert with its car id as source_id, origin_ms = when it
 * felt the shaking, pred_intensity = what it measured. It counts as the
 * roadside/peer vote, never as the official one. */
#define QS_PEER_ID_MIN        100
#define QS_PEER_ID_MAX        199
/* Python: struct.Struct('<IHBBIIQQddfffI16s') */

#define QS_SHAKE_SAMPLES      20      /* 20 samples per packet (e.g. 100 Hz -> 5 packets/s) */

struct __attribute__((packed)) qs_shake {
    uint32_t magic;          /* QS_SHAKE_MAGIC                              */
    uint16_t source;         /* QS_SRC_OWN_IMU or QS_SRC_ROADSIDE           */
    uint16_t rate_hz;        /* sample rate                                 */
    uint32_t seq;
    uint64_t t0_ms;          /* time of the first sample                   */
    float    accel_g[QS_SHAKE_SAMPLES];  /* vertical/horizontal magnitude, g */
};
_Static_assert(sizeof(struct qs_shake) == 20 + 4 * QS_SHAKE_SAMPLES, "qs_shake wire format changed");
/* Python: struct.Struct('<IHHIQ20f') */

enum qs_source {
    QS_SRC_OFFICIAL  = 1,    /* national EEW network (approved)             */
    QS_SRC_ROADSIDE  = 2,    /* roadside / neighbouring station             */
    QS_SRC_OWN_IMU   = 3,    /* the car's own motion sensor                 */
};

/* =====================================================================
 * 2. States, segments, policies
 * ===================================================================== */
enum qs_state {
    QS_ST_NORMAL = 0,
    QS_ST_WARN,              /* Stage 1: hazards, cap speed, gentle slowing */
    QS_ST_STOPPING,          /* Stage 2: go to the planned stop spot        */
    QS_ST_HOLD,              /* stopped, parking brake, doors unlocked      */
    QS_ST_LEAVE_READY,       /* shaking over                               */
    QS_ST_RESUME,            /* careful crawl                              */
    QS_ST_CANCEL,            /* false alarm, back to normal                */
    QS_ST_COUNT
};

enum qs_segment_type {
    QS_SEG_ROAD = 0,
    QS_SEG_BRIDGE,           /* bridge or viaduct                           */
    QS_SEG_TUNNEL,
    QS_SEG_OVERPASS,         /* driving under an overpass / gantry          */
    QS_SEG_JUNCTION,
    QS_SEG_COUNT
};

enum qs_policy {             /* evidence baselines (design §11)            */
    QS_POL_STOP_IN_LANE = 0, /* what stalled robotaxis did                 */
    QS_POL_PULL_OVER,        /* nearest kerb, ignores structures           */
    QS_POL_QUAKESTOP,        /* all rules                                  */
    QS_POL_COUNT
};

/* Why the state machine did something — logged and shown on the dashboard. */
enum qs_reason {
    QS_R_NONE = 0,
    QS_R_ALERT_ACCEPTED, QS_R_CONFIRMED_2OF3, QS_R_OWN_STRONG_SHAKING,
    QS_R_CANCEL_MSG, QS_R_CANCEL_TIMEOUT, QS_R_STOPPED, QS_R_SHAKING_ENDED,
    QS_R_ROUTE_CLEAR, QS_R_STOP_BEFORE_STRUCTURE, QS_R_DRIVE_OFF_BRIDGE,
    QS_R_CRAWL_STOP_IN_LANE, QS_R_TUNNEL_EXIT, QS_R_NO_SPOT_IN_TIME,
    QS_R_PEER_WARNING,
    QS_R_COUNT
};

/* Alert rejection reasons (alertd F1 checks). */
enum qs_reject {
    QS_REJ_OK = 0, QS_REJ_BAD_MAGIC, QS_REJ_UNAPPROVED, QS_REJ_STALE,
    QS_REJ_REPLAY, QS_REJ_IMPLAUSIBLE, QS_REJ_FORGED, QS_REJ_COUNT
};

/* =====================================================================
 * 3. QNX message passing (internal; not packed)
 *    QNX convention: first field is a 16-bit type. Values above _IO_MAX
 *    (0x1FF) so they never clash with resource-manager I/O messages.
 * ===================================================================== */
enum qs_msg_type {
    QS_MSG_ALERT = 0x400,    /* alertd  -> smrmd    : accepted warning       */
    QS_MSG_SHAKE,            /* sensord -> smrmd    : shaking level          */
    QS_MSG_AI,               /* aid     -> smrmd    : AI confirmation        */
    QS_MSG_CMD,              /* smrmd   -> vehicled : driving command        */
    QS_MSG_FEATURES,         /* sensord -> aid      : window features        */
};

#define QS_PULSE_TICK         (_PULSE_CODE_MINAVAIL + 1)   /* needs <sys/neutrino.h> */

struct qs_msg_alert {
    uint16_t type;           /* QS_MSG_ALERT                                */
    uint8_t  cancel;
    uint8_t  peer;           /* 1 = from another QuakeStop car (W2)         */
    uint32_t event_id;
    uint64_t recv_ms;        /* QNX time alertd received it (for timing)    */
    uint64_t origin_ms;
    float    magnitude;
    float    pred_intensity;
    double   epi_lat, epi_lon;
    uint64_t s_arrival_abs_ms;  /* absolute S-wave arrival time at the car  */
};

struct qs_msg_shake {
    uint16_t type;           /* QS_MSG_SHAKE                                */
    uint16_t source;         /* QS_SRC_OWN_IMU / QS_SRC_ROADSIDE            */
    uint16_t stale;          /* 1 = data frozen or missing                  */
    uint16_t level;          /* 0 none, 1 weak, 2 strong                    */
    float    peak_g;
    uint64_t t_ms;
};

struct qs_msg_ai {
    uint16_t type;           /* QS_MSG_AI                                   */
    uint16_t is_quake;       /* 1 = model says earthquake                   */
    float    score;          /* 0..1                                        */
    uint64_t t_ms;
};

#define QS_AI_FEATURES        16
struct qs_msg_features {
    uint16_t type;           /* QS_MSG_FEATURES                             */
    uint16_t n;
    float    f[QS_AI_FEATURES];
    uint64_t t_ms;
};

struct qs_cmd {              /* what smrmd asks the car to do               */
    float    target_speed_mps;
    float    max_decel_mps2; /* never exceeded by vehicled                  */
    uint8_t  hazards;
    uint8_t  park_brake;
    uint8_t  doors_unlocked;
    uint8_t  pull_to_kerb;   /* drift toward the kerb lane                  */
};

struct qs_msg_cmd {
    uint16_t type;           /* QS_MSG_CMD                                  */
    uint16_t reserved;
    uint32_t seq;
    uint64_t sent_ms;
    struct qs_cmd cmd;
};

/* =====================================================================
 * 4. Car state (shared by vehicled, qs_sim, libquakestop)
 * ===================================================================== */
struct qs_car {
    double   pos_m;          /* distance along the route                    */
    float    speed_mps;
    float    accel_mps2;     /* current (negative = braking)                */
    double   follower_pos_m;
    float    follower_speed_mps;
    uint8_t  hazards;
    uint8_t  park_brake;
    uint8_t  doors_unlocked;
    uint8_t  degraded;       /* 1 = vehicled is applying its timeout rule   */
};

/* =====================================================================
 * 5. Shared memory /qs_state (created by superd)
 *    Writers: increment seq (odd) -> write -> increment seq (even).
 *    Readers: retry if seq is odd or changed during the read.
 * ===================================================================== */
enum qs_proc {
    QS_P_SUPERD = 0, QS_P_VEHICLED, QS_P_SMRMD, QS_P_ALERTD,
    QS_P_SENSORD, QS_P_AID, QS_P_TELEMD, QS_P_COUNT
};

struct qs_decision {         /* smrmd's persistent state (survives restart) */
    uint32_t state;          /* enum qs_state                               */
    uint32_t reason;         /* enum qs_reason                              */
    uint64_t state_since_ms;
    uint32_t event_id;
    uint64_t s_arrival_abs_ms;
    float    pred_intensity;
    double   stop_target_m;  /* planned stop position (route metres), <0 = none */
    uint64_t vote_ms[4];     /* last valid vote time, indexed by qs_source  */
    uint32_t cmd_seq;
    struct qs_cmd last_cmd;
};

struct qs_shared {
    volatile uint32_t seq;   /* seqlock                                     */
    uint32_t version;        /* QS_PROTO_VERSION                            */
    uint64_t heartbeat_ms[QS_P_COUNT];
    uint32_t restarts[QS_P_COUNT];
    struct qs_decision dec;  /* written by smrmd                            */
    struct qs_car car;       /* written by vehicled                         */
    uint64_t car_updated_ms;
    uint32_t alerts_accepted;
    uint32_t alerts_rejected[QS_REJ_COUNT];
    uint64_t last_alert_recv_ms;      /* timing: warning received           */
    uint64_t last_first_brake_ms;     /* timing: first brake command after it */
};

/* Names for logs and the dashboard. */
static inline const char *qs_state_name(uint32_t s) {
    static const char *n[] = { "NORMAL", "WARN", "STOPPING", "HOLD",
                               "LEAVE_READY", "RESUME", "CANCEL" };
    return s < QS_ST_COUNT ? n[s] : "?";
}

#endif /* QUAKESTOP_H */
