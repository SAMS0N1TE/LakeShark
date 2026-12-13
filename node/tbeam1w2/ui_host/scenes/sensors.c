/* SENSORS host scenes (app_render.py sensors): the view filled as decodes fill it */
#include "napp.h"
#include "app_host.h"
#include "s4_view.h"

static void add(lr433_class_t cls, const char *model, const char *id, int ch, double v, const char *unit, int rssi10)
{
    s4_lock();
    const unsigned i = S4.device_count++;
    s4_device_t *d = &S4.devices[i];
    memset(d, 0, sizeof(*d));
    d->cls = cls; strcpy(d->model, model); strcpy(d->id, id); d->channel = (int8_t)ch; d->value = v;
    strcpy(d->unit, unit); d->rssi = (int16_t)rssi10; d->count = 1 + i; d->first_ms = d->last_ms = host_ms(); d->battery = 1;
    S4.recent[S4.head].device = i; S4.recent[S4.head].ms = host_ms();
    S4.head = (S4.head + 1) % S4_RECENT; if(S4.count < S4_RECENT) S4.count++;
    S4.change++;
    s4_unlock();
}

void scene(void)
{
    host_set_ms(40000);
    host_shot("01_live_idle");
    s4_lock(); S4.running = true; S4.current = 3; S4.sessions[3].rssi_now = -1080; S4.sessions[3].bursts = 14; S4.sessions[3].decoded = 3; S4.sessions[3].undecoded = 11; S4.sessions[3].last_burst_ms = 38000; s4_unlock();
    add(LR433_SENSOR, "Acurite-Tower", "11478", 'A', 21.4, "C", -742);
    add(LR433_REMOTE, "EV1527", "5A3C1", -1, 4, "button", -615);
    host_run("", 300, 30);
    add(LR433_TPMS, "Schrader", "1B2C3D4", -1, 227.5, "kPa", -884);
    host_run("02_flip", 500, 30);
    host_shot("03_live");
    host_key(UI_RIGHT);
    host_shot("04_devices");
    host_key(UI_RIGHT);
    host_shot("05_sessions");
}
