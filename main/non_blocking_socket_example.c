#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "nvs_flash.h"
#include "lwip/ip_addr.h"
#include "driver/gpio.h"
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"

#define WIFI_SSID      "sidd"
#define WIFI_PASS      "12345678"
#define WIFI_MAX_RETRY 5
#define LED_PIN        GPIO_NUM_2

static const char *TAG = "HTTP_DASH";
static EventGroupHandle_t wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
static int  wifi_retry = 0;
static bool led_state  = false;
static uint32_t uptime_sec = 0;

/* ================================================================
 * HTML — auto refreshes every 2 seconds
 * ================================================================ */
static const char* HTML =
    "<!DOCTYPE html><html><head>"
    "<title>ESP32 Dashboard</title>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<meta http-equiv='refresh' content='2'>"
    "<style>"
    "body{font-family:Arial;text-align:center;background:#1a1a2e;color:white;padding:20px;}"
    "h1{color:#00d4ff;}"
    ".card{background:#16213e;padding:20px;margin:12px auto;max-width:300px;border-radius:12px;}"
    ".val{font-size:2em;font-weight:bold;color:#00ff88;}"
    ".btn{padding:15px 0;width:130px;font-size:1em;border:none;"
    "border-radius:8px;cursor:pointer;font-weight:bold;margin:6px;}"
    ".on{background:#00cc44;color:white;}"
    ".off{background:#cc2200;color:white;}"
    "</style></head><body>"
    "<h1>ESP32 Dashboard</h1>"
    "<p>Altrobyte Automation Pvt Ltd</p>"
    "<div class='card'><p>Uptime</p><div class='val' id='up'>%lu sec</div></div>"
    "<div class='card'><p>Free Heap</p><div class='val'>%lu KB</div></div>"
    "<div class='card'>"
    "<p>LED: <strong>%s</strong></p>"
    "<a href='/on'> <button class='btn on' >LED ON</button></a>"
    "<a href='/off'><button class='btn off'>LED OFF</button></a>"
    "</div>"
    "</body></html>";

/* ================================================================
 * HANDLERS
 * ================================================================ */
static esp_err_t root_handler(httpd_req_t *req)
{
    char page[2048];
    snprintf(page, sizeof(page), HTML,
             uptime_sec,
             esp_get_free_heap_size() / 1024,
             led_state ? "ON" : "OFF");
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, page, strlen(page));
    return ESP_OK;
}

static esp_err_t led_on_handler(httpd_req_t *req)
{
    led_state = true;
    gpio_set_level(LED_PIN, 1);
    ESP_LOGI(TAG, "LED -> ON");
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t led_off_handler(httpd_req_t *req)
{
    led_state = false;
    gpio_set_level(LED_PIN, 0);
    ESP_LOGI(TAG, "LED -> OFF");
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

/* ================================================================
 * UPTIME TASK
 * ================================================================ */
static void uptime_task(void* arg)
{
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        uptime_sec++;
    }
}

/* ================================================================
 * START SERVER
 * ================================================================ */
static void start_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;
    httpd_start(&server, &config);

    httpd_uri_t root = { "/",    HTTP_GET, root_handler,    NULL };
    httpd_uri_t on   = { "/on",  HTTP_GET, led_on_handler,  NULL };
    httpd_uri_t off  = { "/off", HTTP_GET, led_off_handler, NULL };

    httpd_register_uri_handler(server, &root);
    httpd_register_uri_handler(server, &on);
    httpd_register_uri_handler(server, &off);

    ESP_LOGI(TAG, "Server ready!");
}

/* ================================================================
 * WI-FI
 * ================================================================ */
static void wifi_event_handler(void* arg, esp_event_base_t base,
                                int32_t event_id, void* event_data)
{
    if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START)
        esp_wifi_connect();
    else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (wifi_retry < WIFI_MAX_RETRY) { esp_wifi_connect(); wifi_retry++; }
        else xEventGroupSetBits(wifi_event_group, WIFI_FAIL_BIT);
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* e = (ip_event_got_ip_t*)event_data;
        ESP_LOGI(TAG, "IP: " IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "Open browser: http://" IPSTR, IP2STR(&e->ip_info.ip));
        wifi_retry = 0;
        xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init(void)
{
    wifi_event_group = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));
    wifi_config_t wifi_config = {
        .sta = { .ssid = WIFI_SSID, .password = WIFI_PASS,
                 .threshold.authmode = WIFI_AUTH_WPA2_PSK },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    EventBits_t bits = xEventGroupWaitBits(wifi_event_group,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
    if (bits & WIFI_FAIL_BIT) { ESP_LOGE(TAG, "WiFi failed!"); esp_restart(); }
}

/* ================================================================
 * APP MAIN
 * ================================================================ */
void app_main(void)
{
    WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);

    printf("\n========================================\n");
    printf("  HTTP Dashboard — Altrobyte\n");
    printf("  Open browser -> type ESP32 IP\n");
    printf("========================================\n\n");

    gpio_reset_pin(LED_PIN);
    gpio_set_direction(LED_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(LED_PIN, 0);

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    wifi_init();
    xTaskCreate(uptime_task, "uptime", 2048, NULL, 5, NULL);
    start_server();
}