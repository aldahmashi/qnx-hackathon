/*
 * qs_route.c — the route the car drives: segments (road, bridge, tunnel,
 * overpass, junction) and allowed kerb-side stop spots.
 *
 * File format (assets/maps/NAME.route, simple text so it needs no JSON parser):
 *   name <text>
 *   seg <start_m> <end_m> <road|bridge|tunnel|overpass|junction>
 *   spot <pos_m>
 * Lines starting with '#' are comments. tools/osm_to_route.py writes it.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "qs_lib.h"

static int type_from_name(const char *s)
{
    static const char *names[QS_SEG_COUNT] = { "road", "bridge", "tunnel", "overpass", "junction" };
    for (int i = 0; i < QS_SEG_COUNT; i++)
        if (strcmp(s, names[i]) == 0) return i;
    return -1;
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

int qs_route_load(struct qs_route *r, const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    memset(r, 0, sizeof(*r));
    char line[256];
    int lineno = 0;
    while (fgets(line, sizeof line, f)) {
        lineno++;
        char kind[16], typ[16];
        double a, b;
        if (line[0] == '#' || line[0] == '\n') continue;
        if (sscanf(line, "name %63[^\n]", r->name) == 1) continue;
        if (sscanf(line, "seg %lf %lf %15s", &a, &b, typ) == 3) {
            int t = type_from_name(typ);
            if (t < 0 || b <= a || r->nseg >= QS_MAX_SEGMENTS) goto bad;
            r->seg[r->nseg++] = (struct qs_segment){ a, b, (uint8_t)t };
            if (b > r->length_m) r->length_m = b;
            continue;
        }
        if (sscanf(line, "spot %lf", &a) == 1) {
            if (r->nspot >= QS_MAX_SPOTS) goto bad;
            r->spot_m[r->nspot++] = a;
            continue;
        }
        if (sscanf(line, "%15s", kind) == 1) goto bad;
    }
    fclose(f);
    qsort(r->spot_m, (size_t)r->nspot, sizeof(double), cmp_double);
    return r->nseg > 0 ? 0 : -1;
bad:
    fprintf(stderr, "route %s: bad line %d: %s", path, lineno, line);
    fclose(f);
    return -1;
}

void qs_route_straight(struct qs_route *r, double length_m)
{
    memset(r, 0, sizeof(*r));
    strcpy(r->name, "straight road");
    r->seg[0] = (struct qs_segment){ 0.0, length_m, QS_SEG_ROAD };
    r->nseg = 1;
    r->length_m = length_m;
    for (double p = 50.0; p < length_m && r->nspot < QS_MAX_SPOTS; p += 50.0)
        r->spot_m[r->nspot++] = p;
}

const struct qs_segment *qs_route_segment_at(const struct qs_route *r, double pos_m)
{
    /* Structures (bridge, tunnel, overpass, junction) win over plain road. */
    const struct qs_segment *road = NULL;
    for (int i = 0; i < r->nseg; i++) {
        const struct qs_segment *s = &r->seg[i];
        if (pos_m >= s->start_m && pos_m < s->end_m) {
            if (s->type != QS_SEG_ROAD) return s;
            road = s;
        }
    }
    return road;
}

void qs_route_add_segment(struct qs_route *r, double start_m, double end_m, int type)
{
    if (r->nseg >= QS_MAX_SEGMENTS || end_m <= start_m) return;
    r->seg[r->nseg++] = (struct qs_segment){ start_m, end_m, (uint8_t)type };
    if (end_m > r->length_m) r->length_m = end_m;
}

void qs_route_add_spot(struct qs_route *r, double pos_m)
{
    if (r->nspot >= QS_MAX_SPOTS) return;
    r->spot_m[r->nspot++] = pos_m;
    qsort(r->spot_m, (size_t)r->nspot, sizeof(double), cmp_double);
}

int qs_route_zone(const struct qs_segment *s, double *lo, double *hi)
{
    switch (s->type) {
    case QS_SEG_BRIDGE:
    case QS_SEG_OVERPASS:
        *lo = s->start_m - QS_FALL_ZONE_M;  *hi = s->end_m + QS_FALL_ZONE_M;      return 1;
    case QS_SEG_TUNNEL:
        *lo = s->start_m - QS_TUNNEL_ENTRY_M; *hi = s->end_m + QS_TUNNEL_MOUTH_M; return 1;
    case QS_SEG_JUNCTION:
        *lo = s->start_m - QS_JUNCTION_ZONE_M; *hi = s->end_m + QS_JUNCTION_ZONE_M; return 1;
    default:
        return 0;
    }
}

const struct qs_segment *qs_route_no_stop(const struct qs_route *r, double pos_m)
{
    for (int i = 0; i < r->nseg; i++) {
        double lo, hi;
        if (qs_route_zone(&r->seg[i], &lo, &hi) && pos_m >= lo && pos_m < hi)
            return &r->seg[i];
    }
    return NULL;
}

const struct qs_segment *qs_route_next_structure(const struct qs_route *r, double pos_m)
{
    const struct qs_segment *best = NULL;
    for (int i = 0; i < r->nseg; i++) {
        const struct qs_segment *s = &r->seg[i];
        if (s->type == QS_SEG_ROAD || s->type == QS_SEG_JUNCTION) continue;
        if (s->start_m <= pos_m) continue;              /* behind us or under us */
        if (!best || s->start_m < best->start_m) best = s;
    }
    return best;
}

double qs_route_first_free(const struct qs_route *r, double from_m)
{
    double p = from_m;
    for (int guard = 0; guard < QS_MAX_SEGMENTS; guard++) {   /* zones may chain */
        const struct qs_segment *s = qs_route_no_stop(r, p);
        if (!s) return p;
        double lo, hi;
        qs_route_zone(s, &lo, &hi);
        p = hi;
    }
    return p;
}

double qs_route_free_spot(const struct qs_route *r, double from_m, double to_m)
{
    for (int i = 0; i < r->nspot; i++) {
        double p = r->spot_m[i];
        if (p < from_m) continue;
        if (p > to_m) break;
        if (!qs_route_no_stop(r, p)) return p;
    }
    return -1.0;
}

double qs_route_last_free(const struct qs_route *r, double to_m, double min_m, double margin_m)
{
    double p = to_m;
    for (int guard = 0; guard < QS_MAX_SEGMENTS; guard++) {
        const struct qs_segment *s = qs_route_no_stop(r, p);
        if (!s) return p >= min_m ? p : -1.0;
        double lo, hi;
        qs_route_zone(s, &lo, &hi);
        p = lo - margin_m;
        if (p < min_m) return -1.0;
    }
    return -1.0;
}
