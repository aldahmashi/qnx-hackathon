/*
 * qs_synth.c — physics-based synthetic acceleration records at 100 Hz, for
 * training the earthquake-vs-road classifier and for qs_sim.
 *
 * Every record contains normal driving vibration (except a door slam, which
 * happens at rest). Event kinds:
 *   quake       weak P-wave, then strong S-wave: band-limited noise with an
 *               omega-squared (Brune) source spectrum, corner frequency fc and
 *               high-frequency decay kappa, under a rise-and-decay envelope
 *   pothole     wheel hop (8-18 Hz, damped) + body motion; front then rear wheel
 *   speed bump  body bounce (1-1.8 Hz), front then rear axle
 *   rough road  sustained broadband 4-30 Hz vibration
 *   rail joints periodic short impulses
 *   braking     smooth low-frequency step (car decelerating) + pitch oscillation
 *   door slam   sharp high-frequency impulse at rest
 * These are simplified models; the README says so.
 */
#include <math.h>
#include <string.h>
#include "qs_lib.h"

double qs_rng_u(struct qs_rng *r)
{
    r->s ^= r->s >> 12; r->s ^= r->s << 25; r->s ^= r->s >> 27;
    return (double)((r->s * 2685821657736338717ULL) >> 11) / 9007199254740992.0;
}
double qs_rng_n(struct qs_rng *r)
{
    double u1 = qs_rng_u(r) + 1e-12, u2 = qs_rng_u(r);
    return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}
static double U(struct qs_rng *r, double a, double b) { return a + (b - a) * qs_rng_u(r); }

const char *qs_synth_name(int kind)
{
    static const char *n[QS_SYN_COUNT] = { "quake", "pothole", "speed bump", "rough road",
                                           "rail joints", "braking", "door slam" };
    return kind >= 0 && kind < QS_SYN_COUNT ? n[kind] : "?";
}

#define DT (1.0 / QS_AI_RATE_HZ)

/* band-limited noise as a sum of random sinusoids, added into buf[from..to) times env() */
static void add_tones(struct qs_rng *r, float *buf, int from, int to, double f_lo, double f_hi,
                      int ntones, double fc, double kappa, double amp_rms, int env_kind,
                      double tm, double dur)
{
    double fr[96], am[96], ph[96], norm = 0;
    if (ntones > 96) ntones = 96;
    for (int k = 0; k < ntones; k++) {
        fr[k] = f_lo * pow(f_hi / f_lo, (k + qs_rng_u(r)) / ntones);
        double a = 1.0;
        if (fc > 0) a = (fr[k] * fr[k]) / (1.0 + (fr[k] / fc) * (fr[k] / fc));   /* omega^2 source */
        if (kappa > 0) a *= exp(-M_PI * kappa * fr[k]);
        am[k] = a * (0.5 + qs_rng_u(r));
        ph[k] = U(r, 0, 2 * M_PI);
        norm += am[k] * am[k] / 2;
    }
    double scale = amp_rms / sqrt(norm + 1e-30);
    for (int i = from; i < to; i++) {
        double t = (i - from) * DT, e = 1.0;
        if (env_kind == 1) {                        /* quake S-wave: rise, plateau, decay */
            e = t < tm ? pow(t / tm, 2.0) : (t < tm + dur ? 1.0 : exp(-(t - tm - dur) / (0.4 * dur + 1)));
        } else if (env_kind == 2) {                 /* smooth on/off over dur */
            e = t < 1.0 ? t : (t > dur - 1.0 ? fmax(0.0, dur - t) : 1.0);
            if (t > dur) e = 0;
        }
        if (e < 1e-4) continue;
        double s = 0;
        for (int k = 0; k < ntones; k++) s += am[k] * sin(2 * M_PI * fr[k] * t + ph[k]);
        buf[i] += (float)(scale * e * s);
    }
}

/* damped oscillation kick starting at sample i0 */
static void add_kick(float *buf, int n, int i0, double f, double zeta, double amp)
{
    double w = 2 * M_PI * f;
    for (int i = i0; i < n; i++) {
        double t = (i - i0) * DT, e = exp(-zeta * w * t);
        if (e < 1e-3) break;
        buf[i] += (float)(amp * e * sin(w * t));
    }
}

static void road_noise(struct qs_rng *r, float *buf, int n, double rms)
{
    add_tones(r, buf, 0, n, 1.0, 35.0, 48, 0, 0, rms * 0.8, 0, 0, 0);
    for (int i = 0; i < n; i++) buf[i] += (float)(qs_rng_n(r) * rms * 0.6);
}

float qs_synth(struct qs_rng *r, int kind, float *buf, int n, int start, float amp)
{
    memset(buf, 0, sizeof(float) * (size_t)n);
    if (kind != QS_SYN_DOOR_SLAM) road_noise(r, buf, n, U(r, 0.003, 0.02));
    else for (int i = 0; i < n; i++) buf[i] += (float)(qs_rng_n(r) * 0.001);

    switch (kind) {
    case QS_SYN_QUAKE: {
        double tp = U(r, 1.0, 8.0);                         /* P to S lag, s */
        double fc = exp(U(r, log(0.3), log(3.0)));          /* corner frequency */
        double kappa = U(r, 0.02, 0.07);
        double dur = U(r, 4.0, 40.0);                       /* strong-shaking plateau */
        double rise = U(r, 0.8, 4.0);
        double u = qs_rng_u(r);
        int far = u < 0.30, basin = u >= 0.15 && u < 0.45;  /* some quakes are both */
        if (far) {                                          /* distant quake: high frequencies die out */
            kappa = U(r, 0.08, 0.25);
            dur = U(r, 20.0, 90.0);
            rise = U(r, 3.0, 10.0);
        }
        int is = start + (int)(tp / DT);
        add_tones(r, buf, start, is < n ? is : n, 2.0, 12.0, 40, 0, kappa, amp * U(r, 0.05, 0.2), 2, 0, tp);
        if (is < n) {
            double share = basin ? U(r, 0.3, 0.8) : 0.0;    /* soft-soil basin: slow resonance */
            add_tones(r, buf, is, n, 0.2, 25.0, 80, fc, kappa, amp / 2.5 * sqrt(1 - share * share), 1, rise, dur);
            if (basin) {
                double f0 = exp(U(r, log(0.3), log(1.2)));
                add_tones(r, buf, is, n, f0 * 0.8, f0 * 1.25, 12, 0, 0, amp / 2.5 * share, 1,
                          rise * 1.5, dur * U(r, 1.0, 1.8));
            }
        }
        break;
    }
    case QS_SYN_POTHOLE: {
        double v = U(r, 4.0, 20.0), wb = U(r, 2.5, 3.0);
        double f = U(r, 8.0, 18.0), z = U(r, 0.08, 0.3);
        add_kick(buf, n, start, f, z, amp);
        add_kick(buf, n, start, U(r, 1.0, 2.0), 0.3, amp * U(r, 0.15, 0.4));
        int i2 = start + (int)(wb / v / DT);
        if (i2 < n) { add_kick(buf, n, i2, f * U(r, 0.9, 1.1), z, -amp * U(r, 0.5, 1.0)); }
        break;
    }
    case QS_SYN_SPEED_BUMP: {
        double v = U(r, 2.0, 8.0), wb = U(r, 2.5, 3.0), f = U(r, 1.0, 1.8), z = U(r, 0.2, 0.4);
        add_kick(buf, n, start, f, z, amp);
        add_kick(buf, n, start, U(r, 8.0, 14.0), 0.2, amp * 0.2);
        int i2 = start + (int)(wb / v / DT);
        if (i2 < n) add_kick(buf, n, i2, f, z, -amp * U(r, 0.6, 1.0));
        break;
    }
    case QS_SYN_ROUGH_ROAD: {
        double dur = U(r, 3.0, 25.0);
        add_tones(r, buf, start, n, U(r, 3.0, 6.0), 30.0, 60, 0, 0, amp / 3.0, 2, 0, dur);
        add_tones(r, buf, start, n, 1.0, 2.0, 6, 0, 0, amp / 10.0, 2, 0, dur);
        break;
    }
    case QS_SYN_RAIL_JOINTS: {
        double period = U(r, 0.5, 3.0);
        int cnt = (int)U(r, 3, 12);
        for (int j = 0; j < cnt; j++) {
            int i = start + (int)(j * period / DT);
            if (i >= n) break;
            add_kick(buf, n, i, U(r, 10.0, 25.0), 0.2, amp * U(r, 0.6, 1.0));
        }
        break;
    }
    case QS_SYN_BRAKING: {
        double ramp = U(r, 0.4, 1.5), hold = U(r, 1.0, 6.0), sign = qs_rng_u(r) < 0.5 ? -1 : 1;
        for (int i = start; i < n; i++) {
            double t = (i - start) * DT, a;
            if (t < ramp) a = 0.5 - 0.5 * cos(M_PI * t / ramp);
            else if (t < ramp + hold) a = 1.0;
            else if (t < 2 * ramp + hold) a = 0.5 + 0.5 * cos(M_PI * (t - ramp - hold) / ramp);
            else a = 0;
            buf[i] += (float)(sign * amp * a);
        }
        add_kick(buf, n, start, U(r, 1.0, 1.6), 0.3, amp * 0.15);
        break;
    }
    case QS_SYN_DOOR_SLAM:
        add_kick(buf, n, start, U(r, 15.0, 40.0), U(r, 0.1, 0.3), amp);
        add_kick(buf, n, start, U(r, 1.0, 2.5), 0.15, amp * U(r, 0.05, 0.2));
        break;
    }
    float peak = 0;
    for (int i = start; i < n; i++) if (fabsf(buf[i]) > peak) peak = fabsf(buf[i]);
    return peak;
}
