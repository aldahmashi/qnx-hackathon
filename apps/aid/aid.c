/*
 * aid — QuakeStop AI: is the car's own shaking an earthquake or the road?
 *
 * Potholes, speed bumps, rail joints and hard braking all shake a car hard.
 * Without help, the own-sensor vote would stop the car for them. aid tells
 * an earthquake from road vibration with a small neural network (15 features
 * -> 16 -> 1, trained on the host by tools/ai/train.c and tested on real
 * earthquakes), so the own sensor only votes for real earthquakes.
 *
 * - Wakes on a pulse from sensord (every 0.2 s while data flows) and takes a
 *   consistent copy of the last 10 s from shared memory /qs_ai.
 * - Quiet windows (< QS_AI_FLOOR_G) are not scored. Others: features ->
 *   network -> smoothed decision (qs_ai_vote_update, same code as training).
 * - Sends QS_MSG_AI to smrmd every evaluation and as a keep-alive every
 *   0.5 s (smrmd treats silence > 3 s as "no AI" and goes back to the raw rule).
 * - Runs at priority 10, the lowest of QuakeStop: a busy CPU starves the AI
 *   first, never the braking. The pulse priority is fixed at 10 too, so the
 *   pulse cannot lift aid to sensord's priority.
 * - Every QuakeStop car is a seismometer (W2): when aid confirms an earthquake,
 *   it sends a peer warning (a struct qs_alert with this car's id) over UDP to
 *   the fleet address, so cars further from the epicentre get seconds of
 *   warning. Advisory only: sent after the decision, never waited on.
 *
 * Usage: aid [-P prio] [-I car_id] [-F fleet_ip] [-v]
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include "qs_qnx.h"
#include "qs_ai.h"

#define PULSE_TICK (_PULSE_CODE_MINAVAIL + 1)

typedef union {
    uint16_t type;
    struct _pulse pulse;
} aid_msg_t;

static void send_ai(int *smr, const struct qs_ai_vote *v, uint64_t now)
{
    struct qs_msg_ai m = { .type = QS_MSG_AI, .is_quake = (uint16_t)v->quake, .score = v->ema, .t_ms = now };
    if (*smr < 0) *smr = name_open(QS_NAME_SMRMD, 0);
    if (*smr >= 0 && qs_send_timeout(*smr, &m, sizeof m, NULL, 0, QS_SEND_TIMEOUT_NS) < 0 && errno != ETIMEDOUT) {
        name_close(*smr); *smr = -1;
    }
}

/* JMA-style instrumental intensity from peak acceleration (approximation
   I = 2 log10(PGA in gal) + 0.94); 0.3 g -> 5.9, 0.05 g -> 4.3. */
static float intensity_from_g(float g)
{
    float gal = g * 980.665f;
    return gal > 1.0f ? 2.0f * log10f(gal) + 0.94f : 0.0f;
}

/* Tell the other cars: "I am shaking, and it is an earthquake". */
static void send_peer_warning(int sock, const struct sockaddr_in *to, uint16_t car_id,
                              uint64_t felt_ms, float peak_g)
{
    static uint32_t event;
    uint64_t now = qs_now_ms();
    struct qs_alert a = {
        .magic = QS_ALERT_MAGIC, .source_id = car_id,
        .seq = (uint32_t)(now / 10),          /* increases across restarts too */
        .event_id = ++event, .issued_ms = now, .origin_ms = felt_ms,
        .pred_intensity = intensity_from_g(peak_g), .magnitude = 0.0f,
        .s_arrival_ms = 0,                    /* the shaking is here, at this car */
    };
    ssize_t n = sendto(sock, &a, sizeof a, MSG_DONTWAIT, (const struct sockaddr *)to, sizeof *to);
    qs_log("aid: PEER WARNING sent to the fleet as car %u (measured intensity %.1f): %s\n",
           car_id, a.pred_intensity, n == (ssize_t)sizeof a ? "ok" : strerror(errno));
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    qs_log_init("aid");
    int prio = 10, verbose = 0, opt, car_id = QS_PEER_ID_MIN;
    const char *fleet = "192.168.122.1";      /* demo: the host dashboard stands in for the other cars */
    while ((opt = getopt(argc, argv, "P:I:F:v")) != -1) {
        switch (opt) {
        case 'P': prio = atoi(optarg); break;
        case 'I': car_id = atoi(optarg); break;
        case 'F': fleet = optarg; break;
        case 'v': verbose = 1; break;
        default:
            fprintf(stderr, "usage: %s [-P prio] [-I car_id] [-F fleet_ip] [-v]\n", argv[0]);
            return 1;
        }
    }
    qs_set_priority("aid", prio);

    struct qs_shared *shm = qs_shm_map(1);
    struct qs_ai_shared *ai = qs_ai_map(0);
    if (!ai) ai = qs_ai_map(1);                 /* running without superd */
    if (!shm || !ai) { perror("aid: shm"); return 1; }
    snprintf(ai->model, sizeof ai->model, "%s", qs_ai_model_info);
    ai->score = ai->smoothed = 0;                 /* a restarted aid starts from "road" */
    ai->is_quake = 0;
    ai->eval_t_ms = qs_now_ms();

    int fleet_sock = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in fleet_addr = { .sin_family = AF_INET, .sin_port = htons(QS_PORT_FLEET) };
    if (fleet_sock < 0 || inet_aton(fleet, &fleet_addr.sin_addr) == 0) {
        fprintf(stderr, "aid: no fleet address (%s): peer warnings off\n", fleet);
        if (fleet_sock >= 0) close(fleet_sock);
        fleet_sock = -1;
    }

    name_attach_t *att = name_attach(NULL, QS_NAME_AID, 0);
    if (!att) { perror("aid: name_attach"); return 1; }
    if (qs_start_tick(att->chid, PULSE_TICK, 500) != 0) { perror("aid: timer"); return 1; }
    qs_harden("aid", prio, 0);
    qs_log("aid: ready (%s), priority %d, model: %s\n", QS_NAME_AID, prio, qs_ai_model_info);
    if (fleet_sock >= 0)
        qs_log("aid: peer warnings go to %s:%d as car %d\n", fleet, QS_PORT_FLEET, car_id);

    static float hist[QS_AI_HIST];
    struct qs_ai_vote vote = { 0 };
    uint32_t last_written = 0;
    int smr = -1, last_quake = 0;

    for (;;) {
        aid_msg_t msg;
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, NULL);
        if (rcvid < 0) continue;
        if (qs_handle_system_msg(rcvid, &msg)) continue;
        if (rcvid > 0) { MsgError(rcvid, ENOSYS); continue; }
        qs_heartbeat(shm, QS_P_AID);
        if (msg.pulse.code == PULSE_TICK) {
            /* keep-alive every 0.5 s, so smrmd knows the AI is running even when
               no data flows (a silent AI makes smrmd fall back to the raw rule) */
            uint64_t now = qs_now_ms();
            if (ai->t_ms && now - ai->t_ms > 1000 && vote.quake) {
                memset(&vote, 0, sizeof vote);            /* data stopped: forget */
                ai->is_quake = 0;
                ai->score = ai->smoothed = 0;
                qs_log("aid: no data for 1 s, decision reset\n");
                last_quake = 0;
            }
            ai->eval_t_ms = now;                          /* "aid alive" for telemd */
            send_ai(&smr, &vote, now);
            continue;
        }
        if (msg.pulse.code != QS_PULSE_AI) continue;

        /* consistent copy (sensord may write meanwhile: retry) */
        uint32_t written = 0;
        for (int tries = 0; tries < 5; tries++) {
            uint32_t a = ai->seq;
            __sync_synchronize();
            memcpy(hist, (const void *)ai->hist, sizeof hist);
            written = ai->written;
            __sync_synchronize();
            if (!(a & 1) && a == ai->seq) break;
        }
        if (written == last_written) continue;      /* nothing new (pulses can pile up) */
        uint32_t dt_ms = (written - last_written) * 1000u / QS_AI_RATE_HZ;
        last_written = written;
        if (dt_ms > 1000) dt_ms = QS_AI_EVAL_MS;    /* after a gap: one step */

        uint64_t t0 = qs_now_us();
        float peak = 0, p = 0, f[QS_AI_NFEAT];
        for (int i = QS_AI_HIST - QS_AI_WIN; i < QS_AI_HIST; i++)
            if (fabsf(hist[i]) > peak) peak = fabsf(hist[i]);
        int scored = peak >= QS_AI_FLOOR_G && written >= QS_AI_WIN;
        if (scored) {
            qs_ai_features(hist, f);
            p = qs_ai_predict(f);
        }
        int quake = qs_ai_vote_update(&vote, p, dt_ms);
        uint32_t us = (uint32_t)(qs_now_us() - t0);

        ai->score = p;
        ai->smoothed = vote.ema;
        ai->is_quake = (uint32_t)quake;
        ai->evals += scored;
        if (scored) {
            ai->last_eval_us = us;
            if (us > ai->max_eval_us) ai->max_eval_us = us;
            memcpy(ai->feat, f, sizeof f);
        }
        ai->eval_t_ms = qs_now_ms();

        send_ai(&smr, &vote, ai->eval_t_ms);

        if (quake != last_quake)
            qs_log("aid: %s (smoothed %.2f, window peak %.3f g, %u us)\n",
                   quake ? "EARTHQUAKE confirmed" : "back to road / quiet", vote.ema, peak, us);
        if (quake && !last_quake && fleet_sock >= 0)     /* after the decision went to smrmd */
            send_peer_warning(fleet_sock, &fleet_addr, (uint16_t)car_id,
                              ai->eval_t_ms - QS_AI_CONFIRM_MS, peak);
        else if (verbose && scored)
            qs_log("aid: score %.2f smoothed %.2f peak %.3f g (%u us)\n", p, vote.ema, peak, us);
        last_quake = quake;
    }
}
