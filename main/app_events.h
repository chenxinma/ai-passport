// main/app_events.h —— 应用事件队列的统一事件类型(按键 / 网络 / 音频各层汇聚到应用任务)。
#pragma once

#include "bsp_button.h"
#include "voice_proto.h"

typedef enum {
    APP_EVT_KEY = 1,           // 按键事件(button 回调入队)
    APP_EVT_PROTO,             // 一条下行 JSON 事件已解析
    APP_EVT_NET_STATUS,        // 连接层状态变化(给 UI 用)
    APP_EVT_NET_DOWN,          // WS 连接断开(可能触发自动重连)
    APP_EVT_FRAME,             // 一帧麦克风音频就绪
    APP_EVT_AUDIO_DATA,        // 收到一块下行 TTS 音频(驱动播放态)
    APP_EVT_PLAYBACK_DRAINED,  // 本地 TTS 播放排空
} app_evt_kind_t;

// APP_EVT_NET_STATUS 的 status 取值。
typedef enum {
    APP_NET_WIFI_CONNECTING = 0,
    APP_NET_WIFI_OK,
    APP_NET_WIFI_FAIL,
    APP_NET_PROBING,         // HTTPS 探测 /healthz 中
    APP_NET_BACKEND_OK,      // /healthz 有 JSON 应答
    APP_NET_BACKEND_NA,      // /healthz 不可达
    APP_NET_WS_CONNECTING,
    APP_NET_WS_OK,
} app_net_status_t;

typedef struct {
    app_evt_kind_t kind;
    union {
        struct {
            bsp_btn_t btn;
            bsp_btn_ev_t ev;
        } key;
        voice_evt_t proto;
        struct {
            app_net_status_t status;
            int rssi;
        } net;
        struct {
            uint8_t *data;      // 指向音频池缓冲,应用任务处理完必须归还
        } frame;
    };
} app_event_t;
