// main/voice_turn.c —— 伴读轮次状态机(纯逻辑)。语义见 voice_turn.h。
#include "voice_turn.h"

void vt_init(voice_turn_t *t) {
    *t = (voice_turn_t){ 0 };
    t->turn = -1;
}

void vt_on_connecting(voice_turn_t *t) {
    t->connecting = true;
}

void vt_on_ready(voice_turn_t *t) {
    t->connecting = false;
    t->connected = true;
    t->phase = VT_PHASE_LISTENING;
    t->turn_open = false;
    t->speech_end_sent = 0;
    t->echo_frames_left = 0;
}

void vt_on_state(voice_turn_t *t, voice_state_t state, int turn) {
    if (!t->connected) return;
    if (turn >= 0) t->turn = turn;
    if (state == VOICE_STATE_LISTENING) t->cancel_sent = 0;  // 回倾听才解除取消抑制
    switch (state) {
    case VOICE_STATE_LISTENING:
        t->phase = VT_PHASE_LISTENING;
        t->turn_open = false;
        t->speech_end_sent = 0;
        break;
    case VOICE_STATE_THINKING:
        t->phase = VT_PHASE_THINKING;
        t->turn_open = true;
        t->speech_end_sent = 0;
        break;
    case VOICE_STATE_SPEAKING:
        t->phase = VT_PHASE_SPEAKING;
        t->turn_open = true;
        break;
    default:
        break;                                  // 未知相位:保持现状
    }
}

void vt_on_speech_start(voice_turn_t *t) {
    (void)t;                                    // 仅 UI 提示用,状态不变
}

void vt_on_unheard(voice_turn_t *t) {
    t->unheard_count++;
}

void vt_on_turn_end(voice_turn_t *t, bool cancelled) {
    (void)cancelled;
    if (!t->connected) return;
    if (t->turn_open) t->turns_completed++;
    t->turn_open = false;
    t->phase = VT_PHASE_LISTENING;
    t->speech_end_sent = 0;
    t->cancel_sent = 0;
}

void vt_on_error(voice_turn_t *t, bool fatal) {
    if (fatal) {
        t->connected = false;
        t->connecting = false;
        t->phase = VT_PHASE_IDLE;
        t->turn_open = false;
        t->playing = false;
    }
}

void vt_on_disconnect(voice_turn_t *t) {
    t->connected = false;
    t->connecting = false;
    t->phase = VT_PHASE_IDLE;
    t->turn_open = false;
    t->playing = false;
    t->turn_open = false;
    t->echo_frames_left = 0;
    t->speech_end_sent = 0;
}

void vt_on_audio_chunk(voice_turn_t *t) {
    // cancel 后在飞的 TTS 不得重新拉起播放(否则“跳过”要等服务端 turn_end 才生效)。
    if (t->connected && !t->cancel_sent) t->playing = true;
}

void vt_on_playback_drained(voice_turn_t *t) {
    t->playing = false;
    t->echo_frames_left = VT_ECHO_GUARD_FRAMES;
}

void vt_on_playback_cleared(voice_turn_t *t) {
    t->playing = false;
    t->echo_frames_left = VT_ECHO_GUARD_FRAMES;
}

void vt_on_mic_frame(voice_turn_t *t, bool sent) {
    if (t->echo_frames_left > 0) {
        t->echo_frames_left--;
        t->frames_dropped++;
        return;
    }
    if (sent) t->frames_sent++;
    else t->frames_dropped++;
}

void vt_set_muted(voice_turn_t *t, bool muted) {
    t->muted = muted;
}

bool vt_mic_frame_allowed(const voice_turn_t *t) {
    return t->connected && t->phase == VT_PHASE_LISTENING && !t->playing &&
           !t->muted && t->echo_frames_left == 0;
}

vt_audio_t vt_audio_mode(const voice_turn_t *t) {
    if (!t->connected) return VT_AUDIO_OFF;
    if (t->playing) return VT_AUDIO_SPK;
    if (t->phase == VT_PHASE_LISTENING && !t->muted) return VT_AUDIO_MIC;
    return VT_AUDIO_OFF;
}

vt_action_t vt_on_key(voice_turn_t *t, char key) {
    if (key == 'O' || key == 'd') {             // OK 长按 / DOWN 短按:断开
        return t->connected ? VT_ACT_DISCONNECT : VT_ACT_NONE;
    }
    if (!t->connected) {
        return key == 'o' ? VT_ACT_CONNECT : VT_ACT_NONE;
    }
    switch (key) {
    case 'o':                                   // OK = 状态推进
        if (t->turn_open || t->playing) {       // 思考/回答中:跳过回答,切回倾听
            t->cancel_sent = 1;
            return VT_ACT_CANCEL;
        }
        if (t->phase == VT_PHASE_LISTENING && !t->muted &&
            t->speech_end_sent == 0) {
            t->speech_end_sent = 1;
            return VT_ACT_SPEECH_END;           // 倾听中:说完了
        }
        return VT_ACT_NONE;
    case 'u':                                   // 跳过回答
        if (t->turn_open || t->playing) {
            t->cancel_sent = 1;
            return VT_ACT_CANCEL;
        }
        return VT_ACT_NONE;
    case 'U':                                   // 麦克风静音开关
        t->muted = !t->muted;
        return VT_ACT_MUTE_TOGGLE;
    default:
        return VT_ACT_NONE;
    }
}

vt_ui_state_t vt_ui_state(const voice_turn_t *t) {
    if (t->connecting) return VT_UI_CONNECTING;
    if (!t->connected) return VT_UI_STANDBY;
    if (t->playing) return VT_UI_SPEAKING;      // 本地还在播尾音时按"回答中"呈现
    if (t->muted && t->phase == VT_PHASE_LISTENING) return VT_UI_MUTED;
    switch (t->phase) {
    case VT_PHASE_LISTENING: return VT_UI_LISTENING;
    case VT_PHASE_THINKING: return VT_UI_THINKING;
    case VT_PHASE_SPEAKING: return VT_UI_SPEAKING;
    default: return VT_UI_STANDBY;
    }
}
