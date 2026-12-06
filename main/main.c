// main/main.c —— 伴读 bandu 设备端应用:Wi-Fi + wss 语音轮次对话。
//
// 应用构成(全部为本应用自研 UI,不复用基线 demo 测试菜单/ui_pixel 外壳):
//   voice_proto / voice_turn  纯逻辑协议与轮次状态机(host 单测覆盖)
//   app_net                   Wi-Fi STA + 伴读后端 WebSocket 收发
//   app_audio_io              16k 采集帧上报 / 24k TTS 播放(分时复用 codec)
//   app_ui                    待机屏 + 对话屏(状态环/声波柱/文案/电量)
//
// 按键语义(全局统一):
//   OK  短按   待机=发起连接;对话=「说完了」手动断句
//   OK  长按   对话=断开连接回待机
//   UP  短按   对话=「跳过回答」取消本轮;UP 双击=麦克风静音开关
//   DOWN 短按  对话=断开确认(再按 DOWN 确认,防误触)
#include "app_audio_io.h"
#include "app_events.h"
#include "app_net.h"
#include "app_ui.h"
#include "bsp_battery.h"
#include "bsp_button.h"
#include "bsp_display.h"
#include "bsp_i2c.h"
#include "bsp_pins.h"      // 错误日志里打印 BSP_LCD_* 引脚号
#include "key_guard.h"
#include "voice_proto.h"
#include "voice_turn.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "main";

#define APP_QUEUE_DEPTH 8
#define APP_TASK_STACK  6144

static QueueHandle_t s_app_queue;
static volatile bool s_input_ready;

// ---------------------------------------------------------------------------
// 按键分发(button 回调跑在共享 esp_timer 任务上,只入队就返回)
// ---------------------------------------------------------------------------

// Waking from deep sleep by key reboots the chip while that key is still held: the
// button component starts a few hundred milliseconds later, registers a press that
// is already down, and grades it a long press once it has been down for its
// threshold (500 ms here), so an unintended action fires almost immediately. Drop
// key actions until that press comes up; the deadline is only a safety net so a
// stuck key cannot leave the pad dead. The state machine lives in key_guard.h so it
// can be unit-tested without the rest of the app.
#define KEY_GUARD_MAX_US (10LL * 1000 * 1000)
static key_guard_t s_key_guard;

static void on_key(bsp_btn_t btn, bsp_btn_ev_t ev, void *user) {
    (void)user;
    // Consume the guard before the readiness check: a release can arrive after the
    // post-init voltage sample but before input dispatch is ready, and dropping it
    // here would leave the guard armed to swallow the next real press.
    const bool was_armed = s_key_guard.armed;
    if (key_guard_consume(&s_key_guard, ev == BSP_BTN_RELEASE, esp_timer_get_time())) {
        if (was_armed && !s_key_guard.armed) {
            ESP_LOGI(TAG, "唤醒键已松手,按键恢复响应");
        }
        return;
    }
    if (!s_input_ready || !s_app_queue) return;
    app_event_t event = { .kind = APP_EVT_KEY };
    event.key.btn = btn;
    event.key.ev = ev;
    (void)xQueueSend(s_app_queue, &event, 0);
}

// ---------------------------------------------------------------------------
// 应用状态机(单一应用任务消费事件队列,持有 voice_turn)
// ---------------------------------------------------------------------------

typedef struct {
    voice_turn_t turn;
    aio_mode_t mode;
    bool user_disconnect;  // 用户主动断开,忽略随后的 NET_DOWN
} app_ctx_t;

static void sync_mode(app_ctx_t *ctx) {
    aio_mode_t want = vt_audio_mode(&ctx->turn);
    if (want != ctx->mode) {
        if (app_audio_io_set_mode(want) == ESP_OK) {
            ctx->mode = want;
        }
    }
}

static void do_disconnect(app_ctx_t *ctx) {
    ctx->user_disconnect = true;
    app_net_disconnect();
    vt_on_disconnect(&ctx->turn);
    app_audio_io_clear_playback();
    ctx->mode = AIO_MODE_OFF;
    (void)app_audio_io_set_mode(AIO_MODE_OFF);
    app_ui_show_talk(false);
    app_ui_show_disconnected();
}

static void handle_proto(app_ctx_t *ctx, const voice_evt_t *evt) {
    switch (evt->type) {
    case VOICE_EVT_READY:
        ESP_LOGI(TAG, "后端会话就绪");
        ctx->user_disconnect = false;
        vt_on_ready(&ctx->turn);
        app_ui_show_talk(true);
        break;
    case VOICE_EVT_STATE:
        ESP_LOGI(TAG, "相位=%d 轮次=%d", (int)evt->state, evt->turn);
        vt_on_state(&ctx->turn, evt->state, evt->turn);
        break;
    case VOICE_EVT_SPEECH_START:
        vt_on_speech_start(&ctx->turn);
        break;
    case VOICE_EVT_USER_TEXT:
    case VOICE_EVT_ASSISTANT_DELTA:
        break;                            // 对话文本不在设备端显示(需求约定)
    case VOICE_EVT_UNHEARD:
        vt_on_unheard(&ctx->turn);
        app_ui_toast(UI_TOAST_UNHEARD);
        break;
    case VOICE_EVT_TURN_END:
        ESP_LOGI(TAG, "轮次结束 turn=%d cancelled=%d", evt->turn, (int)evt->cancelled);
        vt_on_turn_end(&ctx->turn, evt->cancelled);
        if (evt->cancelled) app_ui_toast(UI_TOAST_SKIPPED);
        break;
    case VOICE_EVT_ERROR:
        ESP_LOGW(TAG, "后端错误 fatal=%d: %.48s", (int)evt->fatal, evt->text);
        vt_on_error(&ctx->turn, evt->fatal);
        app_ui_toast(UI_TOAST_ERROR);
        if (evt->fatal) {
            do_disconnect(ctx);
        }
        break;
    default:
        break;
    }
}

static void handle_key(app_ctx_t *ctx, bsp_btn_t btn, bsp_btn_ev_t ev) {
    char key = 0;
    if (btn == BSP_BTN_OK) {
        key = (ev == BSP_BTN_LONG) ? 'O' : (ev == BSP_BTN_CLICK) ? 'o' : 0;
    } else if (btn == BSP_BTN_UP) {
        key = (ev == BSP_BTN_CLICK) ? 'u' : (ev == BSP_BTN_DOUBLE) ? 'U' : 0;
    } else if (btn == BSP_BTN_DOWN) {
        key = (ev == BSP_BTN_CLICK) ? 'd' : 0;
    }
    if (!key) return;

    if (key == 'd' && ctx->turn.connected) {
        // 行为约定:DOWN 单按直接断开,不做二次确认。
        do_disconnect(ctx);
        return;
    }

    char msg[32];
    switch (vt_on_key(&ctx->turn, key)) {
    case VT_ACT_CONNECT:
        ctx->user_disconnect = false;
        vt_on_connecting(&ctx->turn);
        app_ui_set_net_status(APP_NET_WIFI_CONNECTING);
        (void)app_net_connect();
        break;
    case VT_ACT_SPEECH_END:
        (void)app_net_send_text(msg, voice_proto_build_speech_end(msg, sizeof(msg)));
        break;
    case VT_ACT_CANCEL:
        (void)app_net_send_text(msg, voice_proto_build_cancel(msg, sizeof(msg)));
        app_audio_io_clear_playback();
        vt_on_playback_cleared(&ctx->turn);
        break;
    case VT_ACT_MUTE_TOGGLE:
        app_ui_toast(ctx->turn.muted ? UI_TOAST_MUTED : UI_TOAST_UNMUTED);
        break;
    case VT_ACT_DISCONNECT:
        do_disconnect(ctx);
        break;
    default:
        break;
    }
}

static void app_task(void *arg) {
    (void)arg;
    app_ctx_t ctx = { 0 };
    vt_init(&ctx.turn);
    ctx.mode = AIO_MODE_OFF;

    vt_on_connecting(&ctx.turn);
    app_ui_set_phase(vt_ui_state(&ctx.turn));
    (void)app_net_connect();               // 开机自动连接

    app_event_t ev;
    int stat_ticks = 0;
    for (;;) {
        if (xQueueReceive(s_app_queue, &ev, pdMS_TO_TICKS(100)) != pdTRUE) {
            if (++stat_ticks >= 100) {          // 约 10s 一次诊断水位
                stat_ticks = 0;
                ESP_LOGI(TAG, "stat: heap=%u largest=%u sent=%u dropped=%u turns=%u unheard=%u play_drop=%u",
                         (unsigned)esp_get_free_heap_size(),
                         (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                         (unsigned)ctx.turn.frames_sent,
                         (unsigned)ctx.turn.frames_dropped,
                         (unsigned)ctx.turn.turns_completed,
                         (unsigned)ctx.turn.unheard_count,
                         (unsigned)app_audio_io_dropped_playback_bytes());
            }
            continue;
        }
        stat_ticks = 0;
        switch (ev.kind) {
        case APP_EVT_KEY:
            handle_key(&ctx, ev.key.btn, ev.key.ev);
            break;
        case APP_EVT_PROTO:
            handle_proto(&ctx, &ev.proto);
            break;
        case APP_EVT_NET_STATUS:
            app_ui_set_net_status(ev.net.status);
            break;
        case APP_EVT_NET_DOWN:
            if (ctx.user_disconnect) break;
            vt_on_disconnect(&ctx.turn);   // esp_websocket_client 自动重连中
            vt_on_connecting(&ctx.turn);
            ctx.mode = AIO_MODE_OFF;
            (void)app_audio_io_set_mode(AIO_MODE_OFF);
            break;
        case APP_EVT_FRAME: {
            bool allowed = vt_mic_frame_allowed(&ctx.turn);
            bool sent = false;
            if (allowed) {
                sent = app_net_send_audio(ev.frame.data, VOICE_FRAME_BYTES) == ESP_OK;
            }
            vt_on_mic_frame(&ctx.turn, sent);
            app_audio_io_return_frame(ev.frame.data);
            break;
        }
        case APP_EVT_AUDIO_DATA:
            vt_on_audio_chunk(&ctx.turn);    // 下行 TTS 到达 → 播放态(闸门采集)
            break;
        case APP_EVT_PLAYBACK_DRAINED:
            vt_on_playback_drained(&ctx.turn);
            break;
        default:
            break;
        }
        sync_mode(&ctx);
        app_ui_set_phase(vt_ui_state(&ctx.turn));
        app_ui_set_turn(ctx.turn.turn);
    }
}

// ---------------------------------------------------------------------------
// 启动
// ---------------------------------------------------------------------------

void app_main(void) {
    ESP_LOGI(TAG, "伴读 bandu 设备端启动");
    const uint32_t wake_causes = esp_sleep_get_wakeup_causes();
    if (wake_causes & ~(1u << ESP_SLEEP_WAKEUP_UNDEFINED)) {
        ESP_LOGI(TAG, "休眠唤醒原因位图: 0x%02x", (unsigned)wake_causes);
    }
    // 按键唤醒时,那颗键在整个启动期间还按着。先挡住它的动作(见 on_key)。
    if (wake_causes & (1u << ESP_SLEEP_WAKEUP_GPIO)) {
        key_guard_arm(&s_key_guard, esp_timer_get_time(), KEY_GUARD_MAX_US);
        ESP_LOGI(TAG, "按键唤醒:先屏蔽按键动作,直到那颗键松手");
    }

    bsp_i2c_init();

    if (bsp_display_init() != ESP_OK || !bsp_lvgl_init()) {
        ESP_LOGE(TAG, "显示/LVGL 初始化失败,伴读无法继续。"
                      "检查 SPI 接线(MOSI=%d SCLK=%d CS=%d DC=%d BL=%d)",
                 BSP_LCD_MOSI, BSP_LCD_SCLK, BSP_LCD_CS, BSP_LCD_DC, BSP_LCD_BL);
        return;
    }
    bsp_display_backlight(100);
    if (bsp_battery_init() != ESP_OK) {
        ESP_LOGW(TAG, "电量计不可用,UI 电量显示将隐藏");
    }

    s_app_queue = xQueueCreate(APP_QUEUE_DEPTH, sizeof(app_event_t));
    if (!s_app_queue) {
        ESP_LOGE(TAG, "事件队列创建失败");
        return;
    }

    app_ui_init();
    if (app_audio_io_init(s_app_queue) != ESP_OK) {
        ESP_LOGE(TAG, "音频初始化失败,语音对话不可用");
        app_ui_toast(UI_TOAST_ERROR);
    }
    (void)app_net_init(s_app_queue);

    esp_err_t button_err = bsp_button_init(on_key, NULL);
    if (button_err != ESP_OK) {
        ESP_LOGE(TAG, "按键初始化失败: %s", esp_err_to_name(button_err));
    } else if (s_key_guard.armed) {
        // 若唤醒键在按键驱动启动前就已松手,组件不会产生 release 事件,守卫会一直
        // 拦到兜底。初始化完成后按真实电压同步一次:已松手立即撤防。
        const bool released = bsp_button_read_mv() >= BSP_BTN_MV_RELEASED_MIN;
        key_guard_sync_released(&s_key_guard, released);
        if (!s_key_guard.armed) {
            ESP_LOGI(TAG, "唤醒键在按键驱动启动前已松手,提前撤防");
        }
    }
    s_input_ready = true;

    if (xTaskCreate(app_task, "bandu_app", APP_TASK_STACK, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "应用任务创建失败");
        return;
    }
    ESP_LOGI(TAG, "就绪:Display=1 Button=%d Audio=1",
             button_err == ESP_OK ? 1 : 0);
}
