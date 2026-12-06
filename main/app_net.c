// main/app_net.c —— Wi-Fi STA + 伴读后端 WebSocket 连接执行层。语义见 app_net.h。
#include "app_net.h"
#include "app_config.h"
#include "app_events.h"
#include "app_audio_io.h"
#include "voice_proto.h"

#include <string.h>

#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_websocket_client.h"
#include "esp_wifi.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"

static const char *TAG = "app_net";

#define WS_TEXT_ACC_MAX 2048
#define WS_SEND_TIMEOUT_MS 300

static QueueHandle_t s_queue;
static SemaphoreHandle_t s_send_mutex;
static esp_websocket_client_handle_t s_ws;
static esp_netif_t *s_sta_netif;
static esp_event_handler_instance_t s_wifi_handler;
static esp_event_handler_instance_t s_ip_handler;
static bool s_netif_up;
static bool s_event_loop_up;
static bool s_wifi_started;
static bool s_wifi_handlers;
static bool s_have_ip;
static bool s_ws_wanted;         // 应用期望链路保持
static int s_reconnect_tries;

static char s_text_acc[WS_TEXT_ACC_MAX];
static size_t s_text_len;

static void post_status(app_net_status_t status);
static esp_err_t ws_start(void);

// ---------------------------------------------------------------------------
// 后端健康探针:HTTPS GET /healthz，拿 JSON 应答作为链路反馈。
// 把“网络/TLS 通不通”与“WS 会话层”分开定位，结果同时进日志与状态卡。
// ---------------------------------------------------------------------------

static esp_err_t http_event_handler(esp_http_client_event_t *evt) {
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->user_data && evt->data_len > 0) {
        // user_data 指向 {char buf[96], int len} 捕获器。
        char *capture = (char *)evt->user_data;
        int *len = (int *)(capture + 96);
        if (*len < 95) {
            int n = evt->data_len < 95 - *len ? evt->data_len : 95 - *len;
            memcpy(capture + *len, evt->data, n);
            *len += n;
            capture[*len] = '\0';
        }
    }
    return ESP_OK;
}

static void probe_task(void *arg) {
    (void)arg;
    post_status(APP_NET_PROBING);

    // 由 APP_BACKEND_URI 推导:http(s)://host:port/healthz
    char url[160] = { 0 };
    const char *uri = APP_BACKEND_URI;
    if (strncmp(uri, "wss://", 6) == 0) {
        snprintf(url, sizeof(url), "https://%s", uri + 6);
    } else if (strncmp(uri, "ws://", 5) == 0) {
        snprintf(url, sizeof(url), "http://%s", uri + 5);
    } else {
        snprintf(url, sizeof(url), "%s", uri);
    }
    char *slash = strrchr(url, '/');
    if (slash && (size_t)(slash - url) >= 8) *slash = '\0';  // 只切路径,不动 scheme 的斜杠
    strlcat(url, "/healthz", sizeof(url));

    struct {
        char body[96];
        int len;
    } capture = { { 0 }, 0 };
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 8000,
        .event_handler = http_event_handler,
        .user_data = &capture,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_err_t err = client ? esp_http_client_perform(client) : ESP_ERR_NO_MEM;
    bool ok = false;
    if (err == ESP_OK) {
        int status = esp_http_client_get_status_code(client);
        ok = (status == 200);
        ESP_LOGI(TAG, "探针 %s -> HTTP %d, JSON: %s", url, status, capture.body);
    } else {
        ESP_LOGW(TAG, "探针 %s 失败: %s", url, esp_err_to_name(err));
    }
    if (client) esp_http_client_cleanup(client);
    post_status(ok ? APP_NET_BACKEND_OK : APP_NET_BACKEND_NA);
    if (s_ws_wanted) (void)ws_start();
    vTaskDelete(NULL);
}

static void post_status(app_net_status_t status) {
    if (!s_queue) return;
    app_event_t ev = { .kind = APP_EVT_NET_STATUS, .net = { .status = status, .rssi = 0 } };
    (void)xQueueSend(s_queue, &ev, 0);
}

static void post_proto(const voice_evt_t *evt) {
    if (!s_queue) return;
    app_event_t ev = { .kind = APP_EVT_PROTO };
    ev.proto = *evt;
    (void)xQueueSend(s_queue, &ev, 0);
}

static void post_net_down(void) {
    if (!s_queue) return;
    app_event_t ev = { .kind = APP_EVT_NET_DOWN };
    (void)xQueueSend(s_queue, &ev, 0);
}

// ---------------------------------------------------------------------------
// WebSocket
// ---------------------------------------------------------------------------

static void ws_event_handler(void *handler_args, esp_event_base_t base,
                             int32_t event_id, void *event_data) {
    (void)handler_args;
    (void)base;
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;
    switch (event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "WebSocket 已连接");
        post_status(APP_NET_WS_OK);
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "WebSocket 断开");
        post_net_down();
        break;
    case WEBSOCKET_EVENT_DATA:
        if (!data) break;
        if (data->op_code == 0x1) {                 // 文本帧:JSON 事件
            if (data->payload_offset == 0) s_text_len = 0;
            if (s_text_len + data->data_len < sizeof(s_text_acc)) {
                memcpy(s_text_acc + s_text_len, data->data_ptr, data->data_len);
                s_text_len += data->data_len;
            } else {
                s_text_len = 0;                     // 超长:丢弃,坏帧不断连
                break;
            }
            if (data->payload_offset + data->data_len < data->payload_len) break;
            voice_evt_t evt;
            if (voice_proto_parse_event(s_text_acc, s_text_len, &evt)) {
                post_proto(&evt);
            }
            s_text_len = 0;
        } else if (data->op_code == 0x2) {          // 二进制帧:24k PCM TTS
            app_audio_io_feed_playback((const uint8_t *)data->data_ptr, data->data_len);
            app_event_t ev = { .kind = APP_EVT_AUDIO_DATA };
            (void)xQueueSend(s_queue, &ev, 0);      // 通知应用任务进入播放态
        }
        break;
    default:
        break;
    }
}

static void ws_stop(void) {
    if (!s_ws) return;
    esp_websocket_client_stop(s_ws);
    esp_websocket_client_destroy(s_ws);
    s_ws = NULL;
}

static esp_err_t ws_start(void) {
    if (s_ws) return ESP_OK;
    if (!s_have_ip) return ESP_ERR_INVALID_STATE;

    esp_websocket_client_config_t cfg = {
        .uri = APP_BACKEND_URI,
        .task_stack = 6144,
        .buffer_size = 2048,
        // 握手/写超时兕大:C3 软件跑 TLS 握手受 CPU/射频调度影响，10s 默认值
        // 在弱射频窗口内不够用（实测 select() 超时）。
        .network_timeout_ms = 30000,
        // 内网自签证书:不带 CA 即跳过服务端证书校验(交付说明已标注安全取舍)。
        .skip_cert_common_name_check = true,
    };
    s_ws = esp_websocket_client_init(&cfg);
    if (!s_ws) return ESP_ERR_NO_MEM;
    s_text_len = 0;
    esp_err_t err = esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY,
                                                 ws_event_handler, NULL);
    if (err == ESP_OK) err = esp_websocket_client_start(s_ws);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "WebSocket 启动失败: %s", esp_err_to_name(err));
        ws_stop();
        return err;
    }
    post_status(APP_NET_WS_CONNECTING);
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Wi-Fi
// ---------------------------------------------------------------------------

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
        post_status(APP_NET_WIFI_CONNECTING);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_have_ip = false;
        post_status(APP_NET_WIFI_CONNECTING);
        if (s_ws_wanted) {
            // 有限次立即重连,之后由应用层按键重试,避免坏凭证时无谓刷射频。
            if (s_reconnect_tries < 5) {
                s_reconnect_tries++;
                esp_wifi_connect();
            } else {
                post_status(APP_NET_WIFI_FAIL);
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_have_ip = true;
        s_reconnect_tries = 0;
        post_status(APP_NET_WIFI_OK);
        if (s_ws_wanted) {
            // 先探 /healthz 拿 JSON 链路反馈，再拉起 WS(见 probe_task)。
            if (xTaskCreate(probe_task, "bandu_probe", 6144, NULL, 4, NULL) != pdPASS) {
                (void)ws_start();
            }
        }
    }
}

static esp_err_t wifi_start(void) {
    if (s_wifi_started) return ESP_OK;

    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        // 不自动擦除:不为拉起网络而抹掉用户分区。
        ESP_LOGE(TAG, "NVS 初始化失败: %s", esp_err_to_name(err));
        return err;
    }
    if (!s_netif_up) {
        err = esp_netif_init();
        if (err != ESP_OK) return err;
        s_netif_up = true;
    }
    if (!s_event_loop_up) {
        err = esp_event_loop_create_default();
        if (err != ESP_OK) return err;
        s_event_loop_up = true;
    }
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (!s_sta_netif) return ESP_ERR_NO_MEM;

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_cfg);
    if (err != ESP_OK) return err;

    err = esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, &s_wifi_handler);
    if (err != ESP_OK) return err;
    err = esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL, &s_ip_handler);
    if (err != ESP_OK) return err;
    s_wifi_handlers = true;

    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK) return err;
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) return err;

    wifi_config_t wc = { 0 };
    strncpy((char *)wc.sta.ssid, APP_WIFI_SSID, sizeof(wc.sta.ssid) - 1);
    strncpy((char *)wc.sta.password, APP_WIFI_PASS, sizeof(wc.sta.password) - 1);
    wc.sta.threshold.authmode = WIFI_AUTH_OPEN;  // 允许开放/各种加密,凭证在配置里
    err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (err != ESP_OK) return err;

    err = esp_wifi_start();
    if (err != ESP_OK) return err;
    s_wifi_started = true;
    // 持续语音流需要稳定的收发：modem 省电会在休眠窗内突发丢包/重传，
    // 表现为 TLS 握手 select() 超时与流媒体写停滞（实测）。活跃会话期关闭省电。
    esp_wifi_set_ps(WIFI_PS_NONE);
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// 对外接口
// ---------------------------------------------------------------------------

esp_err_t app_net_init(QueueHandle_t app_queue) {
    s_queue = app_queue;
    if (!s_send_mutex) {
        s_send_mutex = xSemaphoreCreateMutex();
        if (!s_send_mutex) return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t app_net_connect(void) {
    s_ws_wanted = true;
    s_reconnect_tries = 0;
    esp_err_t err = wifi_start();
    if (err != ESP_OK) {
        post_status(APP_NET_WIFI_FAIL);
        return err;
    }
    post_status(APP_NET_WIFI_CONNECTING);
    if (s_have_ip) return ws_start();
    return ESP_OK;
}

void app_net_disconnect(void) {
    s_ws_wanted = false;
    ws_stop();
}

bool app_net_ws_connected(void) {
    return s_ws && esp_websocket_client_is_connected(s_ws);
}

esp_err_t app_net_send_text(const char *json, size_t len) {
    if (!s_ws || !esp_websocket_client_is_connected(s_ws)) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_send_mutex, portMAX_DELAY);
    int sent = esp_websocket_client_send_text(s_ws, json, len,
                                              pdMS_TO_TICKS(WS_SEND_TIMEOUT_MS));
    xSemaphoreGive(s_send_mutex);
    if (sent <= 0) ESP_LOGW(TAG, "控制消息发送失败: %d", sent);
    return sent > 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t app_net_send_audio(const uint8_t *frame, size_t len) {
    if (!s_ws || !esp_websocket_client_is_connected(s_ws)) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_send_mutex, portMAX_DELAY);
    int sent = esp_websocket_client_send_bin(s_ws, (const char *)frame, len,
                                             pdMS_TO_TICKS(WS_SEND_TIMEOUT_MS));
    xSemaphoreGive(s_send_mutex);
    if (sent <= 0) ESP_LOGW(TAG, "音频帧发送失败: %d (heap free=%u)", sent,
                            (unsigned)esp_get_free_heap_size());
    return sent > 0 ? ESP_OK : ESP_FAIL;
}

int app_net_wifi_rssi(void) {
    if (!s_wifi_started) return 0;
    wifi_ap_record_t ap = { 0 };
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return 0;
    return ap.rssi;
}
