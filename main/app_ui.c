// main/app_ui.c —— 伴读应用 UI 实现。设计与线程模型见 app_ui.h。
//
// 视觉方案(全新,不沿用 demo 测试菜单与 ui_pixel 像素纸面外壳):
//   深海蓝底 + 状态色圆环 + 声波柱动画;相位用配色与文案双重编码;
//   顶部轮次/电量,底部三键提示,中央圆环为视觉焦点。
// 字体:assets/fonts/app_font_24.c(标题/相位)与 app_font_16.c(其余),
// 由 lv_font_conv 从 OFL 字体生成,覆盖本文案全集(见 assets/fonts/README.md)。
#include "app_ui.h"
#include "app_audio_io.h"
#include "bsp_battery.h"
#include "bsp_display.h"

#include "esp_log.h"
#include "lvgl.h"

LV_FONT_DECLARE(app_font_16);
LV_FONT_DECLARE(app_font_24);

// ---- 调色板 ----
#define C_BG        0x0F1B2D   // 深海蓝底
#define C_PANEL     0x16263D   // 圆环填充
#define C_TEXT      0xE6EDF5   // 主文字
#define C_DIM       0x8FA3B8   // 次级文字
#define C_TEAL      0x2DD4BF   // 倾听
#define C_AMBER     0xFBBF24   // 思考
#define C_CORAL     0xF87171   // 回答
#define C_BLUE      0x60A5FA   // 连接中
#define C_GRAY      0x64748B   // 静音/待机

// ---- 全部界面文案(字体覆盖审计的唯一来源) ----
#define T_BRAND        "伴读"
#define T_BRAND_EN     "BANDU"
#define T_NET_WIFI_ING "正在连接 Wi-Fi"
#define T_NET_WIFI_OK  "Wi-Fi 已连接"
#define T_NET_WIFI_ERR "Wi-Fi 连接失败"
#define T_NET_PROBE    "正在探测后端"
#define T_NET_BACKEND_OK "后端可达"
#define T_NET_BACKEND_NA "后端不可达"
#define T_NET_WS_ING   "正在连接伴读后端"
#define T_NET_WS_OK    "后端已连接"
#define T_STANDBY      "未连接"
#define T_DISCONNECTED "已断开"
#define T_HINT_CONNECT "按 OK 连接"
#define T_HINT_RECONN  "按 OK 重新连接"
#define T_LISTENING    "倾听中"
#define T_THINKING     "思考中"
#define T_SPEAKING     "回答中"
#define T_MUTED        "已静音"
#define T_CONNECTING   "连接中"
#define T_TURN_FMT     "第 %d 轮"
#define T_TOAST_UNHEARD  "没听清，请再说一次"
#define T_TOAST_SKIPPED  "已跳过回答"
#define T_TOAST_ERROR    "出错了，请重试"
#define T_TOAST_MUTED    "麦克风已静音"
#define T_TOAST_UNMUTED  "麦克风已开启"
#define T_HINT_OK        "OK 说完了"
#define T_HINT_OK_SKIP    "OK 跳过"
#define T_HINT_UP        "UP 跳过"
#define T_HINT_DOWN      "DOWN 断开"

#define BAR_COUNT   7
#define BAR_W       10
#define BAR_MAX_H   56
#define TICK_MS     50
#define TOAST_TICKS (2500 / TICK_MS)
#define BATT_TICKS  (2000 / TICK_MS)

static lv_obj_t *s_scr;
static lv_obj_t *s_ring;
static lv_obj_t *s_bars[BAR_COUNT];
static lv_obj_t *s_title, *s_sub, *s_status;      // 待机屏
static lv_obj_t *s_turn_lbl, *s_batt_lbl;          // 对话屏顶部
static lv_obj_t *s_state_lbl, *s_toast_lbl;        // 对话屏中部/提示
static lv_obj_t *s_hint_ok, *s_hint_up, *s_hint_down;
static lv_timer_t *s_timer;

static bool s_talk;
static vt_ui_state_t s_phase = VT_UI_STANDBY;
static int s_turn = -1;
static app_net_status_t s_net_status = APP_NET_WIFI_CONNECTING;
static ui_toast_t s_toast_kind = UI_TOAST_NONE;
static int s_toast_ticks;
static int s_batt_ticks = BATT_TICKS;
static int s_anim_tick;
static int s_bar_cur[BAR_COUNT];

// 平滑波形用整数正弦表(振幅 ±17)。
static const int WAVE[16] = {
    0, 6, 11, 15, 17, 15, 11, 6, 0, -6, -11, -15, -17, -15, -11, -6,
};

static uint32_t phase_color(vt_ui_state_t state) {
    switch (state) {
    case VT_UI_LISTENING:  return C_TEAL;
    case VT_UI_THINKING:   return C_AMBER;
    case VT_UI_SPEAKING:   return C_CORAL;
    case VT_UI_CONNECTING: return C_BLUE;
    case VT_UI_MUTED:      return C_GRAY;
    default:               return C_GRAY;
    }
}

static const char *phase_text(vt_ui_state_t state) {
    switch (state) {
    case VT_UI_LISTENING:  return T_LISTENING;
    case VT_UI_THINKING:   return T_THINKING;
    case VT_UI_SPEAKING:   return T_SPEAKING;
    case VT_UI_CONNECTING: return T_CONNECTING;
    case VT_UI_MUTED:      return T_MUTED;
    default:               return T_STANDBY;
    }
}

static const char *net_text(app_net_status_t status) {
    switch (status) {
    case APP_NET_WIFI_CONNECTING: return T_NET_WIFI_ING;
    case APP_NET_WIFI_OK:         return T_NET_WIFI_OK;
    case APP_NET_WIFI_FAIL:       return T_NET_WIFI_ERR;
    case APP_NET_PROBING:         return T_NET_PROBE;
    case APP_NET_BACKEND_OK:      return T_NET_BACKEND_OK;
    case APP_NET_BACKEND_NA:      return T_NET_BACKEND_NA;
    case APP_NET_WS_CONNECTING:   return T_NET_WS_ING;
    case APP_NET_WS_OK:           return T_NET_WS_OK;
    default:                      return T_STANDBY;
    }
}

static const char *toast_text(ui_toast_t toast) {
    switch (toast) {
    case UI_TOAST_UNHEARD:      return T_TOAST_UNHEARD;
    case UI_TOAST_SKIPPED:      return T_TOAST_SKIPPED;
    case UI_TOAST_ERROR:        return T_TOAST_ERROR;
    case UI_TOAST_MUTED:        return T_TOAST_MUTED;
    case UI_TOAST_UNMUTED:      return T_TOAST_UNMUTED;
    default:                    return "";
    }
}

// ---- 通用小部件 ----

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font,
                            uint32_t color, lv_align_t align, int x, int y) {
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_align(label, align, x, y);
    return label;
}

static void build_ring_and_bars(lv_obj_t *parent, int cy) {
    s_ring = lv_obj_create(parent);
    lv_obj_set_size(s_ring, 168, 168);
    lv_obj_set_style_radius(s_ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_ring, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(s_ring, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ring, 3, 0);
    lv_obj_set_style_border_color(s_ring, lv_color_hex(phase_color(s_phase)), 0);
    lv_obj_set_style_shadow_width(s_ring, 24, 0);
    lv_obj_set_style_shadow_opa(s_ring, LV_OPA_40, 0);
    lv_obj_set_style_shadow_color(s_ring, lv_color_hex(phase_color(s_phase)), 0);
    lv_obj_align(s_ring, LV_ALIGN_TOP_MID, 0, cy);

    for (int i = 0; i < BAR_COUNT; i++) {
        s_bars[i] = lv_obj_create(parent);
        lv_obj_set_size(s_bars[i], BAR_W, 12);
        lv_obj_set_style_radius(s_bars[i], BAR_W / 2, 0);
        lv_obj_set_style_bg_color(s_bars[i], lv_color_hex(phase_color(s_phase)), 0);
        lv_obj_set_style_bg_opa(s_bars[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_bars[i], 0, 0);
        lv_obj_align(s_bars[i], LV_ALIGN_TOP_MID,
                     (i - BAR_COUNT / 2) * 18, cy + 84 + 30);
    }
}

// ---- 屏幕构建 ----

static void build_standby(void) {
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr, false);

    s_title = make_label(s_scr, &app_font_24, C_TEXT, LV_ALIGN_TOP_MID, 0, 34);
    lv_label_set_text(s_title, T_BRAND);
    s_sub = make_label(s_scr, &app_font_16, C_DIM, LV_ALIGN_TOP_MID, 0, 68);
    lv_label_set_text(s_sub, T_BRAND_EN);

    build_ring_and_bars(s_scr, 96);

    s_status = make_label(s_scr, &app_font_16, C_TEXT, LV_ALIGN_TOP_MID, 0, 274);
    lv_label_set_text(s_status, net_text(s_net_status));
    lv_obj_t *hint = make_label(s_scr, &app_font_16, C_DIM, LV_ALIGN_TOP_MID, 0, 300);
    lv_label_set_text(hint, T_HINT_CONNECT);

    s_turn_lbl = s_batt_lbl = s_state_lbl = s_toast_lbl = NULL;
    s_hint_ok = s_hint_up = s_hint_down = NULL;
    lv_screen_load(s_scr);
}

static void build_talk(void) {
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr, false);

    s_turn_lbl = make_label(s_scr, &app_font_16, C_DIM, LV_ALIGN_TOP_LEFT, 16, 16);
    if (s_turn >= 0) {
        lv_label_set_text_fmt(s_turn_lbl, T_TURN_FMT, s_turn);
    } else {
        lv_label_set_text(s_turn_lbl, T_BRAND);
    }
    s_batt_lbl = make_label(s_scr, &app_font_16, C_DIM, LV_ALIGN_TOP_RIGHT, -16, 16);
    lv_label_set_text(s_batt_lbl, "");

    build_ring_and_bars(s_scr, 62);

    s_state_lbl = make_label(s_scr, &app_font_24, C_TEXT, LV_ALIGN_TOP_MID, 0, 236);
    lv_label_set_text(s_state_lbl, phase_text(s_phase));
    lv_obj_set_style_text_color(s_state_lbl, lv_color_hex(phase_color(s_phase)), 0);
    s_toast_lbl = make_label(s_scr, &app_font_16, C_DIM, LV_ALIGN_TOP_MID, 0, 268);
    lv_label_set_text(s_toast_lbl, s_toast_ticks > 0 ? toast_text(s_toast_kind) : "");

    s_hint_ok = make_label(s_scr, &app_font_16, C_DIM, LV_ALIGN_TOP_LEFT, 12, 296);
    lv_label_set_text(s_hint_ok, T_HINT_OK);
    s_hint_up = make_label(s_scr, &app_font_16, C_DIM, LV_ALIGN_TOP_MID, 0, 296);
    lv_label_set_text(s_hint_up, T_HINT_UP);
    s_hint_down = make_label(s_scr, &app_font_16, C_DIM, LV_ALIGN_TOP_RIGHT, -12, 296);
    lv_label_set_text(s_hint_down, T_HINT_DOWN);

    s_title = s_sub = s_status = NULL;
    lv_screen_load(s_scr);
}

// ---- 动画/周期刷新(LVGL 任务内) ----

static void bars_update(void) {
    s_anim_tick++;
    int level = app_audio_io_level();
    for (int i = 0; i < BAR_COUNT; i++) {
        int target;
        switch (s_phase) {
        case VT_UI_LISTENING: {
            static const int weight[BAR_COUNT] = { 100, 72, 112, 64, 104, 78, 92 };
            target = 6 + level * weight[i] / 100;
            break;
        }
        case VT_UI_SPEAKING: {
            int w = WAVE[(s_anim_tick + i * 3) & 15];
            target = 26 + w + WAVE[(s_anim_tick / 2 + i) & 15] / 2;
            break;
        }
        case VT_UI_THINKING:
            target = 10 + WAVE[(s_anim_tick / 3 + i * 2) & 15] / 2;
            break;
        case VT_UI_CONNECTING:
            target = 8 + (WAVE[(s_anim_tick / 2 + i * 2) & 15] + 17) / 3;
            break;
        case VT_UI_MUTED:
            target = 4;
            break;
        default:
            target = 14 + WAVE[(s_anim_tick / 4 + i * 2) & 15] / 3;
            break;
        }
        if (target < 4) target = 4;
        if (target > BAR_MAX_H) target = BAR_MAX_H;
        s_bar_cur[i] += (target - s_bar_cur[i]) / 3;   // 平滑趋近
        int h = s_bar_cur[i] < 4 ? 4 : s_bar_cur[i];
        lv_obj_set_height(s_bars[i], h);
        lv_obj_align(s_bars[i], LV_ALIGN_TOP_MID,
                     (i - BAR_COUNT / 2) * 18,
                     s_talk ? 62 + 84 + 30 - h : 96 + 84 + 30 - h);
    }
}

static void timer_cb(lv_timer_t *timer) {
    (void)timer;
    if (!s_scr) return;

    if (s_toast_ticks > 0) {
        s_toast_ticks--;
        if (s_toast_ticks == 0 && s_toast_lbl) {
            s_toast_kind = UI_TOAST_NONE;
            lv_label_set_text(s_toast_lbl, "");
        }
    }
    if (--s_batt_ticks <= 0) {
        s_batt_ticks = BATT_TICKS;
        if (s_batt_lbl) {
            int soc = bsp_battery_soc();
            if (soc >= 0) {
                lv_label_set_text_fmt(s_batt_lbl, "%d%%", soc);
            } else {
                lv_label_set_text(s_batt_lbl, "");
            }
        }
    }
    bars_update();
}

// ---- 对外接口(应用任务调用,内部持 LVGL 锁) ----

void app_ui_init(void) {
    if (!bsp_lvgl_lock(1000)) return;
    build_standby();
    if (!s_timer) s_timer = lv_timer_create(timer_cb, TICK_MS, NULL);
    bsp_lvgl_unlock();
}

void app_ui_show_talk(bool talk) {
    if (!bsp_lvgl_lock(1000)) return;
    if (s_talk != talk || !s_scr) {
        s_talk = talk;
        if (s_scr) {
            lv_obj_delete(s_scr);
            s_scr = NULL;
        }
        if (talk) {
            build_talk();
        } else {
            build_standby();
        }
    }
    bsp_lvgl_unlock();
}

void app_ui_set_net_status(app_net_status_t status) {
    if (!bsp_lvgl_lock(500)) return;
    s_net_status = status;
    if (s_status) lv_label_set_text(s_status, net_text(status));
    ESP_LOGI("app_ui", "状态卡 -> %s", net_text(status));
    bsp_lvgl_unlock();
}

void app_ui_show_disconnected(void) {
    if (!bsp_lvgl_lock(500)) return;
    if (s_status) lv_label_set_text(s_status, T_DISCONNECTED);
    bsp_lvgl_unlock();
}

void app_ui_set_phase(vt_ui_state_t state) {
    if (!bsp_lvgl_lock(500)) return;
    s_phase = state;
    if (s_state_lbl) {
        lv_label_set_text(s_state_lbl, phase_text(state));
        lv_obj_set_style_text_color(s_state_lbl, lv_color_hex(phase_color(state)), 0);
    }
    if (s_ring) {
        lv_obj_set_style_border_color(s_ring, lv_color_hex(phase_color(state)), 0);
        lv_obj_set_style_shadow_color(s_ring, lv_color_hex(phase_color(state)), 0);
    }
    for (int i = 0; i < BAR_COUNT; i++) {
        if (s_bars[i]) {
            lv_obj_set_style_bg_color(s_bars[i], lv_color_hex(phase_color(state)), 0);
        }
    }
    if (s_hint_ok) {
        // OK 是状态推进键:倾听中=说完了,思考/回答中=跳过。
        bool advancing = (state == VT_UI_THINKING || state == VT_UI_SPEAKING ||
                          state == VT_UI_CONNECTING);
        lv_label_set_text(s_hint_ok, advancing ? T_HINT_OK_SKIP : T_HINT_OK);
    }
    bsp_lvgl_unlock();
}

void app_ui_set_turn(int turn) {
    if (!bsp_lvgl_lock(500)) return;
    s_turn = turn;
    if (s_turn_lbl) {
        if (turn >= 0) {
            lv_label_set_text_fmt(s_turn_lbl, T_TURN_FMT, turn);
        } else {
            lv_label_set_text(s_turn_lbl, T_BRAND);
        }
    }
    bsp_lvgl_unlock();
}

void app_ui_toast(ui_toast_t toast) {
    if (!bsp_lvgl_lock(500)) return;
    if (toast == UI_TOAST_NONE) {
        s_toast_kind = UI_TOAST_NONE;
        s_toast_ticks = 0;
        if (s_toast_lbl) lv_label_set_text(s_toast_lbl, "");
    } else {
        s_toast_kind = toast;
        s_toast_ticks = TOAST_TICKS;
        if (s_toast_lbl) lv_label_set_text(s_toast_lbl, toast_text(toast));
    }
    bsp_lvgl_unlock();
}
