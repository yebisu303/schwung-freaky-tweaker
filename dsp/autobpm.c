#include <math.h>
#include <string.h>
#include "autobpm.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* 帯域の分割点 (Hz)。低い方を細かく取る (リズムの手がかりが多いため) */
static const float AB_EDGE[AB_BANDS + 1] = { 40.f, 120.f, 300.f, 800.f, 2000.f, 5000.f, 12000.f };

/* 採点に使うテンポ候補の刻み */
#define AB_BPM_STEP 0.5f
/* 同じ答えが何回続いたら採用するか (安定重視) */
#define AB_CONFIRM  3
/* 採点の間隔 (秒) */
#define AB_EVAL_SEC 1.0

void fxm_autobpm_init(fxm_autobpm_t *a, int sample_rate) {
    memset(a, 0, sizeof(*a));
    a->sr = sample_rate > 0 ? sample_rate : 44100;
    a->hop_samples = a->sr * AB_HOP_MS / 1000;
    if (a->hop_samples < 1) a->hop_samples = 1;
    a->next_eval = (double)a->sr * AB_EVAL_SEC;
}

void fxm_autobpm_reset(fxm_autobpm_t *a) {
    memset(a->lp, 0, sizeof(a->lp));
    memset(a->env, 0, sizeof(a->env));
    memset(a->prev, 0, sizeof(a->prev));
    memset(a->hist, 0, sizeof(a->hist));
    memset(a->hist_raw, 0, sizeof(a->hist_raw));
    memset(a->hist_c, 0, sizeof(a->hist_c));
    a->acc = 0.f; a->acc_t = 0.f; a->acc_n = 0;
    a->hist_w = 0; a->hist_n = 0;
    a->longterm = 0.f;
    a->cand = 0.f; a->cand_hits = 0;
    a->confident = 0;
    /* bpm は残す (ブレイク中に値が消えないように) */
}

/* テンポ候補 bpm で、オンセット波形がどれだけ当てはまるかを採点する。
 * 拍の位置に大きな山が来ていれば高得点。位相は総当たりで最良を採る。 */
static float ab_score(const fxm_autobpm_t *a, float bpm, int n) {
    double period = 60.0 / bpm * 1000.0 / AB_HOP_MS;   /* 1 拍 = 何ホップか */
    if (period < 4.0 || period > n / 2.0) return -1.f;

    float best = -1.f;
    int ph_n = (int)(period + 0.5);
    if (ph_n < 1) ph_n = 1;
    for (int ph = 0; ph < ph_n; ph++) {
        float sum = 0.f; int cnt = 0;
        for (double t = ph; t < n; t += period) {
            int i = (int)(t + 0.5);
            if (i >= n) break;
            /* 履歴はリング。新しいほうから n 点を見る */
            int idx = (a->hist_w - n + i + AB_HIST * 2) % AB_HIST;
            sum += a->hist[idx];
            cnt++;
        }
        if (cnt < 4) continue;
        float s = sum / cnt;
        if (s > best) best = s;
    }
    return best;
}

/* 履歴を「新しいほうから n 点」の並びとして読む */
static inline float ab_at(const fxm_autobpm_t *a, int n, int i) {
    return a->hist[(a->hist_w - n + i + AB_HIST * 2) % AB_HIST];
}

static inline float ab_raw(const fxm_autobpm_t *a, int n, int i) {
    return a->hist_raw[(a->hist_w - n + i + AB_HIST * 2) % AB_HIST];
}

/* 精密化 (v1.9.19): 粗いテンポ bpm0 で拍の位置 (位相) を決め、各拍の近くで一番高い山を探して
 * その位置を 3 点の放物線で 10ms より細かく求める。拍番号と山の時刻を直線で当てはめた傾きが 1 拍の長さ。
 * 8 秒ぶん (十数拍) を使うので、1 拍ごとの位置のばらつきが平均されて 0.1 BPM より細かく決まる。
 * 山が見つからない拍 (ブレイク) や、直線から大きく外れた拍は除く。失敗したら 0 を返す (粗い答えを使う) */
static float ab_refine(const fxm_autobpm_t *a, float bpm0, int n) {
    double period = 60.0 / bpm0 * 1000.0 / AB_HOP_MS;
    /* 粗いテンポでの最良の位相 */
    int ph_n = (int)(period + 0.5), best_ph = 0;
    float best = -1.f;
    for (int ph = 0; ph < ph_n; ph++) {
        float sum = 0.f;
        for (double t = ph; t < n; t += period) { int i = (int)(t + 0.5); if (i >= n) break; sum += ab_at(a, n, i); }
        if (sum > best) { best = sum; best_ph = ph; }
    }
    /* 山の高さの基準 (これより低い拍は数えない) */
    float mx = 0.f;
    for (int i = 0; i < n; i++) { float v = ab_at(a, n, i); if (v > mx) mx = v; }
    if (mx <= 0.f) return 0.f;
    const float floor_v = 0.3f * mx;
    const int win = (int)(period * 0.2);           /* 予想位置の前後 ±0.2 拍を探す */

    double bx[64], by[64]; int m = 0;
    for (int k = 0; m < 64; k++) {
        double c = best_ph + k * period;
        if (c > n - 2) break;
        int lo = (int)(c - win), hi = (int)(c + win);
        /* 探す範囲が履歴の端で切れる拍は使わない (山の手前で切れると位置が前にずれ、
         * 最後の拍だけ早く見えてテンポが速く出た。120 BPM で +0.05) */
        if (lo < 1 || hi > n - 2) continue;
        /* 拍があるかどうかは相対値 (hist) で判断し、山の位置は生の強度 (hist_raw) で求める。
         * 相対値は長期平均が馴染むまでの数秒間 8 で頭打ちになり、山が平らに潰れて位置がずれる
         * (テンポが +0.1〜0.3 速く出ていた) */
        int has = 0;
        for (int i = lo; i <= hi; i++) if (ab_at(a, n, i) > floor_v) { has = 1; break; }
        if (!has) continue;
        int pk = -1; float pv = 0.f;
        for (int i = lo; i <= hi; i++) {
            float v = ab_raw(a, n, i);
            if (v > pv) { pv = v; pk = i; }
        }
        if (pk < 1 || pk > n - 2) continue;
        /* 山の時刻 = 前後 3 ホップの「オンセットの強さの重心」。各ホップの中の重心 (hist_c) も使うので、
         * 10ms の格子に縛られない。放物線で頂点を求める方式だと、テンポと格子のずれ方によって
         * ±0.05 BPM ほど揺れた (98.3 BPM で表示が 98.2 と 98.3 を行き来した) */
        double wsum = 0.0, tsum = 0.0;
        for (int d = -1; d <= 1; d++) {
            int i = pk + d;
            double w = ab_raw(a, n, i);
            double ci = a->hist_c[(a->hist_w - n + i + AB_HIST * 2) % AB_HIST];
            wsum += w; tsum += w * ((double)i + ci);
        }
        if (wsum <= 0.0) continue;
        bx[m] = (double)k; by[m] = tsum / wsum; m++;
    }
    /* 直線の当てはめ (外れた拍を 2 回まで取り除く) */
    for (int pass = 0; pass < 3; pass++) {
        if (m < 6) return 0.f;
        double sx = 0, sy = 0, sxx = 0, sxy = 0;
        for (int i = 0; i < m; i++) { sx += bx[i]; sy += by[i]; sxx += bx[i] * bx[i]; sxy += bx[i] * by[i]; }
        double d = m * sxx - sx * sx;
        if (d <= 0) return 0.f;
        double slope = (m * sxy - sx * sy) / d, icpt = (sy - slope * sx) / m;
        /* 残差が 1.5 ホップ (15ms) を超える拍を除いてやり直す */
        int w = 0, removed = 0;
        for (int i = 0; i < m; i++) {
            double r = by[i] - (icpt + slope * bx[i]);
            if (fabs(r) <= 1.5) { bx[w] = bx[i]; by[w] = by[i]; w++; } else removed++;
        }
        if (!removed || pass == 2) {
            double bpm = 60.0 * 1000.0 / AB_HOP_MS / slope;
            /* 粗い答えから 0.6 BPM 以上離れたら信用しない (別の山に引っ張られた) */
            if (fabs(bpm - bpm0) > 0.6) return 0.f;
            return (float)bpm;
        }
        m = w;
    }
    return 0.f;
}

static void ab_evaluate(fxm_autobpm_t *a) {
    int n = a->hist_n < AB_HIST ? a->hist_n : AB_HIST;
    if (n < 200) return;            /* 2 秒ぶんは溜めてから */

    /* 【重要】無音や定常音では採点しない。
     * オンセットが無いと履歴が平坦になり、どのテンポでも同じ点になって
     * 探索範囲の下端 (98) が選ばれてしまう。
     * 「山がどれだけ立っているか」を見て、平坦なら諦める。 */
    {
        float mx = 0.f, sum = 0.f;
        for (int i = 0; i < n; i++) {
            int idx = (a->hist_w - n + i + AB_HIST * 2) % AB_HIST;
            float v = a->hist[idx];
            if (v > mx) mx = v;
            sum += v;
        }
        float mean = sum / n;
        if (mx < 0.25f) return;                 /* そもそも動きが無い */
        if (mean > 0.f && mx < mean * 2.5f) return;  /* 平坦 = リズムが立っていない */
    }

    float best_bpm = 0.f, best_s = -1.f;
    for (float bpm = AB_BPM_MIN; bpm <= AB_BPM_MAX; bpm += AB_BPM_STEP) {
        float s = ab_score(a, bpm, n);
        if (s > best_s) { best_s = s; best_bpm = bpm; }
    }
    if (best_bpm <= 0.f) return;

    /* 0.5 刻みの粗い答えを、拍ごとの山の位置から精密化する (v1.9.19)。
     * 粗い探索だけだと 0.5 刻み + 10ms の格子のため、最大 0.5 BPM ずれていた (128 → 127.5 など) */
    float fine = ab_refine(a, best_bpm, n);   /* 0 = 精密化できなかった (拍が足りない等) */
    if (fine > 0.f) best_bpm = fine;

    /* 0.1 BPM 単位に丸める */
    float r = (float)(((long)(best_bpm * 10.f + 0.5f)) / 10.0);

    /* 同じ答えが続いたときだけ採用する (安定重視)。
     * 続いた答えは平均して丸める (0.1 刻みの揺れを表示に出さないため。v1.9.19) */
    if (fabsf(r - a->cand) < 0.6f) {
        a->cand_hits++;
    } else {
        a->cand = r;
        a->cand_hits = 1;
    }
    /* 直近 3 回の精密な答え (精密化できなかった回は 0 = 使わない) */
    a->cand_recent[0] = a->cand_recent[1];
    a->cand_recent[1] = a->cand_recent[2];
    a->cand_recent[2] = (fine > 0.f && fabsf(fine - r) < 0.6f) ? fine : 0.f;
    if (a->cand_hits >= AB_CONFIRM) {
        /* 精密な答えの平均 (古い答えを引きずらない)。まだ 1 つも無ければ出さずに待つ。
         * 粗い答え (0.5 刻み) を先に出すと、数秒後に 0.1〜0.4 動いて見えるため */
        float sum = 0.f; int c = 0;
        for (int i = 0; i < 3; i++) if (a->cand_recent[i] > 0.f && fabsf(a->cand_recent[i] - r) < 0.6f) { sum += a->cand_recent[i]; c++; }
        if (c > 0) {
            float avg = sum / (float)c;
            a->bpm = (float)(((long)(avg * 10.f + 0.5f)) / 10.0);
            a->confident = 1;
        }
    }
}

void fxm_autobpm_process(fxm_autobpm_t *a, const float *L, const float *R, int frames) {
    const float sr = (float)a->sr;

    /* 各帯域のフィルタ係数 (バンドパス = ローパス 2 段の差分) */
    float lo_a[AB_BANDS], hi_a[AB_BANDS];
    for (int b = 0; b < AB_BANDS; b++) {
        lo_a[b] = 1.f - expf(-2.f * (float)M_PI * AB_EDGE[b + 1] / sr);
        hi_a[b] = 1.f - expf(-2.f * (float)M_PI * AB_EDGE[b] / sr);
    }
    /* 包絡の時定数 (立ち上がりを拾うので速め) */
    float ea = 1.f - expf(-1.f / (0.005f * sr));
    /* 長期平均 (しきい値の基準)。2 秒くらいで馴染む */
    float la = 1.f - expf(-1.f / (2.0f * sr));

    for (int n = 0; n < frames; n++) {
        float x = 0.5f * (L[n] + R[n]);

        /* 帯域ごとの包絡の「増加分」を足す = 簡易 spectral flux */
        float flux = 0.f;
        for (int b = 0; b < AB_BANDS; b++) {
            a->lp[b][0] += lo_a[b] * (x - a->lp[b][0]);
            a->lp[b][1] += hi_a[b] * (x - a->lp[b][1]);
            float band = a->lp[b][0] - a->lp[b][1];
            float mag = fabsf(band);
            a->env[b] += ea * (mag - a->env[b]);
            float d = a->env[b] - a->prev[b];
            if (d > 0.f) flux += d;             /* 増えたぶんだけ数える */
            a->prev[b] = a->env[b];
        }

        a->acc += flux;
        a->acc_t += flux * (float)a->acc_n;
        a->acc_n++;
        a->now += 1.0;

        /* 1 ホップぶん溜まったら履歴へ積む */
        if (a->acc_n >= a->hop_samples) {
            float v = a->acc / (float)a->acc_n;
            float cen = (a->acc > 1e-12f) ? (a->acc_t / a->acc + 0.5f) / (float)a->acc_n : 0.5f;   /* 0..1 */
            a->acc = 0.f; a->acc_t = 0.f; a->acc_n = 0;

            /* Effective Gate と同じ考え方: 長期平均に対する相対値にする。
             * 音量や曲の密度が変わっても同じように効く。 */
            a->longterm += la * (v - a->longterm) * (float)a->hop_samples;
            float base = a->longterm > 1e-9f ? a->longterm : 1e-9f;
            float rel = v / base - 1.f;         /* 平均を超えたぶん */
            if (rel < 0.f) rel = 0.f;
            if (rel > 8.f) rel = 8.f;

            a->hist[a->hist_w] = rel;
            a->hist_raw[a->hist_w] = v;
            a->hist_c[a->hist_w] = cen;
            a->hist_w = (a->hist_w + 1) % AB_HIST;
            if (a->hist_n < AB_HIST) a->hist_n++;
        }

        /* 一定間隔で採点し直す */
        if (a->now >= a->next_eval) {
            a->next_eval = a->now + (double)a->sr * AB_EVAL_SEC;
            ab_evaluate(a);
        }
    }
}

float fxm_autobpm_get(const fxm_autobpm_t *a) {
    return a->bpm;    /* 一度出たら保持する */
}
