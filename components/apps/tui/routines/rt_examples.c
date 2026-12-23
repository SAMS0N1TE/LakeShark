/* Rules to start from. The same texts are files in data/routines. */
#include "rt_svc.h"

const rt_example_t rt_examples[] = {
    { "tracker_follows.lsr", "Warn me when a tracker follows",
      "ROUTINE Something follows me\n"
      "# The same tag for ten minutes while you travel\n"
      "WHEN detect tracker for 10m moving\n"
      "DO alert \"A tracker has been with you 10 min\" vibrate\n"
      "DO log trackers\n"
      "COOLDOWN 30m\n" },
    { "cameras_downtown.lsr", "Look for cameras at a place",
      "ROUTINE Cameras downtown\n"
      "WHEN gps enter downtown\n"
      "DO sweep start camera bodycam flock\n"
      "DO notify \"SWEEP is on\"\n"
      "ON EXIT\n"
      "DO sweep stop\n" },
    { "p25_at_home.lsr", "Load a P25 profile on my Wi-Fi",
      "ROUTINE P25 at home\n"
      "WHEN wifi seen \"HOMENET\"\n"
      "IF time between 06:00..23:30\n"
      "DO p25 profile p25_profile_home.txt\n"
      "DO notify \"Home profile loaded\"\n"
      "COOLDOWN 30m\n"
      "RADIO ask\n" },
    { "forgot_keys.lsr", "Tell me if my keys stay home",
      "ROUTINE Forgot my keys\n"
      "WHEN gps exit home\n"
      "IF not ble near \"My Keys\"\n"
      "DO alert \"Your keys are not with you\" vibrate\n" },
    { "left_behind.lsr", "Tell me if I lose my keys",
      "ROUTINE Keys left behind\n"
      "WHEN ble gone \"My Keys\" for 2m\n"
      "IF not inside home\n"
      "DO alert \"Your keys are out of range\" vibrate\n"
      "COOLDOWN 10m\n" },
    { "low_battery.lsr", "Warn me about the battery",
      "ROUTINE Battery low\n"
      "WHEN battery below 20%\n"
      "IF not charging\n"
      "DO alert \"Battery is under 20%\"\n"
      "ON EXIT\n"
      "DO notify \"Battery is fine again\"\n" },
    { "fire_page.lsr", "Catch a word in a page",
      "ROUTINE Fire page\n"
      "WHEN page contains \"FIRE\"\n"
      "DO alert \"Fire page\"\n"
      "DO log pages\n"
      "HOURS 08:00..22:00\n" },
    { "plane_near.lsr", "Tell me when a plane is close",
      "ROUTINE Plane near\n"
      "WHEN aircraft within 3mi\n"
      "DO notify \"Look up\"\n"
      "COOLDOWN 5m\n" },
    { "police_near.lsr", "Bodycams and police gear",
      "ROUTINE Bodycam near\n"
      "WHEN detect bodycam axon police\n"
      "DO alert \"Bodycam or police gear near\" vibrate\n"
      "DO log bodycams\n"
      "COOLDOWN 10m\n" },
    { "night.lsr", "Keep a switch for the night",
      "ROUTINE Night\n"
      "WHEN time between 22:00..06:00\n"
      "DO var night on\n"
      "ON EXIT\n"
      "DO var night off\n" },
    { "storm_warning.lsr", "Tell me about storm warnings",
      "ROUTINE Storm warning\n"
      "WHEN weather alert with \"Warning\"\n"
      "DO alert \"A weather warning came in\" vibrate\n"
      "DO log weather\n" },
    { "pressure_falls.lsr", "Warn me when pressure falls",
      "ROUTINE Pressure falling\n"
      "WHEN pressure falls 2mb in 3h\n"
      "DO alert \"Air pressure is falling, weather may turn\"\n"
      "COOLDOWN 3h\n" },
    { "friend_back.lsr", "A friend's mesh node is back",
      "ROUTINE Sam is back\n"
      "WHEN mesh heard \"Sam\" after 1h\n"
      "DO notify \"Sam is on the mesh again\"\n"
      "DO beep\n" },
    { "battery_on_drive.lsr", "Low battery on a drive",
      "ROUTINE Battery on a drive\n"
      "WHEN gps speed > 20mph\n"
      "IF battery below 30%\n"
      "IF not charging\n"
      "DO alert \"Battery is under 30%, plug it in\"\n"
      "COOLDOWN 30m\n" },
    { "plane_low.lsr", "A plane low and close",
      "ROUTINE Low plane\n"
      "WHEN aircraft within 2mi below 2000ft\n"
      "DO alert \"A low plane is close\"\n"
      "COOLDOWN 5m\n" },
    { "talkgroup.lsr", "A P25 talkgroup is active",
      "ROUTINE Talkgroup active\n"
      "WHEN p25 talkgroup 1201\n"
      "DO notify \"Talkgroup 1201 is talking\"\n"
      "DO log calls\n"
      "COOLDOWN 5m\n" },
    { "card_full.lsr", "The card is nearly full",
      "ROUTINE Card nearly full\n"
      "WHEN card free below 10%\n"
      "DO alert \"The memory card is nearly full\"\n" },
    { "plug_in_tonight.lsr", "Remind me to charge at night",
      "ROUTINE Plug me in\n"
      "WHEN time at 22:00\n"
      "IF battery below 60%\n"
      "IF not charging\n"
      "DO alert \"Plug me in for the night\"\n" },
    { "mesh_help.lsr", "A mesh message asks for help",
      "ROUTINE Help on the mesh\n"
      "WHEN mesh message contains \"HELP\"\n"
      "DO alert \"Someone on the mesh asks for help\" vibrate\n"
      "DO log mesh\n" },
    { "drone_near.lsr", "A drone is nearby",
      "ROUTINE Drone near\n"
      "WHEN detect drone\n"
      "DO alert \"A drone is nearby\"\n"
      "DO log drones\n"
      "COOLDOWN 10m\n" },
};
const int rt_examples_count = (int)(sizeof(rt_examples) / sizeof(rt_examples[0]));
