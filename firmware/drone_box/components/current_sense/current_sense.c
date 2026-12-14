#include "current_sense.h"

#include <stdbool.h>

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_continuous.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "isense";

// 2 kHz x 64 samples = one frame every 32 ms. The RC filter (10 ms) has already
// averaged the 20 kHz PWM, so this only needs to be fast against the settle
// time (300 ms), and 2 kHz is well above the S3's 611 Hz minimum.
#define SAMPLE_FREQ_HZ     2000
#define SAMPLES_PER_FRAME  (SAMPLE_FREQ_HZ * CURRENT_SENSE_FRAME_MS / 1000)
#define FRAME_BYTES        (SAMPLES_PER_FRAME * SOC_ADC_DIGI_RESULT_BYTES)
#define TASK_PRIORITY      10
#define TASK_STACK         4096

static adc_continuous_handle_t s_adc;
static adc_cali_handle_t       s_cali;
static adc_channel_t           s_channel;
static TaskHandle_t            s_task;
static current_sense_cb_t      s_on_reading;

// ISR: a frame is ready. Wake the task and nothing else.
static bool IRAM_ATTR on_conv_done(adc_continuous_handle_t handle,
                                   const adc_continuous_evt_data_t *edata, void *user)
{
    (void)handle; (void)edata; (void)user;
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_task, &woken);
    return woken == pdTRUE;
}

static void sense_task(void *arg)
{
    (void)arg;
    static adc_continuous_data_t samples[SAMPLES_PER_FRAME];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);            // sleeps until a frame is done
        uint32_t n = 0;
        // Drain every frame that is ready; timeout 0 never blocks.
        while (adc_continuous_read_parse(s_adc, samples, SAMPLES_PER_FRAME, &n, 0) == ESP_OK
               && n > 0) {
            uint32_t sum = 0, count = 0;
            for (uint32_t i = 0; i < n; i++) {
                if (samples[i].valid && samples[i].unit == ADC_UNIT_1
                    && samples[i].channel == s_channel) {
                    sum += samples[i].raw_data;
                    count++;
                }
            }
            if (count == 0) {
                continue;
            }
            int mv = 0;
            if (adc_cali_raw_to_voltage(s_cali, (int)(sum / count), &mv) == ESP_OK && s_on_reading) {
                s_on_reading(mv > 0 ? (uint32_t)mv : 0);
            }
        }
    }
}

void current_sense_init(current_sense_cb_t on_reading)
{
    s_on_reading = on_reading;

    adc_unit_t unit;
    ESP_ERROR_CHECK(adc_continuous_io_to_channel(BOARD_CURRENT_SENSE_PIN, &unit, &s_channel));
    // ADC2 is shared with Wi-Fi on the S3; only ADC1 gives readings with the AP up.
    configASSERT(unit == ADC_UNIT_1);

    const adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id  = ADC_UNIT_1,
        .chan     = s_channel,
        .atten    = ADC_ATTEN_DB_12,            // 0 .. ~3.1 V
        .bitwidth = ADC_BITWIDTH_12,
    };
    ESP_ERROR_CHECK(adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali));

    const adc_continuous_handle_cfg_t handle_cfg = {
        .max_store_buf_size = FRAME_BYTES * 4,
        .conv_frame_size    = FRAME_BYTES,
        .flags              = { .flush_pool = 1 },   // stale data is worthless: drop it
    };
    ESP_ERROR_CHECK(adc_continuous_new_handle(&handle_cfg, &s_adc));

    adc_digi_pattern_config_t pattern = {
        .atten     = ADC_ATTEN_DB_12,
        .channel   = (uint8_t)s_channel,
        .unit      = ADC_UNIT_1,
        .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH,
    };
    const adc_continuous_config_t cfg = {
        .pattern_num    = 1,
        .adc_pattern    = &pattern,
        .sample_freq_hz = SAMPLE_FREQ_HZ,
        .conv_mode      = ADC_CONV_SINGLE_UNIT_1,
    };
    ESP_ERROR_CHECK(adc_continuous_config(s_adc, &cfg));

    configASSERT(xTaskCreate(sense_task, "isense", TASK_STACK, NULL,
                             TASK_PRIORITY, &s_task) == pdPASS);
    const adc_continuous_evt_cbs_t cbs = { .on_conv_done = on_conv_done };
    ESP_ERROR_CHECK(adc_continuous_register_event_callbacks(s_adc, &cbs, NULL));
    ESP_ERROR_CHECK(adc_continuous_start(s_adc));
    ESP_LOGI(TAG, "R_IS on GPIO%d (ADC1 ch%d), %d Hz, frame %d ms",
             BOARD_CURRENT_SENSE_PIN, (int)s_channel, SAMPLE_FREQ_HZ, CURRENT_SENSE_FRAME_MS);
}
