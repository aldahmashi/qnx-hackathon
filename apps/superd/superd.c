/*
 * superd — QuakeStop supervisor.
 *
 * - Creates shared memory /qs_state and starts the QuakeStop daemons.
 * - Crash: a child that exits is restarted at once (waitpid, checked every
 *   10 ms at the highest priority in the system).
 * - Freeze: a child whose heartbeat in /qs_state is older than its limit is
 *   killed (SIGKILL) and restarted. smrmd reloads its decision state and
 *   vehicled its car state from /qs_state, so a restart mid-manoeuvre
 *   continues where it stopped.
 * - While smrmd is down, vehicled's own 200 ms rule brakes the car safely.
 *
 * Start with sudo to get /dev/quakestop/status (root is dropped after telemd starts).
 *
 * Usage: superd [-b bindir] [-r route] [-p start_pos_m] [-s kmh] [-P prio]
 *               [-x name ...]   (do not start that daemon, e.g. -x sensord)
 */
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/wait.h>
#include "qs_qnx.h"
#include "qs_ai.h"

extern char **environ;

#define GRACE_MS 1000            /* after a (re)start, before heartbeats count */

struct child {
    const char *name;
    int         proc;            /* enum qs_proc, for heartbeat and restarts   */
    int         hb_limit_ms;     /* heartbeat older than this = frozen         */
    char       *argv[12];
    pid_t       pid;
    uint64_t    started_ms;
    int         disabled;
    int         frozen;          /* SIGKILL sent, waiting for it to be gone   */
};

static struct child kids[] = {
    { "vehicled", QS_P_VEHICLED, QS_HEARTBEAT_LIMIT_MS, {0}, 0, 0, 0, 0 },
    { "smrmd",    QS_P_SMRMD,    QS_HEARTBEAT_LIMIT_MS, {0}, 0, 0, 0, 0 },
    { "alertd",   QS_P_ALERTD,   250,                   {0}, 0, 0, 0, 0 },
    { "sensord",  QS_P_SENSORD,  300,                   {0}, 0, 0, 0, 0 },
    { "aid",      QS_P_AID,      10000,                 {0}, 0, 0, 0, 0 },
    { "telemd",   QS_P_TELEMD,   1000,                  {0}, 0, 0, 0, 0 },
};
#define NKIDS (int)(sizeof kids / sizeof kids[0])

static struct qs_shared *shm;
static struct qs_ai_shared *ext;     /* /qs_ai: pids for /dev/quakestop/ctl */
/* After a restart, give the others time to recover: a frozen vehicled also
 * stalls smrmd (it waits for vehicled's reply), which must not count. */
static uint64_t settle_until_ms;
static uint64_t last_loop_ms;
#define STALL_MS 30          /* superd's own 10 ms loop late by this much = system pause */
#define SETTLE_MS 300
#define DEPENDENT_SETTLE_MS 100   /* after killing a frozen daemon */

/* Who each daemon sends to with MsgSend (it blocks while that server is stuck). */
#define SERVER_STALL_MS 20   /* servers beat every 10 ms */
static struct child *server_kid(const struct child *k)
{
    int sp = k->proc == QS_P_SMRMD ? QS_P_VEHICLED
           : (k->proc == QS_P_ALERTD || k->proc == QS_P_SENSORD || k->proc == QS_P_AID) ? QS_P_SMRMD : -1;
    for (int i = 0; sp >= 0 && i < NKIDS; i++)
        if (kids[i].proc == sp && !kids[i].disabled) return &kids[i];
    return NULL;
}

static void start(struct child *k)
{
    pid_t pid;
    int rc = posix_spawn(&pid, k->argv[0], NULL, NULL, k->argv, environ);
    if (rc != 0) {
        fprintf(stderr, "superd: cannot start %s: %s\n", k->argv[0], strerror(rc));
        k->pid = 0;
        return;
    }
    k->pid = pid;
    k->started_ms = qs_now_ms();
    if (ext) ext->pid[k->proc] = pid;
    qs_log("superd: started %s (pid %d)\n", k->name, (int)pid);
}

static void restart(struct child *k, const char *why)
{
    uint64_t t0 = qs_now_us();
    qs_shm_write_begin(shm);
    shm->restarts[k->proc]++;
    qs_shm_write_end(shm);
    start(k);
    settle_until_ms = qs_now_ms() + SETTLE_MS;
    qs_log("superd: RESTART %s (%s), restart #%u, spawn took %llu us\n", k->name, why,
           shm->restarts[k->proc], (unsigned long long)(qs_now_us() - t0));
}

static char *dup_path(const char *dir, const char *name)
{
    size_t n = strlen(dir) + strlen(name) + 2;
    char *p = malloc(n);
    snprintf(p, n, "%s/%s", dir, name);
    return p;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    qs_log_init("superd");
    const char *bindir = ".", *route = NULL, *pos = NULL, *kmh = NULL;
    int prio = 62, opt;
    while ((opt = getopt(argc, argv, "b:r:p:s:P:x:")) != -1) {
        switch (opt) {
        case 'b': bindir = optarg; break;
        case 'r': route = optarg; break;
        case 'p': pos = optarg; break;
        case 's': kmh = optarg; break;
        case 'P': prio = atoi(optarg); break;
        case 'x':
            for (int i = 0; i < NKIDS; i++)
                if (strcmp(kids[i].name, optarg) == 0) kids[i].disabled = 1;
            break;
        default:
            fprintf(stderr, "usage: %s [-b bindir] [-r route] [-p pos] [-s kmh] [-P prio] [-x name]\n",
                    argv[0]);
            return 1;
        }
    }
    qs_set_priority("superd", prio);
    signal(SIGPIPE, SIG_IGN);

    /* Fresh shared memory for a new run (old decision state must not leak in). */
    shm_unlink(QS_SHM_NAME);
    shm_unlink(QS_AI_SHM_NAME);
    shm = qs_shm_map(1);
    if (!shm) { perror("superd: shm"); return 1; }
    ext = qs_ai_map(1);
    if (!ext) perror("superd: /qs_ai");
    else ext->pid[QS_P_SUPERD] = getpid();
    if (geteuid() == 0) {
        /* the daemons run as the normal user (see below): give them the memory */
        const char *su = getenv("SUDO_UID"), *sg = getenv("SUDO_GID");
        const char *names[2] = { QS_SHM_NAME, QS_AI_SHM_NAME };
        for (int i = 0; i < 2; i++) {
            int fd = shm_open(names[i], O_RDWR, 0);
            if (fd < 0 || fchown(fd, su ? (uid_t)atoi(su) : 1000, sg ? (gid_t)atoi(sg) : 1000) != 0 ||
                fchmod(fd, 0660) != 0)
                fprintf(stderr, "superd: cannot hand %s to the normal user\n", names[i]);
            if (fd >= 0) close(fd);
        }
    }

    /* Build each child's command line. */
    for (int i = 0; i < NKIDS; i++) {
        struct child *k = &kids[i];
        int a = 0;
        k->argv[a++] = dup_path(bindir, k->name);
        if (k->proc == QS_P_VEHICLED) {
            if (pos) { k->argv[a++] = "-p"; k->argv[a++] = (char *)pos; }
            if (kmh) { k->argv[a++] = "-s"; k->argv[a++] = (char *)kmh; }
        }
        if (k->proc == QS_P_SMRMD && route) { k->argv[a++] = "-r"; k->argv[a++] = (char *)route; }
        k->argv[a] = NULL;
    }

    qs_log("superd: supervising %d daemons, priority %d, heartbeat limit %d ms\n",
           NKIDS, prio, QS_HEARTBEAT_LIMIT_MS);
    /* Least privilege: if started as root (needed only for telemd's
     * /dev/quakestop path), start telemd first, then drop root so every
     * other daemon runs as the normal user. */
    if (geteuid() == 0) {
        for (int i = 0; i < NKIDS; i++)
            if (kids[i].proc == QS_P_TELEMD && !kids[i].disabled) { start(&kids[i]); usleep(100000); }
        /* The one root privilege the daemons keep after root is dropped: locking
           their memory in RAM (mlockall). Passed on to the daemons superd starts. */
        if (procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_INHERIT_YES |
                               PROCMGR_AID_MEM_LOCK, PROCMGR_AID_EOL) != EOK)
            qs_log("superd: cannot keep the memory-lock ability for the daemons\n");
        const char *su = getenv("SUDO_UID"), *sg = getenv("SUDO_GID");
        if (setgid(sg ? (gid_t)atoi(sg) : 1000) == 0 && setuid(su ? (uid_t)atoi(su) : 1000) == 0)
            qs_log("superd: dropped root, daemons run as uid %d\n", (int)getuid());
    }
    for (int i = 0; i < NKIDS; i++) {
        if (kids[i].disabled || kids[i].pid) continue;
        start(&kids[i]);
        usleep(50000);           /* vehicled first, then smrmd, then the inputs */
    }
    qs_harden("superd", prio, QS_ALLOW_SPAWN);

    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    for (;;) {
        next.tv_nsec += QS_TICK_MS * 1000000L;
        if (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        uint64_t now = qs_now_ms();

        /* superd has the highest priority: if even it woke up late, the whole
           machine was paused (e.g. the VM was descheduled by the host). That is
           not a frozen daemon, so give everyone time to catch up. */
        if (last_loop_ms && now - last_loop_ms > STALL_MS) {
            qs_log("superd: whole system paused for %llu ms (not a daemon fault), heartbeat checks wait %d ms\n",
                   (unsigned long long)(now - last_loop_ms), SETTLE_MS);
            settle_until_ms = now + SETTLE_MS;
        }
        last_loop_ms = now;

        /* Crashed children. */
        int status;
        pid_t pid;
        while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
            for (int i = 0; i < NKIDS; i++) {
                if (kids[i].pid != pid) continue;
                char why[64];
                if (WIFSIGNALED(status)) snprintf(why, sizeof why, "killed by signal %d", WTERMSIG(status));
                else snprintf(why, sizeof why, "exited with code %d", WEXITSTATUS(status));
                qs_log("superd: %s (pid %d) %s\n", kids[i].name, (int)pid, why);
                kids[i].pid = 0;
                if (kids[i].frozen) {               /* killed above for a missing heartbeat */
                    kids[i].frozen = 0;
                    restart(&kids[i], "frozen");
                    continue;
                }
                if (now - kids[i].started_ms < 1000) {
                    /* crash loop (e.g. bad config): back off instead of spinning */
                    qs_log("superd: %s died within 1 s of starting, retry in 500 ms\n", kids[i].name);
                    kids[i].started_ms = now;
                    continue;
                }
                restart(&kids[i], "crash");
            }
        }

        /* Frozen children (alive but no heartbeat). */
        for (int i = 0; i < NKIDS; i++) {
            struct child *k = &kids[i];
            if (k->disabled) continue;
            if (!k->pid) { if (now - k->started_ms > 500) restart(k, "not running"); continue; }
            if (k->frozen || now - k->started_ms < GRACE_MS || now < settle_until_ms) continue;
            uint64_t hb = shm->heartbeat_ms[k->proc];
            if (hb && now > hb && now - hb > (uint64_t)k->hb_limit_ms) {
                /* Blame the root cause: a client stuck in MsgSend to a stalled
                   server is a victim. If the server it sends to has also missed
                   its heartbeats, kill the server; that releases the client. */
                struct child *srv;
                while ((srv = server_kid(k)) && srv->pid && !srv->frozen &&
                       shm->heartbeat_ms[srv->proc] && now > shm->heartbeat_ms[srv->proc] &&
                       now - shm->heartbeat_ms[srv->proc] > SERVER_STALL_MS) {
                    qs_log("superd: %s is stuck waiting for %s (no heartbeat for %llu ms): blaming %s\n",
                           k->name, srv->name,
                           (unsigned long long)(now - shm->heartbeat_ms[srv->proc]), srv->name);
                    k = srv;
                }
                hb = shm->heartbeat_ms[k->proc];
                qs_log("superd: %s FROZEN (no heartbeat for %llu ms) -> kill and restart\n",
                       k->name, (unsigned long long)(hb && now > hb ? now - hb : 0));   /* hb may have just moved */
                /* Never wait here for it to die: a starved low-priority process
                   (e.g. aid under a CPU hog) can take seconds to finish exiting,
                   and superd must keep watching everyone else meanwhile. The
                   reaper above restarts it as soon as it is gone. */
                kill(k->pid, SIGKILL);
                k->frozen = 1;
                /* A client that was blocked on this server (e.g. smrmd waiting
                   for a reply from a frozen vehicled) is released when the
                   server dies: give the others a moment before judging them. */
                settle_until_ms = now + DEPENDENT_SETTLE_MS;
                break;
            }
        }
        shm->heartbeat_ms[QS_P_SUPERD] = now;
    }
}
