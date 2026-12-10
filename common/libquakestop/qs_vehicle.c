/*
 * qs_vehicle.c — simple longitudinal car model plus a following car.
 *
 * Our car: tracks the commanded target speed, never braking harder than
 * the command's max_decel and never accelerating faster than 1.5 m/s^2.
 * Follower: Intelligent Driver Model, perceiving our speed with a 1 s
 * delay, desired 2 s headway, braking at most 4 m/s^2 (design §10).
 * We log the smallest gap and
 * whether a rear-end collision happened.
 */
#include <math.h>
#include <string.h>
#include "qs_lib.h"

#define ACCEL_MAX        1.5f    /* m/s^2, normal acceleration          */
#define FOLLOWER_BRAKE   4.0f    /* m/s^2                                */
#define FOLLOWER_ACCEL   1.5f
#define CAR_LENGTH_M     4.5
#define IDM_S0           2.0f    /* m, minimum standstill gap            */
#define IDM_T            QS_FOLLOWER_GAP_S   /* s, desired time headway   */
#define IDM_B            2.0f    /* m/s^2, comfortable braking           */

static float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }

void qs_vehicle_init(struct qs_vehicle *v, double pos_m, float speed_mps, float follower_gap_s)
{
    memset(v, 0, sizeof(*v));
    v->car.pos_m = pos_m;
    v->car.speed_mps = speed_mps;
    v->car.follower_speed_mps = speed_mps;
    v->car.follower_pos_m = pos_m - CAR_LENGTH_M - follower_gap_s * speed_mps;
    v->cruise_mps = speed_mps;
    for (int i = 0; i < QS_FOLLOWER_DELAY_TICKS; i++) v->lead_hist[i] = speed_mps;
    v->min_gap_m = (float)(v->car.pos_m - v->car.follower_pos_m - CAR_LENGTH_M);
}

void qs_vehicle_restore(struct qs_vehicle *v, const struct qs_car *car)
{
    v->car = *car;
    /* the follower's 1 s memory must match the restored speed, not the start speed */
    for (int i = 0; i < QS_FOLLOWER_DELAY_TICKS; i++) v->lead_hist[i] = car->speed_mps;
    v->min_gap_m = (float)(car->pos_m - car->follower_pos_m - CAR_LENGTH_M);
}

void qs_vehicle_step(struct qs_vehicle *v, const struct qs_cmd *cmd, float dt_s)
{
    struct qs_car *c = &v->car;

    /* ---- our car ---- */
    float target = v->cruise_mps;
    float max_dec = QS_DECEL_FIRM;
    if (cmd && cmd->target_speed_mps >= 0.0f) {
        target = cmd->target_speed_mps;
        max_dec = cmd->max_decel_mps2 > 0.0f ? cmd->max_decel_mps2 : QS_DECEL_GENTLE;
    }
    if (cmd) {
        c->hazards = cmd->hazards;
        c->park_brake = cmd->park_brake;
        c->doors_unlocked = cmd->doors_unlocked;
    }
    if (c->park_brake) target = 0.0f;

    /* simple speed controller: reach target within ~1 s, within limits */
    float a = (target - c->speed_mps) / 1.0f;
    a = clampf(a, -max_dec, ACCEL_MAX);
    c->accel_mps2 = a;
    c->speed_mps += a * dt_s;
    if (c->speed_mps < 0.0f) c->speed_mps = 0.0f;
    if (c->park_brake && c->speed_mps < 0.3f) c->speed_mps = 0.0f;
    c->pos_m += c->speed_mps * dt_s;

    /* ---- follower: sees our speed 1 s late ---- */
    float lead_seen = v->lead_hist[v->hist_i];
    v->lead_hist[v->hist_i] = c->speed_mps;
    v->hist_i = (v->hist_i + 1) % QS_FOLLOWER_DELAY_TICKS;

    /* Intelligent Driver Model (Treiber, Hennecke & Helbing, 2000), using
     * the leader speed the follower perceived 1 s ago. */
    float gap = (float)(c->pos_m - c->follower_pos_m - CAR_LENGTH_M);
    float fv = c->follower_speed_mps;
    float v0 = v->cruise_mps > 1.0f ? v->cruise_mps : 1.0f;
    float s_star = IDM_S0 + fv * IDM_T + fv * (fv - lead_seen) / (2.0f * sqrtf(FOLLOWER_ACCEL * IDM_B));
    if (s_star < IDM_S0) s_star = IDM_S0;
    float s = gap > 0.1f ? gap : 0.1f;
    float ratio = fv / v0;
    float fa = FOLLOWER_ACCEL * (1.0f - ratio * ratio * ratio * ratio - (s_star / s) * (s_star / s));
    fa = clampf(fa, -FOLLOWER_BRAKE, FOLLOWER_ACCEL);
    c->follower_speed_mps += fa * dt_s;
    if (c->follower_speed_mps < 0.0f) c->follower_speed_mps = 0.0f;
    c->follower_pos_m += c->follower_speed_mps * dt_s;

    gap = (float)(c->pos_m - c->follower_pos_m - CAR_LENGTH_M);
    if (gap < v->min_gap_m) v->min_gap_m = gap;
    if (gap <= 0.0f) {                      /* collision: stop the follower */
        v->rear_end = 1;
        c->follower_pos_m = c->pos_m - CAR_LENGTH_M;
        c->follower_speed_mps = c->speed_mps;
    }
}
