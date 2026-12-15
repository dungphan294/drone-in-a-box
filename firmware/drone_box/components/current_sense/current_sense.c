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

// Two channels (R_IS, L_IS) alternate in one DMA stream: 4 kHz total is 2 kHz
// each, 64 samples each per 32 ms frame. The RC filters (10 ms) have already
// averaged the 20 kHz PWM, so this only needs to be fast against the pinch
// hold time (100 ms) and the roof-up settle time (300 ms). Each channel stays
// well above the S3's 611 Hz minimum.
#define CHANNELS           2
#define SAMPLE_FREQ_HZ     (2000 * CHANNELS)
#define SAMPLES_PER_FRAME  (SAMPLE_FREQ_HZ * CURRENT_SENSE_FRAME_MS / 1000)
#define FRAME_BYTES        (SAMPLES_PER_FRAME * SOC_ADC_DIGI_RESULT_BYTES)
#define TASK_PRIORITY      10
#define TASK_STACK         4096

enum { SIDE_R, SIDE_L };

static adc_continuous_handle_t s_adc;
static adc_cali_handle_t       s_cali[CHANNELS];
static adc_channel_t           s_channel[CHANNELS];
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

static uint32_t to_mv(int side, uint32_t sum, uint32_t count)
{
    int mv = 0;
    if (count == 0 || adc_cali_raw_to_voltage(s_cali[side], (int)(sum / count), &mv) != ESP_OK) {
        return 0;
    }
    return mv > 0 ? (uint32_t)mv : 0;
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
            uint32_t sum[CHANNELS] = {0}, count[CHANNELS] = {0};
            for (uint32_t i = 0; i < n; i++) {
                if (!samples[i].valid || samples[i].unit != ADC_UNIT_1) {
                    continue;
                }
                for (int side = 0; side < CHANNELS; side++) {
                    if (samples[i].channel == s_channel[side]) {
                        sum[side] += samples[i].raw_data;
                        count[side]++;
                    }
                }
            }
            if ((count[SIDE_R] == 0 && count[SIDE_L] == 0) || !s_on_reading) {
                continue;
            }
            s_on_reading(to_mv(SIDE_R, sum[SIDE_R], count[SIDE_R]),
                         to_mv(SIDE_L, sum[SIDE_L], count[SIDE_L]));
        }
    }
}

static void setup_side(int side, int gpio, adc_digi_pattern_config_t *pattern)
{
    adc_unit_t unit;
    ESP_ERROR_CHECK(adc_continuous_io_to_channel(gpio, &unit, &s_channel[side]));
    // ADC2 is shared with Wi-Fi on the S3; only ADC1 gives readings with the AP up.
    configASSERT(unit == ADC_UNIT_1);

    const adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id  = ADC_UNIT_1,
        .chan     = s_channel[side],
        .atten    = ADC_ATTEN_DB_12,            // 0 .. ~3.1 V
        .bitwidth = ADC_BITWIDTH_12,
    };
    ESP_ERROR_CHECK(adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali[side]));

    *pattern = (adc_digi_pattern_config_t){
        .atten     = ADC_ATTEN_DB_12,
        .channel   = (uint8_t)s_channel[side],
        .unit      = ADC_UNIT_1,
        .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH,
    };
}

void current_sense_init(current_sense_cb_t on_reading)
{
    s_on_reading = on_reading;

    adc_digi_pattern_config_t pattern[CHANNELS];
    setup_side(SIDE_R, BOARD_CURRENT_SENSE_PIN,   &pattern[SIDE_R]);
    setup_side(SIDE_L, BOARD_CURRENT_SENSE_L_PIN, &pattern[SIDE_L]);

    const adc_continuous_handle_cfg_t handle_cfg = {
        .max_store_buf_size = FRAME_BYTES * 4,
        .conv_frame_size    = FRAME_BYTES,
        .flags              = { .flush_pool = 1 },   // stale data is worthless: drop it
    };
    ESP_ERROR_CHECK(adc_continuous_new_handle(&handle_cfg, &s_adc));

    const adc_continuous_config_t cfg = {
        .pattern_num    = CHANNELS,
        .adc_pattern    = pattern,
        .sample_freq_hz = SAMPLE_FREQ_HZ,
        .conv_mode      = ADC_CONV_SINGLE_UNIT_1,
    };
    ESP_ERROR_CHECK(adc_continuous_config(s_adc, &cfg));

    configASSERT(xTaskCreate(sense_task, "isense", TASK_STACK, NULL,
                             TASK_PRIORITY, &s_task) == pdPASS);
    const adc_continuous_evt_cbs_t cbs = { .on_conv_done = on_conv_done };
    ESP_ERROR_CHECK(adc_continuous_register_event_callbacks(s_adc, &cbs, NULL));
    ESP_ERROR_CHECK(adc_continuous_start(s_adc));
    ESP_LOGI(TAG, "R_IS on GPIO%d (ADC1 ch%d), L_IS on GPIO%d (ADC1 ch%d), %d Hz each, frame %d ms",
             BOARD_CURRENT_SENSE_PIN, (int)s_channel[SIDE_R],
             BOARD_CURRENT_SENSE_L_PIN, (int)s_channel[SIDE_L],
             SAMPLE_FREQ_HZ / CHANNELS, CURRENT_SENSE_FRAME_MS);
}
