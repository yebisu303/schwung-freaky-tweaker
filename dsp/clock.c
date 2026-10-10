#include <string.h>
#include "clock.h"

void fxm_clock_init(fxm_clock_t *c, int sample_rate) {
    memset(c, 0, sizeof(*c));
    c->sr = sample_rate;
    c->bpm = 120.f;
    c->internal_bpm = 120.f;
}

void fxm_clock_advance(fxm_clock_t *c, int frames) {
    c->samples_now += (double)frames;
    /* クロック途絶検知: 2秒ticksなし → have_clock落とす */
    if (c->have_clock && (c->samples_now - c->last_tick) > 2.0 * c->sr)
        c->have_clock = 0;
}

void fxm_clock_on_realtime(fxm_clock_t *c, uint8_t status) {
    switch (status) {
        case 0xFA: c->running = 1; c->last_tick = 0; c->ema_interval = 0; break; /* start */
        case 0xFB: c->running = 1; break;                                        /* continue */
        case 0xFC: c->running = 0; break;                                        /* stop */
        case 0xF8: {
            double now = c->samples_now;
            if (c->last_tick > 0.0) {
                double iv = now - c->last_tick;
                /* 妥当範囲: 20..999 BPM → interval = 60/(bpm*24)*sr */
                double min_iv = 60.0 / (999.0 * 24.0) * c->sr;
                double max_iv = 60.0 / (20.0 * 24.0) * c->sr;
                if (iv >= min_iv && iv <= max_iv) {
                    if (c->ema_interval <= 0.0) c->ema_interval = iv;
                    else c->ema_interval += 0.1 * (iv - c->ema_interval);
                    c->bpm = (float)(60.0 * c->sr / (c->ema_interval * 24.0));
                    c->have_clock = 1;
                }
            }
            c->last_tick = now;
            break;
        }
        default: break;
    }
}

float fxm_clock_bpm(const fxm_clock_t *c) {
    return c->have_clock ? c->bpm : c->internal_bpm;
}

void fxm_clock_set_internal_bpm(fxm_clock_t *c, float bpm) {
    if (bpm < 20.f) bpm = 20.f;
    if (bpm > 300.f) bpm = 300.f;
    c->internal_bpm = bpm;
}
