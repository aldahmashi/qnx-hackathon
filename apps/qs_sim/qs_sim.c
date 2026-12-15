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
 * Fleet study (W2, -F): every QuakeStop car is a seismometer. A car whose AI
 * confirms an earthquake warns the others (peer warning). -F prints how much
 * warning time that gives a car with no official warning, by distance and
 * fleet density, then re-runs blind-zone scenarios with and without it.
 *
 * Usage: qs_sim [-r route] [-n runs] [-S seed] [-o results.csv] [-v]
 *        qs_sim -F [-r route] [-n runs] [-S seed] [-D densities, e.g. 0.01,0.1,1,10]
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "qs_lib.h"

#define DT_MS        QS_TICK_MS
#define MAX_SIM_MS   900000      /* give up after 15 minutes (a 3.5 km deck at 20 km/h takes ~10) */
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
    int      peer;           /* fleet study: a peer warning comes first      */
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
    float    kmh_at_s;       /* speed when strong shaking started            */
    float    stop_after_s;   /* seconds from strong shaking to standstill    */
    int      deck_shake;     /* was on a bridge deck while it shook          */
    float    deck_fast_m;    /* metres driven on a shaking deck above 20 km/h */
    float    deck_max_kmh;   /* fastest on a shaking deck, 10 s after shaking began */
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
    s.peer = 0;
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
    } else if (sc->peer) {   /* fleet: a car nearer the epicentre confirmed it; shaking in eta_ms */
        struct qs_msg_alert a = { .type = QS_MSG_ALERT, .peer = 1, .event_id = 1, .recv_ms = now,
                                  .origin_ms = now, .pred_intensity = 5.5f, .s_arrival_abs_ms = now };
        qs_core_on_alert(&core, &a, now);
    }
    float prev_speed = v.car.speed_mps;
    int seen_s = 0;
    for (; now - t0 < MAX_SIM_MS; now += DT_MS) {
        uint64_t t = now - t0;
        if (!seen_s && now >= s_arrival) { seen_s = 1; res.kmh_at_s = v.car.speed_mps * 3.6f; }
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
        double pos_before = v.car.pos_m;
        qs_vehicle_step(&v, &cmd, DT_MS / 1000.0f);
        if (now >= s_arrival && now < s_arrival + SHAKE_LEN_MS) {      /* bridge deck while shaking */
            const struct qs_segment *g = qs_route_segment_at(route, v.car.pos_m);
            if (g && g->type == QS_SEG_BRIDGE) {
                res.deck_shake = 1;
                float kmh = v.car.speed_mps * 3.6f;
                if (kmh > 20.5f) res.deck_fast_m += (float)(v.car.pos_m - pos_before);
                if (now >= s_arrival + 10000 && kmh > res.deck_max_kmh) res.deck_max_kmh = kmh;
            }
        }
        float dec = (prev_speed - v.car.speed_mps) / (DT_MS / 1000.0f);
        if (prev_speed > 0.5f && dec > res.max_decel) res.max_decel = dec;   /* skip the stop snap */
        prev_speed = v.car.speed_mps;
        if (core.dec.state == QS_ST_HOLD && !res.stopped) {
            res.stopped = 1;
            res.stopped_before_s = now <= s_arrival;
            res.stop_after_s = now > s_arrival ? (float)(now - s_arrival) / 1000.0f : 0.0f;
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
    int deck_runs, deck_fast_runs;
    double deck_fast_m_sum;
    float deck_max_kmh;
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
    if (r->deck_shake) {
        t->deck_runs++;
        t->deck_fast_m_sum += r->deck_fast_m;
        t->deck_fast_runs += r->deck_max_kmh > 20.5f;
        if (r->deck_max_kmh > t->deck_max_kmh) t->deck_max_kmh = r->deck_max_kmh;
    }
    t->rear_end += r->rear_end;
    t->before_s += r->stopped_before_s;
    t->min_gap_sum += r->min_gap;
    if (r->max_decel > t->max_decel) t->max_decel = r->max_decel;
}

static double pct(int a, int n) { return n ? 100.0 * a / n : 0.0; }

/* ---------------- fleet study (W2) ---------------- */
#define FLEET_DETECT_S  ((QS_AI_CONFIRM_MS + QS_AI_EVAL_MS) / 1000.0 + 0.1)  /* AI confirm + 1 eval + network */

/* Distance (km) from the epicentre to the nearest fleet car, cars spread at
 * `rho` per km^2 (Poisson): P(r_min > x) = exp(-rho * pi * x^2). */
static double nearest_car_km(double rho, double u)
{
    if (u < 1e-12) u = 1e-12;
    return sqrt(-log(u) / (rho * M_PI));
}

/* Warning time (s) a car at r_km gets from the fleet: the S-wave reaches the
 * nearest car first, its AI confirms, then the wave still has to travel to us. */
static double fleet_lead_s(double r_km, double rho, double u)
{
    double rmin = nearest_car_km(rho, u);
    if (rmin > r_km) rmin = r_km;                 /* we are a fleet car ourselves */
    return (r_km - rmin) / QS_S_WAVE_KMPS - FLEET_DETECT_S;
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

static int fleet_study(const struct qs_route *route, int n, uint64_t seed, const char *dens_list)
{
    double dens[8];
    int nd = 0;
    char buf[128];
    snprintf(buf, sizeof buf, "%s", dens_list);
    for (char *t = strtok(buf, ","); t && nd < 8; t = strtok(NULL, ",")) dens[nd++] = atof(t);
    static const double dist[] = { 5, 10, 15, 20, 30, 40, 60 };
    const int ndist = (int)(sizeof dist / sizeof dist[0]);
    enum { MC = 20000 };
    static double leads[MC];

    printf("QuakeStop fleet study: every QuakeStop car is a seismometer (seed %llu)\n",
           (unsigned long long)seed);
    printf("A car that feels strong shaking and whose AI confirms an earthquake sends a peer warning.\n"
           "Model: S-wave %.1f km/s; peer warning ready %.1f s after the S-wave reaches the first car\n"
           "(AI confirmation %d ms + one evaluation + 0.1 s network); fleet cars spread at random\n"
           "(Poisson) at the given density. Distances are epicentral, shallow quake.\n\n",
           QS_S_WAVE_KMPS, FLEET_DETECT_S, QS_AI_CONFIRM_MS);

    rng_state = seed ? seed : 1;
    printf("1) Warning time from the fleet before strong shaking: median s (share of quakes with >= 3 s)\n");
    printf("%-14s", "distance");
    for (int d = 0; d < nd; d++) printf("   %6g cars/km2", dens[d]);
    printf("\n");
    for (int i = 0; i < ndist; i++) {
        printf("%5.0f km      ", dist[i]);
        for (int d = 0; d < nd; d++) {
            int ok3 = 0;
            for (int k = 0; k < MC; k++) {
                leads[k] = fleet_lead_s(dist[i], dens[d], urand());
                ok3 += leads[k] >= 3.0;
            }
            qsort(leads, MC, sizeof leads[0], cmp_double);
            double med = leads[MC / 2];
            printf("   %5.1f s (%3.0f%%)  ", med > 0 ? med : 0.0, 100.0 * ok3 / MC);
        }
        printf("\n");
    }
    printf("Even a dense fleet cannot warn cars within ~%.0f km: the S-wave travels that far while the\n"
           "first car's AI confirms. Further out, every 3.5 km adds about 1 s of warning.\n\n",
           QS_S_WAVE_KMPS * FLEET_DETECT_S);

    /* 2) closed loop: blind-zone scenarios through the real decision code */
    printf("2) Blind-zone runs (no official warning), QuakeStop policy, the SAME decision code as the car:\n"
           "   %d scenarios; car %d-%d km from the epicentre; without fleet the shaking is the first sign.\n",
           n, 8, 40);
    printf("%-16s %7s %8s %13s %13s %10s %9s %8s\n", "fleet", "warned", "median", "speed when",
           "stopped", "bad place", "rear-end", "max dec");
    printf("%-16s %7s %8s %13s %13s %10s %9s %8s\n", "", "", "warning", "shaking began",
           "after shaking", "", "", "m/s^2");
    for (int d = -1; d < nd; d++) {
        rng_state = (seed ? seed : 1) + 7;       /* same scenarios for every density */
        struct totals t;
        memset(&t, 0, sizeof t);
        int warned = 0, nl = 0;
        double kmh_sum = 0, stop_sum = 0;
        for (int i = 0; i < n; i++) {
            struct scenario sc = draw(route);
            double r_km = uniform(8.0, 40.0), u = urand();   /* drawn every time: same scenarios */
            double lead = d >= 0 ? fleet_lead_s(r_km, dens[d], u) : 0.0;
            sc.blind = 1;
            sc.roadside = 0;
            sc.peer = lead > 0.0;
            sc.eta_ms = sc.peer ? (uint32_t)(lead * 1000.0) : 0;
            if (sc.peer) { warned++; if (nl < MC) leads[nl++] = lead; }
            struct result r = run_one(route, QS_POL_QUAKESTOP, &sc);
            add(&t, &r);
            kmh_sum += r.kmh_at_s;
            stop_sum += r.stop_after_s;
        }
        double med = 0;
        if (nl) { qsort(leads, (size_t)nl, sizeof leads[0], cmp_double); med = leads[nl / 2]; }
        char name[32];
        if (d < 0) snprintf(name, sizeof name, "none (today)");
        else snprintf(name, sizeof name, "%g cars/km2", dens[d]);
        printf("%-16s %6.1f%% %6.1f s %8.0f km/h %10.1f s %9.1f%% %8.1f%% %8.2f\n", name, pct(warned, n), med,
               kmh_sum / n, stop_sum / n, pct(t.bad_place, t.runs), pct(t.rear_end, t.runs), t.max_decel);
    }
    printf("(warned = got a peer warning before the shaking; speed and stop time are averages over all\n"
           " runs; bad place = stopped on/under a bridge or overpass, in a tunnel or its mouth, or near a\n"
           " junction)\n");
    printf("A peer warning alone only slows the car (WARN, 30 km/h, no entering bridges or tunnels);\n"
           "it stops when its own sensor confirms (peer + own = 2 of 3).\n");
    return 0;
}

int main(int argc, char **argv)
{
    const char *route_path = NULL, *csv_path = NULL;
    int n = 500, verbose = 0, opt;
    uint64_t seed = 20261210;
    int trace_run = -1, fleet = 0;
    const char *dens = "0.01,0.1,1,10";
    while ((opt = getopt(argc, argv, "r:n:S:o:vi:FD:")) != -1) {
        switch (opt) {
        case 'r': route_path = optarg; break;
        case 'n': n = atoi(optarg); break;
        case 'S': seed = strtoull(optarg, NULL, 10); break;
        case 'o': csv_path = optarg; break;
        case 'v': verbose = 1; break;
        case 'i': trace_run = atoi(optarg); break;
        case 'F': fleet = 1; break;
        case 'D': dens = optarg; break;
        default:
            fprintf(stderr, "usage: %s [-r route] [-n runs] [-S seed] [-o results.csv] [-v] [-F [-D densities]]\n", argv[0]);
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
    if (fleet) return fleet_study(&route, n, seed, dens);

    FILE *csv = csv_path ? fopen(csv_path, "w") : NULL;
    if (csv_path && !csv) { perror(csv_path); return 1; }
    if (csv) fprintf(csv, "run,policy,start_m,kmh,gap_s,blind,eta_ms,roadside,stopped,stop_m,"
                          "zone,rear_end,min_gap_m,stopped_before_s,max_decel,plan,deck_fast_m,deck_max_kmh\n");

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
                fprintf(csv, "%d,%s,%.1f,%.1f,%.2f,%d,%u,%d,%d,%.1f,%s,%d,%.2f,%d,%.2f,%s,%.1f,%.1f\n",
                        i, pol_name[p], sc.pos_m, sc.kmh, sc.gap_s, sc.blind, sc.eta_ms, sc.roadside,
                        r.stopped, r.stop_pos, r.zone_type >= 0 ? zone_name[r.zone_type] : "allowed",
                        r.rear_end, r.min_gap, r.stopped_before_s, r.max_decel, qs_plan_name(r.plan),
                        r.deck_fast_m, r.deck_max_kmh);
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
        printf("On a bridge, QuakeStop drove off and stopped clear in %d of %d runs.\n",
               drove_off, gtot[G_BRIDGE][0].runs);
    printf("\nOn a bridge deck while it shook (R8b, rule %s):\n", QS_BRIDGE_SHAKE_SLOW ? "on" : "off = plain R8");
    printf("%-14s %6s %16s %18s %16s\n", "policy", "runs", ">20 km/h 10 s in", "avg m >20 km/h", "fastest 10 s in");
    for (int p = 0; p < QS_POL_COUNT; p++) {
        struct totals *t = &tot[p];
        printf("%-14s %6d %15.1f%% %17.0f %13.0f km/h\n", pol_name[p], t->deck_runs,
               pct(t->deck_fast_runs, t->deck_runs),
               t->deck_runs ? t->deck_fast_m_sum / t->deck_runs : 0.0, t->deck_max_kmh);
    }
    printf("(a car on a shaking deck must be able to stop before a gap at a joint: ~8 m at 20 km/h,\n"
           " ~69 m at 60 km/h with 2 m/s^2 braking; QuakeStop must also never stop on the deck)\n");
    printf("simulated %d runs (%.1f hours of driving) in %.2f s: %.0f runs/s, %.0fx faster than real time\n",
           n * QS_POL_COUNT, sim_s_total / 3600.0, secs, n * QS_POL_COUNT / secs,
           secs > 0 ? sim_s_total / secs : 0.0);
    return 0;
}
