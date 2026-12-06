// main/app_net.h —— 连接执行层:Wi-Fi STA + 伴读后端 WebSocket(wss,自签证书跳过校验)。
//
// 职责边界:voice_turn(纯逻辑)决定"该发什么",本模块只负责链路收发与生命周期。
// 事件(就绪/下行事件/断线/状态)统一投递到应用事件队列(见 app_events.h)。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

// 初始化网络栈(惰性:Wi-Fi 与 WS 在 connect 时才真正拉起)。
esp_err_t app_net_init(QueueHandle_t app_queue);

// 建立/保持链路:Wi-Fi STA(带凭证)+ WS 连接。可重复调用(幂等)。
esp_err_t app_net_connect(void);

// 断开 WS(保留 Wi-Fi,便于快速重连)。
void app_net_disconnect(void);

bool app_net_ws_connected(void);

// 发送上行控制 JSON / 音频帧。未连接返回 ESP_ERR_INVALID_STATE。
esp_err_t app_net_send_text(const char *json, size_t len);
esp_err_t app_net_send_audio(const uint8_t *frame, size_t len);

// 当前 Wi-Fi RSSI(dBm);未连接返回 0。
int app_net_wifi_rssi(void);
