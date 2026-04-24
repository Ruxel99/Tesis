#include "mjpeg_server.h"

#include <string.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"

static const char *TAG = "mjpeg_http";

#define MJPEG_PORT      8080
#define MJPEG_BOUNDARY  "fbdr"
#define FRAME_BUF_MAX   (100 * 1024)

static esp_err_t stream_handler(httpd_req_t *req)
{

    httpd_resp_set_type(req,
        "multipart/x-mixed-replace;boundary=" MJPEG_BOUNDARY);
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control",               "no-cache, no-store");
    httpd_resp_set_hdr(req, "Pragma",                      "no-cache");
    httpd_resp_set_hdr(req, "X-Framerate",                 "10");

    uint8_t *buf = heap_caps_malloc(FRAME_BUF_MAX,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = malloc(FRAME_BUF_MAX);
    if (!buf) {
        ESP_LOGE(TAG, "buf alloc failed");
        return ESP_FAIL;
    }

    char part_hdr[128];
    ESP_LOGI(TAG, "cliente conectado: %s", req->aux ? "?" : "?");

    while (1) {

        size_t flen = 0;
        if (xSemaphoreTake(g_fb_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
            if (g_fb && g_fb->buf &&
                g_fb->len > 0 &&
                g_fb->len <= FRAME_BUF_MAX) {
                memcpy(buf, g_fb->buf, g_fb->len);
                flen = g_fb->len;
            }
            xSemaphoreGive(g_fb_mutex);
        }

        if (flen > 0) {

            int hlen = snprintf(part_hdr, sizeof(part_hdr),
                "--" MJPEG_BOUNDARY "\r\n"
                "Content-Type: image/jpeg\r\n"
                "Content-Length: %zu\r\n\r\n",
                flen);

            esp_err_t e = httpd_resp_send_chunk(req, part_hdr, hlen);
            if (e == ESP_OK)
                e = httpd_resp_send_chunk(req, (const char *)buf, (ssize_t)flen);
            if (e == ESP_OK)
                e = httpd_resp_send_chunk(req, "\r\n", 2);

            if (e != ESP_OK) {

                ESP_LOGI(TAG, "cliente desconectado");
                break;
            }
        }

        vTaskDelay(pdMS_TO_TICKS(100));
    }

    free(buf);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

esp_err_t mjpeg_server_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port      = MJPEG_PORT;
    cfg.ctrl_port        = MJPEG_PORT + 1;
    cfg.stack_size       = 8192;
    cfg.max_open_sockets = 3;
    cfg.lru_purge_enable = true;

    httpd_handle_t srv = NULL;
    esp_err_t err = httpd_start(&srv, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start: %s", esp_err_to_name(err));
        return err;
    }

    httpd_uri_t uri_stream = {
        .uri      = "/stream",
        .method   = HTTP_GET,
        .handler  = stream_handler,
        .user_ctx = NULL,
    };
    httpd_register_uri_handler(srv, &uri_stream);

    ESP_LOGI(TAG, "http://<ip>:%d/stream", MJPEG_PORT);
    return ESP_OK;
}
