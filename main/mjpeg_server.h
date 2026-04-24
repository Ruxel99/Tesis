#pragma once

#include "esp_err.h"
#include "esp_camera.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

extern camera_fb_t      *g_fb;
extern SemaphoreHandle_t g_fb_mutex;

esp_err_t mjpeg_server_start(void);
