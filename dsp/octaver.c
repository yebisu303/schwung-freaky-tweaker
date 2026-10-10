/* octaver.c — サブバンド分割 + 位相倍化 / 半減 によるオクターブ変換
 *
 * 【原理】解析信号 a = A*e^{j phi} に対して a^2/|a| を取ると、振幅 A を保ったまま位相が 2 倍 =
 * 1 オクターブ上になる。sqrt なら位相が半分 = 1 オクターブ下。窓もグレインも要らないので、
 * 遅れはフィルタの群遅延だけ。振幅に手を入れないので、音量変化のタイミングは帯域ごとに原音のまま。
 * 和音にそのまま掛けると相互変調が出る (2 音 f1, f2 → f1+f2 が生える) ので、ERB スケールの
 * 狭帯域フィルタバンクで分け、「1 帯域に正弦波がほぼ 1 本」の状態にしてから変換して足し戻す。
 * 参考: E. Thuillier, "Real-Time Polyphonic Octave Doubling for the Guitar" (Aalto, 2016) の ERB-PS。
 *
 * 【フィルタバンク】複素ガンマトーン = 複素 1 次フィルタ z' = g*x + p*z を 4 段。
 * 実数入力に掛けると出力がそのまま解析信号 (正の周波数側だけ) になるので、Hilbert 変換器が要らない。
 *
 * 【帯域幅は「和音の濁り」と「遅れ」の綱引き】(実測。数値は「出力のうち狙いの音程にある割合」)
 *     帯域幅      上げ: A3 の三和音  下げ: A3 の三和音   遅れ 80Hz / 300Hz / 2kHz
 *     1.0  ERB        76%               10%            19 / 11 / 3 ms
 *     0.7  ERB        94%               47%            28 / 15 / 4 ms
 *     0.5  ERB        99%               93%            40 / 23 / 6 ms
 *     0.35 ERB       100%              100%            54 / 33 / 7 ms
 * 下げ方向は 1 帯域に 2 音入ったときの崩れ方がずっと大きい (和の位相がうなりの谷で 180 度飛び、
 * 半分にすると 90 度の飛びになる)。そこで 上げ = 0.7 ERB、下げ = 0.5 ERB とし、どちらも 1kHz から
 * 4kHz にかけて 1.0 ERB まで広げる (高域は 1 帯域あたりの音数が元々少なく、遅れを増やす意味が薄い)。
 * 100Hz 以下も 1.3 ERB に広げる (bw_factor 参照)。中心の刻みは常に帯域幅の 0.85 倍。
 * この設定での実測: 帯域数 上げ 47 / 下げ 61。遅れ (上げ) 55Hz 15ms / 80Hz 16ms / 300Hz 17ms / 2kHz 4ms。
 * A3 の三和音 上げ 95% / 下げ 100%、A2 の五度 92% / 99%、ベース + 三和音 97% / 100%。
 * 正弦波 60Hz〜4kHz の出力レベルの幅: 上げ -0.6〜+0.8dB、下げ -1.2〜+0.6dB
 *
 * 【帯域の境目】境目にある正弦波は両隣の帯域に入り、フィルタの位相特性ぶんだけ位相がずれている。
 * 位相を 2 倍 / 半分にするとそのずれも 2 倍 / 半分になり、足し戻したときに打ち消し合う
 * (v1.9.4 で試した 2 帯域分割が 90% 脈動したのと同じ問題)。
 *   上げ: 4 次・刻み = 帯域幅 x 0.85 だと、隣どうしの位相差の 2 倍がほぼ 360 度になって自然に揃う
 *         (次数と刻みを総当たりして選んだ。2 次や 1.3 倍刻みだと -15dB の穴が開く)
 *   下げ: 揃わないので、隣との中点での位相差の半分を帯域ごとに累積した回転 (cr, ci) を掛けて揃える
 *
 * 【下げ方向の符号】sqrt には ± の 2 通りがあり、どちらを選んでも「1 オクターブ下」にはなるが、
 *   (a) 時間方向: サンプルごとに選び直すと波形が反転する → 前サンプルに近いほうを選び続ける
 *   (b) 帯域方向: 同じ正弦波を持つ隣どうしで符号が逆だと打ち消し合う → 隣との整合度
 *       Re(Y_k * conj(Y_{k-1})) を平滑 (10ms) して監視し、はっきり逆相 (-0.6 以下) が続いたら
 *       弱いほうの帯域の符号を反転する。これが無いと、無音を挟むたびに符号がばらばらになる
 *       (ランダムな単音 300 発で平均 -7.4dB、最悪 -37dB。入れると平均 -0.2dB、最悪 -3.7dB)。
 *       しきい値を -0.3 にすると、和音で 2 音が入った帯域がうなりに合わせて反転を繰り返し、
 *       三和音の純度が 99% → 94% に落ちた。
 *       反転は約 3ms かけて -1↔+1 を滑らかに動かす (一瞬その帯域が凹むだけで、プツッとは鳴らない)。
 *       判定は 8 サンプルに 1 回 (負荷を下げるため。平滑しているので毎サンプル見る必要が無い)。
 *
 * 【速度】帯域方向のループを素直な配列演算にしてあり、-O3 で自動ベクトル化される。
 */
#include <math.h>
#include <string.h>
#include "octaver.h"

#define OCT_F_LO      40.0
#define OCT_F_HI      16000.0
#define OCT_F_HI_UP   10000.0    /* 上げ方向で使う上限 (2 倍して 20kHz) */
#define OCT_STEP_K    0.85       /* 中心の刻み = 帯域幅 x これ */
#define OCT_BW_UP     0.7        /* 帯域幅 (ERB 単位)。1kHz 以下 */
#define OCT_BW_DN     0.5
#define OCT_BW_HI     1.0        /* 4kHz 以上 */
#define OCT_BW_LOW    1.3        /* 100Hz 以下 */
#define OCT_COH_EVERY 8
#ifndef OCT_COH_MS
#define OCT_COH_MS    10.f     /* 整合度の平滑 */
#endif
#ifndef OCT_COH_THR
#define OCT_COH_THR   0.6f     /* これより逆相寄りが続いたら反転 */
#endif

static long g_flip_count = 0;
long oct_flip_count_test(void) { return g_flip_count; }

static double erb_hz(double f)  { return 24.7 * (4.37 * f / 1000.0 + 1.0); }
static double f_to_e(double f)  { return 21.4 * log10(4.37 * f / 1000.0 + 1.0); }
static double e_to_f(double e)  { return (pow(10.0, e / 21.4) - 1.0) * 1000.0 / 4.37; }
static double bw_factor(double f, double lo) {
    /* 100Hz 以下は広げる。低域は 1 帯域あたりの音数が少ない (ベースは単音、あとはキック) 一方、
     * ERB が狭くて遅れが大きい (0.7 ERB のままだと 55Hz で 30ms。1.3 ERB で 15ms)。250Hz までで戻す */
    if (f <= 100.0) return OCT_BW_LOW;
    if (f < 250.0)  return OCT_BW_LOW + (lo - OCT_BW_LOW) * (log(f / 100.0) / log(2.5));
    if (f <= 1000.0) return lo;
    if (f >= 4000.0) return OCT_BW_HI;
    return lo + (OCT_BW_HI - lo) * (log(f / 1000.0) / log(4.0));
}

static void bank_init(oct_bank_t *bk, float sr, double bw_lo, double f_hi, int align) {
    static double c[OCT_MAX_BANDS], b[OCT_MAX_BANDS];
    memset(bk, 0, sizeof(*bk));
    int n = 0;
    double e = f_to_e(OCT_F_LO);
    while (n < OCT_MAX_BANDS) {
        double f = e_to_f(e);
        if (f > f_hi || f > sr * 0.45) break;
        double k = bw_factor(f, bw_lo);
        c[n] = f; b[n] = k * erb_hz(f);
        double r = exp(-2.0 * M_PI * b[n] / sr), w = 2.0 * M_PI * f / sr;
        bk->pr[n] = (float)(r * cos(w)); bk->pi[n] = (float)(r * sin(w));
        /* 4 段ぶんの (1-r) と、解析信号にするための 2 倍を、1 段目の入力ゲインにまとめる */
        bk->g[n] = (float)(2.0 * pow(1.0 - r, OCT_ORDER));
        e += OCT_STEP_K * k;
        n++;
    }
    bk->n = n;
    double acc = 0.0;
    for (int k = 0; k < OCT_MAX_BANDS; k++) {
        if (align && k > 0 && k < n) {
            /* 隣との中点で、両者のフィルタ位相の差の半分を打ち消す回転を累積する */
            double fm = 0.5 * (c[k] + c[k - 1]);
            double th_k = -OCT_ORDER * atan((fm - c[k]) / b[k]);
            double th_p = -OCT_ORDER * atan((fm - c[k - 1]) / b[k - 1]);
            acc -= (th_k - th_p) * 0.5;
        }
        bk->cr[k] = (float)cos(acc); bk->ci[k] = (float)sin(acc);
    }
}

/* 正弦波を通したときの平坦部のゲインを測って、出力ゲインを決める (帯域の設計を変えても合うように) */
static void oct_calibrate(oct_t *o);

void oct_init(oct_t *o, float sr) {
    memset(o, 0, sizeof(*o));
    o->sr = sr;
    bank_init(&o->up, sr, OCT_BW_UP, OCT_F_HI_UP, 0);
    bank_init(&o->dn, sr, OCT_BW_DN, OCT_F_HI, 1);
    o->a_coh = 1.f - expf(-(float)OCT_COH_EVERY / (OCT_COH_MS * 0.001f * sr));
    o->a_sgn = 1.f - expf(-1.f / (0.001f * sr));   /* 時定数 1ms ≒ 3ms で反転し終える */
    o->cool_n = (int)(0.030f * sr / OCT_COH_EVERY);
    o->up.out_gain = o->dn.out_gain = 1.f;
    /* 【重要】出力ゲインの較正 (oct_calibrate) は正弦波 24 本 × 0.35 秒 = 8.4 秒ぶんの音を内部で回すので重い
     * (開発機で 377ms、Move では 1 秒前後)。FX の確保はパッチ読み込み時に UI スレッドで行われ、
     * 実機ではその間オーディオが止まるため、起動直後の「Loading...」中に音が途切れていた (v1.9.10 で発覚)。
     * 結果はサンプルレートだけで決まるので、Move の 44.1kHz (と 48kHz) は Move 向けビルド
     * (aarch64 -O3) で計算した値を埋め込む。それ以外のレートは初回だけ較正して覚えておく。 */
    if (sr == 44100.f)      { o->up.out_gain = 0x1.7879bep-1f; o->dn.out_gain = 0x1.38dc58p-1f; }
    else if (sr == 48000.f) { o->up.out_gain = 0x1.7827dep-1f; o->dn.out_gain = 0x1.38db6ep-1f; }
    else {
        static float cached_sr = 0.f, cached_up = 1.f, cached_dn = 1.f;
        if (cached_sr != sr) {
            oct_calibrate(o);
            cached_sr = sr; cached_up = o->up.out_gain; cached_dn = o->dn.out_gain;
        }
        o->up.out_gain = cached_up; o->dn.out_gain = cached_dn;
    }
    oct_reset(o);
}

/* テスト用: 埋め込み値を使わず、その場で較正した値を返す */
void oct_calibrated_gains(float sr, float *up, float *dn) {
    static oct_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.sr = sr;
    bank_init(&tmp.up, sr, OCT_BW_UP, OCT_F_HI_UP, 0);
    bank_init(&tmp.dn, sr, OCT_BW_DN, OCT_F_HI, 1);
    tmp.a_coh = 1.f - expf(-(float)OCT_COH_EVERY / (OCT_COH_MS * 0.001f * sr));
    tmp.a_sgn = 1.f - expf(-1.f / (0.001f * sr));
    tmp.cool_n = (int)(0.030f * sr / OCT_COH_EVERY);
    tmp.up.out_gain = tmp.dn.out_gain = 1.f;
    oct_calibrate(&tmp);
    *up = tmp.up.out_gain; *dn = tmp.dn.out_gain;
}

void oct_reset(oct_t *o) {
    memset(o->zr, 0, sizeof(o->zr)); memset(o->zi, 0, sizeof(o->zi));
    memset(o->coh, 0, sizeof(o->coh)); memset(o->pw, 0, sizeof(o->pw));
    memset(o->cool, 0, sizeof(o->cool));
    memset(o->yr, 0, sizeof(o->yr)); memset(o->yi, 0, sizeof(o->yi));
    o->tick = 0;
    for (int ch = 0; ch < 2; ch++)
        for (int k = 0; k < OCT_MAX_BANDS; k++) {
            o->wr[ch][k] = 1.f; o->wi[ch][k] = 0.f;
            o->sgn[ch][k] = 1.f; o->sgn_t[ch][k] = 1.f;
        }
}

static float oct_channel(oct_t *o, int dir, int ch, float x) {
    const oct_bank_t *bk = (dir > 0) ? &o->up : &o->dn;
    const int nb = (bk->n + 3) & ~3;               /* 4 の倍数まで回す (余りの帯域は g = 0 なので無音) */
    const float *restrict pr = bk->pr, *restrict pi = bk->pi;
    float ar[OCT_MAX_BANDS], ai[OCT_MAX_BANDS];
    x += 1e-18f;                                   /* デノーマル対策 */
    /* 複素 1 次 x 4 段。1 段目だけ実数入力 */
    {
        float *restrict zr = o->zr[ch][0], *restrict zi = o->zi[ch][0];
        for (int k = 0; k < nb; k++) {
            float r = bk->g[k] * x + pr[k] * zr[k] - pi[k] * zi[k];
            float i =                pr[k] * zi[k] + pi[k] * zr[k];
            zr[k] = r; zi[k] = i; ar[k] = r; ai[k] = i;
        }
    }
    for (int s = 1; s < OCT_ORDER; s++) {
        float *restrict zr = o->zr[ch][s], *restrict zi = o->zi[ch][s];
        for (int k = 0; k < nb; k++) {
            float r = ar[k] + pr[k] * zr[k] - pi[k] * zi[k];
            float i = ai[k] + pr[k] * zi[k] + pi[k] * zr[k];
            zr[k] = r; zi[k] = i; ar[k] = r; ai[k] = i;
        }
    }
    float sum = 0.f;
    if (dir > 0) {
        /* a^2 / |a| の実部 */
        for (int k = 0; k < nb; k++) {
            float m2 = ar[k] * ar[k] + ai[k] * ai[k] + 1e-30f;
            sum += (ar[k] * ar[k] - ai[k] * ai[k]) / sqrtf(m2);
        }
        return sum * bk->out_gain;
    }
    /* ---- 下げ: 位相を半分に ----
     * 単位ベクトル u = a/|a| の半角は (1 + u) を正規化したもの (主値: 実部 >= 0)。 */
    float *restrict wr = o->wr[ch], *restrict wi = o->wi[ch];
    float *restrict sg = o->sgn[ch]; const float *restrict st = o->sgn_t[ch];
    float *restrict yr = o->yr[ch], *restrict yi = o->yi[ch];
    const float a_sgn = o->a_sgn;
    for (int k = 0; k < nb; k++) {
        const float pwr = wr[k], pwi = wi[k];
        float m2 = ar[k] * ar[k] + ai[k] * ai[k] + 1e-30f;
        float mag = sqrtf(m2);
        /* 桁落ちしない形の複素平方根 (単位ベクトル化したもの):
         *   実部 >= 0 … t = sqrt((|a|+re)/2),  w = ( t, im/(2t) )
         *   実部 <  0 … t = sqrt((|a|-re)/2),  w = ( |im|/(2t), sign(im)*t )
         * (1+u) を正規化する素朴な形は、位相が 180 度の近くで |a|+re が桁落ちして向きが狂い、
         * 下の符号選びを誤る (約 1.5 秒に 1 回、隣の帯域と逆相になって音が消えた)。
         * 分岐なしで両方計算して選ぶ (ベクトル化のため)。 */
        float are = fabsf(ar[k]);
        float t  = sqrtf(0.5f * (mag + are));              /* >= sqrt(|a|/2) > 0 */
        float q  = 0.5f * ai[k] / t;
        float isn = 1.f / sqrtf(mag);                       /* |sqrt(a)| = sqrt(|a|) で割って単位長に */
        float pos = 0.5f + copysignf(0.5f, ar[k]);        /* 実部 >= 0 なら 1、負なら 0 */
        float hr = (pos * t + (1.f - pos) * fabsf(q)) * isn;
        float hi = (pos * q + (1.f - pos) * copysignf(t, ai[k])) * isn;
        /* (a) 時間方向の連続性: 前サンプルの半角に近いほうの符号 */
        float d = hr * pwr + hi * pwi;
        float f = copysignf(1.f, d);
        hr *= f; hi *= f;
        wr[k] = hr; wi[k] = hi;
        /* 帯域間の位相合わせの回転と、(b) の符号 */
        float s = sg[k] + a_sgn * (st[k] - sg[k]); sg[k] = s;
        float m = mag * s;
        yr[k] = (hr * bk->cr[k] - hi * bk->ci[k]) * m;
        yi[k] = (hr * bk->ci[k] + hi * bk->cr[k]) * m;
        sum += yr[k];
    }
    /* (b) 隣の帯域との整合 (8 サンプルに 1 回。L と R で半分ずつずらす) */
    if (((o->tick + ch * (OCT_COH_EVERY / 2)) % OCT_COH_EVERY) == 0) {
        float *coh = o->coh[ch], *pw = o->pw[ch]; int *cool = o->cool[ch]; float *stt = o->sgn_t[ch];
        for (int k = 1; k < bk->n; k++) {
            float c = yr[k] * yr[k - 1] + yi[k] * yi[k - 1];         /* Re(Y_k * conj(Y_{k-1})) */
            float pk = yr[k] * yr[k] + yi[k] * yi[k], pq = yr[k - 1] * yr[k - 1] + yi[k - 1] * yi[k - 1];
            /* 比較用のパワーは 2 帯域の平均。片方だけ極端に弱い組 (打ち消しが問題にならない) は反転しにくくなる */
            coh[k] += o->a_coh * (c - coh[k]);
            pw[k]  += o->a_coh * (0.5f * (pk + pq) - pw[k]);
            if (cool[k] > 0) { cool[k]--; continue; }
            /* 2 つの帯域の強さが 10dB 以内のときだけ判定する。差が大きい組は打ち消し合っても影響が小さく、
             * 和音では弱い側の位相が別の音に引っ張られて整合度が揺れ、反転を繰り返してしまう
             * (A3 の三和音で 4 秒に 553 回反転した) */
            float lo = pk < pq ? pk : pq, hi2 = pk < pq ? pq : pk;
            if (coh[k] < -OCT_COH_THR * pw[k] && pw[k] > 1e-10f && lo > 0.1f * hi2) {
                /* 弱いほうを反転する。強いほうを動かすと、さらに隣との関係まで崩れる */
                int t = (pk <= pq) ? k : k - 1;
                stt[t] = -stt[t];
                coh[k] = 0.f; cool[k] = o->cool_n;
                if (t + 1 < bk->n) { coh[t + 1] = 0.f; cool[t + 1] = o->cool_n; }
                if (t > 0)         { coh[t] = 0.f; if (cool[t] < o->cool_n / 2) cool[t] = o->cool_n / 2; }
                g_flip_count++;
            }
        }
    }
    return sum * bk->out_gain;
}

void oct_step(oct_t *o, int dir, float inL, float inR, float *outL, float *outR) {
    *outL = oct_channel(o, dir, 0, inL);
    *outR = oct_channel(o, dir, 1, inR);
    o->tick++;
}

static void oct_calibrate(oct_t *o) {
    /* 100Hz〜3kHz の正弦波 12 本で、狙いの周波数の出力振幅を測り、平均が 1 になるゲインにする */
    for (int dir = 1; dir >= -1; dir -= 2) {
        double acc = 0.0; int cnt = 0;
        for (int q = 0; q < 12; q++) {
            double f = 100.0 * pow(30.0, q / 11.0), ft = dir > 0 ? 2.0 * f : 0.5 * f;
            oct_reset(o);
            int n = (int)(o->sr * 0.35f), n0 = (int)(o->sr * 0.2f);
            double sr_ = 0, cr = 0;
            for (int t = 0; t < n; t++) {
                float x = (float)sin(2.0 * M_PI * f * t / o->sr), l, r;
                oct_step(o, dir, x, x, &l, &r);
                if (t >= n0) { sr_ += l * sin(2.0 * M_PI * ft * t / o->sr); cr += l * cos(2.0 * M_PI * ft * t / o->sr); }
            }
            acc += 2.0 * sqrt(sr_ * sr_ + cr * cr) / (n - n0); cnt++;
        }
        float gain = (float)(1.0 / (acc / cnt + 1e-12));
        if (dir > 0) o->up.out_gain = gain; else o->dn.out_gain = gain;
    }
    g_flip_count = 0;
}
