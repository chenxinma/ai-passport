// main/voice_proto.h —— 伴读 bandu WS 语音轮次协议的【纯逻辑】编码/解码层。
//
// 协议契约(与后端 docs/伴读WS轮次架构.md 一致):
//   上行二进制 = 16kHz/mono/int16 PCM,100ms 一帧(1600 采样 = 3200 字节);
//   上行文本   = JSON 控制消息 speech_end / cancel / ping;
//   下行文本   = JSON 事件(平铺对象,type 字段定类);
//   下行二进制 = 24kHz/mono/int16 PCM TTS 语音。
//
// 本文件不依赖 ESP-IDF / FreeRTOS / LVGL,便于 host 单测(见
// tests/test_voice_proto.c)。JSON 只做"顶层键值"提取:按状态机扫描、跳过
// 字符串内容与嵌套对象,字符串值做最小反转义,足够本协议的平铺事件使用。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ---- 音频契约(上游 16kHz 帧) ----
#define VOICE_PCM_IN_HZ        16000
#define VOICE_PCM_OUT_HZ       24000
#define VOICE_FRAME_MS         100
#define VOICE_FRAME_SAMPLES    (VOICE_PCM_IN_HZ * VOICE_FRAME_MS / 1000)  // 1600
#define VOICE_FRAME_BYTES      (VOICE_FRAME_SAMPLES * 2)                 // 3200

// ---- 下行事件 ----
typedef enum {
    VOICE_EVT_UNKNOWN = 0,
    VOICE_EVT_READY,
    VOICE_EVT_STATE,
    VOICE_EVT_SPEECH_START,
    VOICE_EVT_USER_TEXT,
    VOICE_EVT_ASSISTANT_DELTA,
    VOICE_EVT_UNHEARD,
    VOICE_EVT_TURN_END,
    VOICE_EVT_ERROR,
    VOICE_EVT_PONG,
} voice_evt_type_t;

// 与后端 state 事件的 state 字段一一对应。
typedef enum {
    VOICE_STATE_UNKNOWN = 0,
    VOICE_STATE_LISTENING,
    VOICE_STATE_THINKING,
    VOICE_STATE_SPEAKING,
} voice_state_t;

#define VOICE_EVT_TEXT_MAX 64

typedef struct {
    voice_evt_type_t type;
    voice_state_t state;                  // STATE 事件
    int turn;                             // STATE / TURN_END 的轮次号(-1 = 未给出)
    bool rule_triggered;                  // USER_TEXT / ASSISTANT_DELTA
    bool cancelled;                       // TURN_END
    bool fatal;                           // ERROR
    char text[VOICE_EVT_TEXT_MAX];        // ERROR 的 message / UNHEARD 的 reason(截断)
} voice_evt_t;

// 解析一条下行 JSON 文本帧。失败(非 JSON 对象/无 type)时返回 false,
// out->type 置 VOICE_EVT_UNKNOWN。未知 type 返回 true 且 type=UNKNOWN,
// 连接层自行决定忽略 —— 坏帧不断连。
bool voice_proto_parse_event(const char *json, size_t len, voice_evt_t *out);

// 上行控制消息构造。写入 buf,始终 NUL 结尾;返回写入长度(不含 NUL),
// 容量不足返回 0 且 buf 内容未定义。
size_t voice_proto_build_speech_end(char *buf, size_t cap);
size_t voice_proto_build_cancel(char *buf, size_t cap);
size_t voice_proto_build_ping(char *buf, size_t cap);

// 字符串值反转义辅助(暴露给 host 测试):解析 JSON 字符串字面量内容到 out,
// 处理 \" \\ \/ \b \f \n \r \t,\uXXXX 转 UTF-8;无法识别的转义按原样保留。
// src 指向开引号之后,len 为剩余长度;*used 回填消费的字节数(含闭引号)。
// 返回 false 表示格式错误或 out 容量不足。
bool voice_proto_unescape(const char *src, size_t len, char *out, size_t cap,
                          size_t *used);
