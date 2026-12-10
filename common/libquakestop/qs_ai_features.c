/*
 * qs_ai_features.c — features for the earthquake-vs-road classifier.
 *
 * Input: the last QS_AI_HIST samples (10.24 s at 100 Hz) of one horizontal
 * acceleration axis in g, newest last. The analysed window is the newest
 * QS_AI_WIN samples (2.56 s); the full history gives one long-context feature.
 * All features are amplitude-normalised, so a model trained on one shaking
 * level works on others (and on real records from other sensors).
 *
 * The same code runs in training (tools/ai/train.c), in qs_sim, and on QNX
 * (sensord), so training and the car compute features identically.
 */
#include <math.h>
#include <string.h>
#include "qs_lib.h"

const char *qs_ai_feature_names[QS_AI_NFEAT] = {
    "band 0.4-1.2 Hz", "band 1.2-3 Hz", "band 3-6 Hz", "band 6-12 Hz", "band 12-25 Hz",
    "band 25-50 Hz", "log centroid", "log kurtosis", "log crest", "sustained 2.5 s",
    "sub-RMS spread", "envelope trend", "peak position", "zero crossings", "sustained 10 s" };

void qs_ai_features(const float *hist, float *f)
{
    const int N = QS_AI_WIN;
    const float *x0 = hist + (QS_AI_HIST - N);
    float x[QS_AI_WIN];
    double mean = 0;
    for (int i = 0; i < N; i++) mean += x0[i];
    mean /= N;
    double m2 = 0, m4 = 0, peak = 0;
    int ipeak = 0;
    for (int i = 0; i < N; i++) {
        x[i] = (float)(x0[i] - mean);
        double v = (double)x[i] * x[i];
        m2 += v; m4 += v * v;
        if (fabs(x[i]) > peak) { peak = fabs(x[i]); ipeak = i; }
    }
    m2 /= N; m4 /= N;
    double rms = sqrt(m2) + 1e-9;

    /* power spectrum by direct DFT (k = 1..N/2-1, 0.39 Hz per bin at 100 Hz) */
    static const int edges[7] = { 1, 4, 8, 16, 31, 65, QS_AI_WIN / 2 };
    _Static_assert((QS_AI_WIN & (QS_AI_WIN - 1)) == 0, "QS_AI_WIN must be a power of two");
    static double ctab[QS_AI_WIN], stab[QS_AI_WIN];     /* cos/sin(2 pi m / N), filled once */
    static int tab_ready;
    if (!tab_ready) {
        for (int m = 0; m < N; m++) { ctab[m] = cos(2.0 * M_PI * m / N); stab[m] = sin(2.0 * M_PI * m / N); }
        tab_ready = 1;
    }
    double band[6] = { 0 }, total = 0, centroid = 0;
    for (int k = 1; k < N / 2; k++) {
        double re = 0, im = 0;
        for (int i = 0, m = 0; i < N; i++, m = (m + k) & (QS_AI_WIN - 1)) { re += x[i] * ctab[m]; im -= x[i] * stab[m]; }
        double p = re * re + im * im;
        total += p;
        centroid += p * k * (double)QS_AI_RATE_HZ / N;
        for (int b = 0; b < 6; b++)
            if (k >= edges[b] && k < edges[b + 1]) band[b] += p;
    }
    total += 1e-18;
    for (int b = 0; b < 6; b++) f[b] = (float)(band[b] / total);
    f[6] = (float)log(centroid / total + 0.1);
    f[7] = (float)log(m4 / (m2 * m2 + 1e-30) + 1e-6);
    f[8] = (float)log(peak / rms + 1e-6);

    /* 8 sub-windows of 0.32 s */
    double sub[8], smax = 0, ssum = 0;
    for (int s = 0; s < 8; s++) {
        double e = 0;
        for (int i = s * 32; i < (s + 1) * 32; i++) e += (double)x[i] * x[i];
        sub[s] = sqrt(e / 32);
        if (sub[s] > smax) smax = sub[s];
        ssum += sub[s];
    }
    int sustained = 0;
    double smean = ssum / 8, svar = 0;
    for (int s = 0; s < 8; s++) {
        if (sub[s] > 0.3 * smax) sustained++;
        svar += (sub[s] - smean) * (sub[s] - smean);
    }
    f[9] = sustained / 8.0f;
    f[10] = (float)(sqrt(svar / 8) / (smean + 1e-12));
    double e1 = 0, e2 = 0;
    for (int i = 0; i < N / 2; i++) e1 += (double)x[i] * x[i];
    for (int i = N / 2; i < N; i++) e2 += (double)x[i] * x[i];
    double tr = 0.5 * log((e2 + 1e-18) / (e1 + 1e-18));
    f[11] = (float)(tr > 3 ? 3 : tr < -3 ? -3 : tr);
    f[12] = (float)ipeak / N;
    int zc = 0;
    for (int i = 1; i < N; i++) if ((x[i - 1] < 0) != (x[i] < 0)) zc++;
    f[13] = zc * (float)QS_AI_RATE_HZ / N / 50.0f;

    /* long context: share of the last 10 s (40 blocks of 0.25 s) with energy
     * comparable to the current window (a pothole is isolated, a quake is not) */
    int strong = 0;
    for (int bkt = 0; bkt < QS_AI_HIST / 25; bkt++) {   /* 40 blocks of 0.25 s */
        double bm = 0, be = 0;
        const float *p = hist + bkt * 25;
        for (int i = 0; i < 25; i++) bm += p[i];
        bm /= 25;
        for (int i = 0; i < 25; i++) be += (p[i] - bm) * (p[i] - bm);
        if (sqrt(be / 25) > 0.25 * rms) strong++;
    }
    f[14] = strong / (float)(QS_AI_HIST / 25);
}
