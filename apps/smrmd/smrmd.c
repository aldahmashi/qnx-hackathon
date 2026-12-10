/*
 * smrmd — QuakeStop decision core ("seismic minimum-risk manoeuvre daemon").
 *
 * - Receives accepted warnings (alertd), shaking levels (sensord) and AI
 *   confirmations (aid) by QNX message passing.
 * - Every 10 ms (timer pulse) runs libquakestop's state machine and sends
 *   the resulting command to vehicled (MsgSend, the only path to the car).
 * - Saves its decision state to shared memory /qs_state every tick and
 *   reloads it after a restart, so a crash mid-manoeuvre loses nothing.
 *
 * Usage: smrmd [-r route_file] [-m policy 0|1|2] [-P prio]
 */
#include <stdlib.h>
#include "qs_qnx.h"
#include "qs_ai.h"
#include "qs_lib.h"

#define PULSE_TICK (_PULSE_CODE_MINAVAIL + 1)

typedef union {
    struct _pulse          pulse;
    uint16_t               type;
    struct qs_msg_alert    alert;
    struct qs_msg_shake    shake;
    struct qs_msg_ai       ai;
} smr_msg_t;

static const char *reason_name(uint32_t r)
{
    static const char *n[QS_R_COUNT] = {
        "", "warning accepted", "confirmed 2 of 3", "own strong shaking",
        "official cancel", "no confirmation by ETA (cancel)", "car stopped",
        "shaking ended", "route clear", "stop before structure", "drive off bridge",
        "crawl, stop in lane", "tunnel exit", "no spot in time", "peer car warning" };
    return r < QS_R_COUNT ? n[r] : "?";
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);     /* print each line at once (logs, ssh) */
    qs_log_init("smrmd");
    const char *route_path = NULL;
    int policy = QS_POL_QUAKESTOP, prio = 55, opt;
    while ((opt = getopt(argc, argv, "r:m:P:")) != -1) {
        switch (opt) {
        case 'r': route_path = optarg; break;
        case 'm': policy = atoi(optarg); break;
        case 'P': prio = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-r route] [-m policy] [-P prio]\n", argv[0]);
            return 1;
        }
    }
    qs_set_priority("smrmd", prio);

    static struct qs_route route;
    if (route_path) {
        if (qs_route_load(&route, route_path) != 0) {
            fprintf(stderr, "smrmd: cannot load route %s\n", route_path);
            return 1;
        }
    } else {
        qs_route_straight(&route, 20000.0);
    }

    struct qs_shared *shm = qs_shm_map(1);
    if (!shm) { perror("smrmd: shm"); return 1; }

    struct qs_core core;
    qs_core_init(&core, &route, (uint32_t)policy);
    /* Crash recovery: reload the decision state if it is recent. */
    uint64_t now = qs_now_ms();
    if (shm->heartbeat_ms[QS_P_SMRMD] && now - shm->heartbeat_ms[QS_P_SMRMD] < 5000 &&
        shm->dec.state != QS_ST_NORMAL) {
        core.dec = shm->dec;
        qs_log("smrmd: RECOVERED state %s from shared memory (stop target %.1f m)\n",
               qs_state_name(core.dec.state), core.dec.stop_target_m);
    }

    name_attach_t *att = name_attach(NULL, QS_NAME_SMRMD, 0);
    if (!att) { perror("smrmd: name_attach"); return 1; }
    if (qs_start_tick(att->chid, PULSE_TICK, QS_TICK_MS) != 0) { perror("smrmd: timer"); return 1; }

    int veh = -1;                         /* connection to vehicled */
    struct qs_car car = shm->car;
    uint32_t last_state = core.dec.state, last_plan = core.plan;
    uint64_t alert_recv_us = 0;           /* for warning -> first brake timing */
    struct qs_msg_alert last_alert;
    int alert_to_log = 0;
    struct qs_ai_shared *ai = NULL;       /* dashboard extras (qs_ai.h) */
    uint64_t ai_retry_ms = 0;
    uint32_t last_blocked = 0;
    qs_harden("smrmd", prio, 0);
    qs_log("smrmd: ready (%s), route '%s', policy %d, priority %d\n",
           QS_NAME_SMRMD, route.name, policy, prio);

    for (;;) {
        smr_msg_t msg;
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, NULL);
        if (rcvid < 0) { perror("smrmd: MsgReceive"); continue; }
        if (qs_handle_system_msg(rcvid, &msg)) continue;
        now = qs_now_ms();

        if (rcvid > 0) {
            switch (msg.type) {
            case QS_MSG_ALERT:
                MsgReply(rcvid, EOK, NULL, 0);
                if (!msg.alert.cancel) alert_recv_us = qs_now_us();
                last_alert = msg.alert;           /* printed after the command is sent */
                alert_to_log = 1;
                qs_core_on_alert(&core, &msg.alert, now);
                goto control_tick;        /* act now, don't wait for the next tick */
            case QS_MSG_SHAKE:
                MsgReply(rcvid, EOK, NULL, 0);
                qs_core_on_shake(&core, &msg.shake, now);
                break;
            case QS_MSG_AI:
                MsgReply(rcvid, EOK, NULL, 0);
                qs_core_on_ai(&core, &msg.ai, now);
                break;
            default:
                MsgError(rcvid, ENOSYS);
                break;
            }
            continue;
        }
        if (msg.pulse.code != PULSE_TICK) continue;

control_tick:;
        /* ---- 100 Hz control tick (also run at once when a warning arrives) ---- */
        struct qs_cmd cmd = qs_core_tick(&core, &car, now);
        if (veh < 0) veh = name_open(QS_NAME_VEHICLED, 0);
        if (veh >= 0) {
            struct qs_msg_cmd m = { .type = QS_MSG_CMD, .seq = ++core.dec.cmd_seq,
                                    .sent_ms = now, .cmd = cmd };
            if (qs_send_timeout(veh, &m, sizeof m, &car, sizeof car, QS_SEND_TIMEOUT_CAR_NS) < 0) {
                /* timeout: vehicled frozen (it brakes by its own 200 ms rule;
                   superd restarts it). Other errors: gone, reconnect next tick. */
                if (errno != ETIMEDOUT) { name_close(veh); veh = -1; }
            } else if (alert_recv_us && cmd.hazards) {
                uint64_t dt = qs_now_us() - alert_recv_us;
                qs_log("smrmd: TIMING warning received -> first safety command sent: %llu us\n",
                       (unsigned long long)dt);
                shm->last_first_brake_ms = now;
                alert_recv_us = 0;
            }
        }

        if (core.dec.state != last_state) {
            qs_log("smrmd: %s -> %s  (%s)\n", qs_state_name(last_state),
                   qs_state_name(core.dec.state), reason_name(core.dec.reason));
            if (core.dec.state == QS_ST_STOPPING)
                qs_log("smrmd: PLAN %s, stop target %s%.1f m (car at %.1f m, %.0f km/h)\n",
                       qs_plan_name(core.plan), core.dec.stop_target_m < 0 ? "in lane ~" : "",
                       core.dec.stop_target_m < 0
                           ? car.pos_m + car.speed_mps * car.speed_mps / (2.0 * QS_DECEL_GENTLE)
                           : core.dec.stop_target_m,
                       car.pos_m, car.speed_mps * 3.6);
            last_state = core.dec.state;
            last_plan = core.plan;
        } else if (core.plan != last_plan) {
            qs_log("smrmd: PLAN changed -> %s\n", qs_plan_name(core.plan));
            last_plan = core.plan;
        }

        if (alert_to_log && last_alert.peer) {
            qs_log("smrmd: PEER CAR warning: it felt intensity %.1f (counts as the peer vote; "
                   "a stop still needs a second vote)\n", last_alert.pred_intensity);
            alert_to_log = 0;
        }
        if (alert_to_log) {                   /* logging off the safety path */
            qs_log("smrmd: warning event %u M%.1f intensity %.1f, S-wave in %.1f s%s\n",
                   last_alert.event_id, last_alert.magnitude, last_alert.pred_intensity,
                   ((double)last_alert.s_arrival_abs_ms - (double)now) / 1000.0,
                   last_alert.cancel ? " (CANCEL)" : "");
            alert_to_log = 0;
        }

        qs_shm_write_begin(shm);
        shm->dec = core.dec;
        shm->heartbeat_ms[QS_P_SMRMD] = now;
        qs_shm_write_end(shm);

        /* dashboard extras (plan, AI effect); best effort, never blocks */
        if (!ai && now >= ai_retry_ms) { ai = qs_ai_map(0); ai_retry_ms = now + 1000; }
        if (ai) {
            ai->plan = core.dec.state == QS_ST_STOPPING || core.dec.state == QS_ST_HOLD ? core.plan : 0;
            ai->ai_quake_seen = (uint32_t)core.ai_quake;
            if (core.ai_blocked != last_blocked) {
                qs_log("smrmd: strong own-sensor shaking NOT counted: AI says road (%u times)\n",
                       core.ai_blocked);
                last_blocked = core.ai_blocked;
            }
            ai->ai_blocked = core.ai_blocked;
        }
    }
}
