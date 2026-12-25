/* BTHome v2: sensor values in a Bluetooth advertisement, as Home Assistant and
   others read them without pairing. Writes them and reads them.
       lap_bthome_t b;
       lap_bthome_begin(&b);
       lap_bthome_put(&b, LAP_BTH_TEMPERATURE, 21.5);      // degrees Celsius
       lap_bthome_put(&b, LAP_BTH_BATTERY, 87);
       advert.data_len = lap_bthome_advert(&b, advert.data);    // for lap_ble_advertise
   Give every new set of values a new LAP_BTH_PACKET, or a receiver may take it
   for the old one. Not encrypted: anybody near can read it, and imitate it. */
#ifndef LAP_BTHOME_H
#define LAP_BTHOME_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define LAP_BTHOME_UUID 0xFCD2
#define LAP_BTHOME_MAX 24                       /* what 31 bytes have left */
enum { LAP_BTH_PACKET = 0x00, LAP_BTH_BATTERY = 0x01, LAP_BTH_TEMPERATURE = 0x02, LAP_BTH_HUMIDITY = 0x03,
       LAP_BTH_PRESSURE = 0x04 /* hPa */, LAP_BTH_VOLTAGE = 0x0C, LAP_BTH_CHARGING = 0x16, LAP_BTH_MOVING = 0x22,
       LAP_BTH_BUTTON = 0x3A /* 0 nothing, 1 press, 2 double, 4 long */ };
typedef struct { uint8_t d[LAP_BTHOME_MAX]; int n; } lap_bthome_t;
void lap_bthome_begin(lap_bthome_t *b);
/* False for an id it does not know, a value that does not fit it, or no room.
   The order does not matter, it sorts them as the format asks. */
bool lap_bthome_put(lap_bthome_t *b, int id, double value);
/* The whole advertisement, flags and all; its length. */
int lap_bthome_advert(const lap_bthome_t *b, uint8_t out[31]);

typedef struct { uint8_t id, at, bytes, places; bool yes_no; double value; const char *name, *unit; } lap_bthome_value_t;
/* One value after the other from service data behind the UUID; *at starts at 0.
   False at the end, at an id it does not know, or when it is encrypted. */
bool lap_bthome_next(const uint8_t *d, int n, int *at, lap_bthome_value_t *out);
#ifdef __cplusplus
}
#endif
#endif
