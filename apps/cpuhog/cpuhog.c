/*
 * cpuhog — overload test for QuakeStop: one busy thread per CPU, each pinned
 * to its own CPU, at SCHED_FIFO priority P (default 12) for D seconds.
 *
 * At priority 12 it sits above the AI (10) and below telemetry (20), the
 * network stack (io-sock, 21) and every safety daemon (45-62). So on QNX the
 * AI gets no CPU at all, smrmd falls back to the plain rule, and the warning
 * path keeps its microsecond timing. (ssh at priority 10 also pauses.)
 *
 * Usage: cpuhog [-d seconds] [-P prio] [-t threads] [-w wait_s]
 */
#include <stdlib.h>
#include "qs_qnx.h"

static volatile int stop;
static volatile unsigned long long spins[64];

struct arg { int idx, cpu, prio; };

static void *burn(void *p)
{
    struct arg *a = p;
    struct { int size; unsigned run; unsigned inherit; } rm = { 1, 1u << a->cpu, 1u << a->cpu };
    ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET_INHERIT, &rm);
    struct sched_param sp = { .sched_priority = a->prio };
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    while (!stop) spins[a->idx]++;
    return NULL;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    qs_log_init("cpuhog");
    int secs = 10, prio = 12, nthr = _syspage_ptr->num_cpu, wait_s = 0, opt;
    while ((opt = getopt(argc, argv, "d:P:t:w:")) != -1) {
        switch (opt) {
        case 'd': secs = atoi(optarg); break;
        case 'P': prio = atoi(optarg); break;
        case 't': nthr = atoi(optarg); break;
        case 'w': wait_s = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-d seconds] [-P prio] [-t threads] [-w wait_s]\n", argv[0]);
            return 1;
        }
    }
    if (nthr < 1) nthr = 1;
    if (nthr > 64) nthr = 64;
    if (secs < 1 || secs > 120) secs = 10;              /* never hog for long */
    if (wait_s > 0) sleep((unsigned)wait_s);
    /* the controlling thread runs above the hogs so it can always stop them */
    struct sched_param sp = { .sched_priority = prio + 1 };
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    qs_log("cpuhog: %d busy threads at priority %d on %d CPUs for %d s\n", nthr, prio,
           _syspage_ptr->num_cpu, secs);
    pthread_t th[64];
    struct arg args[64];
    for (int i = 0; i < nthr; i++) {
        args[i] = (struct arg){ i, i % _syspage_ptr->num_cpu, prio };
        pthread_create(&th[i], NULL, burn, &args[i]);
    }
    sleep((unsigned)secs);
    stop = 1;
    unsigned long long total = 0;
    for (int i = 0; i < nthr; i++) { pthread_join(th[i], NULL); total += spins[i]; }
    qs_log("cpuhog: done, %.1f billion loop turns\n", total / 1e9);
    return 0;
}
