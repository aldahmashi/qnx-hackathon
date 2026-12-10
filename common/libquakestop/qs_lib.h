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
    int      own_ai_ok;              /* AI agrees it is a quake              */
    uint32_t plan;                   /* enum qs_plan, set when STOPPING starts */
};

void qs_core_init(struct qs_core *c, const struct qs_route *route, uint32_t policy);
void qs_core_on_alert(struct qs_core *c, const struct qs_msg_alert *a, uint64_t now_ms);
void qs_core_on_shake(struct qs_core *c, const struct qs_msg_shake *s, uint64_t now_ms);
void qs_core_on_ai(struct qs_core *c, const struct qs_msg_ai *m, uint64_t now_ms);
/* One control tick: returns the command for the car. */
struct qs_cmd qs_core_tick(struct qs_core *c, const struct qs_car *car, uint64_t now_ms);

#endif
