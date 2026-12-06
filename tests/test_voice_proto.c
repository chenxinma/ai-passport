// tests/test_voice_proto.c —— voice_proto 的 host 单测:事件解析、坏帧、转义、控制消息。
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../main/voice_proto.h"

static voice_evt_t parse(const char *json) {
    voice_evt_t evt;
    assert(voice_proto_parse_event(json, strlen(json), &evt));
    return evt;
}

static void test_ready_and_nested_objects(void) {
    voice_evt_t evt = parse(
        "{\"type\":\"ready\",\"session_id\":\"abc\",\"log_path\":\"x\","
        "\"audio\":{\"input_sample_rate\":16000,\"output_sample_rate\":24000,"
        "\"frame_ms\":100}}");
    assert(evt.type == VOICE_EVT_READY);
    assert(evt.turn == -1);
    puts("ready (nested audio ignored): PASS");
}

static void test_state_events(void) {
    voice_evt_t evt = parse("{\"type\":\"state\",\"state\":\"listening\",\"turn\":3}");
    assert(evt.type == VOICE_EVT_STATE);
    assert(evt.state == VOICE_STATE_LISTENING);
    assert(evt.turn == 3);

    evt = parse("{\"type\":\"state\",\"state\":\"thinking\",\"turn\":4}");
    assert(evt.state == VOICE_STATE_THINKING);
    evt = parse("{\"type\":\"state\",\"state\":\"speaking\"}");
    assert(evt.state == VOICE_STATE_SPEAKING);
    assert(evt.turn == -1);
    evt = parse("{\"type\":\"state\",\"state\":\"weird\"}");
    assert(evt.state == VOICE_STATE_UNKNOWN);
    puts("state events: PASS");
}

static void test_turn_end_and_timings(void) {
    voice_evt_t evt = parse(
        "{\"type\":\"turn_end\",\"turn_id\":7,\"reply\":\"你好\","
        "\"cancelled\":true,"
        "\"timings\":{\"asr_ms\":1100,\"first_sentence_ms\":1800,"
        "\"first_audio_ms\":2100}}");
    assert(evt.type == VOICE_EVT_TURN_END);
    assert(evt.turn == 7);
    assert(evt.cancelled);
    puts("turn_end (nested timings, cancelled): PASS");
}

static void test_error_and_unheard(void) {
    voice_evt_t evt =
        parse("{\"type\":\"error\",\"message\":\"ASR 500 \\\"timeout\\\"\",\"fatal\":true}");
    assert(evt.type == VOICE_EVT_ERROR);
    assert(evt.fatal);
    assert(strcmp(evt.text, "ASR 500 \"timeout\"") == 0);

    evt = parse("{\"type\":\"unheard\",\"reason\":\"empty\"}");
    assert(evt.type == VOICE_EVT_UNHEARD);
    assert(strcmp(evt.text, "empty") == 0);
    puts("error / unheard: PASS");
}

static void test_unknown_and_malformed(void) {
    voice_evt_t evt = parse("{\"type\":\"future_event\",\"x\":1}");
    assert(evt.type == VOICE_EVT_UNKNOWN);

    assert(!voice_proto_parse_event("not json", 8, &evt));
    assert(!voice_proto_parse_event("{\"no_type\":1}", 13, &evt));
    assert(!voice_proto_parse_event("", 0, &evt));
    puts("unknown / malformed frames: PASS");
}

static void test_keys_inside_string_values(void) {
    // 消息文本里出现的 "type"/"turn" 字样不得被顶层扫描误认。
    voice_evt_t evt = parse(
        "{\"type\":\"assistant_delta\",\"text\":\"a \\\"turn\\\":99 \\\"type\\\":\\\"cancel\\\" b\","
        "\"rule_triggered\":false}");
    assert(evt.type == VOICE_EVT_ASSISTANT_DELTA);
    assert(!evt.rule_triggered);
    assert(evt.turn == -1);
    puts("keys inside string values ignored: PASS");
}

static void test_unescape(void) {
    char out[64];
    size_t used = 0;

    assert(voice_proto_unescape("a\\\"b\\\\c\\nd\"", 11, out, sizeof(out), &used));
    assert(strcmp(out, "a\"b\\c\nd") == 0);
    assert(used == 11);

    assert(voice_proto_unescape("\\u4e2d\\u6587\"", 13, out, sizeof(out), &used));
    assert(strcmp(out, "\xe4\xb8\xad\xe6\x96\x87") == 0);

    assert(voice_proto_unescape("\\ud83d\\ude00\"", 13, out, sizeof(out), &used));
    assert(strcmp(out, "\xf0\x9f\x98\x80") == 0);

    assert(voice_proto_unescape("\\q\"", 3, out, sizeof(out), &used));
    assert(strcmp(out, "\\q") == 0);            // 未知转义原样保留

    assert(!voice_proto_unescape("abc", 3, out, sizeof(out), &used));   // 无闭引号
    assert(!voice_proto_unescape("\\", 1, out, sizeof(out), &used));    // 截断转义
    assert(!voice_proto_unescape("abc\"", 4, out, 3, &used));           // 容量不足
    puts("unescape: PASS");
}

static void test_builders(void) {
    char buf[32];
    assert(voice_proto_build_speech_end(buf, sizeof(buf)) == 21);
    assert(strcmp(buf, "{\"type\":\"speech_end\"}") == 0);
    assert(voice_proto_build_cancel(buf, sizeof(buf)) == 17);
    assert(strcmp(buf, "{\"type\":\"cancel\"}") == 0);
    assert(voice_proto_build_ping(buf, sizeof(buf)) == 15);
    assert(strcmp(buf, "{\"type\":\"ping\"}") == 0);
    assert(voice_proto_build_cancel(buf, 10) == 0);   // 容量不足
    puts("control builders: PASS");
}

int main(void) {
    test_ready_and_nested_objects();
    test_state_events();
    test_turn_end_and_timings();
    test_error_and_unheard();
    test_unknown_and_malformed();
    test_keys_inside_string_values();
    test_unescape();
    test_builders();
    puts("voice_proto tests: PASS");
    return 0;
}
