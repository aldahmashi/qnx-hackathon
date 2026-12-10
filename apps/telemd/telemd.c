/*
 * telemd — QuakeStop telemetry (lowest priority; never in the safety path).
 *
 * - Reads shared memory /qs_state (seqlock snapshot) 20 times a second and
 *   sends it as one JSON line per UDP packet to the host dashboard
 *   (QS_PORT_TELEM).
 * - Resource manager: /dev/quakestop/status. `cat /dev/quakestop/status` on
 *   the target prints the live state, process health and alert counters.
 *
 * Usage: telemd [-h host_ip] [-p port] [-P prio] [-n]   (-n: no resource manager)
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <sys/iofunc.h>
#include <sys/socket.h>
#include <math.h>
#include "qs_qnx.h"
#include "qs_ai.h"

static struct qs_shared *shm;
static struct qs_ai_shared *ai;   /* NULL until sensord/superd created it */
static const char *proc_name[QS_P_COUNT] = { "superd", "vehicled", "smrmd", "alertd",
                                             "sensord", "aid", "telemd" };
static const char *rej_name[QS_REJ_COUNT] = { "ok", "bad_magic", "unapproved", "stale",
                                              "replay", "implausible", "forged" };

static int vote_on(const struct qs_shared *s, int src, uint64_t now)
{
    uint64_t t = s->dec.vote_ms[src];
    return t && now >= t && now - t <= QS_VOTE_WINDOW_MS;
}

/* ---------------- /dev/quakestop/status ---------------- */
static char status_buf[3072];
static int  status_len;

static void format_status(void)
{
    struct qs_shared s;
    qs_shm_read(shm, &s);
    uint64_t now = qs_now_ms();
    int n = 0;
    n += snprintf(status_buf + n, sizeof status_buf - n,
                  "QuakeStop status\n"
                  "state        %s (for %.1f s)\n"
                  "car          pos %.1f m, speed %.1f km/h, accel %.2f m/s^2%s%s%s\n"
                  "follower     gap %.1f m, speed %.1f km/h\n"
                  "stop target  %s",
                  qs_state_name(s.dec.state),
                  s.dec.state_since_ms ? (now - s.dec.state_since_ms) / 1000.0 : 0.0,
                  s.car.pos_m, s.car.speed_mps * 3.6, s.car.accel_mps2,
                  s.car.hazards ? ", HAZARDS" : "", s.car.park_brake ? ", PARK BRAKE" : "",
                  s.car.degraded ? ", DEGRADED (no commands)" : "",
                  s.car.pos_m - s.car.follower_pos_m - 4.5, s.car.follower_speed_mps * 3.6,
                  s.dec.stop_target_m < 0 ? "in lane / none\n" : "");
    if (s.dec.stop_target_m >= 0)
        n += snprintf(status_buf + n, sizeof status_buf - n, "%.1f m\n", s.dec.stop_target_m);
    if (s.dec.s_arrival_abs_ms)
        n += snprintf(status_buf + n, sizeof status_buf - n, "S-wave       %+.1f s, intensity %.1f\n",
                      ((double)s.dec.s_arrival_abs_ms - (double)now) / 1000.0, s.dec.pred_intensity);
    n += snprintf(status_buf + n, sizeof status_buf - n,
                  "votes        official %d, roadside %d, own sensor %d\n"
                  "alerts       accepted %u, rejected:",
                  vote_on(&s, QS_SRC_OFFICIAL, now), vote_on(&s, QS_SRC_ROADSIDE, now),
                  vote_on(&s, QS_SRC_OWN_IMU, now), s.alerts_accepted);
    for (int i = 1; i < QS_REJ_COUNT; i++)
        n += snprintf(status_buf + n, sizeof status_buf - n, " %s %u", rej_name[i], s.alerts_rejected[i]);
    if (!ai) ai = qs_ai_map(0);
    if (ai) {
        n += snprintf(status_buf + n, sizeof status_buf - n,
                      "\nplan         %s\n"
                      "AI           %s, smoothed score %.2f, %u windows, last %u us (max %u us)\n"
                      "             road shaking kept from voting: %u\n"
                      "model        %s",
                      qs_plan_name(ai->plan), ai->is_quake ? "EARTHQUAKE" : "road / quiet", ai->smoothed,
                      ai->evals, ai->last_eval_us, ai->max_eval_us, ai->ai_blocked, ai->model);
    }
    n += snprintf(status_buf + n, sizeof status_buf - n, "\nprocess      heartbeat age   restarts\n");
    for (int p = 0; p < QS_P_COUNT; p++) {
        if (!s.heartbeat_ms[p]) continue;
        n += snprintf(status_buf + n, sizeof status_buf - n, "  %-10s %8llu ms   %u\n", proc_name[p],
                      (unsigned long long)(now > s.heartbeat_ms[p] ? now - s.heartbeat_ms[p] : 0),
                      s.restarts[p]);
    }
    status_len = n < (int)sizeof status_buf ? n : (int)sizeof status_buf - 1;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int st = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (st != EOK) return st;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    if (ocb->offset == 0) format_status();          /* fresh snapshot per read */
    off_t off = ocb->offset;
    size_t n = off < status_len ? (size_t)(status_len - off) : 0;
    if (n > _IO_READ_GET_NBYTES(msg)) n = _IO_READ_GET_NBYTES(msg);
    _IO_SET_READ_NBYTES(ctp, n);
    if (n == 0) return _RESMGR_NPARTS(0);
    SETIOV(ctp->iov, status_buf + off, n);
    ocb->offset += n;
    return _RESMGR_NPARTS(1);
}

static dispatch_t *dpp;

/* Register /dev/quakestop/status (needs root / PROCMGR_AID_PATHSPACE). */
static int resmgr_setup(void)
{
    static resmgr_connect_funcs_t cfuncs;
    static resmgr_io_funcs_t iofuncs;
    static iofunc_attr_t attr;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cfuncs, _RESMGR_IO_NFUNCS, &iofuncs);
    iofuncs.read = io_read;
    iofunc_attr_init(&attr, S_IFREG | 0444, NULL, NULL);
    dpp = dispatch_create();
    if (!dpp) { perror("telemd: dispatch_create"); return -1; }
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;
    if (resmgr_attach(dpp, &rattr, QS_DEV_PATH "/status", _FTYPE_ANY, 0, &cfuncs, &iofuncs, &attr) < 0) {
        fprintf(stderr, "telemd: cannot register %s/status: %s (start it as root; -n to skip)\n",
                QS_DEV_PATH, strerror(errno));
        return -1;
    }
    printf("telemd: resource manager %s/status ready\n", QS_DEV_PATH);
    return 0;
}

static void *resmgr_thread(void *arg)
{
    (void)arg;
    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if (!(ctp = dispatch_block(ctp))) continue;
        dispatch_handler(ctp);
    }
    return NULL;
}

/* Least privilege: after registering the path, stop being root. */
static void drop_root(void)
{
    if (geteuid() != 0) return;
    const char *su = getenv("SUDO_UID"), *sg = getenv("SUDO_GID");
    uid_t uid = su ? (uid_t)atoi(su) : 1000;
    gid_t gid = sg ? (gid_t)atoi(sg) : 1000;
    if (setgid(gid) == 0 && setuid(uid) == 0)
        printf("telemd: dropped root, now running as uid %d\n", (int)getuid());
    else
        perror("telemd: cannot drop root");
}

/* ---------------- UDP telemetry ---------------- */
int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *host = "192.168.122.1";      /* the WSL2 host as seen from the QEMU VM */
    int port = QS_PORT_TELEM, prio = 8, use_resmgr = 1, opt;
    while ((opt = getopt(argc, argv, "h:p:P:n")) != -1) {
        switch (opt) {
        case 'h': host = optarg; break;
        case 'p': port = atoi(optarg); break;
        case 'P': prio = atoi(optarg); break;
        case 'n': use_resmgr = 0; break;
        default:
            fprintf(stderr, "usage: %s [-h host_ip] [-p port] [-P prio] [-n]\n", argv[0]);
            return 1;
        }
    }
    qs_set_priority("telemd", prio);
    shm = qs_shm_map(1);
    if (!shm) { perror("telemd: shm"); return 1; }

    if (use_resmgr && resmgr_setup() == 0) {
        pthread_t th;
        pthread_create(&th, NULL, resmgr_thread, NULL);
    }
    drop_root();

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    if (sock < 0 || inet_pton(AF_INET, host, &to.sin_addr) != 1) {
        fprintf(stderr, "telemd: bad host %s\n", host);
        return 1;
    }
    printf("telemd: sending telemetry to %s:%d at 20 Hz, priority %d\n", host, port, prio);

    for (;;) {
        usleep(50000);
        struct qs_shared s;
        qs_shm_read(shm, &s);
        uint64_t now = qs_now_ms();
        char j[1400];
        int n = snprintf(j, sizeof j,
            "{\"t\":%llu,\"state\":\"%s\",\"reason\":%u,\"since\":%.1f,"
            "\"pos\":%.2f,\"v\":%.2f,\"a\":%.2f,\"fpos\":%.2f,\"fv\":%.2f,"
            "\"haz\":%u,\"pb\":%u,\"doors\":%u,\"deg\":%u,\"target\":%.1f,"
            "\"eta\":%.2f,\"intensity\":%.1f,\"votes\":[%d,%d,%d],"
            "\"acc\":%u,\"rej\":%u,\"first_brake_ms\":%lld,\"hb\":{",
            (unsigned long long)now, qs_state_name(s.dec.state), s.dec.reason,
            s.dec.state_since_ms ? (now - s.dec.state_since_ms) / 1000.0 : 0.0,
            s.car.pos_m, s.car.speed_mps, s.car.accel_mps2, s.car.follower_pos_m,
            s.car.follower_speed_mps, s.car.hazards, s.car.park_brake, s.car.doors_unlocked,
            s.car.degraded, s.dec.stop_target_m,
            s.dec.s_arrival_abs_ms ? ((double)s.dec.s_arrival_abs_ms - (double)now) / 1000.0 : 0.0,
            s.dec.pred_intensity, vote_on(&s, QS_SRC_OFFICIAL, now), vote_on(&s, QS_SRC_ROADSIDE, now),
            vote_on(&s, QS_SRC_OWN_IMU, now), s.alerts_accepted,
            s.alerts_rejected[QS_REJ_BAD_MAGIC] + s.alerts_rejected[QS_REJ_UNAPPROVED] +
            s.alerts_rejected[QS_REJ_STALE] + s.alerts_rejected[QS_REJ_REPLAY] +
            s.alerts_rejected[QS_REJ_IMPLAUSIBLE] + s.alerts_rejected[QS_REJ_FORGED],
            s.last_first_brake_ms && s.last_alert_recv_ms
                ? (long long)s.last_first_brake_ms - (long long)s.last_alert_recv_ms : -1LL);
        for (int p = 0; p < QS_P_COUNT && n < (int)sizeof j - 64; p++) {
            if (!s.heartbeat_ms[p]) continue;
            n += snprintf(j + n, sizeof j - n, "%s\"%s\":[%llu,%u]", j[n - 1] == '{' ? "" : ",",
                          proc_name[p],
                          (unsigned long long)(now > s.heartbeat_ms[p] ? now - s.heartbeat_ms[p] : 0),
                          s.restarts[p]);
        }
        n += snprintf(j + n, sizeof j - n, "}");
        if (!ai) ai = qs_ai_map(0);
        if (ai && n < (int)sizeof j - 300) {
            float ipk = 0;                              /* own sensor, last 0.2 s */
            for (int i = QS_AI_HIST - 20; i < QS_AI_HIST; i++)
                if (fabsf(ai->hist[i]) > ipk) ipk = fabsf(ai->hist[i]);
            if (now - ai->t_ms > 500) ipk = 0;
            n += snprintf(j + n, sizeof j - n,
                ",\"plan\":\"%s\",\"ipk\":%.3f,\"ai\":{\"p\":%.3f,\"s\":%.3f,\"q\":%u,"
                "\"n\":%u,\"us\":%u,\"max\":%u,\"age\":%lld,\"blk\":%u}",
                qs_plan_name(ai->plan), ipk, ai->score, ai->smoothed, ai->is_quake, ai->evals,
                ai->last_eval_us, ai->max_eval_us,
                ai->eval_t_ms ? (long long)now - (long long)ai->eval_t_ms : -1LL, ai->ai_blocked);
        }
        n += snprintf(j + n, sizeof j - n, "}");
        sendto(sock, j, (size_t)n, 0, (struct sockaddr *)&to, sizeof to);
        shm->heartbeat_ms[QS_P_TELEMD] = now;
    }
}
