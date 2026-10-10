/*
 * schwung_api.h — Schwung ホストAPIの取り込み口
 *
 * 【重要】以前はdocsから書き起こしたローカル定義を使っていたが、
 * plugin_api_v2_t の get_error フィールドが欠落しており ABI不一致で
 * DSPが正常にロード/動作しなかった。現在は schwung 本体のヘッダを
 * dsp/host/ にvendorし、それをそのままincludeする。
 *
 * schwungリポジトリ内でビルドする場合は -Isrc が dsp/host より優先されるよう
 * にするか、dsp/host/ を削除すれば本体のヘッダが使われる(内容は同一)。
 */
#ifndef FXM_SCHWUNG_API_H
#define FXM_SCHWUNG_API_H

#include "host/plugin_api_v1.h"      /* host_api_v1_t, plugin_api_v2_t, 定数群 */
#include "host/audio_fx_api_v2.h"   /* audio_fx_api_v2_t (end_of_chain FX として動かす) */

#endif /* FXM_SCHWUNG_API_H */
