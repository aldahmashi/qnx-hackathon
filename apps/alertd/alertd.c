/*
 * alertd — QuakeStop warning gateway.
 *
 * - Listens on UDP QS_PORT_ALERT for struct qs_alert packets (from the
 *   host-side injector, standing in for the national warning network).
 * - Checks every packet (design F1): size + magic, approved sender, stale
 *   (older than QS_ALERT_MAX_AGE_MS), replay (seq must increase per sender),
 *   and plausibility (values inside physical ranges).
 * - Forwards accepted warnings to smrmd by QNX message passing (MsgSend),
 *   counts accepts/rejects in shared memory /qs_state, logs every reject.
 * - Senders QS_PEER_ID_MIN..QS_PEER_ID_MAX are other QuakeStop cars (W2):
 *   the same checks apply, and smrmd counts them as the peer vote only.
 *
 * Usage: alertd [-p port] [-a approved_ids, default 1,101,102,103] [-P prio]
 */
#include <stdlib.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include "qs_qnx.h"

#define MAX_SOURCES 16

static const char *reject_name(int r)
{
    static const char *n[QS_REJ_COUNT] = {
        "ok", "bad size/magic", "sender not approved", "stale",
        "replay", "implausible values", "bad signature" };
    return (r >= 0 && r < QS_REJ_COUNT) ? n[r] : "?";
}

static uint16_t approved[MAX_SOURCES];
static int      n_approved;

/* Replay protection: last accepted seq per sender. */
static struct { uint16_t id; uint32_t seq; int used; } last_seq[MAX_SOURCES];

static int is_approved(uint16_t id)
{
    for (int i = 0; i < n_approved; i++)
        if (approved[i] == id) return 1;
    return 0;
}

static int seq_slot(uint16_t id)
{
    for (int i = 0; i < MAX_SOURCES; i++)
        if (last_seq[i].used && last_seq[i].id == id) return i;
    for (int i = 0; i < MAX_SOURCES; i++)
        if (!last_seq[i].used) { last_seq[i].used = 1; last_seq[i].id = id; last_seq[i].seq = 0; return i; }
    return 0;
}

static int plausible(const struct qs_alert *a, uint64_t now)
{
    if (a->cancel > 1) return 0;
    if (a->issued_ms > now + QS_ALERT_MAX_AGE_MS) return 0;     /* from the future   */
    if (a->cancel) return 1;                                     /* cancel: ids only  */
    if (!(a->magnitude >= 0.0f && a->magnitude <= 10.0f)) return 0;
    if (!(a->pred_intensity >= 0.0f && a->pred_intensity <= 7.0f)) return 0;
    if (!(a->depth_km >= 0.0f && a->depth_km <= 700.0f)) return 0;
    if (!(a->epi_lat >= -90.0 && a->epi_lat <= 90.0)) return 0;
    if (!(a->epi_lon >= -180.0 && a->epi_lon <= 180.0)) return 0;
    if (a->s_arrival_ms > 300000u) return 0;                     /* > 5 min: nonsense */
    if (a->origin_ms > a->issued_ms + 1000u) return 0;           /* issued before quake */
    if (a->issued_ms - a->origin_ms > 300000u) return 0;
    return 1;
}

/* Returns QS_REJ_OK or a reject reason. */
static int check(const struct qs_alert *a, ssize_t len, uint64_t now)
{
    if (len != (ssize_t)sizeof *a || a->magic != QS_ALERT_MAGIC) return QS_REJ_BAD_MAGIC;
    if (!is_approved(a->source_id))                               return QS_REJ_UNAPPROVED;
    if (!plausible(a, now))                                       return QS_REJ_IMPLAUSIBLE;
    if (now > a->issued_ms && now - a->issued_ms > QS_ALERT_MAX_AGE_MS) return QS_REJ_STALE;
    int s = seq_slot(a->source_id);
    if (a->seq <= last_seq[s].seq)                                return QS_REJ_REPLAY;
    return QS_REJ_OK;
}

static void parse_approved(const char *list)
{
    n_approved = 0;
    char buf[128];
    snprintf(buf, sizeof buf, "%s", list);
    for (char *t = strtok(buf, ","); t && n_approved < MAX_SOURCES; t = strtok(NULL, ","))
        approved[n_approved++] = (uint16_t)atoi(t);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);     /* print each line at once (logs, ssh) */
    qs_log_init("alertd");
    int port = QS_PORT_ALERT, prio = 50, opt;
    parse_approved("1,101,102,103");      /* official network + three peer cars */
    while ((opt = getopt(argc, argv, "p:a:P:")) != -1) {
        switch (opt) {
        case 'p': port = atoi(optarg); break;
        case 'a': parse_approved(optarg); break;
        case 'P': prio = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-p port] [-a approved_ids] [-P prio]\n", argv[0]);
            return 1;
        }
    }
    qs_set_priority("alertd", prio);

    struct qs_shared *shm = qs_shm_map(1);
    if (!shm) { perror("alertd: shm"); return 1; }

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) { perror("alertd: socket"); return 1; }
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                                .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(sock, (struct sockaddr *)&addr, sizeof addr) != 0) { perror("alertd: bind"); return 1; }
    /* Wake up every 20 ms even without packets, to keep the heartbeat fresh. */
    struct timeval tv = { 0, 20000 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    qs_harden("alertd", prio, 0);
    qs_log("alertd: listening on UDP %d, %d approved sender(s), priority %d\n",
           port, n_approved, prio);

    int smr = -1;                                    /* connection to smrmd */
    for (;;) {
        union { struct qs_alert a; uint8_t raw[256]; } pkt;
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t len = recvfrom(sock, &pkt, sizeof pkt, 0, (struct sockaddr *)&from, &fl);
        uint64_t now = qs_now_ms();

        if (len < 0) {                               /* timeout: just heartbeat */
            qs_shm_write_begin(shm);
            shm->heartbeat_ms[QS_P_ALERTD] = now;
            qs_shm_write_end(shm);
            continue;
        }

        const struct qs_alert *a = &pkt.a;
        int r = check(a, len, now);
        if (r != QS_REJ_OK) {
            qs_log("alertd: REJECT from %s: %s (src %u seq %u, age %lld ms)\n",
                   inet_ntoa(from.sin_addr), reject_name(r),
                   r != QS_REJ_BAD_MAGIC ? a->source_id : 0, r != QS_REJ_BAD_MAGIC ? a->seq : 0,
                   r != QS_REJ_BAD_MAGIC ? (long long)(now - a->issued_ms) : 0LL);
            qs_shm_write_begin(shm);
            shm->alerts_rejected[r]++;
            shm->heartbeat_ms[QS_P_ALERTD] = now;
            qs_shm_write_end(shm);
            continue;
        }
        last_seq[seq_slot(a->source_id)].seq = a->seq;

        struct qs_msg_alert m = {
            .type = QS_MSG_ALERT, .cancel = a->cancel, .event_id = a->event_id,
            .peer = a->source_id >= QS_PEER_ID_MIN && a->source_id <= QS_PEER_ID_MAX,
            .recv_ms = now, .origin_ms = a->origin_ms,
            .magnitude = a->magnitude, .pred_intensity = a->pred_intensity,
            .epi_lat = a->epi_lat, .epi_lon = a->epi_lon,
            .s_arrival_abs_ms = a->origin_ms + a->s_arrival_ms,
        };
        if (smr < 0) smr = name_open(QS_NAME_SMRMD, 0);
        if (smr < 0 || qs_send_timeout(smr, &m, sizeof m, NULL, 0, QS_SEND_TIMEOUT_NS) < 0) {
            /* smrmd down (superd will restart it); try once more with a new connection. */
            if (smr >= 0) name_close(smr);
            smr = name_open(QS_NAME_SMRMD, 0);
            if (smr < 0 || qs_send_timeout(smr, &m, sizeof m, NULL, 0, QS_SEND_TIMEOUT_NS) < 0)
                fprintf(stderr, "alertd: cannot reach smrmd: %s\n", strerror(errno));
        }
        /* log only after forwarding: logging is a message to the file system, keep it off the safety path */
        qs_log("alertd: ACCEPT %s %u seq %u event %u%s, age %llu ms\n",
               m.peer ? "peer car" : "src", a->source_id, a->seq, a->event_id, a->cancel ? " CANCEL" : "",
               (unsigned long long)(now > a->issued_ms ? now - a->issued_ms : 0));

        qs_shm_write_begin(shm);
        shm->alerts_accepted++;
        shm->last_alert_recv_ms = now;
        shm->heartbeat_ms[QS_P_ALERTD] = now;
        qs_shm_write_end(shm);
    }
}
