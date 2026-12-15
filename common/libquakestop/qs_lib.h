/*
 * qs_lib.h — QuakeStop decision logic and vehicle model.
 * Plain C, no QNX calls: used by smrmd/vehicled on QNX, by qs_sim for
 * the evidence campaign, and by host unit tests (tools/test_lib).
 * All times are milliseconds on one shared clock supplied by the caller.
 */
#ifndef QS_LIB_H
#define QS_LIB_H

#include <stddef.h>
#include "quakestop.h"

/* ---------------- Route (qs_route.c) ---------------- */
#define QS_MAX_SEGMENTS 256
#define QS_MAX_SPOTS    256

struct qs_segment {
    double   start_m, end_m;   /* position along the route              */
    uint8_t  type;             /* enum qs_segment_type                  */
};

struct qs_route {
    char     name[64];
    int      nseg, nspot;
    struct qs_segment seg[QS_MAX_SEGMENTS];
    double   spot_m[QS_MAX_SPOTS];   /* allowed kerb-side stop spots, sorted */
    double   length_m;
};

/* No-stop zones around structures (design §7, rules R2-R6). */
#define QS_FALL_ZONE_M      30.0   /* before/after a bridge or overpass      */
#define QS_TUNNEL_MOUTH_M  100.0   /* past a tunnel exit (rockfall)          */
#define QS_TUNNEL_ENTRY_M   30.0   /* before a tunnel entrance               */
#define QS_JUNCTION_ZONE_M  30.0   /* around a junction                      */
#define QS_TUNNEL_MPS      (40.0f / 3.6f)   /* R4: tunnel speed cap          */
#define QS_DRIVE_OFF_MARGIN_S 2.0  /* R3: clear the bridge 2 s before the S-wave */
#define QS_STOP_MARGIN_M     5.0   /* stop this far short of a no-stop zone             */
#define QS_AIM_SHORT_M       1.5   /* braking aims this far short of any stop target     */
/* R8 (added 15 Dec): inside any no-stop zone (bridge, tunnel, overpass, junction)
 * the car keeps its speed and only slows down and stops after it leaves the
 * zone. Replaces the R3 bridge crawl and the R4 40 km/h tunnel cap.
 * Build with -DQS_KEEP_SPEED_IN_ZONES=0 for the old behaviour. */
#ifndef QS_KEEP_SPEED_IN_ZONES
#define QS_KEEP_SPEED_IN_ZONES 1
#endif
/* R8b (15 Dec): exception to R8 on a bridge deck once strong shaking is felt:
 * slow gently to this speed and roll off (stopping distance ~8 m at 2 m/s^2),
 * never stop on the deck. Our engineering choice; no authority gives a number. */
#define QS_BRIDGE_SHAKE_MPS (20.0f / 3.6f)
#ifndef QS_BRIDGE_SHAKE_SLOW          /* build with -DQS_BRIDGE_SHAKE_SLOW=0 for plain R8 */
#define QS_BRIDGE_SHAKE_SLOW 1
#endif

int  qs_route_load(struct qs_route *r, const char *path);      /* 0 = ok */
void qs_route_straight(struct qs_route *r, double length_m);   /* plain road */
void qs_route_add_segment(struct qs_route *r, double start_m, double end_m, int type);
void qs_route_add_spot(struct qs_route *r, double pos_m);      /* keeps spots sorted */
const struct qs_segment *qs_route_segment_at(const struct qs_route *r, double pos_m);
/* No-stop zone of a structure segment: [*lo, *hi). Plain road has none (returns 0). */
int  qs_route_zone(const struct qs_segment *s, double *lo, double *hi);
/* The structure whose no-stop zone contains pos, or NULL if stopping there is allowed. */
const struct qs_segment *qs_route_no_stop(const struct qs_route *r, double pos_m);
/* First bridge/tunnel/overpass that starts ahead of pos (pos may already be in its zone), or NULL. */
const struct qs_segment *qs_route_next_structure(const struct qs_route *r, double pos_m);
/* First position >= from outside every no-stop zone. */
double qs_route_first_free(const struct qs_route *r, double from_m);
/* Last position <= to (and >= min) outside every no-stop zone, stepping back
 * margin metres before each zone; -1 if there is none. */
double qs_route_last_free(const struct qs_route *r, double to_m, double min_m, double margin_m);
/* First allowed kerb spot in [from, to] outside every no-stop zone, or -1. */
double qs_route_free_spot(const struct qs_route *r, double from_m, double to_m);

/* ---------------- Vehicle model (qs_vehicle.c) ---------------- */
#define QS_FOLLOWER_DELAY_TICKS 100           /* 1 s reaction at 10 ms ticks */

struct qs_vehicle {
    struct qs_car car;
    float  cruise_mps;                        /* normal driving speed        */
    float  lead_hist[QS_FOLLOWER_DELAY_TICKS];
    int    hist_i;
    float  min_gap_m;                         /* smallest follower gap seen  */
    int    rear_end;                          /* 1 if the follower hit us    */
};

void qs_vehicle_init(struct qs_vehicle *v, double pos_m, float speed_mps,
                     float follower_gap_s);
/* Continue from a saved car state (after a vehicled restart). */
void qs_vehicle_restore(struct qs_vehicle *v, const struct qs_car *car);
/* Advance one step. cmd may be NULL (= no override, normal driving). */
void qs_vehicle_step(struct qs_vehicle *v, const struct qs_cmd *cmd, float dt_s);

/* ---------------- Decision core (qs_core.c) ---------------- */
/* What the stop-place planner decided (rules R2-R7). */
enum qs_plan {
    QS_PLAN_NONE = 0,
    QS_PLAN_KERB_SPOT,          /* R7: first allowed kerb spot               */
    QS_PLAN_BEFORE_STRUCTURE,   /* R2: stop before a bridge/tunnel/overpass  */
    QS_PLAN_DRIVE_OFF_BRIDGE,   /* R3: time allows, no shaking: drive off    */
    QS_PLAN_CRAWL_IN_LANE,      /* R3: on a bridge, no time: crawl and stop  */
    QS_PLAN_TUNNEL_EXIT,        /* R4: continue to exit + 100 m              */
    QS_PLAN_PASS_OVERPASS,      /* R5: pass the overpass first               */
    QS_PLAN_IN_LANE,            /* R7: no spot in time: stop in lane          */
    QS_PLAN_BASELINE,           /* evidence baseline policy                  */
    QS_PLAN_COUNT
};
const char *qs_plan_name(uint32_t p);

struct qs_core {
    struct qs_decision dec;          /* persisted to /qs_state by smrmd     */
    const struct qs_route *route;
    uint32_t policy;                 /* enum qs_policy                       */
    uint64_t last_strong_shake_ms;   /* own-sensor strong shaking            */
    int      own_strong_now;
    int      own_ai_ok;              /* own sensor may vote: AI says quake, or no AI */
    int      ai_quake;               /* last AI decision                     */
    uint64_t last_ai_ms;             /* 0 = no AI heard; silent > QS_AI_STALE_MS = no AI */
    uint32_t ai_blocked;             /* strong own shaking the AI kept from voting */
    uint32_t plan;                   /* enum qs_plan, set when STOPPING starts */
    uint64_t peer_until_ms;          /* peer warning keeps WARN until then   */
    uint32_t peer_warnings;          /* accepted peer warnings (for logs)    */
};

void qs_core_init(struct qs_core *c, const struct qs_route *route, uint32_t policy);
void qs_core_on_alert(struct qs_core *c, const struct qs_msg_alert *a, uint64_t now_ms);
void qs_core_on_shake(struct qs_core *c, const struct qs_msg_shake *s, uint64_t now_ms);
void qs_core_on_ai(struct qs_core *c, const struct qs_msg_ai *m, uint64_t now_ms);
/* One control tick: returns the command for the car. */
struct qs_cmd qs_core_tick(struct qs_core *c, const struct qs_car *car, uint64_t now_ms);

/* ---------------- AI: earthquake vs road (qs_ai_*.c, qs_synth.c) ---------------- */
#define QS_AI_RATE_HZ  100
#define QS_AI_WIN      256       /* analysed window: 2.56 s                    */
#define QS_AI_HIST     1000      /* history: 10 s (long-context feature)       */
#define QS_AI_NFEAT    15
#define QS_AI_HIDDEN   16
extern const char *qs_ai_feature_names[QS_AI_NFEAT];
/* hist: QS_AI_HIST samples of one horizontal axis in g, newest last */
void  qs_ai_features(const float *hist, float *f);
/* P(earthquake) from the features, 0..1 (weights in qs_ai_weights.h) */
float qs_ai_predict(const float *f);
extern const char *qs_ai_model_info;
#define QS_AI_EVAL_MS     200    /* the AI scores a window every 0.2 s          */
#define QS_AI_CONFIRM_MS  2000   /* smoothed score must hold this long          */
#define QS_AI_EMA         0.5f   /* smoothing per evaluation                    */
#define QS_AI_FLOOR_G     0.02f  /* quieter windows are not scored (score 0)    */
#define QS_AI_STALE_MS    3000   /* no AI message this long = raw rule only     */
struct qs_ai_vote { float ema; uint32_t above_ms, below_ms; int quake; };
int qs_ai_vote_update(struct qs_ai_vote *v, float p, uint32_t dt_ms);

enum qs_synth_kind { QS_SYN_QUAKE = 0, QS_SYN_POTHOLE, QS_SYN_SPEED_BUMP, QS_SYN_ROUGH_ROAD,
                     QS_SYN_RAIL_JOINTS, QS_SYN_BRAKING, QS_SYN_DOOR_SLAM, QS_SYN_COUNT };
struct qs_rng { uint64_t s; };
double qs_rng_u(struct qs_rng *r);              /* uniform 0..1   */
double qs_rng_n(struct qs_rng *r);              /* normal(0, 1)   */
/* Synthetic 100 Hz record in buf[n] (g); the event starts at sample `start`.
 * amp: event amplitude in g. Returns the peak after start. */
float qs_synth(struct qs_rng *r, int kind, float *buf, int n, int start, float amp);
const char *qs_synth_name(int kind);

#endif
