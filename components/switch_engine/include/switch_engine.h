#pragma once

#include <esp_err.h>

typedef enum {
    SWITCH_FEEDBACK_NONE = 0,
    SWITCH_FEEDBACK_WIFI_RESET,     /* Button held 3s..10s */
    SWITCH_FEEDBACK_FACTORY_RESET,  /* Button held >= 10s */
} switch_feedback_t;

typedef void (*switch_feedback_cb_t)(switch_feedback_t feedback);

void switch_engine_register_feedback_cb(switch_feedback_cb_t cb);
esp_err_t switch_engine_init(void);
