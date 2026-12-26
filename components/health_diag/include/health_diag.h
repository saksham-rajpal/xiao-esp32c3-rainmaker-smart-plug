#pragma once

#include <esp_err.h>

void health_diag_log_boot_banner(void);
void health_diag_log_heap(const char *stage);
void health_diag_start_usj_console(void);
esp_err_t health_diag_start_monitor(void);
