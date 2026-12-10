/*
 * qs_sim — QuakeStop evidence campaign (design §11).
 *
 * Runs N random earthquake scenarios through the SAME decision code that
 * runs on the car (libquakestop), once per policy:
 *   0 stop-in-lane  (what stalled robotaxis did)
 *   1 pull-over     (nearest kerb, ignores structures)
 *   2 QuakeStop     (all rules)
 * Scenario i uses the same random draw for every policy (paired comparison).
 * Faster than real time: 10 ms steps, no sleeping. Plain C: builds for QNX
 * (apps/qs_sim) and for the host.
 *
 * Usage: qs_sim [-r route] [-n runs] [-S seed] [-o results.csv] [-v]
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "qs_lib.h"

#define DT_MS        QS_TICK_MS
#define MAX_SIM_MS   300000      /* give up after 5 minutes of simulated time */
#define SHAKE_LEN_MS 20000       /* strong shaking lasts 20 s                 */

/* xorshift64*: same numbers on every platform for a given seed */
static uint64_t rng_state;
static double urand(void)
{
    rng_state ^= rng_state >> 12; rng_state ^= rng_state << 25; rng_state ^= rng_state >> 27;
    return (double)((rng_state * 2685821657736338717ULL) >> 11) / 9007199254740992.0;
}
static double uniform(double a, double b) { return a + (b - a) * urand(); }

struct scenario {
    double   pos_m;          /* car position when the warning arrives        */
    float    kmh;
    float    gap_s;          /* follower time gap                            */
    int      blind;          /* 1 = no warning, shaking is the first sign    */
    uint32_t eta_ms;         /* warning -> S-wave arrival                    */
    int      roadside;       /* roadside station confirms                   */
    uint32_t roadside_ms;    /* when                                        */
};

struct result {
    double   stop_pos;
    int      stopped;        /* reached HOLD                                 */
    int      zone_type;      /* -1 = allowed place, else enum qs_segment_type */
    int      rear_end;
    float    min_gap;
    int      stopped_before_s;   /* at rest before strong shaking started    */
    float    max_decel;
    uint32_t plan;
    uint64_t sim_ms;         /* simulated time of this run */
};

static struct scenario draw(const struct qs_route *r)
{
    struct scenario s;
    s.pos_m = uniform(0.0, r->length_m - 1500.0);
    s.kmh = (float)uniform(40.0, 90.0);
    s.gap_s = (float)uniform(1.0, 3.0);
    s.blind = urand() < 0.15;
    s.eta_ms = (uint32_t)uniform(2000.0, 20000.0);
    if (s.blind) s.eta_ms = 0;
    s.roadside = urand() < 0.7;
    s.roadside_ms = (uint32_t)uniform(500.0, 2500.0);
    return s;
}

static int trace;           /* -i: print a 1 s trace of this run */

static struct result run_one(const struct qs_route *route, uint32_t policy, const struct scenario *sc)
{
    struct qs_vehicle v;
    struct qs_core core;
    qs_vehicle_init(&v, sc->pos_m, sc->kmh / 3.6f, sc->gap_s);
    qs_core_init(&core, route, policy);
    struct result res = { .zone_type = -1 };

    uint64_t t0 = 1000000, now = t0;
    uint64_t s_arrival = t0 + sc->eta_ms;
    if (!sc->blind) {
        struct qs_msg_alert a = { .type = QS_MSG_ALERT, .event_id = 1, .recv_ms = now,
                                  .origin_ms = now - 2000, .magnitude = 7.0f,
                                  .pred_intensity = 5.5f, .s_arrival_abs_ms = s_arrival };
        qs_core_on_alert(&core, &a, now);
    }
    float prev_speed = v.car.speed_mps;
    for (; now - t0 < MAX_SIM_MS; now += DT_MS) {
        uint64_t t = now - t0;
        /* sensors report every 200 ms, like sensord */
        if (t % 200 == 0) {
            int shaking = now >= s_arrival && now < s_arrival + SHAKE_LEN_MS;
            struct qs_msg_shake own = { .type = QS_MSG_SHAKE, .source = QS_SRC_OWN_IMU,
                                        .level = (uint16_t)(shaking ? 2 : 0),
                                        .peak_g = shaking ? 0.3f : 0.005f, .t_ms = now };
            qs_core_on_shake(&core, &own, now);
            if (!sc->blind && sc->roadside && t >= sc->roadside_ms && t < sc->roadside_ms + 3000) {
                struct qs_msg_shake rs = { .type = QS_MSG_SHAKE, .source = QS_SRC_ROADSIDE,
                                           .level = 2, .peak_g = 0.2f, .t_ms = now };
                qs_core_on_shake(&core, &rs, now);
            }
        }
        struct qs_cmd cmd = qs_core_tick(&core, &v.car, now);
        if (trace && (t % 1000 == 0))
            printf("    t=%5.1f s  %-11s pos %7.1f m  %5.1f km/h  target %7.1f  cmd %5.1f km/h dec %.2f  plan %s\n",
                   t / 1000.0, qs_state_name(core.dec.state), v.car.pos_m, v.car.speed_mps * 3.6f,
                   core.dec.stop_target_m, cmd.target_speed_mps * 3.6f, cmd.max_decel_mps2,
                   qs_plan_name(core.plan));
        qs_vehicle_step(&v, &cmd, DT_MS / 1000.0f);
        float dec = (prev_speed - v.car.speed_mps) / (DT_MS / 1000.0f);
        if (prev_speed > 0.5f && dec > res.max_decel) res.max_decel = dec;   /* skip the stop snap */
        prev_speed = v.car.speed_mps;
        if (core.dec.state == QS_ST_HOLD && !res.stopped) {
            res.stopped = 1;
            res.stopped_before_s = now <= s_arrival;
            res.stop_pos = v.car.pos_m;
            break;
        }
    }
    res.sim_ms = now - t0;
    if (!res.stopped) res.stop_pos = v.car.pos_m;
    const struct qs_segment *z = qs_route_no_stop(route, res.stop_pos);
    res.zone_type = z ? z->type : -1;
    res.rear_end = v.rear_end;
    res.min_gap = v.min_gap_m;
    res.plan = core.plan;
    return res;
}

struct totals {
    int runs, stopped, bad_place, on_bridge, overpass, tunnel, junction;
    int rear_end, before_s;
    double min_gap_sum;
    float max_decel;
};

static void add(struct totals *t, const struct result *r)
{
    t->runs++;
    t->stopped += r->stopped;
    if (r->zone_type >= 0) {
        t->bad_place++;
        if (r->zone_type == QS_SEG_BRIDGE)   t->on_bridge++;
        if (r->zone_type == QS_SEG_OVERPASS) t->overpass++;
        if (r->zone_type == QS_SEG_TUNNEL)   t->tunnel++;
        if (r->zone_type == QS_SEG_JUNCTION) t->junction++;
    }
    t->rear_end += r->rear_end;
    t->before_s += r->stopped_before_s;
    t->min_gap_sum += r->min_gap;
    if (r->max_decel > t->max_decel) t->max_decel = r->max_decel;
}

static double pct(int a, int n) { return n ? 100.0 * a / n : 0.0; }

int main(int argc, char **argv)
{
    const char *route_path = NULL, *csv_path = NULL;
    int n = 500, verbose = 0, opt;
    uint64_t seed = 20261210;
    int trace_run = -1;
    while ((opt = getopt(argc, argv, "r:n:S:o:vi:")) != -1) {
        switch (opt) {
        case 'r': route_path = optarg; break;
        case 'n': n = atoi(optarg); break;
        case 'S': seed = strtoull(optarg, NULL, 10); break;
        case 'o': csv_path = optarg; break;
        case 'v': verbose = 1; break;
        case 'i': trace_run = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-r route] [-n runs] [-S seed] [-o results.csv] [-v]\n", argv[0]);
            return 1;
        }
    }
    static struct qs_route route;
    if (route_path) {
        if (qs_route_load(&route, route_path) != 0) { fprintf(stderr, "cannot load %s\n", route_path); return 1; }
    } else {
        fprintf(stderr, "qs_sim: no -r route given, using a plain straight road\n");
        qs_route_straight(&route, 10000.0);
    }

    FILE *csv = csv_path ? fopen(csv_path, "w") : NULL;
    if (csv_path && !csv) { perror(csv_path); return 1; }
    if (csv) fprintf(csv, "run,policy,start_m,kmh,gap_s,blind,eta_ms,roadside,stopped,stop_m,"
                          "zone,rear_end,min_gap_m,stopped_before_s,max_decel,plan\n");

    static const char *pol_name[QS_POL_COUNT] = { "stop-in-lane", "pull-over", "QuakeStop" };
    static const char *zone_name[QS_SEG_COUNT] = { "road", "bridge", "tunnel", "overpass", "junction" };
    struct totals tot[QS_POL_COUNT];
    memset(tot, 0, sizeof tot);
    /* by where the car was when the warning came: 0 road, 1 bridge, 2 tunnel/overpass */
    enum { G_ROAD, G_NEAR, G_BRIDGE, G_OTHER, G_COUNT };
    static const char *grp_name[G_COUNT] = { "on road, >150 m from a structure",
        "on road, <150 m before a structure", "on a bridge", "in a tunnel / under an overpass" };
    struct totals gtot[G_COUNT][QS_POL_COUNT];
    int drove_off = 0;
    double sim_s_total = 0;
    memset(gtot, 0, sizeof gtot);

    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    rng_state = seed ? seed : 1;
    for (int i = 0; i < n; i++) {
        struct scenario sc = draw(&route);
        const struct qs_segment *seg0 = qs_route_segment_at(&route, sc.pos_m);
        int g = !seg0 || seg0->type == QS_SEG_ROAD || seg0->type == QS_SEG_JUNCTION ? G_ROAD
              : seg0->type == QS_SEG_BRIDGE ? G_BRIDGE : G_OTHER;
        if (g == G_ROAD) {
            const struct qs_segment *nx = qs_route_next_structure(&route, sc.pos_m);
            if (nx && nx->start_m - sc.pos_m < 150.0) g = G_NEAR;
        }
        for (uint32_t p = 0; p < QS_POL_COUNT; p++) {
            trace = (i == trace_run && p == QS_POL_QUAKESTOP);
            if (trace) printf("trace run %d: start %.1f m, %.1f km/h, gap %.2f s, blind %d, eta %u ms, roadside %d\n",
                              i, sc.pos_m, sc.kmh, sc.gap_s, sc.blind, sc.eta_ms, sc.roadside);
            struct result r = run_one(&route, p, &sc);
            add(&tot[p], &r);
            sim_s_total += r.sim_ms / 1000.0;
            add(&gtot[g][p], &r);
            if (p == QS_POL_QUAKESTOP && g == G_BRIDGE && r.zone_type < 0) drove_off++;
            if (csv)
                fprintf(csv, "%d,%s,%.1f,%.1f,%.2f,%d,%u,%d,%d,%.1f,%s,%d,%.2f,%d,%.2f,%s\n",
                        i, pol_name[p], sc.pos_m, sc.kmh, sc.gap_s, sc.blind, sc.eta_ms, sc.roadside,
                        r.stopped, r.stop_pos, r.zone_type >= 0 ? zone_name[r.zone_type] : "allowed",
                        r.rear_end, r.min_gap, r.stopped_before_s, r.max_decel, qs_plan_name(r.plan));
            if (verbose && p == QS_POL_QUAKESTOP && r.zone_type >= 0)
                printf("  run %d: QuakeStop stopped in %s zone at %.0f m (start %.0f m, %.0f km/h, eta %u ms, plan %s)\n",
                       i, zone_name[r.zone_type], r.stop_pos, sc.pos_m, sc.kmh, sc.eta_ms, qs_plan_name(r.plan));
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &b);
    double secs = (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9;
    if (csv) fclose(csv);

    printf("\nQuakeStop evidence campaign: %d scenarios x %d policies, route '%s', seed %llu\n",
           n, QS_POL_COUNT, route.name, (unsigned long long)seed);
    printf("%-14s %8s %10s %8s %8s %8s %8s %9s %10s %9s\n", "policy", "stopped", "bad place",
           "bridge", "overpass", "tunnel", "junction", "rear-end", "before S", "max dec");
    for (int p = 0; p < QS_POL_COUNT; p++) {
        struct totals *t = &tot[p];
        printf("%-14s %7.1f%% %9.1f%% %7.1f%% %7.1f%% %7.1f%% %7.1f%% %8.1f%% %9.1f%% %7.2f\n",
               pol_name[p], pct(t->stopped, t->runs), pct(t->bad_place, t->runs),
               pct(t->on_bridge, t->runs), pct(t->overpass, t->runs), pct(t->tunnel, t->runs),
               pct(t->junction, t->runs), pct(t->rear_end, t->runs), pct(t->before_s, t->runs),
               t->max_decel);
    }
    printf("(bad place = stopped on/under a bridge or overpass, in a tunnel or its mouth, or near a junction;\n"
           " before S = at rest before strong shaking arrived; max dec in m/s^2)\n");
    printf("\nStopped in a bad place, by where the car was when the warning came:\n");
    printf("%-34s %6s %14s %12s %12s\n", "car was", "runs", "stop-in-lane", "pull-over", "QuakeStop");
    for (int gi = 0; gi < G_COUNT; gi++) {
        int nr = gtot[gi][0].runs;
        if (!nr) continue;
        printf("%-34s %6d %13.1f%% %11.1f%% %11.1f%%\n", grp_name[gi], nr,
               pct(gtot[gi][0].bad_place, nr), pct(gtot[gi][1].bad_place, nr),
               pct(gtot[gi][2].bad_place, nr));
    }
    if (gtot[G_BRIDGE][0].runs)
        printf("On a bridge, QuakeStop drove off and stopped clear in %d of %d runs (R3); the rest\n"
               "had too little time or felt shaking, so it crawled and stopped in lane as the rule says.\n",
               drove_off, gtot[G_BRIDGE][0].runs);
    printf("simulated %d runs (%.1f hours of driving) in %.2f s: %.0f runs/s, %.0fx faster than real time\n",
           n * QS_POL_COUNT, sim_s_total / 3600.0, secs, n * QS_POL_COUNT / secs,
           secs > 0 ? sim_s_total / secs : 0.0);
    return 0;
}
