// main/app_ui.h —— 伴读应用 UI(全新界面:待机屏 + 对话屏,不复用 demo 测试菜单/ui_pixel 外壳)。
//
// 线程模型:所有 setter 可从应用任务调用(内部取 bsp_lvgl_lock);动画/电量等周期
// 刷新由 LVGL 定时器在 LVGL 任务内驱动。文案全部集中在 app_ui.c,便于字体覆盖审计。
#pragma once

#include <stdbool.h>

#include "app_events.h"
#include "voice_turn.h"

// UI 提示气泡(文案见 app_ui.c)。
typedef enum {
    UI_TOAST_NONE = 0,
    UI_TOAST_UNHEARD,        // 没听清
    UI_TOAST_SKIPPED,        // 已跳过回答
    UI_TOAST_ERROR,          // 出错了
    UI_TOAST_MUTED,          // 麦克风已静音
    UI_TOAST_UNMUTED,        // 麦克风已开启
} ui_toast_t;

// 初始化 UI 并载入待机屏。必须在 bsp_lvgl_init 成功之后调用。
void app_ui_init(void);

// 切换屏幕:待机(连接/断开状态)或对话(轮次交互)。
void app_ui_show_talk(bool talk);

// 网络层状态(Wi-Fi/后端连接进度与失败)。
void app_ui_set_net_status(app_net_status_t status);

// 待机屏显示"已断开"状态文案(用户主动断开后)。
void app_ui_show_disconnected(void);

// 轮次相位(状态环配色 + 相位文案)。
void app_ui_set_phase(vt_ui_state_t state);

// 轮次号(-1 = 不显示)。
void app_ui_set_turn(int turn);

// 短暂提示气泡。
void app_ui_toast(ui_toast_t toast);
