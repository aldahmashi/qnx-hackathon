/*
 * qs_ai.h — the AI side channel (QNX only): sensord -> aid -> smrmd.
 *
 *   sensord (prio 45)  copies the last 10 s of its own-IMU samples into the
 *                      shared memory /qs_ai (seqlock), then sends aid a PULSE
 *                      at priority 10. A pulse never blocks, so a slow or
 *                      dead AI can never delay the safety path.
 *   aid (prio 10)      wakes on the pulse, takes a consistent copy, computes the
 *                      features + neural network, smooths the score and sends
 *                      QS_MSG_AI to smrmd. It runs at the lowest priority, and
 *                      the pulse priority keeps it there.
 *   smrmd              uses it only to gate the car's own-sensor vote; if aid is
 *                      silent for QS_AI_STALE_MS it falls back to the raw rule.
 *   telemd             reads the status part for the dashboard.
 */
#ifndef QS_AI_H
#define QS_AI_H

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "quakestop.h"
#include "libquakestop/qs_lib.h"

#define QS_NAME_AID      "quakestop/aid"
#define QS_AI_SHM_NAME   "/qs_ai"
#define QS_PULSE_AI      (_PULSE_CODE_MINAVAIL + 2)
#define QS_AI_PULSE_PRIO 10

struct qs_ai_shared {
    /* written by sensord */
    volatile uint32_t seq;          /* seqlock for hist/written                */
    uint32_t written;               /* total samples ever written              */
    uint64_t t_ms;                  /* time of the newest sample               */
    float    hist[QS_AI_HIST];      /* own IMU, horizontal, g, newest last     */
    /* written by aid (single writer, read by telemd; small tearing is harmless) */
    float    score;                 /* last window score 0..1                  */
    float    smoothed;
    uint32_t is_quake;
    uint32_t evals;                 /* windows scored                          */
    uint32_t last_eval_us;          /* features + network time, microseconds  */
    uint32_t max_eval_us;
    uint64_t eval_t_ms;             /* last evaluation or keep-alive (aid alive) */
    float    feat[QS_AI_NFEAT];
    char     model[160];
    /* written by smrmd, for the dashboard */
    uint32_t plan;                  /* enum qs_plan of the current stop        */
    uint32_t ai_blocked;            /* strong own shaking the AI kept from voting */
    uint32_t ai_quake_seen;         /* smrmd's view of the AI decision         */
    /* written by superd, for /dev/quakestop/ctl in telemd */
    int32_t  pid[QS_P_COUNT];       /* current pid of each daemon, 0 = none    */
};

static inline struct qs_ai_shared *qs_ai_map(int create)
{
    int fd = shm_open(QS_AI_SHM_NAME, O_RDWR | (create ? O_CREAT : 0), 0666);
    if (fd < 0) return NULL;
    if (create && ftruncate(fd, sizeof(struct qs_ai_shared)) != 0) { close(fd); return NULL; }
    void *p = mmap(NULL, sizeof(struct qs_ai_shared), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    return p == MAP_FAILED ? NULL : (struct qs_ai_shared *)p;
}

#endif
