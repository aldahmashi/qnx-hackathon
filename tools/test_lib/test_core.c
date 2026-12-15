/*
 * Host unit tests for libquakestop (plain gcc, no QNX).
 *   make -C tools/test_lib
 * Each test simulates the car at 10 ms ticks and checks the outcome.
 */
#include <stdio.h>
#include <string.h>
#include "qs_lib.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct run {
    struct qs_route route;
    struct qs_vehicle v;
    struct qs_core core;
    uint64_t now;
};

static void setup(struct run *r, uint32_t policy, float kmh, float gap_s)
{
    qs_route_straight(&r->route, 5000.0);
    qs_vehicle_init(&r->v, 100.0, kmh / 3.6f, gap_s);
    qs_core_init(&r->core, &r->route, policy);
    r->now = 1000000;
}

static void tick(struct run *r, int n)
{
    for (int i = 0; i < n; i++) {
        r->now += QS_TICK_MS;
        struct qs_cmd cmd = qs_core_tick(&r->core, &r->v.car, r->now);
        qs_vehicle_step(&r->v, &cmd, QS_TICK_MS / 1000.0f);
    }
}

static struct qs_msg_alert alert(uint64_t now, float intensity, uint32_t s_after_ms)
{
    struct qs_msg_alert a = { .type = QS_MSG_ALERT, .event_id = 7, .recv_ms = now,
                              .origin_ms = now, .magnitude = 6.8f,
                              .pred_intensity = intensity,
                              .s_arrival_abs_ms = now + s_after_ms };
    return a;
}

static void test_warn_then_confirm_stops(void)
{
    printf("S1: warning + own strong shaking -> stop, follower safe\n");
    struct run r; setup(&r, QS_POL_QUAKESTOP, 60.0f, 2.0f);
    struct qs_msg_alert a = alert(r.now, 5.0f, 10000);
    qs_core_on_alert(&r.core, &a, r.now);
    tick(&r, 1);
    CHECK(r.core.dec.state == QS_ST_WARN, "state %s, want WARN", qs_state_name(r.core.dec.state));
    CHECK(r.v.car.hazards == 1, "hazards not on after one tick");

    tick(&r, 300);   /* 3 s later, own sensor feels strong shaking */
    struct qs_msg_shake s = { .type = QS_MSG_SHAKE, .source = QS_SRC_OWN_IMU, .level = 2, .peak_g = 0.3f, .t_ms = r.now };
    qs_core_on_shake(&r.core, &s, r.now);
    tick(&r, 1);
    CHECK(r.core.dec.state == QS_ST_STOPPING, "state %s, want STOPPING", qs_state_name(r.core.dec.state));

    tick(&r, 3000);  /* 30 s */
    CHECK(r.core.dec.state == QS_ST_HOLD || r.core.dec.state == QS_ST_LEAVE_READY,
          "state %s, want HOLD", qs_state_name(r.core.dec.state));
    CHECK(r.v.car.speed_mps < 0.1f, "speed %.2f, want 0", r.v.car.speed_mps);
    CHECK(!r.v.rear_end, "rear-end collision (min gap %.1f m)", r.v.min_gap_m);
    printf("  stopped at %.1f m, min follower gap %.1f m, final state %s\n",
           r.v.car.pos_m, r.v.min_gap_m, qs_state_name(r.core.dec.state));
}

static void test_single_warning_no_full_stop_then_cancel(void)
{
    printf("S7: one unconfirmed warning -> WARN only, then cancel\n");
    struct run r; setup(&r, QS_POL_QUAKESTOP, 60.0f, 2.0f);
    struct qs_msg_alert a = alert(r.now, 5.0f, 8000);
    qs_core_on_alert(&r.core, &a, r.now);
    tick(&r, 500);
    CHECK(r.core.dec.state == QS_ST_WARN, "state %s, want WARN", qs_state_name(r.core.dec.state));
    CHECK(r.v.car.speed_mps > QS_WARN_SPEED_MPS - 0.5f, "car stopped on a single warning");
    tick(&r, 1000);  /* past ETA + margin */
    CHECK(r.core.dec.state == QS_ST_NORMAL, "state %s, want NORMAL after cancel", qs_state_name(r.core.dec.state));
}

static void test_blind_zone(void)
{
    printf("S6: no warning, strong own shaking -> stop\n");
    struct run r; setup(&r, QS_POL_QUAKESTOP, 50.0f, 2.5f);
    struct qs_msg_shake s = { .type = QS_MSG_SHAKE, .source = QS_SRC_OWN_IMU, .level = 2, .peak_g = 0.6f, .t_ms = r.now };
    qs_core_on_shake(&r.core, &s, r.now);
    tick(&r, 1);
    CHECK(r.core.dec.state == QS_ST_STOPPING, "state %s, want STOPPING", qs_state_name(r.core.dec.state));
    tick(&r, 3000);
    CHECK(r.v.car.speed_mps < 0.1f, "speed %.2f, want 0", r.v.car.speed_mps);
}

static struct qs_msg_shake shake(uint64_t now, float peak)
{
    struct qs_msg_shake s = { .type = QS_MSG_SHAKE, .source = QS_SRC_OWN_IMU,
                              .level = peak >= 0.10f ? 2 : peak >= 0.02f ? 1 : 0, .peak_g = peak, .t_ms = now };
    return s;
}

static void ai_says(struct run *r, int quake)
{
    struct qs_msg_ai m = { .type = QS_MSG_AI, .is_quake = (uint16_t)quake, .score = quake ? 0.9f : 0.1f, .t_ms = r->now };
    qs_core_on_ai(&r->core, &m, r->now);
}

static void test_ai_gate(void)
{
    printf("AI1: pothole (0.3 g), AI says road -> no stop; AI silent > 3 s -> raw rule again\n");
    struct run r; setup(&r, QS_POL_QUAKESTOP, 50.0f, 2.5f);
    ai_says(&r, 0);
    for (int i = 0; i < 5; i++) {                  /* 1 s of strong road shaking */
        struct qs_msg_shake s = shake(r.now, 0.3f);
        qs_core_on_shake(&r.core, &s, r.now);
        ai_says(&r, 0);
        tick(&r, 20);
    }
    CHECK(r.core.dec.state == QS_ST_NORMAL, "state %s, want NORMAL (AI said road)", qs_state_name(r.core.dec.state));
    CHECK(r.core.ai_blocked == 5, "ai_blocked %u, want 5", r.core.ai_blocked);
    tick(&r, (QS_AI_STALE_MS + 100) / QS_TICK_MS); /* AI goes silent (crashed) */
    struct qs_msg_shake s = shake(r.now, 0.3f);
    qs_core_on_shake(&r.core, &s, r.now);
    tick(&r, 1);
    CHECK(r.core.dec.state == QS_ST_STOPPING, "state %s, want STOPPING (no AI -> raw rule)", qs_state_name(r.core.dec.state));

    printf("AI2: strong shaking, AI confirms 1 s later -> stop at the confirmation\n");
    setup(&r, QS_POL_QUAKESTOP, 50.0f, 2.5f);
    ai_says(&r, 0);
    for (int i = 0; i < 10; i++) {
        struct qs_msg_shake s2 = shake(r.now, 0.2f);
        qs_core_on_shake(&r.core, &s2, r.now);
        ai_says(&r, i >= 5);
        tick(&r, 20);
        if (i == 4) CHECK(r.core.dec.state == QS_ST_NORMAL, "state %s before AI confirms", qs_state_name(r.core.dec.state));
    }
    CHECK(r.core.dec.state == QS_ST_STOPPING, "state %s, want STOPPING after AI confirms", qs_state_name(r.core.dec.state));

    printf("AI3: very strong shaking (0.6 g) counts even if the AI says road\n");
    setup(&r, QS_POL_QUAKESTOP, 50.0f, 2.5f);
    ai_says(&r, 0);
    struct qs_msg_shake s3 = shake(r.now, 0.6f);
    qs_core_on_shake(&r.core, &s3, r.now);
    tick(&r, 1);
    CHECK(r.core.dec.state == QS_ST_STOPPING, "state %s, want STOPPING", qs_state_name(r.core.dec.state));

    printf("AI4: official warning + AI-confirmed own shaking = 2 votes -> stop\n");
    setup(&r, QS_POL_QUAKESTOP, 60.0f, 2.5f);
    struct qs_msg_alert a = alert(r.now, 5.0f, 5000);
    qs_core_on_alert(&r.core, &a, r.now);
    ai_says(&r, 1);
    struct qs_msg_shake s4 = shake(r.now, 0.15f);
    qs_core_on_shake(&r.core, &s4, r.now);
    tick(&r, 1);
    CHECK(r.core.dec.state == QS_ST_STOPPING, "state %s, want STOPPING", qs_state_name(r.core.dec.state));
}

/* The shipped model (qs_ai_weights.h) on fresh synthetic events, through the
 * same rule aid uses: every quake confirmed, most road events not. */
static void test_ai_model(void)
{
    printf("AI5: shipped model + rule on new synthetic events (%s)\n", qs_ai_model_info);
    static float buf[3000];
    struct qs_rng rng = { 99 };
    int quake_ok = 0, road_fa = 0, nq = 60, nr = 0;
    for (int kind = 0; kind < QS_SYN_COUNT; kind++) {
        int count = kind == QS_SYN_QUAKE ? nq : 20;
        for (int e = 0; e < count; e++) {
            memset(buf, 0, sizeof buf);
            float amp = kind == QS_SYN_QUAKE ? 0.1f + 0.5f * (float)qs_rng_u(&rng) : 0.1f + 0.6f * (float)qs_rng_u(&rng);
            qs_synth(&rng, kind, buf, 3000, QS_AI_HIST + 100, amp);
            struct qs_ai_vote v = { 0 };
            int fired = 0;
            for (int end = QS_AI_HIST; end <= 3000 && !fired; end += 20) {
                float wp = 0, f[QS_AI_NFEAT], p = 0;
                for (int i = end - QS_AI_WIN; i < end; i++) if ((buf[i] < 0 ? -buf[i] : buf[i]) > wp) wp = buf[i] < 0 ? -buf[i] : buf[i];
                if (wp >= QS_AI_FLOOR_G) { qs_ai_features(buf + end - QS_AI_HIST, f); p = qs_ai_predict(f); }
                fired = qs_ai_vote_update(&v, p, QS_AI_EVAL_MS) && wp >= 0.10f;
            }
            if (kind == QS_SYN_QUAKE) quake_ok += fired; else { nr++; road_fa += fired; }
        }
    }
    printf("  quakes confirmed %d/%d, road events with a stop vote %d/%d\n", quake_ok, nq, road_fa, nr);
    CHECK(quake_ok >= nq * 95 / 100, "only %d/%d quakes confirmed", quake_ok, nq);
    CHECK(road_fa <= nr / 10, "%d/%d road events would vote", road_fa, nr);
}

static void test_never_speeds_up(void)
{
    printf("R1: never speed up after a warning\n");
    struct run r; setup(&r, QS_POL_QUAKESTOP, 20.0f, 2.0f);   /* slower than WARN speed */
    struct qs_msg_alert a = alert(r.now, 5.0f, 10000);
    qs_core_on_alert(&r.core, &a, r.now);
    float v0 = r.v.car.speed_mps, vmax = 0;
    for (int i = 0; i < 500; i++) { tick(&r, 1); if (r.v.car.speed_mps > vmax) vmax = r.v.car.speed_mps; }
    CHECK(vmax <= v0 + 0.01f, "speed rose from %.2f to %.2f", v0, vmax);
}


/* ---------------- Stop-place rules (R2-R7) ---------------- */

static void setup_at(struct run *r, uint32_t policy, float kmh, float gap_s, double pos)
{
    /* caller has filled r->route */
    qs_vehicle_init(&r->v, pos, kmh / 3.6f, gap_s);
    qs_core_init(&r->core, &r->route, policy);
    r->now = 1000000;
}

static void road_with(struct run *r, double len, double spot_every)
{
    memset(&r->route, 0, sizeof r->route);
    strcpy(r->route.name, "test");
    qs_route_add_segment(&r->route, 0, len, QS_SEG_ROAD);
    for (double p = spot_every; p < len; p += spot_every) qs_route_add_spot(&r->route, p);
}

/* Warning + roadside confirmation = 2 of 3 votes -> STOPPING at once. */
static void confirmed_warning(struct run *r, uint32_t eta_ms)
{
    struct qs_msg_alert a = alert(r->now, 5.5f, eta_ms);
    qs_core_on_alert(&r->core, &a, r->now);
    struct qs_msg_shake rs = { .type = QS_MSG_SHAKE, .source = QS_SRC_ROADSIDE, .level = 2,
                               .peak_g = 0.2f, .t_ms = r->now };
    qs_core_on_shake(&r->core, &rs, r->now);
}

/* Run until stopped (max 60 s); returns max speed seen. */
static float run_to_stop(struct run *r)
{
    float vmax = 0;
    for (int i = 0; i < 6000; i++) {
        tick(r, 1);
        if (r->v.car.speed_mps > vmax) vmax = r->v.car.speed_mps;
        if (r->core.dec.state == QS_ST_HOLD) break;
    }
    return vmax;
}

static void report(const char *what, struct run *r)
{
    const struct qs_segment *z = qs_route_no_stop(&r->route, r->v.car.pos_m);
    printf("  %s: plan '%s', stopped at %.1f m%s, min follower gap %.1f m\n", what,
           qs_plan_name(r->core.plan), r->v.car.pos_m,
           z ? " (IN A NO-STOP ZONE)" : "", r->v.min_gap_m);
}

static void test_s2_stop_before_bridge(void)
{
    printf("S2: bridge ahead, 8 s warning -> stop before it, outside the fall zone\n");
    struct run r; road_with(&r, 5000, 100);           /* spots every 100 m */
    qs_route_add_segment(&r.route, 480, 800, QS_SEG_BRIDGE);
    setup_at(&r, QS_POL_QUAKESTOP, 60, 2.0f, 380);
    confirmed_warning(&r, 8000);
    float v0 = r.v.car.speed_mps, vmax = run_to_stop(&r);
    report("QuakeStop", &r);
    CHECK(r.core.dec.state == QS_ST_HOLD, "state %s, want HOLD", qs_state_name(r.core.dec.state));
    CHECK(r.v.car.pos_m < 480 - QS_FALL_ZONE_M, "stopped at %.1f m, inside the fall zone (< %.0f wanted)",
          r.v.car.pos_m, 480 - QS_FALL_ZONE_M);
    CHECK(vmax <= v0 + 0.01f, "sped up");
    CHECK(!r.v.rear_end, "rear-end collision");

    /* Baseline: plain pull-over picks the next kerb spot, which is on the bridge. */
    struct run b; road_with(&b, 5000, 100);
    qs_route_add_segment(&b.route, 480, 800, QS_SEG_BRIDGE);
    setup_at(&b, QS_POL_PULL_OVER, 60, 2.0f, 380);
    confirmed_warning(&b, 8000);
    run_to_stop(&b);
    report("pull-over baseline", &b);
    CHECK(qs_route_no_stop(&b.route, b.v.car.pos_m) != NULL,
          "baseline expected to stop on the bridge (test route is wrong)");
}

static void test_s2b_warn_does_not_enter(void)
{
    printf("S2b: warning only (no confirmation) -> wait before the bridge, cross after cancel\n");
    struct run r; road_with(&r, 5000, 50);
    qs_route_add_segment(&r.route, 500, 800, QS_SEG_BRIDGE);
    setup_at(&r, QS_POL_QUAKESTOP, 60, 2.0f, 300);
    struct qs_msg_alert a = alert(r.now, 5.0f, 15000);
    qs_core_on_alert(&r.core, &a, r.now);
    double maxpos_warn = 0;
    for (int i = 0; i < 1900 && r.core.dec.state == QS_ST_WARN; i++) {
        tick(&r, 1);
        if (r.v.car.pos_m > maxpos_warn) maxpos_warn = r.v.car.pos_m;
    }
    printf("  furthest point while warned: %.1f m (fall zone starts at 470 m)\n", maxpos_warn);
    CHECK(maxpos_warn < 470, "entered the fall zone while warned (%.1f m)", maxpos_warn);
    tick(&r, 4000);                                    /* cancel -> drives on */
    CHECK(r.v.car.pos_m > 800, "did not cross the bridge after cancel (%.1f m)", r.v.car.pos_m);
}

static void test_s3_drive_off_short_bridge(void)
{
    printf("S3: on a short bridge, enough time, no shaking -> drive off, stop after it\n");
    struct run r; road_with(&r, 5000, 50);
    qs_route_add_segment(&r.route, 500, 700, QS_SEG_BRIDGE);
    setup_at(&r, QS_POL_QUAKESTOP, 60, 2.0f, 650);
    confirmed_warning(&r, 8000);
    float v0 = r.v.car.speed_mps, vmax = run_to_stop(&r);
    report("QuakeStop", &r);
    CHECK(r.core.plan == QS_PLAN_DRIVE_OFF_BRIDGE, "plan '%s'", qs_plan_name(r.core.plan));
    CHECK(r.v.car.pos_m >= 700 + QS_FALL_ZONE_M, "stopped at %.1f m, not past the fall zone", r.v.car.pos_m);
    CHECK(vmax <= v0 + 0.01f, "sped up (%.2f > %.2f)", vmax, v0);
}

#if QS_KEEP_SPEED_IN_ZONES
/* R8: run until stopped, for up to `secs`; returns the lowest speed seen while
 * the car was still inside the zone that ends at `zone_end`. */
static float run_through_zone(struct run *r, int secs, double zone_end)
{
    float vmin = 1e9f;
    for (int i = 0; i < secs * 100 && r->core.dec.state != QS_ST_HOLD; i++) {
        tick(r, 1);
        if (r->v.car.pos_m < zone_end && r->v.car.speed_mps < vmin) vmin = r->v.car.speed_mps;
    }
    return vmin;
}

static void test_s4_long_bridge_crawl(void)
{
    printf("S4: on a long bridge, 3 s warning -> keep speed to the end of the bridge, stop after it (R8)\n");
    struct run r; road_with(&r, 5000, 50);
    qs_route_add_segment(&r.route, 500, 2500, QS_SEG_BRIDGE);
    setup_at(&r, QS_POL_QUAKESTOP, 60, 2.0f, 1000);
    float v0 = r.v.car.speed_mps;
    confirmed_warning(&r, 3000);
    float vmin = run_through_zone(&r, 200, 2500 + QS_FALL_ZONE_M);
    report("QuakeStop", &r);
    CHECK(r.core.plan == QS_PLAN_DRIVE_OFF_BRIDGE, "plan '%s'", qs_plan_name(r.core.plan));
    CHECK(r.v.car.pos_m >= 2500 + QS_FALL_ZONE_M, "stopped at %.1f m, still in the fall zone", r.v.car.pos_m);
    CHECK(vmin >= v0 - 0.2f, "slowed down on the bridge (%.1f km/h)", vmin * 3.6f);
    CHECK(!r.v.rear_end, "rear-end collision");

    printf("S4b: driving off a bridge, then shaking starts -> slow gently to 20 km/h, roll off, stop after (R8b)\n");
    struct run q; road_with(&q, 5000, 50);
    qs_route_add_segment(&q.route, 500, 900, QS_SEG_BRIDGE);
    setup_at(&q, QS_POL_QUAKESTOP, 60, 2.0f, 700);
    confirmed_warning(&q, 20000);
    tick(&q, 101);
    struct qs_msg_shake s = { .type = QS_MSG_SHAKE, .source = QS_SRC_OWN_IMU, .level = 2,
                              .peak_g = 0.3f, .t_ms = q.now };
    qs_core_on_shake(&q.core, &s, q.now);
    float vlast = 0, vprev = q.v.car.speed_mps, maxdec = 0;
    for (int i = 0; i < 6000 && q.core.dec.state != QS_ST_HOLD; i++) {
        tick(&q, 1);
        float d = (vprev - q.v.car.speed_mps) / (QS_TICK_MS / 1000.0f);
        if (q.v.car.speed_mps > 0.5f && d > maxdec) maxdec = d;
        vprev = q.v.car.speed_mps;
        if (q.v.car.pos_m > 880 && q.v.car.pos_m < 900) vlast = q.v.car.speed_mps;  /* last 20 m of deck */
    }
    report("QuakeStop", &q);
    printf("    speed on the last 20 m of the deck %.1f km/h, max braking %.2f m/s^2\n", vlast * 3.6f, maxdec);
    CHECK(q.core.plan == QS_PLAN_DRIVE_OFF_BRIDGE, "plan '%s', want drive off", qs_plan_name(q.core.plan));
    CHECK(q.v.car.pos_m >= 900 + QS_FALL_ZONE_M, "stopped at %.1f m, on the bridge", q.v.car.pos_m);
    CHECK(vlast > 0.5f && vlast <= QS_BRIDGE_SHAKE_MPS + 0.2f, "deck speed %.1f km/h, want <= 20 and moving", vlast * 3.6f);
    CHECK(maxdec <= QS_DECEL_GENTLE + 0.1f, "braked hard (%.2f m/s^2)", maxdec);

    printf("S4c: on a long bridge when shaking starts (no warning) -> 20 km/h, never stop on the deck (R8b)\n");
    struct run w; road_with(&w, 5000, 50);
    qs_route_add_segment(&w.route, 500, 2500, QS_SEG_BRIDGE);
    setup_at(&w, QS_POL_QUAKESTOP, 80, 2.0f, 800);
    float vmin_deck = 1e9f, vmax_late = 0;
    for (int i = 0; i < 60000 && w.core.dec.state != QS_ST_HOLD; i++) {
        if (i % 20 == 0) {                       /* sensord-like 200 ms reports */
            struct qs_msg_shake sh = { .type = QS_MSG_SHAKE, .source = QS_SRC_OWN_IMU,
                                       .level = (uint16_t)(i < 2000 ? 2 : 0),  /* 20 s of shaking */
                                       .peak_g = i < 2000 ? 0.3f : 0.005f, .t_ms = w.now };
            qs_core_on_shake(&w.core, &sh, w.now);
        }
        tick(&w, 1);
        if (w.v.car.pos_m < 2500) {
            if (w.v.car.speed_mps < vmin_deck) vmin_deck = w.v.car.speed_mps;
            if (i > 1500 && w.v.car.speed_mps > vmax_late) vmax_late = w.v.car.speed_mps;
        }
    }
    report("QuakeStop", &w);
    printf("    on the deck: slowest %.1f km/h, fastest after 15 s %.1f km/h\n", vmin_deck * 3.6f, vmax_late * 3.6f);
    CHECK(w.v.car.pos_m >= 2500 + QS_FALL_ZONE_M, "stopped at %.1f m, on the bridge", w.v.car.pos_m);
    CHECK(vmin_deck > 0.5f, "stopped on the deck");
    CHECK(vmax_late <= QS_BRIDGE_SHAKE_MPS + 0.2f, "kept %.1f km/h on a shaking bridge", vmax_late * 3.6f);
}

static void test_s9_junction_keep_speed(void)
{
    printf("S9: warning inside a junction zone -> keep speed through it, slow down after (R8)\n");
    struct run r; road_with(&r, 5000, 50);
    qs_route_add_segment(&r.route, 395, 405, QS_SEG_JUNCTION);
    setup_at(&r, QS_POL_QUAKESTOP, 60, 2.0f, 380);
    float v0 = r.v.car.speed_mps;
    confirmed_warning(&r, 10000);
    float vmin = run_through_zone(&r, 60, 405 + QS_JUNCTION_ZONE_M);
    report("QuakeStop", &r);
    CHECK(vmin >= v0 - 0.2f, "slowed down in the junction zone (%.1f km/h)", vmin * 3.6f);
    CHECK(!qs_route_no_stop(&r.route, r.v.car.pos_m), "stopped in a no-stop zone (%.1f m)", r.v.car.pos_m);
}
#else
static void test_s4_long_bridge_crawl(void)
{
    printf("S4: on a long bridge, 3 s warning -> crawl and stop in lane\n");
    struct run r; road_with(&r, 5000, 50);
    qs_route_add_segment(&r.route, 500, 2500, QS_SEG_BRIDGE);
    setup_at(&r, QS_POL_QUAKESTOP, 60, 2.0f, 1000);
    confirmed_warning(&r, 3000);
    run_to_stop(&r);
    report("QuakeStop", &r);
    CHECK(r.core.plan == QS_PLAN_CRAWL_IN_LANE, "plan '%s'", qs_plan_name(r.core.plan));
    CHECK(r.v.car.pos_m < 1100, "rolled too far (%.1f m) instead of stopping", r.v.car.pos_m);
    CHECK(!r.v.rear_end, "rear-end collision");

    printf("S4b: driving off a bridge, then shaking starts -> crawl and stop in lane\n");
    struct run q; road_with(&q, 5000, 50);
    qs_route_add_segment(&q.route, 500, 900, QS_SEG_BRIDGE);
    setup_at(&q, QS_POL_QUAKESTOP, 60, 2.0f, 700);
    confirmed_warning(&q, 20000);
    tick(&q, 1);
    CHECK(q.core.plan == QS_PLAN_DRIVE_OFF_BRIDGE, "plan '%s', want drive off", qs_plan_name(q.core.plan));
    tick(&q, 100);
    struct qs_msg_shake s = { .type = QS_MSG_SHAKE, .source = QS_SRC_OWN_IMU, .level = 2,
                              .peak_g = 0.3f, .t_ms = q.now };
    qs_core_on_shake(&q.core, &s, q.now);
    run_to_stop(&q);
    report("QuakeStop", &q);
    CHECK(q.core.plan == QS_PLAN_CRAWL_IN_LANE, "plan '%s', want crawl", qs_plan_name(q.core.plan));
    CHECK(q.v.car.pos_m < 900, "kept driving over the bridge during shaking (%.1f m)", q.v.car.pos_m);
}
#endif

static void test_s5_tunnel(void)
{
    printf("S5: inside a tunnel -> continue to the exit, stop 100 m past the mouth\n");
    struct run r; road_with(&r, 5000, 50);
    qs_route_add_segment(&r.route, 500, 1500, QS_SEG_TUNNEL);
    setup_at(&r, QS_POL_QUAKESTOP, 60, 2.0f, 800);
    confirmed_warning(&r, 10000);
    float vmax_late = 0;
    for (int i = 0; i < 9000 && r.core.dec.state != QS_ST_HOLD; i++) {
        tick(&r, 1);
        if (i > 600 && r.v.car.pos_m < 1500 && r.v.car.speed_mps > vmax_late) vmax_late = r.v.car.speed_mps;
    }
    report("QuakeStop", &r);
    CHECK(r.core.plan == QS_PLAN_TUNNEL_EXIT, "plan '%s'", qs_plan_name(r.core.plan));
    CHECK(r.v.car.pos_m >= 1500 + QS_TUNNEL_MOUTH_M, "stopped at %.1f m, inside tunnel or mouth", r.v.car.pos_m);
#if QS_KEEP_SPEED_IN_ZONES
    CHECK(vmax_late >= 60 / 3.6f - 0.2f, "slowed down in the tunnel (%.1f km/h), R8 keeps speed", vmax_late * 3.6f);
#else
    CHECK(vmax_late <= QS_TUNNEL_MPS + 0.1f, "tunnel speed %.1f km/h > 40", vmax_late * 3.6f);
#endif
}

static void test_s8_junction(void)
{
    printf("S8: never stop within 30 m of a junction\n");
    struct run r; road_with(&r, 5000, 50);
    qs_route_add_segment(&r.route, 395, 405, QS_SEG_JUNCTION);
    setup_at(&r, QS_POL_QUAKESTOP, 60, 2.0f, 300);
    confirmed_warning(&r, 10000);
    run_to_stop(&r);
    report("QuakeStop", &r);
    CHECK(qs_route_no_stop(&r.route, r.v.car.pos_m) == NULL, "stopped in the junction zone");
}

static void test_route_file(void)
{
    printf("Route file: assets/maps/baybridge.route loads and has the expected structures\n");
    static struct qs_route r;
    CHECK(qs_route_load(&r, "../../assets/maps/baybridge.route") == 0, "load failed");
    int bridges = 0, tunnels = 0;
    for (int i = 0; i < r.nseg; i++) {
        bridges += r.seg[i].type == QS_SEG_BRIDGE;
        tunnels += r.seg[i].type == QS_SEG_TUNNEL;
    }
    printf("  '%s': %d segments (%d bridges, %d tunnel), %d spots, %.0f m\n",
           r.name, r.nseg, bridges, tunnels, r.nspot, r.length_m);
    CHECK(bridges == 2 && tunnels == 1, "structures wrong");
    CHECK(qs_route_no_stop(&r, 2000) != NULL, "middle of West Span should be no-stop");
    CHECK(qs_route_no_stop(&r, 4200) != NULL, "tunnel mouth should be no-stop");
    CHECK(qs_route_no_stop(&r, 300) == NULL, "city street at 300 m should allow stopping");
}

static void test_peer_warning(void)
{
    printf("P1: peer car warning -> WARN only, never a stop alone; WARN held %d s, then cancel\n",
           QS_PEER_HOLD_MS / 1000);
    struct run r; setup(&r, QS_POL_QUAKESTOP, 60.0f, 2.0f);
    struct qs_msg_alert a = { .type = QS_MSG_ALERT, .peer = 1, .event_id = 1, .recv_ms = r.now,
                              .origin_ms = r.now, .pred_intensity = 5.2f, .s_arrival_abs_ms = r.now };
    qs_core_on_alert(&r.core, &a, r.now);
    tick(&r, 1);
    CHECK(r.core.dec.state == QS_ST_WARN, "state %s, want WARN", qs_state_name(r.core.dec.state));
    CHECK(r.core.dec.reason == QS_R_PEER_WARNING, "reason %u, want peer warning", r.core.dec.reason);
    CHECK(r.core.dec.vote_ms[QS_SRC_OFFICIAL] == 0, "a peer must never give the official vote");
    tick(&r, 1000);  /* 10 s: still WARN (peer hold), not stopped */
    CHECK(r.core.dec.state == QS_ST_WARN, "state %s after 10 s, want WARN", qs_state_name(r.core.dec.state));
    CHECK(r.v.car.speed_mps > 1.0f, "car stopped on a peer warning alone");
    tick(&r, 600);   /* 16 s: hold over, no confirmation -> cancel */
    CHECK(r.core.dec.state == QS_ST_NORMAL, "state %s after 16 s, want NORMAL", qs_state_name(r.core.dec.state));

    printf("P2: peer warning, own shaking 6 s later -> 2 of 3 -> stop, already slowed to 30 km/h\n");
    setup(&r, QS_POL_QUAKESTOP, 60.0f, 2.0f);
    a.recv_ms = a.origin_ms = a.s_arrival_abs_ms = r.now;
    qs_core_on_alert(&r.core, &a, r.now);
    tick(&r, 600);
    struct qs_msg_shake s = shake(r.now, 0.3f);
    qs_core_on_shake(&r.core, &s, r.now);
    tick(&r, 1);
    CHECK(r.core.dec.state == QS_ST_STOPPING, "state %s, want STOPPING", qs_state_name(r.core.dec.state));
    CHECK(r.core.dec.reason == QS_R_CONFIRMED_2OF3, "reason %u, want 2 of 3", r.core.dec.reason);
    CHECK(r.v.car.speed_mps <= QS_WARN_SPEED_MPS + 0.5f, "speed %.1f km/h when shaking came, want <= 30",
          r.v.car.speed_mps * 3.6f);

    printf("P3: weak peer report (intensity 4.2) -> WARN but no vote\n");
    setup(&r, QS_POL_QUAKESTOP, 60.0f, 2.0f);
    a.pred_intensity = 4.2f; a.recv_ms = a.origin_ms = a.s_arrival_abs_ms = r.now;
    qs_core_on_alert(&r.core, &a, r.now);
    tick(&r, 1);
    CHECK(r.core.dec.state == QS_ST_WARN, "state %s, want WARN", qs_state_name(r.core.dec.state));
    CHECK(r.core.dec.vote_ms[QS_SRC_ROADSIDE] == 0, "weak peer report must not vote");
}

int main(void)
{
    test_warn_then_confirm_stops();
    test_single_warning_no_full_stop_then_cancel();
    test_blind_zone();
    test_never_speeds_up();
    test_s2_stop_before_bridge();
    test_s2b_warn_does_not_enter();
    test_s3_drive_off_short_bridge();
    test_s4_long_bridge_crawl();
#if QS_KEEP_SPEED_IN_ZONES
    test_s9_junction_keep_speed();
#endif
    test_s5_tunnel();
    test_s8_junction();
    test_route_file();
    test_ai_gate();
    test_ai_model();
    test_peer_warning();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL TESTS PASSED\n", failures);
    return failures ? 1 : 0;
}
