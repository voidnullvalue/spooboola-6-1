#ifndef APP_MODE_H
#define APP_MODE_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

enum app_mode {
    APP_MODE_PROGRAMMER = 0,
    APP_MODE_CONTROLLER = 1,
};

void app_mode_init(void);
enum app_mode app_mode_get(void);
enum app_mode app_mode_get_next(void);
const char *app_mode_name(enum app_mode mode);
bool app_mode_parse(const char *text, enum app_mode *mode);
esp_err_t app_mode_set(enum app_mode mode);

#endif
