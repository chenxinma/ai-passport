// main/voice_turn.h —— 伴读轮次状态机【纯逻辑】层:相位流转 + 设备侧行为决策。
//
// 与 voice_proto 配套:事件解码后喂进本状态机,设备(上行帧/播放/按键)的
// 行为决策由这里给出,连接层与 UI 只做执行。无平台依赖,host 单测见
// tests/test_voice_turn.c。
//
// 相位模型(服务端为准,见后端 docs/伴读WS轮次架构.md):
//   LISTENING: 上行麦克风帧喂服务端 VAD;服务端判停自动开轮。
//   THINKING : ASR/LLM 处理中,设备停采集(服务端会丢帧)。
//   SPEAKING : 服务端下发 TTS 音频,设备切 24k 播放,期间不采集(防回声)。
//
// 设备侧额外约束(对应浏览器 playingLocally 闸门):
//   服务端在 turn_end 后即回 LISTENING,但本地播放往往还没散尽。播放期间
//   与播放排空后的前 ECHO_GUARD_FRAMES 帧不上传麦克风,免得把喇叭余音
//   当成学生开口。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "voice_proto.h"

// 播放排空后继续丢弃的上行帧数(每帧 100ms),吸收喇叭余音/腔体回声。
#define VT_ECHO_GUARD_FRAMES 2

typedef enum {
    VT_PHASE_IDLE = 0,     // 未连接/待机
    VT_PHASE_LISTENING,
    VT_PHASE_THINKING,
    VT_PHASE_SPEAKING,
} vt_phase_t;

// 建议的设备音频路径(由相位 + 本地播放状态推导)。
typedef enum {
    VT_AUDIO_OFF = 0,      // 不做音频 I/O
    VT_AUDIO_MIC,          // 16k 采集并上传
    VT_AUDIO_SPK,          // 24k 播放下行 TTS
} vt_audio_t;

// 按键动作(状态机给出处决,连接层执行)。
typedef enum {
    VT_ACT_NONE = 0,
    VT_ACT_CONNECT,        // 待机界面 OK 短按:发起连接
    VT_ACT_SPEECH_END,     // OK 短按:手动断句
    VT_ACT_CANCEL,         // UP 短按:跳过回答
    VT_ACT_MUTE_TOGGLE,    // UP 双击:麦克风静音开关
    VT_ACT_DISCONNECT,     // DOWN 短按 / OK 长按:断开回待机
} vt_action_t;

typedef struct {
    bool connecting;           // 连接建立中
    bool connected;            // WS 会话已 ready
    vt_phase_t phase;
    bool playing;              // 本地仍在播 TTS(含缓冲未散尽)
    bool muted;                // 用户静音:不上传麦克风
    bool turn_open;            // 一轮进行中(thinking/speaking,等 turn_end)
    int turn;                  // 当前轮次号(-1 未知)
    uint8_t echo_frames_left;  // 播放排空后的回声保护帧数
    uint8_t speech_end_sent;   // 本轮已发过 speech_end(防连按)
    uint8_t cancel_sent;       // 已发 cancel:抑制在飞 TTS 重新拉起播放,直到 turn_end
    // 统计(诊断/交付说明用)
    uint32_t frames_sent;
    uint32_t frames_dropped;
    uint32_t unheard_count;
    uint32_t turns_completed;
} voice_turn_t;

void vt_init(voice_turn_t *t);

// ---- 服务端事件 ----
void vt_on_connecting(voice_turn_t *t);
void vt_on_ready(voice_turn_t *t);
void vt_on_state(voice_turn_t *t, voice_state_t state, int turn);
void vt_on_speech_start(voice_turn_t *t);
void vt_on_unheard(voice_turn_t *t);
void vt_on_turn_end(voice_turn_t *t, bool cancelled);
void vt_on_error(voice_turn_t *t, bool fatal);
void vt_on_disconnect(voice_turn_t *t);
void vt_on_audio_chunk(voice_turn_t *t);      // 收到一块下行 TTS 音频

// ---- 本地事件 ----
void vt_on_playback_drained(voice_turn_t *t); // 本地播放排空
void vt_on_playback_cleared(voice_turn_t *t); // 本地清空(跳过/断开)
void vt_on_mic_frame(voice_turn_t *t, bool sent);  // 一帧采集完成
void vt_set_muted(voice_turn_t *t, bool muted);

// ---- 决策 ----
bool vt_mic_frame_allowed(const voice_turn_t *t);
vt_audio_t vt_audio_mode(const voice_turn_t *t);
vt_action_t vt_on_key(voice_turn_t *t, char key);  // 'o'=OK 'u'=UP 'd'=DOWN 'O'=OK长按 'U'=UP双击

// UI 相位标签(UI 层直接映射到文案)
typedef enum {
    VT_UI_STANDBY = 0,
    VT_UI_CONNECTING,
    VT_UI_LISTENING,
    VT_UI_THINKING,
    VT_UI_SPEAKING,
    VT_UI_MUTED,
} vt_ui_state_t;

vt_ui_state_t vt_ui_state(const voice_turn_t *t);
