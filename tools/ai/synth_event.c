/*
 * synth_event — writes one synthetic event (the same generator the AI is
 * trained with) as CSV "t_s,g" at 100 Hz, for tools/inject_shake.py --event.
 *   synth_event <kind> <amp_g> [seed] [lead_s] [total_s]
 * kind: quake pothole speed_bump rough_road rail_joints braking door_slam
 * The event starts at t = 0 after lead_s seconds of driving vibration.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qs_lib.h"

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <kind> <amp_g> [seed] [lead_s] [total_s]\n", argv[0]);
        return 1;
    }
    int kind = -1;
    for (int k = 0; k < QS_SYN_COUNT; k++) {
        char name[32];
        snprintf(name, sizeof name, "%s", qs_synth_name(k));
        for (char *c = name; *c; c++) if (*c == ' ') *c = '_';
        if (!strcmp(name, argv[1])) kind = k;
    }
    if (kind < 0) { fprintf(stderr, "unknown kind %s\n", argv[1]); return 1; }
    float amp = (float)atof(argv[2]);
    unsigned long long seed = argc > 3 ? strtoull(argv[3], NULL, 10) : 1;
    struct qs_rng r = { seed };
    double lead = argc > 4 ? atof(argv[4]) : 10.0, total = argc > 5 ? atof(argv[5]) : 40.0;
    int n = (int)(total * QS_AI_RATE_HZ), start = (int)(lead * QS_AI_RATE_HZ);
    if (n < start + 100 || n > 100000) { fprintf(stderr, "bad lengths\n"); return 1; }
    float *buf = calloc((size_t)n, sizeof *buf);
    float peak = qs_synth(&r, kind, buf, n, start, amp);
    printf("# synthetic %s, amp %.3f g, peak %.3f g, seed %llu (qs_synth.c)\n", qs_synth_name(kind), amp,
           peak, seed);
    printf("# t_s,g\n");
    for (int i = 0; i < n; i++) printf("%.2f,%.5f\n", (i - start) / (double)QS_AI_RATE_HZ, buf[i]);
    free(buf);
    return 0;
}
