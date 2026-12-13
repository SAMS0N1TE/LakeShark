/* L76K GPS on UART1 (module TXD -> GPIO5, RXD <- GPIO6, WAKE GPIO16, 9600
 * baud). GGA gives fix, satellites, HDOP and altitude; RMC gives the UTC
 * time. The node's own position tags wardrive lines when the P4 has none. */
#include "node.h"
#include "node_map.h"
#include "node_napp.h"
#include "esp_timer.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define GPS_UART UART_NUM_1
#define GPS_RX 5
#define GPS_TX 6
#define GPS_WAKE 16

static volatile uint64_t utc_at;   /* when the last RMC line set V.utc and V.date */
uint64_t gps_utc_at_us(void) { return utc_at; }
static portMUX_TYPE place_mux = portMUX_INITIALIZER_UNLOCKED;
static struct { int32_t lat, lon; int64_t at; } place;

bool gps_place(int32_t *lat, int32_t *lon)
{
    portENTER_CRITICAL(&place_mux);
    const int64_t at = place.at;
    *lat = place.lat; *lon = place.lon;
    portEXIT_CRITICAL(&place_mux);
    return at && esp_timer_get_time() - at < 5000000;
}

static double nmea_deg(const char *f, const char *hemi)
{
    if(!f || !*f) return 0;
    const double v = atof(f);
    const int d = (int)(v / 100);
    double deg = d + (v - d * 100) / 60.0;
    if(hemi && (*hemi == 'S' || *hemi == 'W')) deg = -deg;
    return deg;
}

static int fields(char *s, char **f, int max)
{
    int n = 0;
    f[n++] = s;
    for(; *s && n < max; s++) {
        if(*s == ',' || *s == '*') { *s = 0; f[n++] = s + 1; }
    }
    return n;
}

static bool checksum_ok(const char *s)
{
    const char *star = strchr(s, '*');
    if(!star || s[0] != '$') return false;
    uint8_t c = 0;
    for(const char *p = s + 1; p < star; p++) c ^= (uint8_t)*p;
    return strtoul(star + 1, NULL, 16) == c;
}

static uint16_t minute_of_day(const char *utc)
{
    if(strspn(utc, "0123456789") < 6) return UINT16_MAX;
    const unsigned hour = (utc[0] - '0') * 10 + utc[1] - '0';
    const unsigned minute = (utc[2] - '0') * 10 + utc[3] - '0';
    return hour < 24 && minute < 60 ? hour * 60 + minute : UINT16_MAX;
}

static void sentence(char *s)
{
    if(!checksum_ok(s)) return;
    char *f[24];
    const int n = fields(s, f, 24);
    if(n < 4) return;
    const char *id = f[0] + 3; /* skip "$GN"/"$GP" */
    if(!strcmp(id, "GSV")) {   /* satellites in view; GPGSV and BDGSV each count their own */
        static uint8_t gp, bd, gl;
        const uint8_t v = (uint8_t)atoi(f[3]);
        if(f[0][1] == 'G' && f[0][2] == 'P') gp = v;
        else if(f[0][1] == 'B' || f[0][2] == 'B') bd = v;
        else gl = v;
        V.gps_view = (uint8_t)(gp + bd + gl);
        return;
    }
    if(n < 10) return;
    if(!strcmp(id, "GGA") && n >= 10) {
        const int q = atoi(f[6]);
        V.gps_sats = (uint8_t)atoi(f[7]);
        V.gps_hdop = (float)atof(f[8]);
        if(q > 0) {
            V.lat = nmea_deg(f[2], f[3]);
            V.lon = nmea_deg(f[4], f[5]);
            V.alt = (float)atof(f[9]);
        }
        V.gps_fix = q > 0;
        const int32_t lat = (int32_t)lround(V.lat * 1e6), lon = (int32_t)lround(V.lon * 1e6);
        const int64_t at = q > 0 ? esp_timer_get_time() : 0;
        portENTER_CRITICAL(&place_mux);
        place.lat = lat; place.lon = lon; place.at = at;
        portEXIT_CRITICAL(&place_mux);
        map_fix(q > 0, (map_place_t){lat, lon}, (uint32_t)(esp_timer_get_time() / 1000),
                minute_of_day(f[1]));
    } else if(!strcmp(id, "RMC") && strlen(f[1]) >= 6) {
        utc_at = 0;   /* napp_utc reads the three together: 0 while they change */
        snprintf(V.utc, sizeof(V.utc), "%.2s:%.2s:%.2s", f[1], f[1] + 2, f[1] + 4);
        if(strlen(f[9]) >= 6) snprintf(V.date, sizeof(V.date), "20%.2s-%.2s-%.2s", f[9] + 4, f[9] + 2, f[9]);
        utc_at = (uint64_t)esp_timer_get_time();
        if(f[2][0] == 'A') { V.gps_kmh = (float)atof(f[7]) * 1.852f; V.gps_course = (float)atof(f[8]); }
        else V.gps_kmh = 0;
    }
}

static void gps_task(void *arg)
{
    (void)arg;
    char line[128];
    unsigned n = 0;
    for(;;) {
        uint8_t b[64];
        const int got = uart_read_bytes(GPS_UART, b, sizeof(b), pdMS_TO_TICKS(200));
        for(int i = 0; i < got; i++) {
            const char c = (char)b[i];
            if(c == '$') n = 0;
            if(c == '\r' || c == '\n') {
                if(n) { line[n] = 0; napp_nmea_line(line); sentence(line); n = 0; }
            } else if(n < sizeof(line) - 1) {
                line[n++] = c;
            }
        }
    }
}

void gps_init(void)
{
    gpio_config(&(gpio_config_t){.pin_bit_mask = 1ULL << GPS_WAKE, .mode = GPIO_MODE_OUTPUT});
    gpio_set_level(GPS_WAKE, 1);
    uart_config_t c = {.baud_rate = 9600, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                       .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
                       .source_clk = UART_SCLK_DEFAULT};
    if(uart_driver_install(GPS_UART, 2048, 0, 0, NULL, 0) != ESP_OK) return;
    uart_param_config(GPS_UART, &c);
    uart_set_pin(GPS_UART, GPS_TX, GPS_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    xTaskCreatePinnedToCore(gps_task, "node_gps", 3072, NULL, 3, NULL, 0);
}
