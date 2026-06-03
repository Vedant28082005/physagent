#include "hal_gpio.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include <cstring>

static const char *TAG = "hal_gpio";

// ── State registry ────────────────────────────────────────────────────────────

static GpioPinState s_gpio_state[HAL_GPIO_MAX_PINS] = {};

const GpioPinState *hal_gpio_get_state(int pin)
{
    if (pin < 0 || pin >= HAL_GPIO_MAX_PINS) return nullptr;
    if (!s_gpio_state[pin].configured)       return nullptr;
    return &s_gpio_state[pin];
}

// ── ISR dispatch ──────────────────────────────────────────────────────────────

struct IsrEvent { int pin; };

struct PinCallback {
    GpioIsrCallback fn;
    void           *arg;
};

static QueueHandle_t s_isr_queue;
static PinCallback   s_callbacks[GPIO_NUM_MAX];
static bool          s_isr_service_installed = false;

static void IRAM_ATTR gpio_isr_handler(void *arg)
{
    IsrEvent ev = { .pin = (int)(intptr_t)arg };
    xQueueSendFromISR(s_isr_queue, &ev, nullptr);
}

static void gpio_worker_task(void *pvParameters)
{
    IsrEvent ev;
    while (true) {
        if (xQueueReceive(s_isr_queue, &ev, portMAX_DELAY)) {
            PinCallback &cb = s_callbacks[ev.pin];
            if (cb.fn) cb.fn(ev.pin, cb.arg);
        }
    }
}

static void ensure_isr_service()
{
    if (s_isr_service_installed) return;
    s_isr_queue = xQueueCreate(16, sizeof(IsrEvent));
    gpio_install_isr_service(0);
    xTaskCreatePinnedToCore(gpio_worker_task, "gpio_worker",
                             2048, nullptr, 5, nullptr, 1);
    s_isr_service_installed = true;
}

// ── Public API ────────────────────────────────────────────────────────────────

esp_err_t hal_gpio_configure(int pin, GpioMode mode, GpioPull pull)
{
    if (pin < 0 || pin >= HAL_GPIO_MAX_PINS) return ESP_ERR_INVALID_ARG;

    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << pin;

    switch (mode) {
        case GpioMode::INPUT:        cfg.mode = GPIO_MODE_INPUT;        break;
        case GpioMode::OUTPUT:       cfg.mode = GPIO_MODE_OUTPUT;       break;
        case GpioMode::INPUT_OUTPUT: cfg.mode = GPIO_MODE_INPUT_OUTPUT; break;
    }
    switch (pull) {
        case GpioPull::NONE: cfg.pull_up_en   = GPIO_PULLUP_DISABLE;
                             cfg.pull_down_en = GPIO_PULLDOWN_DISABLE; break;
        case GpioPull::UP:   cfg.pull_up_en   = GPIO_PULLUP_ENABLE;
                             cfg.pull_down_en = GPIO_PULLDOWN_DISABLE; break;
        case GpioPull::DOWN: cfg.pull_up_en   = GPIO_PULLUP_DISABLE;
                             cfg.pull_down_en = GPIO_PULLDOWN_ENABLE;  break;
    }
    cfg.intr_type = GPIO_INTR_DISABLE;

    esp_err_t ret = gpio_config(&cfg);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "gpio_config pin %d failed: %d", pin, ret); return ret; }

    // Update state registry
    s_gpio_state[pin].configured    = true;
    s_gpio_state[pin].mode          = mode;
    s_gpio_state[pin].pull          = pull;
    s_gpio_state[pin].current_level = (mode == GpioMode::OUTPUT) ? 0 : -1;
    return ESP_OK;
}

esp_err_t hal_gpio_write(int pin, int level)
{
    esp_err_t ret = gpio_set_level((gpio_num_t)pin, level);
    if (ret == ESP_OK && pin >= 0 && pin < HAL_GPIO_MAX_PINS && s_gpio_state[pin].configured) {
        s_gpio_state[pin].current_level = level;
    }
    return ret;
}

int hal_gpio_read(int pin)
{
    return gpio_get_level((gpio_num_t)pin);
}

esp_err_t hal_gpio_set_interrupt(int pin, GpioEdge edge,
                                   GpioIsrCallback cb, void *arg)
{
    ensure_isr_service();

    gpio_int_type_t itype;
    switch (edge) {
        case GpioEdge::RISING:  itype = GPIO_INTR_POSEDGE; break;
        case GpioEdge::FALLING: itype = GPIO_INTR_NEGEDGE; break;
        case GpioEdge::BOTH:
        default:                itype = GPIO_INTR_ANYEDGE; break;
    }

    s_callbacks[pin] = { cb, arg };
    gpio_set_intr_type((gpio_num_t)pin, itype);
    return gpio_isr_handler_add((gpio_num_t)pin,
                                 gpio_isr_handler,
                                 (void *)(intptr_t)pin);
}
