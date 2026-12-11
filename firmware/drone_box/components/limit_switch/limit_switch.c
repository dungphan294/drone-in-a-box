#include "limit_switch.h"

#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_timer.h"

static const gpio_num_t PINS[LIMIT_COUNT] = {
    [LIMIT_RETRACT]     = (gpio_num_t)BOARD_LIMIT_RETRACT_PIN,
    [LIMIT_STEPPER_CCW] = (gpio_num_t)BOARD_LIMIT_STEPPER_CCW_PIN,
    [LIMIT_STEPPER_CW]  = (gpio_num_t)BOARD_LIMIT_STEPPER_CW_PIN,
};

static const char *const NAMES[LIMIT_COUNT] = {
    [LIMIT_RETRACT]     = "retract",
    [LIMIT_STEPPER_CCW] = "stepper-ccw",
    [LIMIT_STEPPER_CW]  = "stepper-cw",
};

static limit_switch_cb_t s_on_pressed;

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

static void poll(void *arg)
{
    (void)arg;
    for (int i = 0; i < LIMIT_COUNT; i++) {
        if (limit_switch_pressed((limit_id_t)i) && s_on_pressed) {
            s_on_pressed((limit_id_t)i);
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
        .intr_type    = GPIO_INTR_DISABLE,
    };
    for (int i = 0; i < LIMIT_COUNT; i++) {
        cfg.pin_bit_mask |= 1ULL << PINS[i];
    }
    ESP_ERROR_CHECK(gpio_config(&cfg));

    static esp_timer_handle_t timer;
    const esp_timer_create_args_t args = { .callback = poll, .name = "limits" };
    ESP_ERROR_CHECK(esp_timer_create(&args, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, BOARD_LIMIT_POLL_MS * 1000ULL));
}
