/* L76K GPS on UART1 (module TXD -> GPIO5, RXD <- GPIO6, WAKE GPIO16, 9600
 * baud). GGA gives fix, satellites, HDOP and altitude; RMC gives the UTC
 * time. The node's own position tags wardrive lines when the P4 has none. */
#include "node.h"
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

static void sentence(char *s)
{
    if(!checksum_ok(s)) return;
    char *f[24];
    const int n = fields(s, f, 24);
    if(n < 10) return;
    const char *id = f[0] + 3; /* skip "$GN"/"$GP" */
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
    } else if(!strcmp(id, "RMC") && strlen(f[1]) >= 6) {
        snprintf(V.utc, sizeof(V.utc), "%.2s:%.2s:%.2s", f[1], f[1] + 2, f[1] + 4);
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
                if(n) { line[n] = 0; sentence(line); n = 0; }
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
