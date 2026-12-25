/* Only LR433 is registered; the chip accepts sessions and receives nothing. */
#define ls_lora_caps sensor_fixture_caps
#include "../shims/ls_exp_fake.c"
#undef ls_lora_caps
uint32_t ls_lora_caps(void);

/* The page lists what the experiment heard: its own file is built here, so a
   test can say a sender was heard. */
#include "experiments/exp_lr433.c"
void sensor_fixture_quiet(void) { memset(s_view.devs, 0, sizeof(s_view.devs)); }
void sensor_fixture_heard(const lr433_msg_t *m)
{
    portENTER_CRITICAL(&s_lock);
    note_msg(&s_view, m, -71, 0, esp_timer_get_time());
    portEXIT_CRITICAL(&s_lock);
    lr433_history_receive(m);
}
void ls_exp_register_builtin(void) { ls_exp_register(&exp_lr433); }

/* This fixture registers only LR433; its screens have no navigation target,
   no map and no home. */
#include "settings.h"
#include "ls_map.h"
bool settings_get_home(float *lat, float *lon) { (void)lat; (void)lon; return false; }
void ls_map_center(double lat, double lon) { (void)lat; (void)lon; }
void ls_map_follow_set(bool on) { (void)on; }
void ls_compass_set_target(double lat, double lon, const char *name)
{
    (void)lat; (void)lon; (void)name;
}
