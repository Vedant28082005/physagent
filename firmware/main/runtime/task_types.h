#pragma once
#include <cstdint>

#define TASK_ID_MAX       32
#define TASK_DESC_MAX     64
#define SOURCE_ID_MAX     32
#define ACTION_ID_MAX     32
#define MAX_SOURCES       4
#define MAX_ACTIONS       16
#define MAX_SAFE_ACTIONS  8
#define MAX_RUNTIME_TASKS 8

enum class SourceType  { GPIO_READ, ADC_PERIODIC };

// GPIO_CONFIGURE and PWM_CONFIGURE run once at task start (setup phase).
// GPIO_WRITE and PWM_SET_DUTY run every tick (loop phase).
enum class ActionType  { GPIO_WRITE, GPIO_CONFIGURE, PWM_SET_DUTY, PWM_CONFIGURE };

enum class GpioPullDef { NONE, UP, DOWN };
enum class TaskStatus  { RUNNING, PAUSED, SAFE_STATE };

struct SourceDef {
    char       id[SOURCE_ID_MAX];
    SourceType type;
    int        pin;           // gpio_read
    int        channel;       // adc_periodic
    int        attenuation;   // 0 = 0dB, 6 = 6dB, 11 = 11dB
    uint32_t   interval_ms;
};

struct ActionDef {
    char        id[ACTION_ID_MAX];
    ActionType  type;
    // gpio_write / gpio_configure
    int         pin;
    int         level;
    int         gpio_mode;   // 0=INPUT, 1=OUTPUT, 2=INPUT_OUTPUT
    GpioPullDef pull;
    // pwm_set_duty / pwm_configure
    int         pwm_channel;
    float       duty_percent;
    uint32_t    freq_hz;
    int         resolution_bits;
};

struct SafeAction {
    ActionType  type;
    int         pin;
    int         level;
    int         pwm_channel;
    float       duty_percent;
};

struct SafetyDef {
    float      max_pwm_duty;
    SafeAction safe_state[MAX_SAFE_ACTIONS];
    int        safe_state_count;
};

struct TaskDef {
    char       task_id[TASK_ID_MAX];
    int        version;
    char       description[TASK_DESC_MAX];
    SourceDef  sources[MAX_SOURCES];
    int        source_count;
    ActionDef  actions[MAX_ACTIONS];
    int        action_count;
    SafetyDef  safety;
    bool       has_safety;
    // Optional periodic toggle (blink). If has_toggle, the runtime flips
    // toggle_pin between HIGH/LOW. If toggle_on_ms != 0, uses asymmetric timing
    // (on_ms HIGH, off_ms LOW). Otherwise uses symmetric toggle_interval_ms.
    bool       has_toggle;
    int        toggle_pin;
    uint32_t   toggle_interval_ms;
    uint32_t   toggle_on_ms;
    uint32_t   toggle_off_ms;
};
