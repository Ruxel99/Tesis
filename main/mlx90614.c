#include "mlx90614.h"
#include "esp_log.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "mlx90614";

#define MLX90614_REG_TA     0x06
#define MLX90614_REG_TOBJ1  0x07

static esp_err_t mlx90614_read16(mlx90614_t *mlx, uint8_t reg, uint16_t *out)
{
    if (!mlx || !out) return ESP_ERR_INVALID_ARG;

    uint8_t rx[3] = {0};

    esp_err_t err = i2c_master_write_read_device(
        mlx->port,
        mlx->address,
        &reg, 1,
        rx, sizeof(rx),
        pdMS_TO_TICKS(100)
    );

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "read16 failed: %s", esp_err_to_name(err));
        return err;
    }

    *out = (uint16_t)rx[0] | ((uint16_t)(rx[1] & 0x7F) << 8);
    return ESP_OK;
}

static esp_err_t mlx90614_read_temp_c(mlx90614_t *mlx, uint8_t reg, float *temp_c)
{
    uint16_t raw = 0;
    esp_err_t err = mlx90614_read16(mlx, reg, &raw);
    if (err != ESP_OK) return err;

    *temp_c = ((float)raw * 0.02f) - 273.15f;
    return ESP_OK;
}

esp_err_t mlx90614_init(mlx90614_t *mlx, i2c_port_t port, uint8_t addr)
{
    if (!mlx) return ESP_ERR_INVALID_ARG;

    memset(mlx, 0, sizeof(*mlx));
    mlx->port = port;
    mlx->address = addr;

    ESP_LOGI(TAG, "MLX90614 listo en 0x%02X", addr);
    return ESP_OK;
}

esp_err_t mlx90614_read_ambient_c(mlx90614_t *mlx, float *temp_c)
{
    return mlx90614_read_temp_c(mlx, MLX90614_REG_TA, temp_c);
}

esp_err_t mlx90614_read_object_c(mlx90614_t *mlx, float *temp_c)
{
    return mlx90614_read_temp_c(mlx, MLX90614_REG_TOBJ1, temp_c);
}
