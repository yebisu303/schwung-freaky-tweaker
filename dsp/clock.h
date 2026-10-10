/* clock.h — 外部MIDIクロック(0xF8, 24ppqn)からのBPM推定 */
#ifndef FXM_CLOCK_H
#define FXM_CLOCK_H

#include <stdint.h>

typedef struct {
    double   samples_now;    /* process_block で加算されるサンプル時計 */
    double   last_tick;      /* 直近0xF8のサンプル時刻 */
    double   ema_interval;   /* tick間隔のEMA (samples) */
    int      running;
    int      have_clock;
    float    bpm;
    float    internal_bpm;   /* 外部クロックが無いときに使うBPM (20-300) */
    int      sr;
} fxm_clock_t;

void fxm_clock_init(fxm_clock_t *c, int sample_rate);
void fxm_clock_advance(fxm_clock_t *c, int frames);       /* audio thread */
void fxm_clock_on_realtime(fxm_clock_t *c, uint8_t status); /* 0xF8/FA/FB/FC */
float fxm_clock_bpm(const fxm_clock_t *c);   /* 外部クロックが無ければ internal_bpm */
void  fxm_clock_set_internal_bpm(fxm_clock_t *c, float bpm);   /* 20-300 にクランプ */

#endif
