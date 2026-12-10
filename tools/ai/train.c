/*
 * train.c — trains the QuakeStop earthquake-vs-road classifier (host, plain C).
 *
 *   make -C tools/ai            # builds and runs: writes qs_ai_weights.h + report
 *
 * 1. Generates synthetic 100 Hz records (common/libquakestop/qs_synth.c):
 *    earthquakes and six kinds of road events, all with driving vibration.
 * 2. Cuts windows from the strong part of each record and computes features
 *    with the SAME code the car runs (qs_ai_features.c).
 * 3. Trains a 15-16-1 neural network (tanh, sigmoid, class-balanced
 *    cross-entropy, SGD with momentum, L2).
 * 4. Validates on records from a different random seed (per event kind).
 * 5. Tests on REAL earthquakes it never saw: OpenEEW records in
 *    CSV files in tools/ai/data/openeew (see fetch_openeew.py), resampled to 100 Hz.
 * 6. Writes common/libquakestop/qs_ai_weights.h and evidence/ai_report.txt.
 */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "qs_lib.h"

#define REC_N      3000      /* 30 s records */
#define MAXW       60000
#define H          QS_AI_HIDDEN
#define F          QS_AI_NFEAT

struct sample { float f[F]; int y; int kind; };
static struct sample tr[MAXW], va[MAXW];
static int ntr, nva;
static float mean_[F], std_[F];
static float W1[H][F], B1[H], W2[H], B2;

static void make_set(uint64_t seed, int per_quake, int per_road, struct sample *out, int *nout)
{
    struct qs_rng r = { seed };
    static float buf[REC_N];
    *nout = 0;
    for (int kind = 0; kind < QS_SYN_COUNT; kind++) {
        int count = kind == QS_SYN_QUAKE ? per_quake : per_road;
        for (int e = 0; e < count && *nout < MAXW - 4; e++) {
            float amp = kind == QS_SYN_QUAKE ? (float)exp(log(0.03) + (log(0.8) - log(0.03)) * qs_rng_u(&r))
                      : kind == QS_SYN_DOOR_SLAM ? (float)(0.05 + 0.45 * qs_rng_u(&r))
                      : (float)exp(log(0.08) + (log(1.0) - log(0.08)) * qs_rng_u(&r));
            int start = QS_AI_HIST + (int)(qs_rng_u(&r) * 300);
            float peak = qs_synth(&r, kind, buf, REC_N, start, amp);
            int got = 0;
            /* 3 windows from the strong part of the event */
            for (int tries = 0; tries < 40 && got < 3; tries++) {
                int end = start + QS_AI_WIN / 4 + (int)(qs_rng_u(&r) * (REC_N - start - QS_AI_WIN / 4));
                float wp = 0;
                for (int i = end - QS_AI_WIN; i < end; i++) if (fabsf(buf[i]) > wp) wp = fabsf(buf[i]);
                if (wp < 0.3f * peak || wp < QS_AI_FLOOR_G) continue;
                struct sample *s = &out[(*nout)++];
                qs_ai_features(buf + end - QS_AI_HIST, s->f);
                s->y = kind == QS_SYN_QUAKE;
                s->kind = kind;
                got++;
            }
            /* 2 windows from anywhere the car would score them: driving noise before the
               event, onset, tail. Only windows that contain the quake are labelled quake. */
            for (int tries = 0, more = 0; tries < 40 && more < 2; tries++) {
                int end = QS_AI_HIST + (int)(qs_rng_u(&r) * (REC_N - QS_AI_HIST));
                float wp = 0;
                for (int i = end - QS_AI_WIN; i < end; i++) if (fabsf(buf[i]) > wp) wp = fabsf(buf[i]);
                if (wp < QS_AI_FLOOR_G) continue;
                struct sample *s = &out[(*nout)++];
                qs_ai_features(buf + end - QS_AI_HIST, s->f);
                s->y = kind == QS_SYN_QUAKE && end > start + 50;
                s->kind = s->y ? QS_SYN_QUAKE : (kind == QS_SYN_QUAKE ? QS_SYN_ROUGH_ROAD : kind);
                more++;
            }
        }
    }
}

static float forward(const float *x, float *hid)
{
    double o = B2;
    for (int h = 0; h < H; h++) {
        double a = B1[h];
        for (int i = 0; i < F; i++) a += W1[h][i] * x[i];
        hid[h] = (float)tanh(a);
        o += W2[h] * hid[h];
    }
    return (float)(1.0 / (1.0 + exp(-o)));
}

static void norm(const float *f, float *x) { for (int i = 0; i < F; i++) x[i] = (f[i] - mean_[i]) / std_[i]; }

static void train(void)
{
    struct qs_rng r = { 12345 };
    for (int i = 0; i < F; i++) {
        double m = 0, v = 0;
        for (int k = 0; k < ntr; k++) m += tr[k].f[i];
        m /= ntr;
        for (int k = 0; k < ntr; k++) v += (tr[k].f[i] - m) * (tr[k].f[i] - m);
        mean_[i] = (float)m; std_[i] = (float)sqrt(v / ntr) + 1e-6f;
    }
    for (int h = 0; h < H; h++) {
        for (int i = 0; i < F; i++) W1[h][i] = (float)(qs_rng_n(&r) * 0.4);
        B1[h] = 0; W2[h] = (float)(qs_rng_n(&r) * 0.4);
    }
    int npos = 0;
    for (int k = 0; k < ntr; k++) npos += tr[k].y;
    double wpos = 0.5 * ntr / npos, wneg = 0.5 * ntr / (ntr - npos);
    static float vW1[H][F], vB1[H], vW2[H], vB2;
    static int idx[MAXW];
    for (int k = 0; k < ntr; k++) idx[k] = k;
    const double mom = 0.9, l2 = 1e-4;
    for (int ep = 0; ep < 60; ep++) {
        double lr = 0.01 * (ep < 40 ? 1.0 : 0.3);
        for (int k = ntr - 1; k > 0; k--) { int j = (int)(qs_rng_u(&r) * (k + 1)); int t = idx[k]; idx[k] = idx[j]; idx[j] = t; }
        double loss = 0;
        for (int n = 0; n < ntr; n++) {
            struct sample *s = &tr[idx[n]];
            float x[F], hid[H];
            norm(s->f, x);
            float p = forward(x, hid);
            double w = s->y ? wpos : wneg;
            loss += -w * (s->y ? log(p + 1e-9) : log(1 - p + 1e-9));
            double d = w * (p - s->y);                     /* dL/dlogit */
            vB2 = (float)(mom * vB2 - lr * d); B2 += vB2;
            for (int h = 0; h < H; h++) {
                double dh = d * W2[h] * (1 - hid[h] * hid[h]);
                vW2[h] = (float)(mom * vW2[h] - lr * (d * hid[h] + l2 * W2[h])); W2[h] += vW2[h];
                vB1[h] = (float)(mom * vB1[h] - lr * dh); B1[h] += vB1[h];
                for (int i = 0; i < F; i++) {
                    vW1[h][i] = (float)(mom * vW1[h][i] - lr * (dh * x[i] + l2 * W1[h][i]));
                    W1[h][i] += vW1[h][i];
                }
            }
        }
        if (ep % 10 == 9) printf("  epoch %2d  loss %.4f\n", ep + 1, loss / ntr);
    }
}

static float predict(const float *f) { float x[F], hid[H]; norm(f, x); return forward(x, hid); }

/* Runs whole records through the car's rule: score every QS_AI_EVAL_MS, quiet
 * windows score 0, smoothed + confirmed by qs_ai_vote_update(). Returns 1 if the
 * rule ever says earthquake; *lat_s = time from the first strong moment
 * (window peak >= strong_g) to the confirmation. */
static int run_rule(const float *x, int n, float floor_g, float strong_g, float *lat_s, int need_strong)
{
    struct qs_ai_vote v = {0};
    int step = QS_AI_EVAL_MS * QS_AI_RATE_HZ / 1000, t_strong = -1;
    for (int end = QS_AI_HIST; end <= n; end += step) {
        float wp = 0, f[F], p = 0;
        for (int i = end - QS_AI_WIN; i < end; i++) if (fabsf(x[i]) > wp) wp = fabsf(x[i]);
        if (wp >= strong_g && t_strong < 0) t_strong = end;
        if (wp >= floor_g) { qs_ai_features(x + end - QS_AI_HIST, f); p = predict(f); }
        if (qs_ai_vote_update(&v, p, QS_AI_EVAL_MS) && (!need_strong || wp >= strong_g)) {
            *lat_s = t_strong >= 0 ? (end - t_strong) / (float)QS_AI_RATE_HZ : 0;
            return 1;
        }
    }
    return 0;
}

static int cmpf(const void *a, const void *b) { float d = *(const float *)a - *(const float *)b; return (d > 0) - (d < 0); }

static void event_eval(FILE *rep, uint64_t seed, int per_kind)
{
    struct qs_rng r = { seed };
    static float buf[REC_N], lat[4000];
    fprintf(rep, "Whole events through the car's rule (new records, seed %llu; score every %d ms,\n"
                 "smoothed, must hold %d ms; quiet windows < %.2f g are not scored):\n",
            (unsigned long long)seed, QS_AI_EVAL_MS, QS_AI_CONFIRM_MS, QS_AI_FLOOR_G);
    for (int kind = 0; kind < QS_SYN_COUNT; kind++) {
        int n = 0, fired = 0, nl = 0, vote = 0, raw = 0;
        for (int e = 0; e < per_kind; e++) {
            float amp = kind == QS_SYN_QUAKE ? (float)exp(log(0.1) + (log(0.8) - log(0.1)) * qs_rng_u(&r))
                      : kind == QS_SYN_DOOR_SLAM ? (float)(0.05 + 0.45 * qs_rng_u(&r))
                      : (float)exp(log(0.08) + (log(1.0) - log(0.08)) * qs_rng_u(&r));
            int start = QS_AI_HIST + (int)(qs_rng_u(&r) * 300);
            qs_synth(&r, kind, buf, REC_N, start, amp);
            float l = 0, mx = 0;
            n++;
            for (int i = 0; i < REC_N; i++) if (fabsf(buf[i]) > mx) mx = fabsf(buf[i]);
            raw += mx >= 0.10f;                       /* raw rule: any strong sample votes */
            if (run_rule(buf, REC_N, QS_AI_FLOOR_G, 0.10f, &l, 0)) { fired++; if (nl < 4000) lat[nl++] = l; }
            if (kind != QS_SYN_QUAKE && run_rule(buf, REC_N, QS_AI_FLOOR_G, 0.10f, &l, 1)) vote++;
        }
        if (kind == QS_SYN_QUAKE) {
            qsort(lat, nl, sizeof lat[0], cmpf);
            fprintf(rep, "  %-12s %4d events: %5.1f%% confirmed as earthquake; delay after strong shaking median %.1f s, 90%% %.1f s\n",
                    qs_synth_name(kind), n, 100.0 * fired / n, nl ? lat[nl / 2] : 0, nl ? lat[nl * 9 / 10] : 0);
        } else {
            fprintf(rep, "  %-12s %4d events: stop vote without AI %5.1f%%, with AI %5.1f%%  (AI said earthquake at some point %4.1f%%)\n",
                    qs_synth_name(kind), n, 100.0 * raw / n, 100.0 * vote / n, 100.0 * fired / n);
        }
    }
    fprintf(rep, "\n");
}

/* ---- real records: CSV t_s,x_gal,y_gal,z_gal (t relative to origin) ---- */
static int eval_openeew(const char *dir, FILE *rep, int *rec_total, int *rec_detected,
                        int *win_total, int *win_quake)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *de;
    static float t[200000], ax[2][200000], rs[2][60000];
    while ((de = readdir(d))) {
        if (!strstr(de->d_name, ".csv")) continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
        FILE *fp = fopen(path, "r");
        if (!fp) continue;
        char line[256];
        int n = 0;
        while (fgets(line, sizeof line, fp) && n < 200000) {
            if (line[0] == '#') continue;
            float tt, x, y, z;
            if (sscanf(line, "%f,%f,%f,%f", &tt, &x, &y, &z) == 4) { t[n] = tt; ax[0][n] = x; ax[1][n] = y; n++; }
        }
        fclose(fp);
        if (n < 1000) continue;
        int rec_w = 0, rec_q = 0;
        double fsum[F] = {0};
        int rule_hit = 0; float rule_lat = 1e9f;
        for (int a = 0; a < 2; a++) {
            /* remove pre-event mean, resample to 100 Hz, gal -> g */
            double m = 0; int mc = 0;
            for (int i = 0; i < n; i++) if (t[i] < 0) { m += ax[a][i]; mc++; }
            m = mc ? m / mc : 0;
            int nr = 0, j = 0;
            for (double tt = t[0]; tt < t[n - 1] && nr < 60000; tt += 0.01) {
                while (j < n - 2 && t[j + 1] < tt) j++;
                double fr = (t[j + 1] > t[j]) ? (tt - t[j]) / (t[j + 1] - t[j]) : 0;
                rs[a][nr++] = (float)(((1 - fr) * ax[a][j] + fr * ax[a][j + 1] - m) / 981.0);
            }
            float peak = 0;
            for (int i = 0; i < nr; i++) if (fabsf(rs[a][i]) > peak) peak = fabsf(rs[a][i]);
            float l = 0;
            if (run_rule(rs[a], nr, 0.25f * peak, 0.5f * peak, &l, 0)) { rule_hit = 1; if (l < rule_lat) rule_lat = l; }
            /* windows from the strong part, every 0.5 s */
            for (int end = QS_AI_HIST; end <= nr; end += 50) {
                float wp = 0;
                for (int i = end - QS_AI_WIN; i < end; i++) if (fabsf(rs[a][i]) > wp) wp = fabsf(rs[a][i]);
                if (wp < 0.5f * peak) continue;
                float f[F];
                qs_ai_features(rs[a] + end - QS_AI_HIST, f);
                rec_w++;
                for (int i = 0; i < F; i++) fsum[i] += (f[i] - mean_[i]) / std_[i];
                if (predict(f) > 0.5f) rec_q++;
            }
        }
        if (!rec_w) continue;
        (*rec_total)++; *win_total += rec_w; *win_quake += rec_q;
        int det = rule_hit;
        *rec_detected += det;
        if (det) fprintf(rep, "  %-28s %3d strong windows, %5.1f%% called earthquake; rule confirmed %+.1f s after strong shaking\n",
                         de->d_name, rec_w, 100.0 * rec_q / rec_w, rule_lat);
        else fprintf(rep, "  %-28s %3d strong windows, %5.1f%% called earthquake; rule never confirmed   <- missed\n",
                     de->d_name, rec_w, 100.0 * rec_q / rec_w);
        if (getenv("QS_AI_DEBUG")) {
            printf("%-28s", de->d_name);
            for (int i = 0; i < F; i++) printf(" %5.1f", fsum[i] / rec_w);
            printf("\n");
        }
    }
    closedir(d);
    return 1;
}

static void write_header(const char *path, const char *info)
{
    FILE *f = fopen(path, "w");
    fprintf(f, "/* Generated by tools/ai/train.c — do not edit. */\n");
    fprintf(f, "#define QS_AI_MODEL_INFO \"%s\"\n", info);
    fprintf(f, "static const float qs_ai_mean[QS_AI_NFEAT] = {");
    for (int i = 0; i < F; i++) fprintf(f, "%s%.7gf", i ? ", " : "", mean_[i]);
    fprintf(f, "};\nstatic const float qs_ai_std[QS_AI_NFEAT] = {");
    for (int i = 0; i < F; i++) fprintf(f, "%s%.7gf", i ? ", " : "", std_[i]);
    fprintf(f, "};\nstatic const float qs_ai_w1[QS_AI_HIDDEN][QS_AI_NFEAT] = {\n");
    for (int h = 0; h < H; h++) {
        fprintf(f, "    {");
        for (int i = 0; i < F; i++) fprintf(f, "%s%.7gf", i ? ", " : "", W1[h][i]);
        fprintf(f, "},\n");
    }
    fprintf(f, "};\nstatic const float qs_ai_b1[QS_AI_HIDDEN] = {");
    for (int h = 0; h < H; h++) fprintf(f, "%s%.7gf", h ? ", " : "", B1[h]);
    fprintf(f, "};\nstatic const float qs_ai_w2[QS_AI_HIDDEN] = {");
    for (int h = 0; h < H; h++) fprintf(f, "%s%.7gf", h ? ", " : "", W2[h]);
    fprintf(f, "};\nstatic const float qs_ai_b2 = %.7gf;\n", B2);
    fclose(f);
}

int main(int argc, char **argv)
{
    const char *root = argc > 1 ? argv[1] : "../..";
    char path[512];
    printf("generating training data (synthetic, seed 1)...\n");
    make_set(1, 3000, 700, tr, &ntr);
    printf("generating validation data (synthetic, seed 2)...\n");
    make_set(2, 800, 200, va, &nva);
    printf("training on %d windows...\n", ntr);
    train();

    snprintf(path, sizeof path, "%s/evidence/ai_report.txt", root);
    FILE *rep = fopen(path, "w");
    if (!rep) rep = stdout;
    fprintf(rep, "QuakeStop AI: earthquake vs road vibration (15 features -> 16 tanh -> 1)\n");
    fprintf(rep, "Training: %d synthetic windows (seed 1). Validation: %d windows from new records (seed 2).\n\n", ntr, nva);
    fprintf(rep, "Validation, per event kind (synthetic, unseen records):\n");
    int ok_all = 0;
    for (int kind = 0; kind < QS_SYN_COUNT; kind++) {
        int n = 0, ok = 0;
        for (int k = 0; k < nva; k++) if (va[k].kind == kind) {
            n++;
            if ((predict(va[k].f) > 0.5f) == va[k].y) ok++;
        }
        ok_all += ok;
        fprintf(rep, "  %-12s %5d windows  %5.1f%% correct (%s)\n", qs_synth_name(kind), n, 100.0 * ok / (n ? n : 1),
                kind == QS_SYN_QUAKE ? "called earthquake" : "called road");
    }
    double val_acc = 100.0 * ok_all / nva;
    fprintf(rep, "  overall      %5d windows  %5.1f%% correct\n\n", nva, val_acc);

    int rt = 0, rd = 0, wt = 0, wq = 0;
    snprintf(path, sizeof path, "%s/tools/ai/data/openeew", root);
    event_eval(rep, 3, 400);
    fprintf(rep, "Real earthquakes never seen in training (OpenEEW, CC BY-SA 4.0). The sensors were far from\n"
                 "the epicentre, so shaking is weak; the features ignore scale, so the shape is what is tested.\n"
                 "Windows are scored above 25%% of each record's peak; strong = 50%% of peak:\n");
    eval_openeew(path, rep, &rt, &rd, &wt, &wq);
    if (rt)
        fprintf(rep, "  => %d of %d real records confirmed by the rule (%.1f%%); %.1f%% of %d strong windows called earthquake\n",
                rd, rt, 100.0 * rd / rt, 100.0 * wq / wt, wt);

    else
        fprintf(rep, "  (no records found; run tools/ai/fetch_openeew.py)\n");

    char info[256], date[32];
    time_t now = time(NULL);
    strftime(date, sizeof date, "%Y-%m-%d", gmtime(&now));
    if (rt)
        snprintf(info, sizeof info, "trained %s on %d synthetic windows; validation %.1f%%; real quakes %d/%d records",
                 date, ntr, val_acc, rd, rt);
    else
        snprintf(info, sizeof info, "trained %s on %d synthetic windows; validation %.1f%%", date, ntr, val_acc);
    fprintf(rep, "\nModel: %s\n", info);
    if (rep != stdout) fclose(rep);
    snprintf(path, sizeof path, "%s/common/libquakestop/qs_ai_weights.h", root);
    write_header(path, info);
    snprintf(path, sizeof path, "%s/evidence/ai_report.txt", root);
    printf("wrote common/libquakestop/qs_ai_weights.h and evidence/ai_report.txt\n\n");
    FILE *rp = fopen(path, "r");
    char l[256];
    while (rp && fgets(l, sizeof l, rp)) fputs(l, stdout);
    if (rp) fclose(rp);
    return 0;
}
