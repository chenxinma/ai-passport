// main/voice_proto.c —— 伴读 WS 协议编码/解码(纯逻辑,无平台依赖)。契约见 voice_proto.h。
#include "voice_proto.h"

#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------
// 最小 JSON 顶层扫描:字符串感知地跳过嵌套,只取顶层键的值。
// ---------------------------------------------------------------------------

typedef enum { JV_STR = 0, JV_NUM, JV_BOOL, JV_OTHER } jv_kind_t;

typedef struct {
    jv_kind_t kind;
    const char *p;   // JV_STR: 引号内原始内容;JV_NUM/JV_BOOL: 记号原文
    size_t len;
    bool bval;
} jval_t;

static bool is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// 从开引号位置开始跳过一个 JSON 字符串,返回闭引号之后的位置;失败返回 NULL。
static const char *skip_string(const char *p, const char *end) {
    p++;  // 开引号
    while (p < end) {
        if (*p == '\\') {
            p += 2;
            continue;
        }
        if (*p == '"') return p + 1;
        p++;
    }
    return NULL;
}

// 从 '{' 或 '[' 开始跳过一个嵌套值(字符串感知),返回其后的位置;失败返回 NULL。
static const char *skip_nested(const char *p, const char *end) {
    int depth = 0;
    while (p < end) {
        if (*p == '"') {
            p = skip_string(p, end);
            if (!p) return NULL;
            continue;
        }
        if (*p == '{' || *p == '[') depth++;
        if (*p == '}' || *p == ']') {
            depth--;
            if (depth == 0) return p + 1;
        }
        p++;
    }
    return NULL;
}

// 取顶层 key 的值。key 为纯 ASCII 无转义写法。找不到返回 false。
static bool json_scan_top(const char *json, size_t len, const char *key, jval_t *out) {
    const char *p = json;
    const char *end = json + len;
    size_t key_len = strlen(key);

    while (p < end && is_ws(*p)) p++;
    if (p >= end || *p != '{') return false;
    p++;

    for (;;) {
        while (p < end && is_ws(*p)) p++;
        if (p >= end) return false;
        if (*p == '}') return false;          // 没有这个键
        if (*p != '"') return false;
        const char *kstart = p + 1;
        const char *kend = skip_string(p, end);
        if (!kend) return false;
        p = kend;
        while (p < end && is_ws(*p)) p++;
        if (p >= end || *p != ':') return false;
        p++;
        while (p < end && is_ws(*p)) p++;
        if (p >= end) return false;

        bool match = ((size_t)(kend - 1 - kstart) == key_len) &&
                     memcmp(kstart, key, key_len) == 0;

        jval_t val = { 0 };
        if (*p == '"') {
            val.kind = JV_STR;
            val.p = p + 1;
            const char *vend = skip_string(p, end);
            if (!vend) return false;
            val.len = (size_t)(vend - 1 - val.p);
            p = vend;
        } else if (*p == '{' || *p == '[') {
            val.kind = JV_OTHER;
            const char *vend = skip_nested(p, end);
            if (!vend) return false;
            p = vend;
        } else {
            const char *vstart = p;
            while (p < end && *p != ',' && *p != '}' && !is_ws(*p)) p++;
            val.kind = JV_NUM;
            val.len = (size_t)(p - vstart);
            val.p = vstart;
            if (val.len == 4 && memcmp(vstart, "true", 4) == 0) {
                val.kind = JV_BOOL;
                val.bval = true;
            } else if (val.len == 5 && memcmp(vstart, "false", 5) == 0) {
                val.kind = JV_BOOL;
                val.bval = false;
            }
        }

        while (p < end && is_ws(*p)) p++;
        if (match) {
            *out = val;
            return true;
        }
        if (p >= end) return false;
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == '}') return false;
        return false;
    }
}

// ---------------------------------------------------------------------------
// 反转义
// ---------------------------------------------------------------------------

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool emit_utf8(uint32_t cp, char *out, size_t cap, size_t *w) {
    if (cp < 0x80) {
        if (*w + 1 >= cap) return false;
        out[(*w)++] = (char)cp;
    } else if (cp < 0x800) {
        if (*w + 2 >= cap) return false;
        out[(*w)++] = (char)(0xC0 | (cp >> 6));
        out[(*w)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        if (*w + 3 >= cap) return false;
        out[(*w)++] = (char)(0xE0 | (cp >> 12));
        out[(*w)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*w)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        if (*w + 4 >= cap) return false;
        out[(*w)++] = (char)(0xF0 | (cp >> 18));
        out[(*w)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[(*w)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*w)++] = (char)(0x80 | (cp & 0x3F));
    }
    return true;
}

// 解析 \uXXXX(含 UTF-16 代理对),src 指向 'u' 之后。返回消费字节数,失败 0。
static size_t unescape_u(const char *src, size_t len, uint32_t *cp) {
    if (len < 4) return 0;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int d = hex_val(src[i]);
        if (d < 0) return 0;
        v = (v << 4) | (uint32_t)d;
    }
    size_t used = 4;
    if (v >= 0xD800 && v <= 0xDBFF && len >= 10 && src[4] == '\\' && src[5] == 'u') {
        uint32_t lo = 0;
        bool ok = true;
        for (int i = 0; i < 4; i++) {
            int d = hex_val(src[6 + i]);
            if (d < 0) {
                ok = false;
                break;
            }
            lo = (lo << 4) | (uint32_t)d;
        }
        if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
            v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
            used = 10;   // 4(高代理) + \u + 4(低代理)
        }
    }
    *cp = v;
    return used;
}

bool voice_proto_unescape(const char *src, size_t len, char *out, size_t cap,
                          size_t *used) {
    size_t r = 0, w = 0;
    if (cap == 0) return false;
    while (r < len) {
        char c = src[r];
        if (c == '"') {                       // 闭引号
            out[w] = '\0';
            if (used) *used = r + 1;
            return true;
        }
        if (c != '\\') {
            if (w + 1 >= cap) return false;
            out[w++] = c;
            r++;
            continue;
        }
        if (r + 1 >= len) return false;
        char e = src[r + 1];
        r += 2;
        switch (e) {
        case '"': case '\\': case '/':
            if (w + 1 >= cap) return false;
            out[w++] = e;
            break;
        case 'b': if (w + 1 >= cap) return false; out[w++] = '\b'; break;
        case 'f': if (w + 1 >= cap) return false; out[w++] = '\f'; break;
        case 'n': if (w + 1 >= cap) return false; out[w++] = '\n'; break;
        case 'r': if (w + 1 >= cap) return false; out[w++] = '\r'; break;
        case 't': if (w + 1 >= cap) return false; out[w++] = '\t'; break;
        case 'u': {
            uint32_t cp = 0;
            size_t u = unescape_u(src + r, len - r, &cp);
            if (u == 0) return false;
            r += u;
            if (!emit_utf8(cp, out, cap, &w)) return false;
            break;
        }
        default:                              // 未知转义:原样保留
            if (w + 2 >= cap) return false;
            out[w++] = '\\';
            out[w++] = e;
            break;
        }
    }
    return false;                             // 没等到闭引号
}

// ---------------------------------------------------------------------------
// 事件解析
// ---------------------------------------------------------------------------

static bool get_str(const char *json, size_t len, const char *key,
                    char *out, size_t cap) {
    jval_t v;
    if (!json_scan_top(json, len, key, &v) || v.kind != JV_STR) return false;
    // v.len 不含闭引号,而闭引号恰在 v.p[v.len];带上它让 unescape 正常终止。
    return voice_proto_unescape(v.p, v.len + 1, out, cap, NULL);
}

static bool get_int(const char *json, size_t len, const char *key, int *out) {
    jval_t v;
    if (!json_scan_top(json, len, key, &v)) return false;
    if (v.kind == JV_BOOL) {
        *out = v.bval ? 1 : 0;
        return true;
    }
    if (v.kind != JV_NUM || v.len == 0) return false;
    char tmp[24];
    size_t n = v.len < sizeof(tmp) - 1 ? v.len : sizeof(tmp) - 1;
    memcpy(tmp, v.p, n);
    tmp[n] = '\0';
    char *endp = NULL;
    long value = strtol(tmp, &endp, 10);
    if (endp == tmp) return false;
    *out = (int)value;
    return true;
}

static bool get_bool(const char *json, size_t len, const char *key, bool *out) {
    jval_t v;
    if (!json_scan_top(json, len, key, &v)) return false;
    if (v.kind == JV_BOOL) {
        *out = v.bval;
        return true;
    }
    if (v.kind == JV_NUM && v.len == 1 && v.p[0] == '1') {
        *out = true;
        return true;
    }
    return false;
}

static voice_state_t state_from_text(const char *s) {
    if (strcmp(s, "listening") == 0) return VOICE_STATE_LISTENING;
    if (strcmp(s, "thinking") == 0) return VOICE_STATE_THINKING;
    if (strcmp(s, "speaking") == 0) return VOICE_STATE_SPEAKING;
    return VOICE_STATE_UNKNOWN;
}

bool voice_proto_parse_event(const char *json, size_t len, voice_evt_t *out) {
    memset(out, 0, sizeof(*out));
    out->type = VOICE_EVT_UNKNOWN;
    out->turn = -1;

    char type[32];
    if (!get_str(json, len, "type", type, sizeof(type))) return false;

    if (strcmp(type, "ready") == 0) out->type = VOICE_EVT_READY;
    else if (strcmp(type, "state") == 0) out->type = VOICE_EVT_STATE;
    else if (strcmp(type, "speech_start") == 0) out->type = VOICE_EVT_SPEECH_START;
    else if (strcmp(type, "user_text") == 0) out->type = VOICE_EVT_USER_TEXT;
    else if (strcmp(type, "assistant_delta") == 0) out->type = VOICE_EVT_ASSISTANT_DELTA;
    else if (strcmp(type, "unheard") == 0) out->type = VOICE_EVT_UNHEARD;
    else if (strcmp(type, "turn_end") == 0) out->type = VOICE_EVT_TURN_END;
    else if (strcmp(type, "error") == 0) out->type = VOICE_EVT_ERROR;
    else if (strcmp(type, "pong") == 0) out->type = VOICE_EVT_PONG;
    else return true;                          // 未知事件:不断连,忽略即可

    switch (out->type) {
    case VOICE_EVT_STATE: {
        char st[16];
        if (get_str(json, len, "state", st, sizeof(st))) {
            out->state = state_from_text(st);
        }
        get_int(json, len, "turn", &out->turn);
        break;
    }
    case VOICE_EVT_USER_TEXT:
    case VOICE_EVT_ASSISTANT_DELTA:
        get_bool(json, len, "rule_triggered", &out->rule_triggered);
        break;
    case VOICE_EVT_TURN_END:
        if (!get_int(json, len, "turn_id", &out->turn)) {
            get_int(json, len, "turn", &out->turn);
        }
        get_bool(json, len, "cancelled", &out->cancelled);
        break;
    case VOICE_EVT_ERROR:
        get_bool(json, len, "fatal", &out->fatal);
        if (!get_str(json, len, "message", out->text, sizeof(out->text))) {
            (void)get_str(json, len, "reason", out->text, sizeof(out->text));
        }
        break;
    case VOICE_EVT_UNHEARD:
        (void)get_str(json, len, "reason", out->text, sizeof(out->text));
        break;
    default:
        break;
    }
    return true;
}

// ---------------------------------------------------------------------------
// 上行控制消息
// ---------------------------------------------------------------------------

static size_t build_fixed(const char *msg, char *buf, size_t cap) {
    size_t n = strlen(msg);
    if (n + 1 > cap) return 0;
    memcpy(buf, msg, n + 1);
    return n;
}

size_t voice_proto_build_speech_end(char *buf, size_t cap) {
    return build_fixed("{\"type\":\"speech_end\"}", buf, cap);
}

size_t voice_proto_build_cancel(char *buf, size_t cap) {
    return build_fixed("{\"type\":\"cancel\"}", buf, cap);
}

size_t voice_proto_build_ping(char *buf, size_t cap) {
    return build_fixed("{\"type\":\"ping\"}", buf, cap);
}
