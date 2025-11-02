#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_err.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_netif.h"
#include "passwd.h"
#include "index.h"
#include "driver/adc.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

//---- Configuration -------------------------------------------------------
#define TAG "HTTP_SERVER"
#define LIGHT_GPIO GPIO_NUM_2
#define PWM_FAN_CHANNEL LEDC_CHANNEL_0
#define PWM_FAN_TIMER LEDC_TIMER_0
#define PWM_FAN_GPIO GPIO_NUM_18
#define PWM_FAN_FREQ_HZ 25000
#define SENSOR_GPIO ADC1_CHANNEL_6

//------ Utility Functions -------------------------------------------------
static void get_client_ip(httpd_req_t *req, char *ip_str, size_t ip_len) {
    struct sockaddr_in6 addr;
    socklen_t addr_size = sizeof(addr);
    int sock = httpd_req_to_sockfd(req);

    if (getpeername(sock, (struct sockaddr *)&addr, &addr_size) == 0) {
        if (addr.sin6_family == AF_INET) {
            struct sockaddr_in *addr4 = (struct sockaddr_in *)&addr;
            inet_ntoa_r(addr4->sin_addr, ip_str, ip_len);
        } else {
            snprintf(ip_str, ip_len, "IPv6 not supported");
        }
    } else {
        snprintf(ip_str, ip_len, "Unknown");
    }
}

static void log_request(httpd_req_t *req) {
    char client_ip[32];
    get_client_ip(req, client_ip, sizeof(client_ip));
    ESP_LOGI(TAG, "Request: %s %s from %s", httpd_method_to_string(req->method), req->uri, client_ip);
}

//------ HTTP Handlers -----------------------------------------------------
static esp_err_t not_found_handler(httpd_req_t *req)
{
    log_request(req);
    ESP_LOGW(TAG, "404 Not Found: %s", req->uri);
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, error_404_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t root_handler(httpd_req_t *req)
{
    log_request(req);
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, index_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t redirect_handler(httpd_req_t *req)
{
    log_request(req);
    ESP_LOGI(TAG, "Redirecting to /home (302 Found)");
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/home");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t light_handler(httpd_req_t *req)
{
    log_request(req);
    char buf[32];
    if (httpd_req_get_url_query_str(req, buf, sizeof(buf)) == ESP_OK) {
        char state_str[8];
        if (httpd_query_key_value(buf, "state", state_str, sizeof(state_str)) == ESP_OK) {
            int state = atoi(state_str);
            gpio_set_level(LIGHT_GPIO, state ? 1 : 0);
            ESP_LOGI(TAG, "Light turned %s", state ? "ON" : "OFF");
            httpd_resp_sendstr(req, "OK");
        } else {
            ESP_LOGW(TAG, "400 Bad Request: Missing state query param");
            httpd_resp_set_status(req, "400 Bad Request");
            httpd_resp_sendstr(req, "Missing state parameter");
        }
    } else {
        ESP_LOGW(TAG, "400 Bad Request: No query string received");
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "Invalid query string");
    }
    return ESP_OK;
}

static esp_err_t fan_handler(httpd_req_t *req)
{
    log_request(req);
    char buf[32]; // Increased size to prevent buffer overflow
    if (httpd_req_get_url_query_str(req, buf, sizeof(buf)) == ESP_OK) {
        char speed_str[4];
        if (httpd_query_key_value(buf, "speed", speed_str, sizeof(speed_str)) == ESP_OK) {
            int sp = atoi(speed_str);
            sp = sp < 0 ? 0 : (sp > 7 ? 7 : sp);
            ledc_set_duty(LEDC_LOW_SPEED_MODE, PWM_FAN_CHANNEL, sp);
            ledc_update_duty(LEDC_LOW_SPEED_MODE, PWM_FAN_CHANNEL);
            ESP_LOGI(TAG, "Fan speed set to %d (scale 0-7)", sp);
            httpd_resp_sendstr(req, "OK");
        } else {
            ESP_LOGW(TAG, "400 Bad Request: Missing speed query param");
            httpd_resp_set_status(req, "400 Bad Request");
            httpd_resp_sendstr(req, "Missing speed parameter");
        }
    } else {
        ESP_LOGW(TAG, "400 Bad Request: No query string received");
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "Invalid query string");
    }
    return ESP_OK;
}

static esp_err_t sensor_handler(httpd_req_t *req)
{
    log_request(req);
    int val = adc1_get_raw(SENSOR_GPIO);
    if (val < 0) {
        ESP_LOGE(TAG, "ADC read error");
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "ADC read error");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Sensor raw value: %d", val);
    char response[32];
    snprintf(response, sizeof(response), "{\"value\": %d}", val);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, response);
    return ESP_OK;
}

//---- Register URI --------------------
static const httpd_uri_t root_uri = {
    .uri       = "/home",
    .method    = HTTP_GET,
    .handler   = root_handler,
    .user_ctx  = NULL
};

static const httpd_uri_t redirect_uri = {
    .uri       = "/",
    .method    = HTTP_GET,
    .handler   = redirect_handler,
    .user_ctx  = NULL
};

static const httpd_uri_t light_uri = {
    .uri       = "/light",
    .method    = HTTP_GET,
    .handler   = light_handler,
    .user_ctx  = NULL
};

static const httpd_uri_t fan_uri = {
    .uri       = "/fan",
    .method    = HTTP_GET,
    .handler   = fan_handler,
    .user_ctx  = NULL
};

static const httpd_uri_t not_found_uri = {
    .uri       = "/*",
    .method    = HTTP_GET,
    .handler   = not_found_handler,
    .user_ctx  = NULL
};

static const httpd_uri_t sensor_uri = {
    .uri       = "/sensor",
    .method    = HTTP_GET,
    .handler   = sensor_handler,
    .user_ctx  = NULL
};

//---- Start HTTP Server ---------------------------------------------------
static httpd_handle_t start_webserver(void)
{
    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    config.uri_match_fn = httpd_uri_match_wildcard;
    
    // Start the httpd server with retry
    for (int i = 0; i < 3; i++) {
        if (httpd_start(&server, &config) == ESP_OK) {
            httpd_register_uri_handler(server, &root_uri);
            httpd_register_uri_handler(server, &redirect_uri);
            httpd_register_uri_handler(server, &light_uri);
            httpd_register_uri_handler(server, &fan_uri);
            httpd_register_uri_handler(server, &sensor_uri);
            httpd_register_uri_handler(server, &not_found_uri); // Fixed typo
            ESP_LOGI(TAG, "HTTP Server started");
            return server;
        }
        ESP_LOGE(TAG, "Error starting HTTP Server! Retrying (%d/3)...", i + 1);
        vTaskDelay(1000 / portTICK_PERIOD_MS); // Wait 1 second before retry
    }
    ESP_LOGE(TAG, "Failed to start HTTP Server after 3 attempts!");
    return NULL;
}

//---- Globals -------------------------------------------------------------
static httpd_handle_t server = NULL;

//-------- EVENT HANDLER -------------------------------------------------
static void on_got_ip(void* arg, esp_event_base_t base, int32_t id, void* data) {
    ip_event_got_ip_t* event = data;
    ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
    if (!server) {
        server = start_webserver();
    }
}

//---- WiFi Initialization -----------------------------------------------
static void on_wifi_disconnect(void* arg, esp_event_base_t base, int32_t id, void* data) {
    ESP_LOGW(TAG, "WiFi disconnected, trying to reconnect...");
    esp_wifi_connect();
}

static void wifi_init_sta(void) {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP,
        &on_got_ip,
        NULL, NULL
    ));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
        &on_wifi_disconnect,
        NULL, NULL
    ));

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    wifi_config_t wcfg = {
        .sta = {
            .ssid     = WIFI_SSID,
            .password = WIFI_PASSWORD,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wcfg));

    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_connect());
    ESP_LOGI(TAG, "Connecting to WiFi SSID \"%s\"…", WIFI_SSID);
}

//---- Main Application ---------------------------------------------------
void app_main(void)
{
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    wifi_init_sta();

    gpio_reset_pin(LIGHT_GPIO);
    gpio_set_direction(LIGHT_GPIO, GPIO_MODE_OUTPUT);

    ledc_timer_config_t ledc_timer = {
        .speed_mode       = LEDC_LOW_SPEED_MODE,
        .timer_num        = PWM_FAN_TIMER,
        .duty_resolution  = LEDC_TIMER_3_BIT,
        .freq_hz          = PWM_FAN_FREQ_HZ,
        .clk_cfg          = LEDC_AUTO_CLK
    };
    ledc_timer_config(&ledc_timer);

    ledc_channel_config_t ledc_channel = {
        .speed_mode     = LEDC_LOW_SPEED_MODE,
        .channel        = PWM_FAN_CHANNEL,
        .timer_sel      = PWM_FAN_TIMER,
        .intr_type      = LEDC_INTR_DISABLE,
        .gpio_num       = PWM_FAN_GPIO,
        .duty           = 0,
        .hpoint         = 0
    };
    ledc_channel_config(&ledc_channel);

    adc1_config_width(ADC_WIDTH_BIT_12);
    adc1_config_channel_atten(SENSOR_GPIO, ADC_ATTEN_DB_11);
}


#ifndef INDEX_HTML_H
#define INDEX_HTML_H

const char index_html[] =
"<!DOCTYPE html>\n"
"<html>\n"
"<head>\n"
"  <meta charset=\"UTF-8\">\n"
"  <title>ESP32</title>\n"
"  <style>\n"
"    body { font-family: Arial; text-align: center; margin-top: 50px; }\n"
"    #toggleBtn { background-color: grey; color: white; padding: 15px 32px; font-size: 16px; border: none; cursor: pointer; }\n"
"    input[type='number'] { padding: 10px; font-size: 16px; width: 100px; margin-top: 20px; }\n"
"    #sensorVal { font-size: 20px; margin-top: 20px; }\n"
"  </style>\n"
"</head>\n"
"<body>\n"
"  <h1>ESP32 Web Control</h1>\n"
"  <button id=\"toggleBtn\" onclick=\"toggleLamp()\">OFF</button><br><br>\n"
"  <input type=\"number\" id=\"speedInput\" min=\"0\" max=\"7\" placeholder=\"Fan speed (0-7)\">\n"
"  <button onclick=\"setFanSpeed()\">Set Speed</button><br><br>\n"
"  <button onclick=\"getSensor()\">Get Sensor</button>\n"
"  <p id=\"sensorVal\">Sensor value: --</p>\n"
"  <script>\n"
"    let isLampOn = false;\n"
"    function toggleLamp() {\n"
"      isLampOn = !isLampOn;\n"
"      const btn = document.getElementById('toggleBtn');\n"
"      btn.style.backgroundColor = isLampOn ? 'orange' : 'grey';\n"
"      btn.innerText = isLampOn ? 'ON' : 'OFF';\n"
"      fetch(`http://${window.location.hostname}/light?state=${isLampOn?1:0}`)\n"
"        .catch(err => console.error('Light control error:', err));\n"
"    }\n"
"    function setFanSpeed() {\n"
"      const speed = parseInt(document.getElementById('speedInput').value);\n"
"      if (speed >= 0 && speed <= 7) {\n"
"        fetch(`http://${window.location.hostname}/fan?speed=${speed}`)\n"
"          .catch(err => console.error('Fan control error:', err));\n"
"      } else {\n"
"        alert('Speed must be between 0 and 7');\n"
"      }\n"
"    }\n"
"    function getSensor() {\n"
"      console.log('Fetching sensor data...');\n"
"      fetch('/sensor')\n"
"        .then(res => {\n"
"          if (!res.ok) throw new Error('HTTP error: ' + res.status);\n"
"          return res.json();\n"
"        })\n"
"        .then(data => {\n"
"          console.log('Sensor data received:', data);\n"
"          document.getElementById('sensorVal').innerText = 'Sensor value: ' + data.value;\n"
"        })\n"
"        .catch(err => {\n"
"          console.error('Sensor fetch error:', err);\n"
"          document.getElementById('sensorVal').innerText = 'Sensor error';\n"
"        });\n"
"    }\n"
"    setInterval(getSensor, 5000);\n"
"  </script>\n"
"</body>\n"
"</html>\n";

const char error_404_html[] =
"<!DOCTYPE html>\n"
"<html lang=\"en\">\n"
"<head>\n"
"  <meta charset=\"UTF-8\">\n"
"  <title>404 Not Found</title>\n"
"  <style>\n"
"    body {\n"
"      background-color: #f8f9fa;\n"
"      font-family: 'Segoe UI', Tahoma, Geneva, Verdana, sans-serif;\n"
"      display: flex;\n"
"      align-items: center;\n"
"      justify-content: center;\n"
"      height: 100vh;\n"
"      margin: 0;\n"
"    }\n"
"    .container {\n"
"      text-align: center;\n"
"    }\n"
"    h1 {\n"
"      font-size: 80px;\n"
"      margin-bottom: 10px;\n"
"      color: #ff6f61;\n"
"    }\n"
"    p {\n"
"      font-size: 24px;\n"
"      color: #555;\n"
"    }\n"
"    a {\n"
"      text-decoration: none;\n"
"      background-color: #007bff;\n"
"      color: white;\n"
"      padding: 12px 24px;\n"
"      border-radius: 5px;\n"
"      margin-top: 20px;\n"
"      display: inline-block;\n"
"      font-size: 16px;\n"
"      transition: background-color 0.3s ease;\n"
"    }\n"
"    a:hover {\n"
"      background-color: #0056b3;\n"
"    }\n"
"  </style>\n"
"</head>\n"
"<body>\n"
"  <div class=\"container\">\n"
"    <h1>404</h1>\n"
"    <p>Oops! The page you're looking for can't be found.</p>\n"
"    <a href=\"/home\">Go Back Home</a>\n"
"  </div>\n"
"</body>\n"
"</html>\n";

#endif