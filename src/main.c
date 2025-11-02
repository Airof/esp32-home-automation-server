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
#include "passwd.h" // has ssid and passwd
#include "index.h" // includes all htmls ==> root_handler function
#include "driver/adc.h" //for sensors
// #include "esp_adc/adc_oneshot.h" // better version
#include "esp_netif.h"
// #include "esp_websocket.h" the web socket files are in http servers



//--------------------needed for VPS-------------------------------
// #include "freertos/FreeRTOS.h"
// #include "freertos/task.h"
// #include "esp_wifi.h"
// #include "esp_event.h"
// #include "nvs_flash.h"
// #include "esp_websocket_client.h" // needs arduino framework?


//for getting sockets and IP of the client 
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "nvs.h" //setting the port
#define DEFAULT_HTTP_PORT 80
#define NVS_NAMESPACE "server_config"

//---- Configuration -------------------------------------------------------
#define TAG "HTTP_SERVER"

// WiFi credentials (replace with your network details)
// #define WIFI_SSID     "SSID"
// #define WIFI_PASSWORD "PASSWORD"
// then remove line 13 or use include/sample_pass.h 


// GPIO for the light (e.g., for a relay or LED)
#define LIGHT_GPIO GPIO_NUM_2

// PWM fan output configuration using LEDC
#define PWM_FAN_CHANNEL  LEDC_CHANNEL_0
#define PWM_FAN_TIMER    LEDC_TIMER_0
#define PWM_FAN_GPIO     GPIO_NUM_18  // Connect your PWM fan control here
#define PWM_FAN_FREQ_HZ  25000        // Frequency in Hz
// We choose a 13-bit resolution: duty can be 0 to 8191.
#define SENSOR_GPIO ADC1_CHANNEL_6  // GPIO34 is ADC1_CH6
#define SENSOR_BUZZER    GPIO_NUM_16


static void log_request(httpd_req_t *req);
static void get_client_ip(httpd_req_t *req, char *ip_str, size_t ip_len);

//------http handler---------------------------------------------------------
static esp_err_t not_found_handler(httpd_req_t *req)
{
    log_request(req); // Log the incoming request
    ESP_LOGW(TAG, "404 Not Found: %s", req->uri);
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, error_404_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t root_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, index_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t redirect_handler(httpd_req_t *req)
{
    log_request(req); // Log the incoming request
    ESP_LOGI(TAG, "Redirecting to /home (302 Found)");
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/home");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t light_handler(httpd_req_t *req)
{
    char buf[32]; // increased size = 4
    if (httpd_req_get_url_query_str(req, buf, sizeof(buf)) == ESP_OK) {
        char state_str[8];
        if (httpd_query_key_value(buf, "state", state_str, sizeof(state_str)) == ESP_OK) {
            int state = atoi(state_str);
            gpio_set_level(LIGHT_GPIO, state ? 1 : 0);
            ESP_LOGI(TAG, "Light turned %s", state ? "ON" : "OFF");
        } else {
            ESP_LOGW(TAG, "Missing state query param");
        }
    } else {
        ESP_LOGW(TAG, "No query string received");
    }
    httpd_resp_sendstr(req, "OK");
    return ESP_OK;
}

static esp_err_t fan_handler(httpd_req_t *req)
{
    // get ?speed=...
    char buf[32];
    if (httpd_req_get_url_query_str(req, buf, sizeof(buf)) == ESP_OK) {
        char speed_str[4];
        if (httpd_query_key_value(buf, "speed", speed_str, sizeof(speed_str)) == ESP_OK) {
            int sp = atoi(speed_str);
            sp = sp < 0 ? 0 : (sp > 7 ? 7 : sp);
            // int duty = (8191 * sp) / 7;
            // ledc_set_duty(LEDC_LOW_SPEED_MODE, PWM_FAN_CHANNEL, duty);

            ledc_set_duty(LEDC_LOW_SPEED_MODE, PWM_FAN_CHANNEL, sp);
            ledc_update_duty(LEDC_LOW_SPEED_MODE, PWM_FAN_CHANNEL);
            ESP_LOGI(TAG, "Fan speed set to %d (scale 0-7)", sp);
        }
    }
    httpd_resp_sendstr(req, "OK");
    return ESP_OK;
}

static esp_err_t sensor_handler(httpd_req_t *req)
{
    int val = adc1_get_raw(SENSOR_GPIO); // read sensor
    //uncomment the line to print the value is console 
    // ESP_LOGI(TAG, "Sensor raw value: %d", val); // Log the value
    char response[32];
    snprintf(response, sizeof(response), "{\"value\": %d}", val); // JSON format
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, response);
    return ESP_OK;
}


//----Register URI--------------------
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
    .uri       = "/*",               // Wildcard to catch all unmatched routes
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
    
    // Start the httpd server
    if (httpd_start(&server, &config) == ESP_OK) {
        // Register URI handlers
        httpd_register_uri_handler(server, &root_uri);
        httpd_register_uri_handler(server, &redirect_uri);
        httpd_register_uri_handler(server, &light_uri);
        httpd_register_uri_handler(server, &fan_uri);    
        httpd_register_uri_handler(server, &sensor_uri);    
        httpd_register_uri_handler(server, &not_found_uri); // open 404 page if no wildcard found
        ESP_LOGI(TAG, "HTTP Server started");
        return server;
    }
    ESP_LOGE(TAG, "Error starting HTTP Server!");         
    return NULL;
}

//---- Globals-------------------------------------------------------------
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
    // 1) TCP/IP & event loop
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    // 2) Register our event handlers
    //    - on_got_ip: when DHCP gives us an address
    //    - on_wifi_disconnect: if we ever drop the AP
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP,
        &on_got_ip,       // your existing handler
        NULL, NULL
    ));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
        &on_wifi_disconnect,
        NULL, NULL
    ));

    // 3) Wi-Fi driver setup
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    // 4) Configure SSID / password
    wifi_config_t wcfg = {
        .sta = {
            .ssid     = WIFI_SSID,
            .password = WIFI_PASSWORD,
            // .threshold or .pmf_cfg can go here if you need
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wcfg));

    // 5) Start & connect
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_connect());
    ESP_LOGI(TAG, "Connecting to WiFi SSID \"%s\"…", WIFI_SSID);
}

static void wifi_init_softap(void) {
    // 1) TCP/IP stack and default event loop
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();  // Create default AP interface

    // 2) Initialize Wi-Fi driver
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));

    // 3) Configure the Access Point
    wifi_config_t ap_config = {
        .ap = {
            .ssid = WIFI_SSID,
            .ssid_len = strlen(WIFI_SSID),
            .password = WIFI_PASSWORD,
            .max_connection = 4,
            .authmode = WIFI_AUTH_WPA_WPA2_PSK
        },
    };

    if (strlen(WIFI_PASSWORD) == 0) {
        ap_config.ap.authmode = WIFI_AUTH_OPEN;  // Open network if no password
    }

    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_config));

    // 4) Start Wi-Fi
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "ESP32 running as AP with SSID: %s", WIFI_SSID);

    start_webserver();

    // log the AP INFO
    esp_netif_ip_info_t ip_info;
    esp_netif_t *ap_netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    ESP_ERROR_CHECK(esp_netif_get_ip_info(ap_netif, &ip_info));
    ESP_LOGI(TAG, "Access Point IP: " IPSTR, IP2STR(&ip_info.ip));


}


//------ Utility Functions ( LOG )-------------------------------------------------
static void log_request(httpd_req_t *req) {
    char client_ip[32];
    get_client_ip(req, client_ip, sizeof(client_ip));
    ESP_LOGI(TAG, "Request: %s %s from %s", http_method_str(req->method), req->uri, client_ip);
}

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



//---- Main Application ---------------------------------------------------
static void loop(void);

void app_main(void)
{
    // Initialize NVS, required for WiFi
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    // Initialize WiFi in Station mode
    // wifi_init_sta();
    // Initialize WiFi in Access point mode
    wifi_init_softap();

    // Configure GPIO for light control
    gpio_reset_pin(LIGHT_GPIO);
    gpio_set_direction(LIGHT_GPIO, GPIO_MODE_OUTPUT);
    // Configure GPIO for light control    
    gpio_reset_pin(SENSOR_BUZZER);
    gpio_set_direction(SENSOR_BUZZER, GPIO_MODE_OUTPUT);


    // Configure LEDC (PWM) for controlling the fan speed
    ledc_timer_config_t ledc_timer = {
        .speed_mode       = LEDC_LOW_SPEED_MODE,
        .timer_num        = PWM_FAN_TIMER,
        // .duty_resolution  = LEDC_TIMER_13_BIT, // 13-bit resolution (0-8191)
        .duty_resolution = LEDC_TIMER_3_BIT, // set the fan speed changes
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
        .duty           = 0, // Start with fan off (duty = 0)
        .hpoint         = 0
    };
    ledc_channel_config(&ledc_channel);
    //get data for  sensor
    adc1_config_width(ADC_WIDTH_BIT_12); // 0-4095
    adc1_config_channel_atten(SENSOR_GPIO, ADC_ATTEN_DB_11); // better range


    // Start the HTTP web server
    // start_webserver(); //==> sent to on_got_ip()

    loop();
}

static void loop(void){
    while (true)
    {
        // Read the sensor value
        int sensor_value = adc1_get_raw(SENSOR_GPIO);

        // Log the sensor value 0 for < 500 and 1 for > 500
        // ESP_LOGI(TAG, "Sensor value: %d", sensor_value); 
        // ESP_LOGI(TAG, "Sensor value: %d, Buzzer state: %d", sensor_value, sensor_value > 500 ? 1 : 0);
        // gpio_set_level(SENSOR_BUZZER, 1);
        if (sensor_value > 500) {
            gpio_set_level(SENSOR_BUZZER, 1);
        } else {
            gpio_set_level(SENSOR_BUZZER, 0);  
        }
 
        vTaskDelay(100 / portTICK_PERIOD_MS);  // 100ms delay 
    }

}