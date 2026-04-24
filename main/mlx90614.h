#pragma once

#include <stdint.h>
#include "driver/i2c.h"
#include "esp_err.h"

#define MLX90614_DEFAULT_ADDR 0x5A

typedef struct {
    i2c_port_t port;
    uint8_t address;
} mlx90614_t;

esp_err_t mlx90614_init(mlx90614_t *mlx, i2c_port_t port, uint8_t addr);
esp_err_t mlx90614_read_ambient_c(mlx90614_t *mlx, float *temp_c);
esp_err_t mlx90614_read_object_c(mlx90614_t *mlx, float *temp_c);
