#include <cstring>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "nvs_flash.h"

#include "mcp_server.h"
#include "mcp_tools.h"
#include "task_runtime.h"
#include "driver_registry.h"

static const char *TAG = "physagent";

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
#define WIFI_MAX_RETRY     10

static EventGroupHandle_t s_wifi_eg;
static int s_retry_num = 0;

// ── WiFi ──────────────────────────────────────────────────────────────────────

static void wifi_event_handler(void *arg, esp_event_base_t base,
                                int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        task_runtime_notify_wifi_disconnected();
        if (s_retry_num < WIFI_MAX_RETRY) {
            esp_wifi_connect();
            s_retry_num++;
            ESP_LOGW(TAG, "WiFi retry %d/%d", s_retry_num, WIFI_MAX_RETRY);
        } else {
            xEventGroupSetBits(s_wifi_eg, WIFI_FAIL_BIT);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "IP: " IPSTR, IP2STR(&ev->ip_info.ip));
        s_retry_num = 0;
        task_runtime_notify_wifi_connected();
        xEventGroupSetBits(s_wifi_eg, WIFI_CONNECTED_BIT);
    }
}

static bool wifi_init_sta(void)
{
    s_wifi_eg = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_instance_t h1, h2;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID,    &wifi_event_handler, nullptr, &h1));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT,   IP_EVENT_STA_GOT_IP, &wifi_event_handler, nullptr, &h2));

    wifi_config_t wcfg = {};
    strncpy((char *)wcfg.sta.ssid,     CONFIG_EXAMPLE_WIFI_SSID,
            sizeof(wcfg.sta.ssid) - 1);
    strncpy((char *)wcfg.sta.password, CONFIG_EXAMPLE_WIFI_PASS,
            sizeof(wcfg.sta.password) - 1);
    wcfg.sta.threshold.authmode  = WIFI_AUTH_WPA2_PSK;
    wcfg.sta.pmf_cfg.capable     = true;
    wcfg.sta.pmf_cfg.required    = false;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wcfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Connecting to %s...", CONFIG_EXAMPLE_WIFI_SSID);

    EventBits_t bits = xEventGroupWaitBits(s_wifi_eg,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
    return (bits & WIFI_CONNECTED_BIT) != 0;
}

// ── Watchdog task (Core 1, priority 7) ───────────────────────────────────────
// Highest priority on Core 1. Monitors connection state.
// Future: if no client for >5s, drive HAL to safe state.

static void watchdog_task(void *pvParameters)
{
    ESP_LOGI(TAG, "Watchdog running on Core %d", xPortGetCoreID());
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        ESP_LOGD(TAG, "Watchdog tick — heap free: %lu B",
                 (unsigned long)esp_get_free_heap_size());
    }
}

// ── Tasks ─────────────────────────────────────────────────────────────────────

static EventGroupHandle_t s_boot_eg;

static void wifi_task(void *pvParameters)
{
    bool ok = wifi_init_sta();
    if (!ok) {
        ESP_LOGE(TAG, "WiFi failed — halting");
        vTaskDelete(nullptr);
        return;
    }
    xEventGroupSetBits(s_boot_eg, WIFI_CONNECTED_BIT);
    while (true) vTaskDelay(pdMS_TO_TICKS(10000));
}

// ── Entry point ───────────────────────────────────────────────────────────────

extern "C" void app_main(void)
{
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs);

    ESP_LOGI(TAG, "PhysAgent Core v0.1.0 booting...");

    s_boot_eg = xEventGroupCreate();

    // Core 0 — WiFi task (priority 5)
    xTaskCreatePinnedToCore(wifi_task, "wifi_task", 6144,
                             nullptr, 5, nullptr, 0);

    // Wait for IP before opening the MCP port.
    xEventGroupWaitBits(s_boot_eg, WIFI_CONNECTED_BIT,
                        pdFALSE, pdTRUE, portMAX_DELAY);

    // Driver registry — register every MCP tool family
    driver_registry_init();

    // Core 0 — MCP server task (priority 4, spawned inside httpd)
    ESP_ERROR_CHECK(mcp_server_start());

    // Task Runtime — loads persisted tasks from NVS and restarts them
    ESP_ERROR_CHECK(task_runtime_init());

    // Core 1 — HAL executor task (priority 6)
    xTaskCreatePinnedToCore(mcp_tools_executor_task, "hal_executor", 8192,
                             nullptr, 6, nullptr, 1);

    // Core 1 — Watchdog task (priority 7)
    xTaskCreatePinnedToCore(watchdog_task, "watchdog", 2048,
                             nullptr, 7, nullptr, 1);

    ESP_LOGI(TAG, "All tasks started. System ready.");
}
