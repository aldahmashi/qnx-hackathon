/*
 * qs_core.c — QuakeStop decision core: the state machine (design §6),
 * voting (§8.3) and the command sent to the car each tick.
 *
 * The stop-place planner (rules R2-R7, design §7) lives in plan_stop():
 * no-stop zones around bridges, overpasses, tunnels and junctions, the
 * bridge drive-off rule and the tunnel exit rule. R8 (QS_KEEP_SPEED_IN_ZONES):
 * inside a no-stop zone the car keeps its speed and stops only after the zone.
 * R8b: on a bridge deck once strong shaking has been felt, the car does not keep
 * its speed: it slows gently to 20 km/h (never brakes hard, never stops on the
 * deck) and rolls off, because bridges fail at joints and seats, leaving gaps
 * and steps a car must be able to stop before (USGS: "stop, but carefully";
 * "DO NOT stop on or under a bridge"; watch for bumps at bridge approaches).
 */
#include <math.h>
#include <string.h>
#include "qs_lib.h"

#define HOLD_CALM_MS       10000   /* shaking below threshold this long -> LEAVE_READY */
#define LEAVE_READY_MS      5000   /* simulated "road intact" check time   */
#define RESUME_CALM_MS     30000   /* crawl this long before NORMAL        */
#define STOPPED_MPS         0.05f

static void set_state(struct qs_core *c, uint32_t st, uint32_t reason, uint64_t now)
{
    if (c->dec.state == st) return;
    c->dec.state = st;
    c->dec.reason = reason;
    c->dec.state_since_ms = now;
}

static int vote_valid(const struct qs_core *c, int src, uint64_t now)
{
    uint64_t t = c->dec.vote_ms[src];
    return t != 0 && now >= t && now - t <= QS_VOTE_WINDOW_MS;
}

static int votes(const struct qs_core *c, uint64_t now)
{
    return vote_valid(c, QS_SRC_OFFICIAL, now) + vote_valid(c, QS_SRC_ROADSIDE, now)
         + vote_valid(c, QS_SRC_OWN_IMU, now);
}

void qs_core_init(struct qs_core *c, const struct qs_route *route, uint32_t policy)
{
    memset(c, 0, sizeof(*c));
    c->route = route;
    c->policy = policy;
    c->dec.state = QS_ST_NORMAL;
    c->dec.stop_target_m = -1.0;
    c->own_ai_ok = 1;          /* no AI running = raw strong-shaking rule only */
}

/* A warning from another QuakeStop car (W2): it felt the shaking and its AI
 * confirmed it. It is the roadside/peer vote, never the official one, so a
 * single car can make others slow down (WARN) but never stop them alone. */
static void on_peer(struct qs_core *c, const struct qs_msg_alert *a, uint64_t now)
{
    if (a->cancel || a->pred_intensity < QS_INTENSITY_WARN) return;   /* peers cannot cancel */
    c->peer_warnings++;
    if (a->pred_intensity >= QS_INTENSITY_STOP)
        c->dec.vote_ms[QS_SRC_ROADSIDE] = now;
    /* where the quake is, is unknown: assume the shaking can come soon */
    uint64_t eta = now + QS_PEER_ETA_MS;
    if (c->dec.s_arrival_abs_ms == 0 || eta < c->dec.s_arrival_abs_ms)
        c->dec.s_arrival_abs_ms = eta;
    c->peer_until_ms = now + QS_PEER_HOLD_MS;
    if (c->dec.state == QS_ST_NORMAL || c->dec.state == QS_ST_CANCEL ||
        c->dec.state == QS_ST_RESUME) {
        if (!c->dec.pred_intensity) c->dec.pred_intensity = a->pred_intensity;
        set_state(c, QS_ST_WARN, QS_R_PEER_WARNING, now);
    }
}

void qs_core_on_alert(struct qs_core *c, const struct qs_msg_alert *a, uint64_t now)
{
    if (a->peer) { on_peer(c, a, now); return; }
    if (a->cancel) {
        if (a->event_id == c->dec.event_id &&
            (c->dec.state == QS_ST_WARN || c->dec.state == QS_ST_STOPPING)) {
            c->dec.vote_ms[QS_SRC_OFFICIAL] = 0;
            set_state(c, QS_ST_CANCEL, QS_R_CANCEL_MSG, now);
        }
        return;
    }
    if (a->pred_intensity < QS_INTENSITY_WARN) return;    /* too weak to act */

    c->dec.event_id = a->event_id;
    c->dec.pred_intensity = a->pred_intensity;
    /* keep the earliest predicted arrival if several warnings come in */
    if (c->dec.s_arrival_abs_ms == 0 || a->s_arrival_abs_ms < c->dec.s_arrival_abs_ms)
        c->dec.s_arrival_abs_ms = a->s_arrival_abs_ms;
    if (a->pred_intensity >= QS_INTENSITY_STOP)
        c->dec.vote_ms[QS_SRC_OFFICIAL] = now;

    if (c->dec.state == QS_ST_NORMAL || c->dec.state == QS_ST_CANCEL ||
        c->dec.state == QS_ST_RESUME)
        set_state(c, QS_ST_WARN, QS_R_ALERT_ACCEPTED, now);
}

void qs_core_on_shake(struct qs_core *c, const struct qs_msg_shake *s, uint64_t now)
{
    if (s->stale) {                       /* frozen data never votes */
        if (s->source == QS_SRC_OWN_IMU) c->own_strong_now = 0;
        return;
    }
    int strong = s->level >= 2;
    if (s->source == QS_SRC_ROADSIDE && strong)
        c->dec.vote_ms[QS_SRC_ROADSIDE] = now;
    if (s->source == QS_SRC_OWN_IMU) {
        c->own_strong_now = strong;
        if (strong) {
            c->last_strong_shake_ms = now;
            /* no AI (never heard, or silent too long): raw strong-shaking rule */
            int ai_alive = c->last_ai_ms && now - c->last_ai_ms <= QS_AI_STALE_MS;
            c->own_ai_ok = !ai_alive || c->ai_quake;
            /* very strong shaking counts whatever the AI says (design §8.4) */
            if (c->own_ai_ok || s->peak_g >= 0.5f)
                c->dec.vote_ms[QS_SRC_OWN_IMU] = now;
            else
                c->ai_blocked++;
        }
    }
}

void qs_core_on_ai(struct qs_core *c, const struct qs_msg_ai *m, uint64_t now)
{
    c->last_ai_ms = now;
    c->ai_quake = m->is_quake ? 1 : 0;
    c->own_ai_ok = c->ai_quake;
    /* the AI confirms while the car is already shaking hard: vote now */
    if (c->ai_quake && c->own_strong_now)
        c->dec.vote_ms[QS_SRC_OWN_IMU] = now;
}

/* Deceleration allowed now: gentle, or firm only if the follower is far. */
static float allowed_decel(const struct qs_car *car)
{
    float gap = (float)(car->pos_m - car->follower_pos_m);
    float gap_s = car->follower_speed_mps > 0.5f ? gap / car->follower_speed_mps : 99.0f;
    return gap_s > QS_FOLLOWER_GAP_S ? QS_DECEL_FIRM : QS_DECEL_GENTLE;
}

const char *qs_plan_name(uint32_t p)
{
    static const char *n[QS_PLAN_COUNT] = {
        "-", "kerb spot (R7)", "stop before structure (R2)", "drive off bridge (R3)",
        "crawl and stop in lane on bridge (R3)", "tunnel: continue to exit +100 m (R4)",
        "pass overpass first (R5)", "no spot in time: stop in lane (R7)", "baseline policy" };
    return p < QS_PLAN_COUNT ? n[p] : "?";
}

/* Seconds until the predicted S-wave; 0 if unknown or already arrived. */
static double time_left_s(const struct qs_core *c, uint64_t now)
{
    if (!c->dec.s_arrival_abs_ms || c->dec.s_arrival_abs_ms <= now) return 0.0;
    return (double)(c->dec.s_arrival_abs_ms - now) / 1000.0;
}

/* A kerb spot at or after `from`, else the first free in-lane position. */
static double spot_or_lane(const struct qs_route *r, double from, uint32_t *plan, uint32_t lane_plan)
{
    double s = qs_route_free_spot(r, from, from + 300.0);
    if (s >= 0) return s;
    *plan = lane_plan;
    return qs_route_first_free(r, from);
}

/* Stop target just before a structure: step back out of any junction zone
 * there, as long as braking (allowed level) can still reach it. */
static double before_target(const struct qs_route *r, const struct qs_car *car, double limit)
{
    double v = car->speed_mps;
    double min_reach = car->pos_m + v * v / (2.0 * allowed_decel(car));
    double t = qs_route_last_free(r, limit, min_reach, QS_STOP_MARGIN_M);
    return t >= 0 ? t : limit;
}

#if QS_KEEP_SPEED_IN_ZONES
/* R8: end of the no-stop zone the car is in, or -1 if it is not in one. */
static double zone_exit(const struct qs_route *r, double pos)
{
    if (!r || !qs_route_no_stop(r, pos)) return -1.0;
    return qs_route_first_free(r, pos);
}

/* R8b: strong shaking felt now or in the last 10 s, and the car is on a bridge
 * deck or will reach one before gentle braking could bring it down to 20 km/h
 * (so it arrives on the deck slow, not at the speed it had in the approach). */
static int on_shaking_bridge(const struct qs_core *c, const struct qs_car *car, uint64_t now)
{
    if (!QS_BRIDGE_SHAKE_SLOW || !c->route || c->policy != QS_POL_QUAKESTOP) return 0;
    const struct qs_segment *g = qs_route_segment_at(c->route, car->pos_m);
    if (!g || g->type != QS_SEG_BRIDGE) {
        const struct qs_segment *nx = qs_route_next_structure(c->route, car->pos_m);
        double v = car->speed_mps, vb = QS_BRIDGE_SHAKE_MPS;
        double reach = v > vb ? (v * v - vb * vb) / (2.0 * QS_DECEL_GENTLE) : 0.0;
        if (!nx || nx->type != QS_SEG_BRIDGE || nx->start_m - car->pos_m > reach + 5.0) return 0;
    }
    return c->own_strong_now ||
           (c->last_strong_shake_ms && now - c->last_strong_shake_ms < HOLD_CALM_MS);
}

/* R8 speed inside a no-stop zone: keep it, except on a shaking bridge (R8b). */
static float zone_speed(const struct qs_core *c, const struct qs_car *car, uint64_t now)
{
    return on_shaking_bridge(c, car, now) ? fminf(car->speed_mps, QS_BRIDGE_SHAKE_MPS)
                                          : car->speed_mps;
}
#endif

/* Stop-place planner (design §7, rules R2-R8). Returns a route position, or
 * -1 = "stop in lane as soon as follower-safe braking allows". */
static double plan_stop(struct qs_core *c, const struct qs_car *car, uint64_t now)
{
    const struct qs_route *r = c->route;
    double v = car->speed_mps, pos = car->pos_m;
    double earliest = pos + v * v / (2.0 * QS_DECEL_GENTLE);

    if (c->policy == QS_POL_STOP_IN_LANE) { c->plan = QS_PLAN_BASELINE; return -1.0; }
    if (c->policy == QS_POL_PULL_OVER || !r) {
        /* nearest kerb or shoulder, ignores structures */
        c->plan = QS_PLAN_BASELINE;
        if (r) for (int i = 0; i < r->nspot; i++)
            if (r->spot_m[i] >= earliest && r->spot_m[i] <= earliest + 100.0) return r->spot_m[i];
        return earliest;
    }

    double T = time_left_s(c, now);
    double lo, hi;
    const struct qs_segment *here = qs_route_segment_at(r, pos);
    int here_type = here ? here->type : QS_SEG_ROAD;

#if QS_KEEP_SPEED_IN_ZONES
    /* R8: in a no-stop zone, keep the speed to the end of the zone, then stop
     * at the first place gentle braking reaches after it. */
    double exit_m = zone_exit(r, pos);
    if (exit_m >= 0) {
        c->plan = here_type == QS_SEG_BRIDGE   ? QS_PLAN_DRIVE_OFF_BRIDGE
                : here_type == QS_SEG_TUNNEL   ? QS_PLAN_TUNNEL_EXIT
                : here_type == QS_SEG_OVERPASS ? QS_PLAN_PASS_OVERPASS : QS_PLAN_KERB_SPOT;
        uint32_t lane_plan = c->plan == QS_PLAN_KERB_SPOT ? QS_PLAN_IN_LANE : c->plan;
        return spot_or_lane(r, exit_m + v * v / (2.0 * QS_DECEL_GENTLE), &c->plan, lane_plan);
    }
#endif
    if (here_type == QS_SEG_BRIDGE) {                                   /* R3 */
        qs_route_zone(here, &lo, &hi);
        double t_clear = v > 0.5 ? (hi - pos) / v : 1e9;
        if (t_clear + QS_DRIVE_OFF_MARGIN_S < T && !c->own_strong_now) {
            c->plan = QS_PLAN_DRIVE_OFF_BRIDGE;
            return spot_or_lane(r, hi > earliest ? hi : earliest, &c->plan, QS_PLAN_DRIVE_OFF_BRIDGE);
        }
        c->plan = QS_PLAN_CRAWL_IN_LANE;
        return -1.0;
    }
    if (here_type == QS_SEG_TUNNEL) {                                   /* R4 */
        qs_route_zone(here, &lo, &hi);
        c->plan = QS_PLAN_TUNNEL_EXIT;
        return spot_or_lane(r, hi > earliest ? hi : earliest, &c->plan, QS_PLAN_TUNNEL_EXIT);
    }
    if (here_type == QS_SEG_OVERPASS) {                                 /* R5 */
        qs_route_zone(here, &lo, &hi);
        c->plan = QS_PLAN_PASS_OVERPASS;
        return spot_or_lane(r, hi > earliest ? hi : earliest, &c->plan, QS_PLAN_PASS_OVERPASS);
    }

    /* On plain road (or a junction): look at the next structure ahead. */
    const struct qs_segment *next = qs_route_next_structure(r, pos);
    double limit = 1e18;                         /* stop no further than this */
    if (next) {
        qs_route_zone(next, &lo, &hi);
        limit = lo - QS_STOP_MARGIN_M;
        double stop_dist = v * v / (2.0 * allowed_decel(car));
        if (pos + stop_dist > limit && pos + stop_dist < lo - 0.5) {
            /* inside the aiming margin but still before the zone: stop now */
            c->plan = QS_PLAN_BEFORE_STRUCTURE;
            return -1.0;
        }
        if (pos + stop_dist > limit) {
            /* Too close to stop before it: apply the rule for being on it. */
#if QS_KEEP_SPEED_IN_ZONES
            c->plan = next->type == QS_SEG_BRIDGE ? QS_PLAN_DRIVE_OFF_BRIDGE
                    : next->type == QS_SEG_TUNNEL ? QS_PLAN_TUNNEL_EXIT : QS_PLAN_PASS_OVERPASS;
            return spot_or_lane(r, qs_route_first_free(r, hi) + v * v / (2.0 * QS_DECEL_GENTLE),
                                &c->plan, c->plan);
#endif
            if (next->type == QS_SEG_BRIDGE) {
                double t_clear = v > 0.5 ? (hi - pos) / v : 1e9;
                if (t_clear + QS_DRIVE_OFF_MARGIN_S < T && !c->own_strong_now) {
                    c->plan = QS_PLAN_DRIVE_OFF_BRIDGE;
                    return spot_or_lane(r, hi, &c->plan, QS_PLAN_DRIVE_OFF_BRIDGE);
                }
                c->plan = QS_PLAN_CRAWL_IN_LANE;
                return -1.0;
            }
            c->plan = next->type == QS_SEG_TUNNEL ? QS_PLAN_TUNNEL_EXIT : QS_PLAN_PASS_OVERPASS;
            return spot_or_lane(r, hi, &c->plan, c->plan);
        }
        if (earliest > limit) {                  /* only firm braking stops before it */
            c->plan = QS_PLAN_BEFORE_STRUCTURE;
            return before_target(r, car, limit);
        }
    }

    /* R6/R7: first allowed kerb spot before the next structure, if reachable in time. */
    double win = earliest + 300.0 < limit ? earliest + 300.0 : limit;
    double s = qs_route_free_spot(r, earliest, win);
    double roll = v > QS_WARN_SPEED_MPS ? QS_WARN_SPEED_MPS : (v > 1.0 ? v : 1.0);
    double reach_s = s >= 0 ? (s - pos) / roll : 1e9;
    double limit_s = T > 0 ? T + 5.0 : 15.0;    /* shaking already: allow a short roll */
    if (s >= 0 && reach_s <= limit_s) { c->plan = QS_PLAN_KERB_SPOT; return s; }
    double lane = qs_route_first_free(r, earliest);   /* only junction zones remain here */
    if (lane > limit) {                          /* no free place before the structure */
        c->plan = QS_PLAN_BEFORE_STRUCTURE;
        return before_target(r, car, limit);
    }
    /* a kerb spot just past the in-lane point beats blocking the lane */
    if (s >= 0 && s - lane <= 50.0) { c->plan = QS_PLAN_KERB_SPOT; return s; }
    c->plan = QS_PLAN_IN_LANE;
    return lane;            /* aim at the free point itself (braking harder could stop short in a zone) */
}

struct qs_cmd qs_core_tick(struct qs_core *c, const struct qs_car *car, uint64_t now)
{
    struct qs_cmd cmd = { .target_speed_mps = -1.0f };   /* -1 = no override */
    int nvotes = votes(c, now);

    switch (c->dec.state) {
    case QS_ST_NORMAL:
        if (c->own_strong_now && vote_valid(c, QS_SRC_OWN_IMU, now)) {
            set_state(c, QS_ST_STOPPING, QS_R_OWN_STRONG_SHAKING, now);   /* blind zone */
            c->dec.stop_target_m = plan_stop(c, car, now);
        }
        break;

    case QS_ST_WARN:
        if (nvotes >= 2 || (c->own_strong_now && vote_valid(c, QS_SRC_OWN_IMU, now))) {
            set_state(c, QS_ST_STOPPING, nvotes >= 2 ? QS_R_CONFIRMED_2OF3
                                                     : QS_R_OWN_STRONG_SHAKING, now);
            c->dec.stop_target_m = plan_stop(c, car, now);
        } else if (c->dec.s_arrival_abs_ms && now > c->dec.s_arrival_abs_ms + QS_CANCEL_MARGIN_MS &&
                   now > c->peer_until_ms) {
            set_state(c, QS_ST_CANCEL, QS_R_CANCEL_TIMEOUT, now);
        }
        break;

    case QS_ST_STOPPING:
        /* R3: shaking started while driving off a bridge -> the deck ahead may be gone
         * (replaced by R8: the car keeps going until it is off the bridge) */
        if (!QS_KEEP_SPEED_IN_ZONES && c->plan == QS_PLAN_DRIVE_OFF_BRIDGE && c->own_strong_now && c->route) {
            const struct qs_segment *g = qs_route_segment_at(c->route, car->pos_m);
            if (g && g->type == QS_SEG_BRIDGE) {
                c->plan = QS_PLAN_CRAWL_IN_LANE;
                c->dec.stop_target_m = -1.0;
            }
        }
        if (car->speed_mps <= STOPPED_MPS) set_state(c, QS_ST_HOLD, QS_R_STOPPED, now);
        break;

    case QS_ST_HOLD:
        /* calm = no strong shaking for HOLD_CALM_MS (works with or without a sensor) */
        if (!c->own_strong_now &&
            (c->last_strong_shake_ms == 0 || now - c->last_strong_shake_ms >= HOLD_CALM_MS) &&
            now - c->dec.state_since_ms >= HOLD_CALM_MS)
            set_state(c, QS_ST_LEAVE_READY, QS_R_SHAKING_ENDED, now);
        break;

    case QS_ST_LEAVE_READY:
        if (now - c->dec.state_since_ms >= LEAVE_READY_MS)
            set_state(c, QS_ST_RESUME, QS_R_ROUTE_CLEAR, now);
        break;

    case QS_ST_RESUME:
        if (now - c->dec.state_since_ms >= RESUME_CALM_MS)
            set_state(c, QS_ST_NORMAL, QS_R_NONE, now);
        break;

    case QS_ST_CANCEL:
        memset(c->dec.vote_ms, 0, sizeof c->dec.vote_ms);
        c->dec.s_arrival_abs_ms = 0;
        c->dec.pred_intensity = 0;
        c->peer_until_ms = 0;
        c->dec.stop_target_m = -1.0;
        set_state(c, QS_ST_NORMAL, QS_R_CANCEL_TIMEOUT, now);
        break;
    }

    /* ---- command for the current state ---- */
    switch (c->dec.state) {
    case QS_ST_WARN: {
        cmd.hazards = 1;
        cmd.target_speed_mps = fminf(car->speed_mps, QS_WARN_SPEED_MPS);   /* R1: never faster */
        cmd.max_decel_mps2 = QS_DECEL_GENTLE;
#if QS_KEEP_SPEED_IN_ZONES
        if (c->policy == QS_POL_QUAKESTOP && zone_exit(c->route, car->pos_m) >= 0) {   /* R8 */
            cmd.target_speed_mps = zone_speed(c, car, now);                          /* R8b */
            break;
        }
#endif
        /* R2: do not enter a bridge, tunnel or underpass while warned. */
        const struct qs_segment *here = c->route ? qs_route_segment_at(c->route, car->pos_m) : NULL;
        const struct qs_segment *next = c->route && c->policy == QS_POL_QUAKESTOP
                                        ? qs_route_next_structure(c->route, car->pos_m) : NULL;
        double lo, hi;
        if (here && here->type == QS_SEG_TUNNEL)                           /* R4: keep going */
            cmd.target_speed_mps = fminf(car->speed_mps, QS_TUNNEL_MPS);
        else if (here && here->type == QS_SEG_BRIDGE && qs_route_zone(here, &lo, &hi)) {
            /* R3 early: keep speed if the car can still get off in time, else crawl */
            double v = car->speed_mps, T = time_left_s(c, now);
            double t_clear = v > 0.5 ? (hi - car->pos_m) / v : 1e9;
            cmd.target_speed_mps = (t_clear + QS_DRIVE_OFF_MARGIN_S < T && !c->own_strong_now)
                                   ? car->speed_mps : fminf(car->speed_mps, QS_CRAWL_MPS);
        }
        else if (next && qs_route_zone(next, &lo, &hi)) {
            double d = before_target(c->route, car, lo - QS_STOP_MARGIN_M) - car->pos_m;
            double v = car->speed_mps;
            if (d <= 0.5) {
                if (v < 3.0f && car->pos_m < lo) {                       /* at the line: hold */
                    cmd.target_speed_mps = 0.0f;
                    cmd.max_decel_mps2 = allowed_decel(car);
                }
            } else {
                double need = v * v / (2.0 * d);
                /* brake to wait before it only if follower-safe braking can do it;
                 * otherwise do not crawl into its mouth: R3/R4 apply once on it */
                if (need >= 0.8 * QS_DECEL_GENTLE && need <= allowed_decel(car)) {
                    cmd.target_speed_mps = 0.0f;
                    cmd.max_decel_mps2 = fmaxf((float)need, 0.5f);
                }
            }
        }
        break;
    }
    case QS_ST_STOPPING: {
        cmd.hazards = 1;
        cmd.pull_to_kerb = 1;
#if QS_KEEP_SPEED_IN_ZONES
        if (c->policy == QS_POL_QUAKESTOP && zone_exit(c->route, car->pos_m) >= 0 &&
            car->speed_mps > 0.1f) {                                          /* R8 */
            cmd.target_speed_mps = fmaxf(zone_speed(c, car, now), QS_CRAWL_MPS);   /* R8b */
            cmd.max_decel_mps2 = QS_DECEL_GENTLE;
            break;
        }
#endif
        double target = c->dec.stop_target_m;
        if (target > car->pos_m + 0.5) {
            /* brake so that we arrive at the target: v^2 = 2 a d, aiming a little
             * short because the car slides about 1 m past a braking command */
            double d = target - car->pos_m - QS_AIM_SHORT_M;
            if (d < 0.5) d = 0.5;
            double need = (double)car->speed_mps * car->speed_mps / (2.0 * d);
            if (need < 0.8 * QS_DECEL_GENTLE) {
                /* still far: roll on. R3 keeps speed (never faster), R4 caps
                 * at 40 km/h in a tunnel, otherwise 30 km/h. */
                float cap = c->plan == QS_PLAN_DRIVE_OFF_BRIDGE ? car->speed_mps
                          : c->plan == QS_PLAN_TUNNEL_EXIT     ? QS_TUNNEL_MPS
                                                               : QS_WARN_SPEED_MPS;
#if QS_KEEP_SPEED_IN_ZONES
                if (on_shaking_bridge(c, car, now)) cap = fminf(cap, QS_BRIDGE_SHAKE_MPS);   /* R8b */
#endif
                cmd.target_speed_mps = fminf(car->speed_mps, cap);
                /* R4/R5 require moving on: keep at least a crawl while still rolling */
                if ((c->plan == QS_PLAN_TUNNEL_EXIT || c->plan == QS_PLAN_PASS_OVERPASS) &&
                    car->speed_mps > 0.1f && cmd.target_speed_mps < QS_CRAWL_MPS)
                    cmd.target_speed_mps = QS_CRAWL_MPS;
                cmd.max_decel_mps2 = QS_DECEL_GENTLE;
            } else {
                cmd.target_speed_mps = 0.0f;
                cmd.max_decel_mps2 = fminf((float)need, allowed_decel(car));
            }
        } else {
            cmd.target_speed_mps = 0.0f;
            cmd.max_decel_mps2 = c->policy == QS_POL_STOP_IN_LANE ? QS_DECEL_FIRM
                                                                  : allowed_decel(car);
        }
        break;
    }
    case QS_ST_HOLD:
    case QS_ST_LEAVE_READY:
        cmd.hazards = 1;
        cmd.park_brake = 1;
        cmd.doors_unlocked = 1;
        cmd.target_speed_mps = 0.0f;
        cmd.max_decel_mps2 = QS_DECEL_GENTLE;
        break;
    case QS_ST_RESUME:
        cmd.hazards = 1;
        cmd.target_speed_mps = QS_CRAWL_MPS * 2.0f;   /* <= 20 km/h */
        cmd.max_decel_mps2 = QS_DECEL_GENTLE;
        break;
    default:
        break;
    }
    c->dec.last_cmd = cmd;
    return cmd;
}
