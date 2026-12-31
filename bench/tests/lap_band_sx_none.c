/* Calls test_lap_band_sx.c links but never needs an answer from. */
#define NONE(name) int name(void) { return 0; }
NONE(ls_lap_rx_socket_busy) NONE(ls_lap_copy_input) NONE(ls_lap_service_on) NONE(ls_lap_service_shown)
NONE(ls_lap_resource_owner) NONE(ls_mesh_radio_hold_svc) NONE(ls_mesh_radio_svc_yield)
NONE(ls_lora_multi_scan_counters) NONE(ls_lora_multi_scan) NONE(lr20xx_zb_listen) NONE(lr20xx_zb_hop)
NONE(lr20xx_zb_read) NONE(lr20xx_zb_stop) NONE(ls_field_owned) NONE(ls_lora_scanning) NONE(lr_spec_center)
NONE(ls_lora_start) NONE(ls_lora_cfg_default) NONE(ls_lora_configure) NONE(ls_lora_scan_sweep)
