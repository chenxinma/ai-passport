// tests/test_voice_turn.c —— voice_turn 轮次状态机的 host 单测。
#include <assert.h>
#include <stdio.h>

#include "../main/voice_turn.h"

static void test_full_turn_with_echo_guard(void) {
    voice_turn_t t;
    vt_init(&t);
    assert(vt_ui_state(&t) == VT_UI_STANDBY);
    assert(vt_audio_mode(&t) == VT_AUDIO_OFF);
    assert(!vt_mic_frame_allowed(&t));

    vt_on_connecting(&t);
    assert(vt_ui_state(&t) == VT_UI_CONNECTING);
    vt_on_ready(&t);
    assert(vt_ui_state(&t) == VT_UI_LISTENING);
    assert(vt_audio_mode(&t) == VT_AUDIO_MIC);
    assert(vt_mic_frame_allowed(&t));

    // 倾听:上传若干帧
    for (int i = 0; i < 5; i++) {
        assert(vt_mic_frame_allowed(&t));
        vt_on_mic_frame(&t, true);
    }
    assert(t.frames_sent == 5);

    // 手动断句只发一次
    assert(vt_on_key(&t, 'o') == VT_ACT_SPEECH_END);
    assert(vt_on_key(&t, 'o') == VT_ACT_NONE);

    // 思考:停止采集
    vt_on_state(&t, VOICE_STATE_THINKING, 1);
    assert(t.turn == 1);
    assert(vt_ui_state(&t) == VT_UI_THINKING);
    assert(!vt_mic_frame_allowed(&t));
    assert(vt_audio_mode(&t) == VT_AUDIO_OFF);

    // 回答:下行音频到达 → 播放
    vt_on_state(&t, VOICE_STATE_SPEAKING, 1);
    assert(vt_ui_state(&t) == VT_UI_SPEAKING);
    assert(vt_audio_mode(&t) == VT_AUDIO_OFF);
    vt_on_audio_chunk(&t);
    assert(vt_audio_mode(&t) == VT_AUDIO_SPK);
    assert(!vt_mic_frame_allowed(&t));

    // 本轮结束;服务端回 listening,但本地还在播 → 仍是 SPK、不采集
    vt_on_turn_end(&t, false);
    assert(t.turns_completed == 1);
    assert(vt_ui_state(&t) == VT_UI_SPEAKING);   // 尾音未散仍显示"回答中"
    assert(vt_audio_mode(&t) == VT_AUDIO_SPK);
    assert(!vt_mic_frame_allowed(&t));

    // 播放排空 → 回声保护帧内不上传除非保护过期
    vt_on_playback_drained(&t);
    assert(vt_ui_state(&t) == VT_UI_LISTENING);
    assert(vt_audio_mode(&t) == VT_AUDIO_MIC);
    for (int i = 0; i < VT_ECHO_GUARD_FRAMES; i++) {
        assert(!vt_mic_frame_allowed(&t));
        vt_on_mic_frame(&t, false);
    }
    assert(t.frames_dropped == (uint32_t)VT_ECHO_GUARD_FRAMES);
    assert(vt_mic_frame_allowed(&t));
    vt_on_mic_frame(&t, true);
    assert(t.frames_sent == 6);
    puts("full turn + echo guard: PASS");
}

static void test_cancel_skips_reply(void) {
    voice_turn_t t;
    vt_init(&t);

    // 场景 1:思考中跳过 —— 在飞 TTS 立即被抑制,不再拉起播放
    vt_on_ready(&t);
    vt_on_state(&t, VOICE_STATE_THINKING, 2);
    assert(vt_on_key(&t, 'u') == VT_ACT_CANCEL);
    assert(vt_on_key(&t, 'u') == VT_ACT_CANCEL);   // turn_open 期间都可跳过
    vt_on_state(&t, VOICE_STATE_SPEAKING, 2);      // 迟到的同轮状态事件不解除抑制
    vt_on_audio_chunk(&t);
    assert(vt_audio_mode(&t) == VT_AUDIO_OFF);
    vt_on_playback_cleared(&t);
    assert(vt_audio_mode(&t) == VT_AUDIO_OFF);
    assert(!vt_mic_frame_allowed(&t));
    vt_on_turn_end(&t, true);
    assert(t.turns_completed == 1);
    assert(vt_audio_mode(&t) == VT_AUDIO_MIC);     // 回倾听(2 帧保护后采集)
    assert(!vt_mic_frame_allowed(&t));
    vt_on_audio_chunk(&t);                         // turn_end 后的迟到音频可播
    assert(vt_audio_mode(&t) == VT_AUDIO_SPK);
    vt_on_playback_drained(&t);

    // 场景 2:回答中跳过(OK 状态推进) —— 已在播的立即停,在飞的不再续播
    vt_on_state(&t, VOICE_STATE_THINKING, 3);
    vt_on_state(&t, VOICE_STATE_SPEAKING, 3);
    vt_on_audio_chunk(&t);
    assert(vt_audio_mode(&t) == VT_AUDIO_SPK);
    assert(vt_on_key(&t, 'o') == VT_ACT_CANCEL);   // OK 在回答中 = 跳过
    vt_on_playback_cleared(&t);                    // 连接层执行:本地停播
    assert(vt_audio_mode(&t) == VT_AUDIO_OFF);
    vt_on_audio_chunk(&t);                         // 在飞 TTS 被抑制
    assert(vt_audio_mode(&t) == VT_AUDIO_OFF);
    vt_on_turn_end(&t, true);
    assert(t.turns_completed == 2);
    assert(vt_audio_mode(&t) == VT_AUDIO_MIC);
    puts("cancel skips reply (incl. in-flight suppression): PASS");
}

static void test_late_audio_keeps_mic_gated(void) {
    // turn_end 之后迟到的音频块:继续播完,期间不采集(playingLocally 闸门)。
    voice_turn_t t;
    vt_init(&t);
    vt_on_ready(&t);
    vt_on_state(&t, VOICE_STATE_THINKING, 3);
    vt_on_turn_end(&t, false);
    vt_on_audio_chunk(&t);
    assert(vt_audio_mode(&t) == VT_AUDIO_SPK);
    assert(!vt_mic_frame_allowed(&t));
    vt_on_playback_drained(&t);
    assert(vt_audio_mode(&t) == VT_AUDIO_MIC);
    puts("late audio keeps mic gated: PASS");
}

static void test_unheard_error_and_fatal(void) {
    voice_turn_t t;
    vt_init(&t);
    vt_on_ready(&t);
    vt_on_state(&t, VOICE_STATE_THINKING, 4);
    vt_on_unheard(&t);
    assert(t.unheard_count == 1);
    vt_on_turn_end(&t, false);
    assert(t.turns_completed == 1);

    vt_on_state(&t, VOICE_STATE_THINKING, 5);
    vt_on_error(&t, false);                        // 非致命:会话继续
    assert(t.connected);
    vt_on_turn_end(&t, false);

    vt_on_state(&t, VOICE_STATE_THINKING, 6);
    vt_on_error(&t, true);                         // 致命:会话终止
    assert(!t.connected);
    assert(vt_ui_state(&t) == VT_UI_STANDBY);
    assert(vt_audio_mode(&t) == VT_AUDIO_OFF);
    puts("unheard / error / fatal: PASS");
}

static void test_mute_and_buttons(void) {
    voice_turn_t t;
    vt_init(&t);

    // 待机:OK=连接,其余无效
    assert(vt_on_key(&t, 'o') == VT_ACT_CONNECT);
    assert(vt_on_key(&t, 'u') == VT_ACT_NONE);
    assert(vt_on_key(&t, 'd') == VT_ACT_NONE);

    vt_on_ready(&t);
    assert(vt_on_key(&t, 'O') == VT_ACT_DISCONNECT);
    assert(vt_on_key(&t, 'd') == VT_ACT_DISCONNECT);
    assert(vt_on_key(&t, 'u') == VT_ACT_NONE);     // 空闲时没有可跳过的回答

    // UP 双击切换静音;静音:不采集、不上传、说完了无效
    assert(vt_on_key(&t, 'U') == VT_ACT_MUTE_TOGGLE);
    assert(t.muted);
    assert(vt_on_key(&t, 'U') == VT_ACT_MUTE_TOGGLE);
    assert(!t.muted);
    vt_set_muted(&t, true);
    assert(vt_ui_state(&t) == VT_UI_MUTED);
    assert(vt_audio_mode(&t) == VT_AUDIO_OFF);
    assert(!vt_mic_frame_allowed(&t));
    assert(vt_on_key(&t, 'o') == VT_ACT_NONE);
    vt_set_muted(&t, false);
    assert(vt_audio_mode(&t) == VT_AUDIO_MIC);
    puts("mute and button mapping: PASS");
}

static void test_disconnect_resets(void) {
    voice_turn_t t;
    vt_init(&t);
    vt_on_ready(&t);
    vt_on_state(&t, VOICE_STATE_THINKING, 9);
    vt_on_disconnect(&t);
    assert(!t.connected && t.phase == VT_PHASE_IDLE && !t.turn_open);
    assert(vt_on_key(&t, 'o') == VT_ACT_CONNECT);
    vt_on_connecting(&t);
    vt_on_ready(&t);
    assert(t.connected && vt_mic_frame_allowed(&t));
    puts("disconnect resets: PASS");
}

int main(void) {
    test_full_turn_with_echo_guard();
    test_cancel_skips_reply();
    test_late_audio_keeps_mic_gated();
    test_unheard_error_and_fatal();
    test_mute_and_buttons();
    test_disconnect_resets();
    puts("voice_turn tests: PASS");
    return 0;
}
