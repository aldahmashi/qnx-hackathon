/*
 * vehicled — the simulated car (plus the car behind it).
 *
 * The ONLY process that changes the car's speed. Receives QS_MSG_CMD from
 * smrmd by QNX message passing and replies with the current car state.
 * Runs its own 100 Hz physics tick from a timer pulse.
 *
 * Timeout rule (design v2): if commands were flowing and then stop for
 * QS_CMD_TIMEOUT_MS, brake at 2.0 m/s^2 with hazards on, never accelerate,
 * until a command arrives or the car stops.
 *
 * Usage: vehicled [-s speed_kmh] [-p start_pos_m] [-g follower_gap_s] [-P prio]
 */
#include <stdlib.h>
#include "qs_qnx.h"
#include "qs_lib.h"

#define PULSE_TICK (_PULSE_CODE_MINAVAIL + 1)

typedef union {
    struct _pulse     pulse;
    uint16_t          type;
    struct qs_msg_cmd cmd;
} veh_msg_t;

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);     /* print each line at once (logs, ssh) */
    qs_log_init("vehicled");
    float speed_kmh = 60.0f, gap_s = 2.0f;
    double pos = 0.0;
    int prio = 60, opt;
    while ((opt = getopt(argc, argv, "s:p:g:P:")) != -1) {
        switch (opt) {
        case 's': speed_kmh = strtof(optarg, NULL); break;
        case 'p': pos = strtod(optarg, NULL); break;
        case 'g': gap_s = strtof(optarg, NULL); break;
        case 'P': prio = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-s kmh] [-p pos_m] [-g gap_s] [-P prio]\n", argv[0]);
            return 1;
        }
    }
    qs_set_priority("vehicled", prio);

    struct qs_shared *shm = qs_shm_map(1);
    if (!shm) { perror("vehicled: shm"); return 1; }

    struct qs_vehicle v;
    qs_vehicle_init(&v, pos, speed_kmh / 3.6f, gap_s);
    /* After a restart, continue from the last published car state. */
    uint64_t now = qs_now_ms();
    int restored = 0;
    if (shm->car_updated_ms && now - shm->car_updated_ms < 5000) {
        qs_vehicle_restore(&v, &shm->car);
        restored = 1;
        qs_log("vehicled: restored car at %.1f m, %.1f km/h\n", v.car.pos_m, v.car.speed_mps * 3.6f);
    }

    name_attach_t *att = name_attach(NULL, QS_NAME_VEHICLED, 0);
    if (!att) { perror("vehicled: name_attach"); return 1; }
    if (qs_start_tick(att->chid, PULSE_TICK, QS_TICK_MS) != 0) { perror("vehicled: timer"); return 1; }

    struct qs_cmd cmd = { .target_speed_mps = -1.0f };
    uint64_t last_cmd_ms = 0, last_print = 0;
    if (restored && shm->dec.state != QS_ST_NORMAL) {
        cmd = shm->dec.last_cmd;          /* keep obeying smrmd's last command */
        last_cmd_ms = now;                /* ... and start the 200 ms timeout */
    }
    int degraded = 0;
    qs_harden("vehicled", prio, 0);
    qs_log("vehicled: ready (%s), %.0f km/h at %.0f m, priority %d\n",
           QS_NAME_VEHICLED, v.car.speed_mps * 3.6f, v.car.pos_m, prio);

    for (;;) {
        veh_msg_t msg;
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, NULL);
        if (rcvid < 0) { perror("vehicled: MsgReceive"); continue; }
        if (qs_handle_system_msg(rcvid, &msg)) continue;

        now = qs_now_ms();
        if (rcvid == 0 && msg.pulse.code == PULSE_TICK) {
            /* ---- physics tick ---- */
            int timed_out = last_cmd_ms && now - last_cmd_ms > QS_CMD_TIMEOUT_MS;
            if (timed_out != degraded) {
                degraded = timed_out;
                qs_log("vehicled: %s\n", degraded
                       ? "NO COMMANDS for 200 ms -> safe braking 2.0 m/s^2, hazards on"
                       : "commands back -> normal control");
            }
            struct qs_cmd safe = { .target_speed_mps = 0.0f, .max_decel_mps2 = QS_DECEL_GENTLE,
                                   .hazards = 1, .park_brake = cmd.park_brake,
                                   .doors_unlocked = cmd.doors_unlocked };
            qs_vehicle_step(&v, degraded ? &safe : &cmd, QS_TICK_MS / 1000.0f);
            v.car.degraded = (uint8_t)degraded;

            qs_shm_write_begin(shm);
            shm->car = v.car;
            shm->car_updated_ms = now;
            shm->heartbeat_ms[QS_P_VEHICLED] = now;
            qs_shm_write_end(shm);

            if (now - last_print >= 500) {
                last_print = now;
                qs_log("car: pos %7.1f m  speed %5.1f km/h  accel %5.2f  hazards %d  follower gap %5.1f m%s\n",
                       v.car.pos_m, v.car.speed_mps * 3.6f, v.car.accel_mps2, v.car.hazards,
                       v.car.pos_m - v.car.follower_pos_m - 4.5, degraded ? "  [DEGRADED]" : "");
            }
            continue;
        }

        if (rcvid > 0 && msg.type == QS_MSG_CMD) {
            cmd = msg.cmd.cmd;
            last_cmd_ms = now;
            MsgReply(rcvid, EOK, &v.car, sizeof v.car);
            continue;
        }
        if (rcvid > 0) MsgError(rcvid, ENOSYS);
    }
}
