#include "limit_switch.h"

#include <stdint.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Above the HTTP server, BLE host and console tasks, so a stop is not queued
// behind a web request; below the Wi-Fi driver, which must not be starved.
#define LIMIT_TASK_PRIORITY  20
#define LIMIT_TASK_STACK     3072

static const gpio_num_t PINS[LIMIT_COUNT] = {
    [LIMIT_ACTUATOR]    = (gpio_num_t)BOARD_LIMIT_ACTUATOR_PIN,
    [LIMIT_STEPPER_CCW] = (gpio_num_t)BOARD_LIMIT_STEPPER_CCW_PIN,
    [LIMIT_STEPPER_CW]  = (gpio_num_t)BOARD_LIMIT_STEPPER_CW_PIN,
};

static const char *const NAMES[LIMIT_COUNT] = {
    [LIMIT_ACTUATOR]    = "actuator",
    [LIMIT_STEPPER_CCW] = "stepper-ccw",
    [LIMIT_STEPPER_CW]  = "stepper-cw",
};

static limit_switch_cb_t s_on_pressed;
static TaskHandle_t      s_task;

// Normally-closed to GND with a pull-up: closed reads 0, pressed (or a broken
// wire) reads 1. Kept in one function so the polarity is stated once.
bool limit_switch_pressed(limit_id_t which)
{
    return gpio_get_level(PINS[which]) != 0;
}

const char *limit_switch_name(limit_id_t which)
{
    return NAMES[which];
}

// The sketch's onLimit()/onFwdLimit()/onBwdLimit(): note which switch fired and
// nothing else. One notify bit per switch, so two switches firing before the
// task runs are both delivered.
static void IRAM_ATTR on_edge(void *arg)
{
    BaseType_t woken = pdFALSE;
    xTaskNotifyFromISR(s_task, 1u << (uint32_t)(uintptr_t)arg, eSetBits, &woken);
    portYIELD_FROM_ISR(woken);
}

static void limit_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, portMAX_DELAY);   // sleeps until an edge
        for (int i = 0; i < LIMIT_COUNT; i++) {
            if ((bits & (1u << i)) && s_on_pressed) {
                s_on_pressed((limit_id_t)i);
            }
        }
    }
}

void limit_switch_init(limit_switch_cb_t on_pressed)
{
    s_on_pressed = on_pressed;

    gpio_config_t cfg = {
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_POSEDGE,      // released -> pressed, as RISING
    };
    for (int i = 0; i < LIMIT_COUNT; i++) {
        cfg.pin_bit_mask |= 1ULL << PINS[i];
    }
    ESP_ERROR_CHECK(gpio_config(&cfg));

    // The task must exist before the first interrupt can notify it.
    configASSERT(xTaskCreate(limit_task, "limits", LIMIT_TASK_STACK, NULL,
                             LIMIT_TASK_PRIORITY, &s_task) == pdPASS);

    // One ISR service per chip. pair_button installs it too; whichever runs
    // first wins and the other accepts ESP_ERR_INVALID_STATE.
    const esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(err);
    }
    for (int i = 0; i < LIMIT_COUNT; i++) {
        ESP_ERROR_CHECK(gpio_isr_handler_add(PINS[i], on_edge, (void *)(uintptr_t)i));
    }
}
