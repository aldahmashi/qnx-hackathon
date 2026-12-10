/*
 * sensord — QuakeStop shaking sensor daemon.
 *
 * - Listens on UDP QS_PORT_SHAKE for struct qs_shake packets (20 samples each,
 *   from the car's own motion sensor or a roadside station; in the demo they
 *   come from tools/inject_shake.py, replaying real or synthetic records).
 * - For each packet: peak acceleration -> level (0 none, 1 weak, 2 strong),
 *   sent to smrmd as QS_MSG_SHAKE by QNX message passing.
 * - Frozen-sensor check: no packet from a source for STALE_MS, or the same
 *   value repeated for a whole packet, -> stale=1 (stale data never votes).
 *
 * - AI feed (own IMU only): the last 10 s of samples go into shared memory
 *   /qs_ai, then a non-blocking pulse at priority 10 wakes aid (see qs_ai.h).
 *   This happens after the safety message, and can never block it.
 *
 * Usage: sensord [-p port] [-P prio]
 */
#include <math.h>
#include <stdlib.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <string.h>
#include "qs_qnx.h"
#include "qs_ai.h"

#define STALE_MS      500       /* no packet for this long -> stale          */
#define WEAK_G        0.02f     /* ~ JMA intensity 3                          */
#define STRONG_G      0.10f     /* ~ JMA intensity 5-lower                    */

struct src_state {
    uint64_t last_rx_ms;        /* 0 = never heard                            */
    uint32_t last_seq;
    int      stale_sent;        /* stale already reported                     */
};
static struct src_state src[4]; /* indexed by qs_source                       */

static int smr = -1;

/* ---- AI feed ---- */
static struct qs_ai_shared *ai;
static int aid = -1;
static uint64_t aid_retry_ms;

static void feed_ai(const float *x, int n, uint64_t now)
{
    if (!ai) ai = qs_ai_map(0);
    if (!ai) return;
    ai->seq++; __sync_synchronize();
    memmove(ai->hist, ai->hist + n, (QS_AI_HIST - n) * sizeof(float));
    memcpy(ai->hist + QS_AI_HIST - n, x, n * sizeof(float));
    ai->written += (uint32_t)n;
    ai->t_ms = now;
    __sync_synchronize(); ai->seq++;
    if (aid < 0 && now >= aid_retry_ms) {          /* aid not running: try once a second */
        aid = name_open(QS_NAME_AID, 0);
        if (aid < 0) aid_retry_ms = now + 1000;
    }
    /* A pulse is queued, never waited on: the AI cannot slow this process. */
    if (aid >= 0 && MsgSendPulse(aid, QS_AI_PULSE_PRIO, QS_PULSE_AI, 0) != 0) {
        name_close(aid);
        aid = -1;
    }
}

static void send_shake(uint16_t source, int stale, int level, float peak, uint64_t now)
{
    struct qs_msg_shake m = { .type = QS_MSG_SHAKE, .source = source, .stale = (uint16_t)stale,
                              .level = (uint16_t)level, .peak_g = peak, .t_ms = now };
    if (smr < 0) smr = name_open(QS_NAME_SMRMD, 0);
    if (smr >= 0 && qs_send_timeout(smr, &m, sizeof m, NULL, 0, QS_SEND_TIMEOUT_NS) < 0 && errno != ETIMEDOUT) {
        name_close(smr);        /* smrmd restarted: reconnect next time      */
        smr = -1;
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    qs_log_init("sensord");
    int port = QS_PORT_SHAKE, prio = 45, opt;
    while ((opt = getopt(argc, argv, "p:P:")) != -1) {
        switch (opt) {
        case 'p': port = atoi(optarg); break;
        case 'P': prio = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-p port] [-P prio]\n", argv[0]);
            return 1;
        }
    }
    qs_set_priority("sensord", prio);

    struct qs_shared *shm = qs_shm_map(1);
    if (!shm) { perror("sensord: shm"); return 1; }

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) { perror("sensord: socket"); return 1; }
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                                .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(sock, (struct sockaddr *)&addr, sizeof addr) != 0) { perror("sensord: bind"); return 1; }
    struct timeval tv = { 0, 50000 };            /* wake every 50 ms for stale checks */
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    qs_harden("sensord", prio, 0);
    qs_log("sensord: listening on UDP %d, weak %.2f g, strong %.2f g, priority %d\n",
           port, WEAK_G, STRONG_G, prio);

    int last_level[4] = { -1, -1, -1, -1 };
    for (;;) {
        struct qs_shake pkt;
        ssize_t len = recv(sock, &pkt, sizeof pkt, 0);
        uint64_t now = qs_now_ms();

        /* Stale check for every source we have heard from. */
        for (int s = QS_SRC_ROADSIDE; s <= QS_SRC_OWN_IMU; s++) {
            if (src[s].last_rx_ms && !src[s].stale_sent && now - src[s].last_rx_ms > STALE_MS) {
                qs_log("sensord: source %d STALE (no data for %d ms) -> no vote\n", s, STALE_MS);
                send_shake((uint16_t)s, 1, 0, 0.0f, now);
                src[s].stale_sent = 1;
                last_level[s] = -1;
            }
        }
        qs_heartbeat(shm, QS_P_SENSORD);
        if (len < 0) continue;

        if (len != (ssize_t)sizeof pkt || pkt.magic != QS_SHAKE_MAGIC ||
            (pkt.source != QS_SRC_OWN_IMU && pkt.source != QS_SRC_ROADSIDE)) {
            qs_log("sensord: dropped bad packet (%zd bytes)\n", len);
            continue;
        }
        struct src_state *st = &src[pkt.source];
        if (st->last_rx_ms && pkt.seq <= st->last_seq) continue;    /* old / duplicate */
        st->last_seq = pkt.seq;
        st->last_rx_ms = now;

        float peak = 0.0f, first = pkt.accel_g[0];
        int frozen = 1;
        for (int i = 0; i < QS_SHAKE_SAMPLES; i++) {
            float g = fabsf(pkt.accel_g[i]);
            if (!isfinite(g)) { g = 0.0f; frozen = 1; break; }
            if (g > peak) peak = g;
            if (pkt.accel_g[i] != first) frozen = 0;
        }
        if (frozen) {                       /* identical samples: stuck sensor */
            if (!st->stale_sent) {
                qs_log("sensord: source %u FROZEN (identical samples) -> no vote\n", pkt.source);
                st->stale_sent = 1;
            }
            send_shake(pkt.source, 1, 0, 0.0f, now);
            last_level[pkt.source] = -1;
            continue;
        }
        if (st->stale_sent) {
            qs_log("sensord: source %u data back\n", pkt.source);
            st->stale_sent = 0;
        }
        int level = peak >= STRONG_G ? 2 : peak >= WEAK_G ? 1 : 0;
        if (level != last_level[pkt.source]) {
            qs_log("sensord: source %u level %d (%s), peak %.3f g\n", pkt.source, level,
                   level == 2 ? "STRONG" : level == 1 ? "weak" : "none", peak);
            last_level[pkt.source] = level;
        }
        send_shake(pkt.source, 0, level, peak, now);
        if (pkt.source == QS_SRC_OWN_IMU) {
            float x[QS_SHAKE_SAMPLES];
            memcpy(x, pkt.accel_g, sizeof x);       /* packed struct: copy first */
            feed_ai(x, QS_SHAKE_SAMPLES, now);
        }
    }
}
