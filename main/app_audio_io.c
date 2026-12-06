// main/app_audio_io.c —— 音频 I/O 执行层。语义见 app_audio_io.h。
//
// 并发契约(实测教训):
//   1. 阻塞 I/O(bsp_audio_read/write)绝不持锁运行 —— I2S RX 断流时 read 会
//      永久阻塞,持锁会把应用任务一并拖死(按键/日志全灭,已实测复现)。
//   2. 格式切换用"限时静默握手":置 s_quiesce_req 后限时等音频任务空闲确认,
//      超时则放弃本次切换并报错,应用层永远有界。
//   3. 采集期间持续给 TX 喂静音:全双工 std 共享时钟, TX DMA 空转可能拖停
//      共享时钟导致 RX read 断流。
#include "app_audio_io.h"
#include "app_events.h"
#include "bsp_audio.h"
#include "voice_proto.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

static const char *TAG = "app_audio_io";

#define FRAME_POOL          3
#define PLAY_BUF_BYTES      (40 * 1024)   // 约 0.83s @24kHz/16bit
#define PLAY_FEED_WAIT_MS   800           // 喂入限时背压总时长:让 TCP 自然限速,减少硬丢
#define SPK_CHUNK_BYTES     1024
#define PLAYBACK_POLL_MS    200
#define DRAIN_MISS_TICKS    6             // 连续空转 6 次 ≈ 1.2s 才判定排空:句间停顿不切模式
#define AUDIO_TASK_STACK    4096
#define QUIESCE_TIMEOUT_MS  1500

static QueueHandle_t s_app_queue;
static QueueHandle_t s_free_frames;      // 帧缓冲指针池
static SemaphoreHandle_t s_io_mutex;     // 只保护模式/格式状态与静默握手
static SemaphoreHandle_t s_quiesced;     // 音频任务已空闲确认(二值)
static StreamBufferHandle_t s_play_buf;
static TaskHandle_t s_task;
static uint8_t *s_frames[FRAME_POOL];
static uint8_t s_scratch[VOICE_FRAME_BYTES];
static uint8_t s_spk_chunk[SPK_CHUNK_BYTES];
static uint8_t s_silence[VOICE_FRAME_BYTES];   // 全 0:采集期喂 TX 防时钟停摆

static volatile aio_mode_t s_mode = AIO_MODE_OFF;
static volatile bool s_quiesce_req;
static uint32_t s_format_hz;             // 当前 codec 采样率(0=未配置)
static volatile int s_level;
static volatile uint32_t s_feed_seq;     // 播放喂入计数(WS 线程自增)
static volatile bool s_clear_req;
static volatile bool s_spk_active;
static uint32_t s_dropped_play;

static void post_event(app_evt_kind_t kind) {
    if (!s_app_queue) return;
    app_event_t ev = { .kind = kind };
    (void)xQueueSend(s_app_queue, &ev, 0);
}

static int compute_level(const uint8_t *pcm) {
    const int16_t *samples = (const int16_t *)pcm;
    int peak = 0;
    for (int i = 0; i < VOICE_FRAME_SAMPLES; i++) {
        int v = samples[i] >= 0 ? samples[i] : -samples[i];
        if (v > peak) peak = v;
    }
    return (int)((int64_t)peak * 100 / 32767);
}

static void audio_task(void *arg) {
    (void)arg;
    uint32_t last_seq = 0;
    int miss_ticks = 0;
    for (;;) {
        if (s_clear_req) {
            xStreamBufferReset(s_play_buf);
            s_clear_req = false;
            s_spk_active = false;
            miss_ticks = 0;
        }
        if (s_quiesce_req) {
            // 格式切换请求:确认已空闲,并在请求撤回前不做任何 PCM I/O。
            (void)xSemaphoreGive(s_quiesced);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        aio_mode_t mode = s_mode;
        if (mode == AIO_MODE_OFF) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        if (mode == AIO_MODE_MIC) {
            // 喂静音保持 TX DMA 有活干(共享时钟不因空转而停),再读一帧。
            (void)bsp_audio_write(s_silence, VOICE_FRAME_BYTES);
            uint8_t *buf = NULL;
            if (xQueueReceive(s_free_frames, &buf, 0) != pdTRUE) buf = s_scratch;
            if (bsp_audio_read(buf, VOICE_FRAME_BYTES) == ESP_OK) {
                s_level = compute_level(buf);
                if (buf != s_scratch) {
                    app_event_t ev = { .kind = APP_EVT_FRAME };
                    ev.frame.data = buf;
                    if (xQueueSend(s_app_queue, &ev, 0) != pdTRUE) {
                        (void)xQueueSend(s_free_frames, &buf, 0);
                    }
                }
            } else {
                ESP_LOGW(TAG, "采集读取失败");
            }
        } else {                              // AIO_MODE_SPK
            size_t n = xStreamBufferReceive(s_play_buf, s_spk_chunk,
                                            sizeof(s_spk_chunk),
                                            pdMS_TO_TICKS(PLAYBACK_POLL_MS));
            if (n > 0) {
                last_seq = s_feed_seq;
                s_spk_active = true;
                miss_ticks = 0;
                if (bsp_audio_write(s_spk_chunk, n) != ESP_OK) {
                    ESP_LOGW(TAG, "播放写入失败");
                }
            } else if (s_spk_active) {
                if (s_feed_seq != last_seq) {
                    last_seq = s_feed_seq;
                    miss_ticks = 0;
                } else if (++miss_ticks >= DRAIN_MISS_TICKS) {
                    s_spk_active = false;
                    miss_ticks = 0;
                    post_event(APP_EVT_PLAYBACK_DRAINED);
                }
            }
        }
    }
}

esp_err_t app_audio_io_init(QueueHandle_t app_queue) {
    if (s_task) return ESP_OK;
    s_app_queue = app_queue;

    s_io_mutex = xSemaphoreCreateMutex();
    s_quiesced = xSemaphoreCreateBinary();
    s_free_frames = xQueueCreate(FRAME_POOL, sizeof(uint8_t *));
    s_play_buf = xStreamBufferCreate(PLAY_BUF_BYTES, 1);
    if (!s_io_mutex || !s_quiesced || !s_free_frames || !s_play_buf) {
        return ESP_ERR_NO_MEM;
    }

    for (int i = 0; i < FRAME_POOL; i++) {
        s_frames[i] = malloc(VOICE_FRAME_BYTES);
        if (!s_frames[i]) return ESP_ERR_NO_MEM;
        (void)xQueueSend(s_free_frames, &s_frames[i], 0);
    }

    esp_err_t err = bsp_audio_init();
    if (err != ESP_OK) return err;
    bsp_audio_set_volume(80);
    s_format_hz = 0;                          // 下次 set_mode 时配置

    if (xTaskCreate(audio_task, "app_audio", AUDIO_TASK_STACK, NULL, 6, &s_task)
        != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "音频 I/O 就绪");
    return ESP_OK;
}

esp_err_t app_audio_io_set_mode(aio_mode_t mode) {
    if (!s_task) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_io_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        ESP_LOGW(TAG, "模式切换互斥超时");
        return ESP_ERR_TIMEOUT;
    }
    if (s_mode == mode) {
        xSemaphoreGive(s_io_mutex);
        return ESP_OK;
    }

    // 静默握手:限时等音频任务确认空闲(I/O 不持锁,音频任务卡死只影响本次切换)。
    s_quiesce_req = true;
    (void)xSemaphoreTake(s_quiesced, 0);      // 清掉历史残留
    if (xSemaphoreTake(s_quiesced, pdMS_TO_TICKS(QUIESCE_TIMEOUT_MS)) != pdTRUE) {
        s_quiesce_req = false;
        xSemaphoreGive(s_io_mutex);
        ESP_LOGE(TAG, "音频任务无响应,放弃模式切换 -> %d", (int)mode);
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t err = ESP_OK;
    uint32_t want = (mode == AIO_MODE_MIC) ? VOICE_PCM_IN_HZ
                  : (mode == AIO_MODE_SPK) ? VOICE_PCM_OUT_HZ
                  : 0;
    if (want != 0 && want != s_format_hz) {
        err = bsp_audio_set_format(want, 16, 1);
        if (err == ESP_OK) {
            s_format_hz = want;
        } else {
            ESP_LOGE(TAG, "音频格式切换失败(%u Hz): %s", (unsigned)want,
                     esp_err_to_name(err));
        }
    }
    if (err == ESP_OK) s_mode = mode;
    s_quiesce_req = false;
    xSemaphoreGive(s_io_mutex);
    return err;
}

void app_audio_io_feed_playback(const uint8_t *pcm, size_t len) {
    if (!s_play_buf) return;
    size_t sent = xStreamBufferSend(s_play_buf, pcm, len, 0);
    if (sent < len && sent == 0) {
        // 缓冲满:TTS 是突发流(合成快于实时),硬丢会句中破音。限时阻塞让
        // TCP 接收背压传导到服务端发送侧,只在超时后才丢剩余。
        int waited = 0;
        while (sent == 0 && waited < PLAY_FEED_WAIT_MS) {
            vTaskDelay(pdMS_TO_TICKS(100));
            waited += 100;
            sent = xStreamBufferSend(s_play_buf, pcm, len, 0);
        }
    }
    s_feed_seq++;
    if (sent < len) s_dropped_play += (uint32_t)(len - sent);
}

void app_audio_io_clear_playback(void) {
    s_clear_req = true;
}

void app_audio_io_return_frame(uint8_t *frame) {
    if (!frame || !s_free_frames) return;
    for (int i = 0; i < FRAME_POOL; i++) {
        if (s_frames[i] == frame) {
            (void)xQueueSend(s_free_frames, &frame, 0);
            return;
        }
    }
}

int app_audio_io_level(void) {
    return s_level;
}

uint32_t app_audio_io_dropped_playback_bytes(void) {
    return s_dropped_play;
}
