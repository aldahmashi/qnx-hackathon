/*
 * qs_qnx.h — small QNX helpers shared by the QuakeStop daemons.
 * QNX-only (uses <sys/neutrino.h>); not used by libquakestop.
 */
#ifndef QS_QNX_H
#define QS_QNX_H

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "quakestop.h"

/* One clock for every process: CLOCK_REALTIME in milliseconds.
 * (Warnings carry absolute times, so all parts must share this clock.) */
static inline uint64_t qs_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Microsecond clock for latency measurements. */
static inline uint64_t qs_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

/* Run the calling thread at SCHED_FIFO priority prio. Returns 0 or errno. */
static inline int qs_set_priority(const char *who, int prio)
{
    struct sched_param sp = { .sched_priority = prio };
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != 0) {
        fprintf(stderr, "%s: cannot set SCHED_FIFO priority %d: %s (run with sudo or 'on -p')\n",
                who, prio, strerror(rc));
        return rc;
    }
    int pol;
    if (pthread_getschedparam(pthread_self(), &pol, &sp) == 0 && sp.sched_priority != prio)
        fprintf(stderr, "%s: asked for priority %d, got %d\n", who, prio, sp.sched_priority);
    return 0;
}

/* Map /qs_state. create=1 creates it if missing. Returns NULL on failure. */
static inline struct qs_shared *qs_shm_map(int create)
{
    int fd = shm_open(QS_SHM_NAME, O_RDWR | (create ? O_CREAT : 0), 0666);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size < (off_t)sizeof(struct qs_shared)) {
        if (ftruncate(fd, sizeof(struct qs_shared)) != 0) { close(fd); return NULL; }
    }
    void *p = mmap(NULL, sizeof(struct qs_shared), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return NULL;
    struct qs_shared *s = p;
    if (s->version == 0) s->version = QS_PROTO_VERSION;
    return s;
}

/* Seqlock: writers call begin/end around updates; readers use qs_shm_read. */
static inline void qs_shm_write_begin(struct qs_shared *s) { s->seq++; __sync_synchronize(); }
static inline void qs_shm_write_end(struct qs_shared *s)   { __sync_synchronize(); s->seq++; }

static inline void qs_shm_read(const struct qs_shared *s, struct qs_shared *out)
{
    uint32_t a, b;
    do {
        a = s->seq; __sync_synchronize();
        memcpy(out, (const void *)s, sizeof(*out));
        __sync_synchronize(); b = s->seq;
    } while ((a & 1u) || a != b);
}

static inline void qs_heartbeat(struct qs_shared *s, int proc)
{
    if (s) s->heartbeat_ms[proc] = qs_now_ms();
}

/* Periodic timer that delivers a pulse with `code` to channel chid.
 * The pulse carries the caller's own priority: a QNX server thread runs at
 * the priority of what it last received, so a default-priority pulse would
 * drop a priority-60 daemon to 10 on every tick. */
static inline int qs_start_tick(int chid, int code, int period_ms)
{
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid < 0) return -1;
    struct sched_param sp;
    int policy;
    int prio = 10;
    if (pthread_getschedparam(pthread_self(), &policy, &sp) == 0) prio = sp.sched_priority;
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, prio, code, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &tid) != 0) return -1;
    struct itimerspec it = {
        .it_value    = { 0, (long)period_ms * 1000000L },
        .it_interval = { 0, (long)period_ms * 1000000L },
    };
    return timer_settime(tid, 0, &it, NULL);
}

/* Handle the system messages a name_attach() channel receives.
 * Returns 1 if the message was handled (caller should continue). */
static inline int qs_handle_system_msg(int rcvid, const void *msg)
{
    const struct _pulse *p = msg;
    if (rcvid == 0) {                                   /* a pulse */
        if (p->code == _PULSE_CODE_DISCONNECT) { ConnectDetach(p->scoid); return 1; }
        if (p->code == _PULSE_CODE_UNBLOCK)    { return 1; }
        return 0;                                       /* our own pulse */
    }
    uint16_t type = *(const uint16_t *)msg;
    if (type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); return 1; }
    if (type > _IO_BASE && type <= _IO_MAX) { MsgError(rcvid, ENOSYS); return 1; }
    return 0;
}

#endif /* QS_QNX_H */
