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
#include <stdarg.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/slog2.h>
#include <sys/syspage.h>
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

/* MsgSend with a kernel timeout (TimerTimeout on the SEND and REPLY blocked
 * states). A frozen server must never freeze its client: without this, a
 * stopped vehicled kept smrmd blocked in MsgSend, and superd had to restart
 * both. Returns like MsgSend; errno ETIMEDOUT on timeout. */
static inline long qs_send_timeout(int coid, const void *smsg, size_t sbytes,
                                   void *rmsg, size_t rbytes, uint64_t timeout_ns)
{
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &timeout_ns, NULL);
    return MsgSend(coid, smsg, sbytes, rmsg, rbytes);
}
#define QS_SEND_TIMEOUT_CAR_NS  (20u * 1000000u)   /* smrmd -> vehicled (2 ticks)  */
#define QS_SEND_TIMEOUT_NS      (50u * 1000000u)   /* inputs -> smrmd               */

/* ---------------- QNX hardening helpers (W1) ---------------- */

/* Core pinning (runmask). Safety daemons (priority >= 45) run on CPU 0; the AI
 * runs on CPU 1 and telemetry/helpers on CPU 2, so background work never
 * competes for the safety core. QNX 8.0 only accepts a runmask that matches a
 * scheduler cluster (by default: one CPU, or all CPUs), so each process gets one
 * CPU, not a "CPUs 1-7" mask. The mask is inherited by threads created later.
 * Returns 0 or -1. */
#define QS_SAFETY_PRIO_MIN 45
static inline int qs_pin_cpus(const char *who, int cpu)
{
    int ncpu = _syspage_ptr->num_cpu;
    if (cpu >= ncpu) cpu = ncpu - 1;
    if (ncpu < 2) return 0;                              /* nothing to separate */
    unsigned mask = 1u << cpu;
    struct { int size; unsigned run; unsigned inherit; } rm = { 1, mask, mask };   /* RMSK_SIZE(<=32) == 1 */
    if (ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET_INHERIT, &rm) == -1) {
        fprintf(stderr, "%s: cannot set CPU runmask: %s\n", who, strerror(errno));
        return -1;
    }
    printf("%s: pinned to CPU %d%s (runmask 0x%x of %d CPUs)\n", who, cpu,
           cpu == 0 ? ", the safety core" : ", away from the safety core", mask, ncpu);
    return 0;
}

/* Least privilege with QNX abilities: deny and lock everything this daemon
 * does not need, for root and non-root alike, so even a compromised process
 * cannot get it back. QS_ALLOW_* keep what a daemon needs. */
#define QS_ALLOW_SPAWN  0x1u     /* superd (children), telemd (cpuhog via ctl) */
static inline int qs_lockdown(const char *who, unsigned allow)
{
    static const unsigned deny[] = {
        PROCMGR_AID_SPAWN_SETUID, PROCMGR_AID_SPAWN_SETGID, PROCMGR_AID_SETUID, PROCMGR_AID_SETGID,
        PROCMGR_AID_PATHSPACE, PROCMGR_AID_REBOOT, PROCMGR_AID_CPUMODE, PROCMGR_AID_RUNSTATE,
        PROCMGR_AID_CONFSET, PROCMGR_AID_RSRCDBMGR, PROCMGR_AID_MEM_ADD, PROCMGR_AID_MEM_PHYS,
        PROCMGR_AID_MEM_SPECIAL, PROCMGR_AID_MEM_PEER, PROCMGR_AID_CLOCKSET, PROCMGR_AID_INTERRUPT,
        PROCMGR_AID_IO, PROCMGR_AID_TRACE, PROCMGR_AID_PRIORITY, PROCMGR_AID_CHROOT,
        PROCMGR_AID_SWAP, PROCMGR_AID_XPROCESS_DEBUG, PROCMGR_AID_XPROCESS_MEM_READ,
        PROCMGR_AID_MOUNTIFS, PROCMGR_AID_PRIVREG, PROCMGR_AID_KPIPE_CREATE,
    };
    /* not inherited: a child (superd's daemons, telemd's cpuhog) sets its own limits */
    const unsigned how = PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK |
                         PROCMGR_AOP_INHERIT_NO;
    int bad = 0, n = 0;
    for (size_t i = 0; i < sizeof deny / sizeof deny[0]; i++, n++)
        if (procmgr_ability(0, how | deny[i], PROCMGR_AID_EOL) != EOK) bad++;
    if (!(allow & QS_ALLOW_SPAWN)) {
        n += 2;
        if (procmgr_ability(0, how | PROCMGR_AID_SPAWN, PROCMGR_AID_EOL) != EOK) bad++;
        if (procmgr_ability(0, how | PROCMGR_AID_FORK, PROCMGR_AID_EOL) != EOK) bad++;
    }
    printf("%s: abilities locked down (%d denied%s%s)\n", who, n - bad,
           (allow & QS_ALLOW_SPAWN) ? ", may still spawn" : ", no spawn/fork", bad ? ", some refused" : "");
    return bad ? -1 : 0;
}

/* Lock all memory in RAM: no page faults later in the control loop. */
static inline int qs_lock_memory(const char *who)
{
    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        printf("%s: mlockall not allowed (%s); running without it\n", who, strerror(errno));
        return -1;
    }
    printf("%s: memory locked (mlockall)\n", who);
    return 0;
}

/* Logging: every line goes to stdout (console / dashboard) and to the QNX
 * system logger slog2 (read on the target with: slog2info -b <daemon>). */
static slog2_buffer_t qs_slog_buf;
static inline void qs_log_init(const char *who)
{
    static slog2_buffer_set_config_t cfg;
    cfg.num_buffers = 1;
    cfg.buffer_set_name = who;
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = who;
    cfg.buffer_config[0].num_pages = 8;
    if (slog2_register(&cfg, &qs_slog_buf, 0) != 0) qs_slog_buf = NULL;
}
static inline void qs_log(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fputs(line, stdout);
    if (qs_slog_buf) {
        if (n > 0 && n < (int)sizeof line && line[n - 1] == '\n') line[n - 1] = 0;
        slog2c(qs_slog_buf, 0, SLOG2_INFO, line);
    }
}

/* Everything above in one call, for a daemon after its setup is done. */
static inline void qs_harden(const char *who, int prio, unsigned allow)
{
    qs_pin_cpus(who, prio >= QS_SAFETY_PRIO_MIN ? 0 : (strcmp(who, "aid") == 0 ? 1 : 2));
    if (prio >= QS_SAFETY_PRIO_MIN) qs_lock_memory(who);
    qs_lockdown(who, allow);
}

#endif /* QS_QNX_H */
