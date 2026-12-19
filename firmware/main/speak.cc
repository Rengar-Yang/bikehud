#include "speak.h"

#include "board.h"
#include "settings.h"

#include <string.h>

#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "opus.h"

static const char *TAG = "speak";

/* 和手机 Speech.kt 同一帧：24 kHz、单声道、60 ms、一包一个 Opus。 */
#define SPK_RATE 24000
#define SPK_MAX_SAMPLES (SPK_RATE * 60 / 1000)
#define SPK_FRAME_BYTES 200
#define SPK_QUEUE 120
#define SPK_START 0x01
#define SPK_END 0x02
#define SPK_ABORT 0x04

struct speak_frame_t {
    uint8_t flags;
    uint8_t len;
    uint8_t data[SPK_FRAME_BYTES];
};

static i2s_chan_handle_t tx;
static bool i2s_on;
static bool hw_failed;
static SemaphoreHandle_t mu;
static SemaphoreHandle_t wake;
static speak_frame_t *frames;
static int next_seq;
static int wr;
static int rd;
static bool reset_dec;
static bool ended;
static int64_t first_packet_us;
static uint8_t play_utt;
static int32_t *pcm32;
static int16_t *pcm16;
static OpusDecoder *dec;

static bool spk_hw_init(void)
{
    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 6,
        .dma_frame_num = 240,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .allow_pd = false,
        .intr_priority = 0,
    };
    esp_err_t err = i2s_new_channel(&chan_cfg, &tx, nullptr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s channel %s", esp_err_to_name(err));
        tx = nullptr;
        return false;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = {
            .sample_rate_hz = SPK_RATE,
            .clk_src = I2S_CLK_SRC_DEFAULT,
#if SOC_I2S_HW_VERSION_2
            .ext_clk_freq_hz = 0,
#endif
            .mclk_multiple = I2S_MCLK_MULTIPLE_256,
        },
        .slot_cfg = {
            .data_bit_width = I2S_DATA_BIT_WIDTH_32BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
            .slot_mode = I2S_SLOT_MODE_MONO,
            .slot_mask = I2S_STD_SLOT_LEFT,
            .ws_width = I2S_DATA_BIT_WIDTH_32BIT,
            .ws_pol = false,
            .bit_shift = true,
#if SOC_I2S_HW_VERSION_2
            .left_align = true,
            .big_endian = false,
            .bit_order_lsb = false,
#endif
        },
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = PIN_SPK_BCLK,
            .ws = PIN_SPK_LRCK,
            .dout = PIN_SPK_DOUT,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    err = i2s_channel_init_std_mode(tx, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s init %s", esp_err_to_name(err));
        i2s_del_channel(tx);
        tx = nullptr;
        return false;
    }
    ESP_LOGI(TAG, "speaker ready");
    return true;
}

static void spk_enable(bool on)
{
    if (on == i2s_on || tx == nullptr) {
        return;
    }
    if (on) {
        if (i2s_channel_enable(tx) == ESP_OK) {
            i2s_on = true;
        }
    } else {
        i2s_channel_disable(tx);
        i2s_on = false;
    }
}

static bool ensure_hw(void)
{
    if (tx != nullptr && pcm32 != nullptr && pcm16 != nullptr) {
        return true;
    }
    if (hw_failed) {
        return false;
    }
    if (pcm32 == nullptr) {
        pcm32 = (int32_t *)heap_caps_malloc(SPK_MAX_SAMPLES * sizeof(int32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (pcm16 == nullptr) {
        pcm16 = (int16_t *)heap_caps_malloc(SPK_MAX_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (pcm32 == nullptr || pcm16 == nullptr || !spk_hw_init()) {
        hw_failed = true;
        ESP_LOGE(TAG, "speaker disabled");
        return false;
    }
    return true;
}

/* 线性音量，满档约 +6 dB，峰值软限幅。结果放进 32 位槽的高 16 位。 */
static void spk_write(const int16_t *pcm, int n)
{
    int vol = settings_get(SET_VOICE);
    if (vol <= 0 || n <= 0 || !ensure_hw()) {
        return;
    }
    if (n > SPK_MAX_SAMPLES) {
        n = SPK_MAX_SAMPLES;
    }
    spk_enable(true);
    int32_t factor = vol * 2;
    for (int i = 0; i < n; i++) {
        int32_t sample = (int32_t)pcm[i] * factor / 100;
        int32_t mag = sample < 0 ? -sample : sample;
        if (mag > 24576) {
            int32_t excess = mag - 24576;
            mag = 24576 + 8191 * excess / (8191 + excess);
        }
        pcm32[i] = (sample < 0 ? -mag : mag) * 65536;
    }
    size_t wrote = 0;
    i2s_channel_write(tx, pcm32, (size_t)n * sizeof(int32_t), &wrote, portMAX_DELAY);
}

extern "C" void speak_player(void *arg)
{
    (void)arg;
    int64_t last_us = 0;
    bool heard_end = false;
    for (;;) {
        xSemaphoreTake(wake, pdMS_TO_TICKS(100));
        for (;;) {
            speak_frame_t fr;
            bool reset = false;
            bool got = false;
            if (xSemaphoreTake(mu, pdMS_TO_TICKS(40)) != pdTRUE) {
                break;
            }
            // Buffer three packets at startup, with a timeout for short messages.
            if (reset_dec && wr > 0 && wr < 3 && !ended &&
                esp_timer_get_time() - first_packet_us < 180000) {
                xSemaphoreGive(mu);
                break;
            }
            reset = reset_dec;
            reset_dec = false;
            if (rd < wr) {
                fr = frames[rd++ % SPK_QUEUE];
                got = true;
            }
            xSemaphoreGive(mu);
            if (reset) {
                if (dec != nullptr) opus_decoder_ctl(dec, OPUS_RESET_STATE);
                heard_end = false;
            }
            if (!got) {
                break;
            }
            if (fr.flags & SPK_END) {
                heard_end = true;
            }
            if (settings_get(SET_VOICE) == 0 || !ensure_hw()) {
                continue;
            }
            if (dec == nullptr) {
                int err = 0;
                dec = opus_decoder_create(SPK_RATE, 1, &err);
                if (dec == nullptr) {
                    ESP_LOGE(TAG, "opus decoder %d", err);
                    hw_failed = true;
                    continue;
                }
            }
            int n = opus_decode(dec, fr.len ? fr.data : nullptr, fr.len, pcm16, SPK_MAX_SAMPLES, 0);
            if (n <= 0) {
                continue;
            }
            spk_write(pcm16, n);
            last_us = esp_timer_get_time();
        }
        if (last_us == 0) {
            continue;
        }
        bool idle = false;
        if (xSemaphoreTake(mu, pdMS_TO_TICKS(20)) == pdTRUE) {
            idle = rd >= wr && (heard_end || esp_timer_get_time() - last_us > 400000);
            xSemaphoreGive(mu);
        }
        if (idle && esp_timer_get_time() - last_us > 120000) {
            int16_t quiet[240];
            memset(quiet, 0, sizeof(quiet));
            if (i2s_on && settings_get(SET_VOICE) > 0) {
                spk_write(quiet, 240);
            }
            spk_enable(false);
            last_us = 0;
            heard_end = false;
        }
    }
}

void speak_init(void)
{
    frames = (speak_frame_t *)heap_caps_malloc(sizeof(speak_frame_t) * SPK_QUEUE,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (frames == nullptr) {
        ESP_LOGE(TAG, "no memory for audio queue");
        return;
    }
    memset(frames, 0, sizeof(speak_frame_t) * SPK_QUEUE);
    mu = xSemaphoreCreateMutex();
    wake = xSemaphoreCreateBinary();
    if (mu == nullptr || wake == nullptr) {
        ESP_LOGE(TAG, "audio sync failed");
        return;
    }
    /* 栈放外部内存。解码器和解码缓冲也等真正播报时再申请，避免开机占满片内内存。 */
    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(speak_player, "speak", 20480, nullptr, 6, nullptr, 0,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "speak task failed");
    }
}

void speak_on_packet(const uint8_t *data, uint16_t len)
{
    if (frames == nullptr || mu == nullptr || len < 6 || data[0] != 0x0A) {
        return;
    }
    uint8_t utt = data[1];
    uint8_t flags = data[2];
    uint16_t seq = (uint16_t)(data[3] | (data[4] << 8));
    uint8_t n = data[5];
    if ((uint16_t)(6 + n) > len || n > SPK_FRAME_BYTES) {
        return;
    }
    if (xSemaphoreTake(mu, pdMS_TO_TICKS(20)) != pdTRUE) {
        return;
    }
    if (flags & SPK_ABORT) {
        next_seq = 0;
        wr = 0;
        rd = 0;
        ended = false;
        reset_dec = true;
        play_utt = utt;
    } else if ((flags & SPK_START) || utt != play_utt) {
        next_seq = 0;
        wr = 0;
        rd = 0;
        ended = false;
        reset_dec = true;
        play_utt = utt;
        if (seq != 0) {
            xSemaphoreGive(mu);
            xSemaphoreGive(wake);
            return;
        }
    }
    // Use Opus loss concealment for short gaps, skip longer gaps.
    if (!(flags & SPK_ABORT) && seq >= next_seq && wr - rd < SPK_QUEUE) {
        int missing = seq - next_seq;
        next_seq = seq + 1;
        if (missing > 3 || wr - rd + missing >= SPK_QUEUE) missing = 0;
        while (missing-- > 0) {
            frames[wr++ % SPK_QUEUE] = {};
        }
        if (wr == 0) first_packet_us = esp_timer_get_time();
        speak_frame_t *fr = &frames[wr++ % SPK_QUEUE];
        fr->flags = flags;
        fr->len = n;
        if (n > 0) {
            memcpy(fr->data, data + 6, n);
        }
        if (flags & SPK_END) {
            ended = true;
        }
    }
    xSemaphoreGive(mu);
    xSemaphoreGive(wake);
}

void speak_stop(void)
{
    if (mu == nullptr) {
        return;
    }
    if (xSemaphoreTake(mu, pdMS_TO_TICKS(30)) != pdTRUE) {
        return;
    }
    next_seq = 0;
    wr = 0;
    rd = 0;
    ended = false;
    reset_dec = true;
    xSemaphoreGive(mu);
    if (wake != nullptr) {
        xSemaphoreGive(wake);
    }
}
