#include "main.h"

static const char *TAG = "firehub";

camera_fb_t      *g_fb       = NULL;
SemaphoreHandle_t g_fb_mutex = NULL;

static EventGroupHandle_t       s_wifi_event_group;
static esp_mqtt_client_handle_t s_mqtt_client = NULL;
static adc_oneshot_unit_handle_t s_adc        = NULL;
#define I2C_PORT        I2C_NUM_0
#define I2C_FREQ_HZ     100000
static mlx90614_t                s_mlx;

#define WIFI_CONNECTED_BIT  BIT0
#define WIFI_FAIL_BIT       BIT1
#define WIFI_MAX_RETRIES    10

#define PIN_MQ2_ADC     GPIO_NUM_1
#define PIN_FLAME_ADC   GPIO_NUM_2
#define PIN_I2C_SDA     GPIO_NUM_5
#define PIN_I2C_SCL     GPIO_NUM_6

#define THRESH_MQ2_WATCH    1500
#define THRESH_MQ2_ALARM    2600
#define THRESH_FLAME_WATCH  1800
#define THRESH_FLAME_ALARM  2200
#define THRESH_TEMP_WATCH   40.0f
#define THRESH_TEMP_ALARM   55.0f

#define TELEMETRY_MS    1000
#define STATUS_MS       10000

static int s_retry_num = 0;

static void publish_status(bool online);

static void wifi_event_handler(void *arg,
                                esp_event_base_t base,
                                int32_t id,
                                void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();

    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_retry_num < WIFI_MAX_RETRIES) {
            esp_wifi_connect();
            s_retry_num++;
            ESP_LOGW(TAG, "WiFi: reintento %d/%d", s_retry_num, WIFI_MAX_RETRIES);
        } else {
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
            ESP_LOGE(TAG, "WiFi: no se pudo conectar tras %d intentos", WIFI_MAX_RETRIES);
        }

    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "WiFi conectado — IP: " IPSTR, IP2STR(&ev->ip_info.ip));
        s_retry_num = 0;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init(void)
{
    s_wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_cfg = {
        .sta = {
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
            .pmf_cfg = {.capable = true, .required = false},
        },
    };

    strncpy((char *)wifi_cfg.sta.ssid,     WIFI_SSID, sizeof(wifi_cfg.sta.ssid));
    strncpy((char *)wifi_cfg.sta.password, WIFI_PASS, sizeof(wifi_cfg.sta.password));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_start());

    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
        pdFALSE, pdFALSE, portMAX_DELAY);

    if (bits & WIFI_CONNECTED_BIT) {
        ESP_LOGI(TAG, "WiFi OK — SSID: %s", WIFI_SSID);
    } else {
        ESP_LOGE(TAG, "WiFi FAIL — verificar SSID/contraseña en wifikeys.h");
    }
}

static esp_err_t camera_init(void)
{
    camera_config_t cfg = {
        .ledc_channel = LEDC_CHANNEL_0,
        .ledc_timer   = LEDC_TIMER_0,

        .pin_d0 = Y2_GPIO_NUM,  .pin_d1 = Y3_GPIO_NUM,
        .pin_d2 = Y4_GPIO_NUM,  .pin_d3 = Y5_GPIO_NUM,
        .pin_d4 = Y6_GPIO_NUM,  .pin_d5 = Y7_GPIO_NUM,
        .pin_d6 = Y8_GPIO_NUM,  .pin_d7 = Y9_GPIO_NUM,

        .pin_xclk  = XCLK_GPIO_NUM,
        .pin_pclk  = PCLK_GPIO_NUM,
        .pin_vsync = VSYNC_GPIO_NUM,
        .pin_href  = HREF_GPIO_NUM,

        .pin_sccb_sda = SIOD_GPIO_NUM,
        .pin_sccb_scl = SIOC_GPIO_NUM,

        .pin_pwdn  = PWDN_GPIO_NUM,
        .pin_reset = RESET_GPIO_NUM,

        .xclk_freq_hz = 20000000,
        .pixel_format = PIXFORMAT_JPEG,
        .frame_size   = FRAMESIZE_QVGA,
        .jpeg_quality = 12,
        .fb_count     = 2,
        .grab_mode    = CAMERA_GRAB_LATEST,
        .fb_location  = CAMERA_FB_IN_PSRAM,
    };

    esp_err_t err = esp_camera_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_camera_init: %s", esp_err_to_name(err));
        return err;
    }

    sensor_t *s = esp_camera_sensor_get();
    if (s) {
        s->set_brightness(s, 0);
        s->set_saturation(s, 0);
        s->set_whitebal(s, 1);
        s->set_exposure_ctrl(s, 1);
    }

    ESP_LOGI(TAG, "Cámara OK — 320×240 JPEG");
    return ESP_OK;
}

static void camera_task(void *pv)
{
    uint32_t n = 0;
    while (1) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb) {
            if (xSemaphoreTake(g_fb_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
                if (g_fb) {
                    esp_camera_fb_return(g_fb);
                    g_fb = NULL;
                }
                g_fb = fb;
                xSemaphoreGive(g_fb_mutex);
            } else {
                esp_camera_fb_return(fb);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(100));
        if ((++n % 100) == 0) {
            ESP_LOGI(TAG, "cam frame #%lu — heap libre: %lu B",
                     (unsigned long)n,
                     (unsigned long)esp_get_free_heap_size());
        }
    }
}

static esp_err_t sensors_init(void)
{

    adc_oneshot_unit_init_cfg_t adc_cfg = {
        .unit_id  = ADC_UNIT_1,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&adc_cfg, &s_adc));

    adc_oneshot_chan_cfg_t ch_cfg = {
        .atten    = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, ADC_CHANNEL_0, &ch_cfg));
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, ADC_CHANNEL_1, &ch_cfg));

    i2c_config_t i2c_cfg = {
    .mode = I2C_MODE_MASTER,
    .sda_io_num = PIN_I2C_SDA,
    .scl_io_num = PIN_I2C_SCL,
    .sda_pullup_en = GPIO_PULLUP_ENABLE,
    .scl_pullup_en = GPIO_PULLUP_ENABLE,
    .master.clk_speed = I2C_FREQ_HZ,
    .clk_flags = 0,
};

ESP_ERROR_CHECK(i2c_param_config(I2C_PORT, &i2c_cfg));
ESP_ERROR_CHECK(i2c_driver_install(I2C_PORT, i2c_cfg.mode, 0, 0, 0));

ESP_ERROR_CHECK(mlx90614_init(&s_mlx, I2C_PORT, MLX90614_DEFAULT_ADDR));

    float ta = 0.0f, to = 0.0f;
    esp_err_t e1 = mlx90614_read_ambient_c(&s_mlx, &ta);
    esp_err_t e2 = mlx90614_read_object_c(&s_mlx,  &to);
    if (e1 == ESP_OK && e2 == ESP_OK) {
        ESP_LOGI(TAG, "MLX90614 OK — ambient=%.2f°C object=%.2f°C", ta, to);
    } else {
        ESP_LOGW(TAG, "MLX90614 advertencia: %s / %s",
                 esp_err_to_name(e1), esp_err_to_name(e2));
    }

    return ESP_OK;
}

static void publish_json(const char *topic, cJSON *root, int qos, int retain)
{
    if (!s_mqtt_client || !root || !topic) return;
    char *payload = cJSON_PrintUnformatted(root);
    if (!payload) return;
    esp_mqtt_client_publish(s_mqtt_client, topic, payload, 0, qos, retain);
    cJSON_free(payload);
}

static void publish_status(bool online)
{
    char topic[64];
    snprintf(topic, sizeof(topic), "cams/%s/status", CAM_ID);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root,   "online",    online);
    cJSON_AddStringToObject(root, "cam_id",    CAM_ID);
    cJSON_AddNumberToObject(root, "uptime_s",
                            (double)(esp_timer_get_time() / 1000000ULL));

    wifi_ap_record_t ap = {0};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        cJSON_AddNumberToObject(root, "rssi", ap.rssi);
    }

    esp_netif_ip_info_t ip_info = {0};
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK) {
        char ip_str[16] = {0};
        snprintf(ip_str, sizeof(ip_str), IPSTR, IP2STR(&ip_info.ip));
        cJSON_AddStringToObject(root, "ip", ip_str);
    }

    publish_json(topic, root, 1, 1);
    cJSON_Delete(root);
}

static const char *compute_alarm_level(int mq2, int flame, float obj_c)
{
    bool mq2_alarm   = (mq2   > THRESH_MQ2_ALARM);
    bool flame_alarm = (flame > THRESH_FLAME_ALARM);
    bool temp_alarm  = (obj_c > THRESH_TEMP_ALARM);

    if ((mq2_alarm   && flame_alarm) ||
        (mq2_alarm   && temp_alarm)  ||
        (flame_alarm && temp_alarm)) {
        return "ALARM";
    }

    if (mq2   > THRESH_MQ2_WATCH   ||
        flame  > THRESH_FLAME_WATCH ||
        obj_c  > THRESH_TEMP_WATCH) {
        return "WATCH";
    }
    return "NORMAL";
}

static void publish_event(const char *level,
                           int mq2, int flame, float obj_c)
{
    if (strcmp(level, "ALARM") != 0) return;

    char topic[64];
    snprintf(topic, sizeof(topic), "cams/%s/event", CAM_ID);

    cJSON *root    = cJSON_CreateObject();
    cJSON *reasons = cJSON_AddArrayToObject(root, "reason");

    cJSON_AddStringToObject(root, "type",        "FIRE_ALARM");
    cJSON_AddStringToObject(root, "alarm_level", level);
    cJSON_AddStringToObject(root, "cam_id",      CAM_ID);
    cJSON_AddNumberToObject(root, "mq2",         mq2);
    cJSON_AddNumberToObject(root, "flame",       flame);
    cJSON_AddNumberToObject(root, "temp",        obj_c);
    cJSON_AddNumberToObject(root, "ts",          (double)time(NULL));

    if (mq2   > THRESH_MQ2_ALARM)   cJSON_AddItemToArray(reasons, cJSON_CreateString("MQ2_HIGH"));
    if (flame > THRESH_FLAME_ALARM)  cJSON_AddItemToArray(reasons, cJSON_CreateString("FLAME_HIGH"));
    if (obj_c > THRESH_TEMP_ALARM)   cJSON_AddItemToArray(reasons, cJSON_CreateString("TEMP_HIGH"));

    publish_json(topic, root, 1, 0);
    cJSON_Delete(root);

    ESP_LOGW(TAG, "*** ALARMA INCENDIO *** mq2=%d flame=%d temp=%.1f",
             mq2, flame, obj_c);
}

static void publish_telemetry(void)
{
    int   mq2_raw   = 0;
    int   flame_raw = 0;
    float ambient   = NAN;
    float object    = NAN;

    adc_oneshot_read(s_adc, ADC_CHANNEL_0, &mq2_raw);
    adc_oneshot_read(s_adc, ADC_CHANNEL_1, &flame_raw);

    mlx90614_read_ambient_c(&s_mlx, &ambient);
    mlx90614_read_object_c(&s_mlx,  &object);

    if (isnan(ambient)) ambient = -999.0f;
    if (isnan(object))  object  = -999.0f;

    const char *level = compute_alarm_level(mq2_raw, flame_raw, object);

    char topic[64];
    snprintf(topic, sizeof(topic), "cams/%s/telemetry", CAM_ID);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "cam_id",      CAM_ID);
    cJSON_AddNumberToObject(root, "ts",          (double)time(NULL));
    cJSON_AddNumberToObject(root, "temp",        object);
    cJSON_AddNumberToObject(root, "ambient",     ambient);
    cJSON_AddNumberToObject(root, "mq2",         mq2_raw);
    cJSON_AddNumberToObject(root, "flame",       flame_raw);
    cJSON_AddNumberToObject(root, "mq2_pct",     (mq2_raw   / 4095.0f) * 100.0f);
    cJSON_AddNumberToObject(root, "flame_pct",   (flame_raw / 4095.0f) * 100.0f);
    cJSON_AddStringToObject(root, "alarm_level", level);

    publish_json(topic, root, 0, 0);
    cJSON_Delete(root);

    ESP_LOGI(TAG, "tel temp=%.2f amb=%.2f mq2=%d flame=%d lvl=%s",
             object, ambient, mq2_raw, flame_raw, level);

    publish_event(level, mq2_raw, flame_raw, object);
}

static void mqtt_event_handler(void *arg,
                                esp_event_base_t base,
                                int32_t id,
                                void *data)
{
    esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t)data;
    switch ((esp_mqtt_event_id_t)id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "MQTT conectado");
            publish_status(true);
            break;
        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "MQTT desconectado — reconectando automáticamente...");
            break;
        case MQTT_EVENT_ERROR:
            ESP_LOGE(TAG, "MQTT error type=%d",
                     ev->error_handle->error_type);
            break;
        default:
            break;
    }
}

static void mqtt_start(void)
{

    const char *lwt_msg = "{\"online\":false}";

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri                       = MQTT_BROKER_URI,
        .credentials.username                     = MQTT_USER,
        .credentials.authentication.password      = MQTT_PASS,
        .session.last_will.topic                  = "cams/" CAM_ID "/status",
        .session.last_will.msg                    = lwt_msg,
        .session.last_will.msg_len                = strlen(lwt_msg),
        .session.last_will.qos                    = 1,
        .session.last_will.retain                 = 1,
        .network.reconnect_timeout_ms             = 5000,
        .session.keepalive                        = 30,
    };

    s_mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(s_mqtt_client,
                                    ESP_EVENT_ANY_ID,
                                    mqtt_event_handler, NULL);
    esp_mqtt_client_start(s_mqtt_client);
}

static void telemetry_task(void *pv)
{
    TickType_t last_status = xTaskGetTickCount();

    while (1) {
        if (s_mqtt_client) {
            publish_telemetry();

            TickType_t now = xTaskGetTickCount();
            if ((now - last_status) >= pdMS_TO_TICKS(STATUS_MS)) {
                publish_status(true);
                last_status = now;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(TELEMETRY_MS));
    }
}

void app_main(void)
{
    
    ESP_LOGI(TAG, "  FireHub XIAO ESP32-S3 Sense  v1.0");
    ESP_LOGI(TAG, "  ESP-IDF %s", esp_get_idf_version());
    ESP_LOGI(TAG, "  cam_id = %s", CAM_ID);
    

    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs);

    setenv("TZ", "UTC0", 1);
    tzset();

    ESP_ERROR_CHECK(camera_init());

    g_fb_mutex = xSemaphoreCreateMutex();
    configASSERT(g_fb_mutex);

    wifi_init();

    {
        esp_sntp_config_t sntp_cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        esp_netif_sntp_init(&sntp_cfg);
    }

    ESP_ERROR_CHECK(sensors_init());

    xTaskCreatePinnedToCore(camera_task,    "cam_task",  6144,
                             NULL, 2, NULL, 1);
    xTaskCreatePinnedToCore(telemetry_task, "tel_task",  10240,
                             NULL, 5, NULL, 0);

    ESP_ERROR_CHECK(rtsp_server_start());

    ESP_ERROR_CHECK(mjpeg_server_start());

    mqtt_start();

    esp_netif_ip_info_t ip_info = {0};
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif) esp_netif_get_ip_info(netif, &ip_info);

    
    ESP_LOGI(TAG, "  RTSP : rtsp://" IPSTR ":8554/mjpeg/1",
             IP2STR(&ip_info.ip));
    ESP_LOGI(TAG, "  MJPEG: http://" IPSTR ":8080/stream  (para go2rtc)",
             IP2STR(&ip_info.ip));
    ESP_LOGI(TAG, "  MQTT : %s  →  cams/%s/#",
             MQTT_BROKER_URI, CAM_ID);
    ESP_LOGI(TAG, "  Heap libre: %lu B",
             (unsigned long)esp_get_free_heap_size());
    

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        ESP_LOGI(TAG, "heap=%lu  min_heap=%lu",
                 (unsigned long)esp_get_free_heap_size(),
                 (unsigned long)esp_get_minimum_free_heap_size());
    }
}
