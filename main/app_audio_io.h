// main/app_audio_io.h —— 音频 I/O 执行层:16k 麦克风采集帧 / 24k TTS 播放。
//
// 职责边界:voice_turn(纯逻辑)决定"该采还是该播",本模块只执行。ES8311 全双工
// 共用一套 BCLK/WS,采样率只能有一个 —— 所以采集(16k)与播放(24k)分时复用,
// 由 set_mode 串行切换(bsp_audio.h 要求:切换前停掉所有 PCM 读写,本模块内部
// 用一把 I/O 互斥保证)。
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

typedef enum {
    AIO_MODE_OFF = 0,   // 不做音频 I/O(思考中/静音等)
    AIO_MODE_MIC,       // 16k 采集,按帧(3200B)上报
    AIO_MODE_SPK,       // 24k 播放下行 TTS
} aio_mode_t;

// 初始化 BSP 音频并启动音频任务。app_queue 为应用事件队列(见 app_events.h)。
esp_err_t app_audio_io_init(QueueHandle_t app_queue);

// 切换音频模式(会等在途的读写完成后重配采样率)。可重复调用。
esp_err_t app_audio_io_set_mode(aio_mode_t mode);

// 喂入下行 TTS PCM(可在 WS 回调线程调用,非阻塞;缓冲满时丢弃并计数)。
void app_audio_io_feed_playback(const uint8_t *pcm, size_t len);

// 清空播放缓冲(跳过回答/断开时立即静音)。
void app_audio_io_clear_playback(void);

// 归还一帧采集缓冲(APP_EVT_FRAME 的 frame 指针,处理完必须归还)。
void app_audio_io_return_frame(uint8_t *frame);

// 最近一帧麦克风电平 0..100(峰值,UI 动画用)。
int app_audio_io_level(void);

// 诊断计数:被丢弃的播放字节数(缓冲满)。
uint32_t app_audio_io_dropped_playback_bytes(void);
