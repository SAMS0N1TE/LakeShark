/* See ls_app_docs.h.
 *
 * These describe the firmware as it is, not as it should be. Several apps
 * here keep nothing and use no position where they obviously could - ADS-B
 * does not record a contact although it
 * already navigates by position. Those entries say so plainly. A contract that
 * flattered the build would be worth nothing to the operator holding it, and
 * the honest version is also the to-do list. */

#include "ls_app_docs.h"
#include "ls_textpack.h"

const ls_app_doc_t ls_doc_home = {
    .purpose = LS_TXT(doc_home_purpose, "The directory. Every app on the board, the four main ones "
               "along the top and the rest as tiles."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_p25 = {
    .purpose = LS_TXT(doc_p25_purpose, "Listen to a P25 trunked system: follow its control channel, "
               "decode voice, and watch which talkgroups are active. Profiles "
               "for a system are loaded from the card."),
    .records     = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_p25_record_note, "N keeps one site hit - the frequency, NAC, talkgroup and "
                   "unit, the signal it was heard at, and the sync and voice "
                   "counts for the session"),
    .gps      = LS_APP_GPS_STAMPS,
    .gps_note = LS_TXT(doc_p25_gps_note, "where this receiver was when you kept the note, which is not "
                "where the transmitter is - a trunked site can be tens of "
                "kilometres away"),
};

const ls_app_doc_t ls_doc_fm = {
    .purpose = LS_TXT(doc_fm_purpose, "The general receiver. NFM, WFM, AM, SAM, USB, LSB, CW and DSB "
               "on any frequency the radio tunes, each with its own filter "
               "and step; pager, ACARS, SAME, APRS and AIS decoders; or sweep "
               "a band to find what is transmitting on it."),
    .records = LS_APP_RECORDS_AUTOMATIC,
    .record_note = LS_TXT(doc_fm_record_note, "CALLS recording, enabled by default and configurable, saves "
                   "squelched audio as WAV plus metadata in "
                   "/sdcard/lakeshark/calls. Optional SAME logging appends voted "
                   "alert headers to /sdcard/lakeshark/alerts/same.log. Pager and "
                   "ACARS payloads are not archived by these options"),
    .gps = LS_APP_GPS_STAMPS,
    .gps_note = LS_TXT(doc_fm_gps_note, "CALLS metadata carries the receiver fix only when it is no "
                "more than five seconds old. The optional SAME header log "
                "contains no receiver position"),
};

const ls_app_doc_t ls_doc_adsb = {
    .purpose = LS_TXT(doc_adsb_purpose, "Aircraft heard directly off 1090 MHz, as a list and as a "
               "mini map that follows them: all in view, the selected one, "
               "or the one nearest you."),
    .records = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_adsb_record_note, "FLIGHT LOG keeps every aircraft heard while ADS-B is open, "
                   "with its altitude range and closest pass; SAVE writes it as CSV to /sdcard/adsb"),
    .gps     = LS_APP_GPS_NAVIGATES,
    .gps_note = LS_TXT(doc_adsb_gps_note, "SET HOME remembers GPS, decimal coordinates or the map center. "
                "The offline mini map rests on saved home, or a fresh GPS fix "
                "when home is unset, and FOLLOW OFF keeps it there. FULL MAP "
                "opens the SD map controls."),
};

const ls_app_doc_t ls_doc_falls = {
    .purpose = LS_TXT(doc_falls_purpose, "A waterfall for every fitted radio. FREQ takes a typed frequency, "
               "VIEW goes between LIVE on it and a SWEEP, and RANGE sets how much is shown: a span in LIVE, "
               "a band or your own FROM and TO in SWEEP. A tapped signal opens in another app with TUNE."),
    .records = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_falls_record_note, "SAVE FREQ (X) keeps the marked frequency in FREQS mine.csv; "
                   "KEEP THIS in RANGE keeps a custom range under a name"),
    .gps     = LS_APP_GPS_STAMPS,
    .gps_note = LS_TXT(doc_falls_gps_note, "a kept frequency carries the fix, so FREQS can list it near here"),
    .keys = LS_TXT(doc_falls_keys, "R radio  T freq  V view  N range  Y tune in  X save  I identify  E mode  "
            "L 2.4 GHz channels  B picture alone  U ref level  ; sheet  O front end"),
};

const ls_app_doc_t ls_doc_cell = {
    .purpose = LS_TXT(doc_cell_purpose, "Compare cellular downlink power with a learned site baseline. "
               "LTE search lists cells with PCI, power and MIB; HIGH RATE separately checks MIB "
               "and reads the operator, area and cell a transmitter claims (SIB1). "
               "Neither that nor RF changes identify a simulator."),
    .records = LS_APP_RECORDS_AUTOMATIC,
    /* Named exactly, because it is the one app that keeps a lot and none of
       it reaches the JOURNAL screen or notes.md. */
    .record_note = LS_TXT(doc_cell_record_note, "detections to its own /sdcard/cell/lte.jsonl, which the "
                   "NOTES KEPT page does not show; SURVEY REPORT in OPTIONS "
                   "writes this visit there as text and CSV"),
    .gps      = LS_APP_GPS_STAMPS,
    .gps_note = LS_TXT(doc_cell_gps_note, "a capture carries the fix it was taken at, and a transmitted "
                "report carries one only when the fix is under five seconds "
                "old and HDOP is five or better"),
    .keys = LS_TXT(doc_cell_keys, "S search/stop  C once  B where  1-3 lists  up/down cell  ENTER its page  "
            "W freqs  G map  K checked  V view  P high rate  L learn  O options  ESC back  H home"),
};

const ls_app_doc_t ls_doc_mesh = {
    .purpose = LS_TXT(doc_mesh_purpose, "A MeshCore node: hear other nodes, relay for them, and send "
               "short messages over LoRa without any infrastructure."),
    .records = LS_APP_RECORDS_AUTOMATIC,
    .record_note = LS_TXT(doc_mesh_record_note, "node sightings with the position you heard them from, "
                   "exported as GPX waypoints beside the track - not journal "
                   "entries"),
    .gps      = LS_APP_GPS_STAMPS,
    .gps_note = LS_TXT(doc_mesh_gps_note, "a sighting stores where you were when you heard it, and "
                "bearing and range to each peer come from that"),
};

const ls_app_doc_t ls_doc_labs = {
    .purpose = LS_TXT(doc_labs_purpose, "The measurement bench: LoRa and FSK packet capture and "
               "a bearing plot that bins signal strength against magnetic "
               "heading. SPECTRUM is the RF LAB app, on every radio."),
    .records     = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_labs_record_note, "MARK keeps one observation - the frequency, signal and "
                   "packet counts at that moment, with the position and "
                   "motion the board had"),
    .gps      = LS_APP_GPS_STAMPS,
    .gps_note = LS_TXT(doc_labs_gps_note, "attached to a kept observation; the plot itself is magnetic "
                "heading, which is the compass and not the receiver"),
};

const ls_app_doc_t ls_doc_lorasniff = {
    .purpose = LS_TXT(doc_lorasniff_purpose, "Watch LoRa traffic: Meshtastic, MeshCore and LoRaWAN by "
               "plan, every packet named by its header, one opened whole "
               "with its fields and payload. The LR2021 hears the whole "
               "plan at once, the SX1262 one channel."),
    .records     = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_lorasniff_record_note, "with SAVE on, every packet as a CSV row and a LoRaTap PCAP "
                   "for Wireshark in /sdcard/lakeshark/lora"),
    .gps      = LS_APP_GPS_STAMPS,
    .gps_note = LS_TXT(doc_lorasniff_gps_note, "each saved packet's CSV row carries the fix the board had "
                "when it came in"),
};

const ls_app_doc_t ls_doc_zigbee = {
    .purpose = LS_TXT(doc_zigbee_purpose, "Zigbee and 802.15.4 on the LR2021: scan channels 11 to 26, "
               "listen on one, and see each network's PAN, devices, "
               "frames and signal."),
    .records     = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_zigbee_record_note, "SAVE writes the networks and devices as CSV in "
                   "/sdcard/lakeshark/zigbee; every session's frames also go to "
                   "a zbNNNNNN.pcap on the card"),
    .gps      = LS_APP_GPS_STAMPS,
    .gps_note = LS_TXT(doc_zigbee_gps_note, "each network is saved with where its strongest frame was "
                "heard"),
};

const ls_app_doc_t ls_doc_dect = {
    .purpose = LS_TXT(doc_dect_purpose, "DECT cordless phones on the LR2021: the bases near you, "
               "their levels, slots and calls. It reads the system "
               "information every base broadcasts. Speech is never "
               "decoded or stored."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_experiments = {
    .purpose = LS_TXT(doc_experiments_purpose, "Radio experiments on the LoRa chip that may become apps of "
               "their own: each says how far along it is and what it listens "
               "for, and shows what it measures while it runs."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_NAVIGATES,
    .gps_note = LS_TXT(doc_experiments_gps_note, "RADIOSONDE gives a balloon's range and bearing from saved "
                "home, or from a fresh GPS fix when home is unset."),
};

const ls_app_doc_t ls_doc_freqs = {
    .purpose = LS_TXT(doc_freqs_purpose, "One list of the frequencies worth knowing, for every app: find one "
               "by band, group, name or how near it is, and TUNE hands it to the app that "
               "can hear it. SAVE keeps one from here or from FM, SUB-GHZ, P25, LORA LABS "
               "or CELL WATCH."),
    .records     = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_freqs_record_note, "each saved frequency as a line of /sdcard/freqs/mine.csv: "
                   "MHz, mode, name, group and the app it came from; banks are plain CSV "
                   "files beside it that can be edited by hand"),
    .gps      = LS_APP_GPS_NAVIGATES,
    .gps_note = LS_TXT(doc_freqs_gps_note, "NEAR lists only the entries that have a place within their "
                "radius of the fix, nearest first, and says NO FIX rather than guess; "
                "nothing is saved with a position"),
};

const ls_app_doc_t ls_doc_notes = {
    .purpose = LS_TXT(doc_notes_purpose, "Write Markdown notes with live readings, or open KEPT to read "
               "observations and sensor snapshots saved by other apps."),
    .records     = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_notes_record_note, "Markdown and map pictures in /sdcard/notes. KEPT uses /sdcard/journal "
                   "and exports its observations there as notes.md"),
    .gps      = LS_APP_GPS_STAMPS,
    .gps_note = LS_TXT(doc_notes_gps_note, "notes insert a fresh fix or report no fix; KEPT shows the position "
                "captured with each observation when available"),
};

const ls_app_doc_t ls_doc_compass = {
    .purpose = LS_TXT(doc_compass_purpose, "A tilt-compensated compass that reads true north from the "
               "World Magnetic Model, follows a saved place, finds a "
               "transmitter by signal strength on any radio, and levels."),
    .records     = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_compass_record_note, "bearings and fixes you save go into NOTES as BEARING and "
                   "FIX lines with the place they were taken from"),
    .gps      = LS_APP_GPS_NAVIGATES,
    .gps_note = LS_TXT(doc_compass_gps_note, "the fix sets declination, places each bearing and gives the "
                "distance to a target; without one the compass reads "
                "magnetic north"),
};

const ls_app_doc_t ls_doc_rfsurvey = {
    .purpose = LS_TXT(doc_rfsurvey_purpose, "Walk or drive and build a map of how loud each channel of a "
               "band is where: a heat map of RF activity over MAP, from any "
               "receiver that gives a level."),
    .records     = LS_APP_RECORDS_AUTOMATIC,
    .record_note = LS_TXT(doc_rfsurvey_record_note, "every pass over the channels at a new place: each channel's "
                   "level, noise floor and whether it was busy, with the place "
                   "and time, in a .lsrf file; EXPORT adds .csv and .geojson"),
    .gps      = LS_APP_GPS_NAVIGATES,
    .gps_note = LS_TXT(doc_rfsurvey_gps_note, "rows are kept as you walk and binned into square "
                "cells on the ground; without a fix levels show live and rows "
                "wait (rfsim on the console stands in indoors)"),
};

const ls_app_doc_t ls_doc_fox = {
    .purpose = LS_TXT(doc_fox_purpose, "Find a transmitter with one receiver: turn with the board to "
               "get a bearing from signal strength and the compass, take "
               "bearings from several places, and see where they cross."),
    .records     = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_fox_record_note, "each bearing you TAKE, with its place, spread and level, as "
                   "a line in a hunt .csv on the card"),
    .gps      = LS_APP_GPS_NAVIGATES,
    .gps_note = LS_TXT(doc_fox_gps_note, "places every bearing; the fix and its error ellipse are worked "
                "out from where the bearings were taken"),
};

const ls_app_doc_t ls_doc_rec = {
    .purpose = LS_TXT(doc_rec_purpose, "Capture what a radio is receiving to the card: an OOK "
               "recorder that writes Flipper-compatible sub-GHz files, and a "
               "one-per-second sensor log. REPLAY loads a capture from FILES with "
               "frequency, pulse preview and nominal power; PLAY ONCE sends it."),
    .records     = LS_APP_RECORDS_AUTOMATIC,
    .record_note = LS_TXT(doc_rec_record_note, "a samples.csv row every second while recording, with "
                   "position, motion and signal; the captured waveform itself "
                   "is a separate file and carries no position"),
    .gps      = LS_APP_GPS_STAMPS,
    .gps_note = LS_TXT(doc_rec_gps_note, "written into each samples.csv row; the capture file itself "
                "is not stamped, which is a gap"),
};

const ls_app_doc_t ls_doc_files = {
    .purpose = LS_TXT(doc_files_purpose, "What is on the card. Open a .sub capture to see its pulses, "
               "send it to a Flipper or open REPLAY in RECORD; read text files; delete "
               "what is no longer wanted."
               " SEND uploads card files and RECEIVE saves locker downloads to /sdcard/inbox."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_subghz = {
    .purpose = LS_TXT(doc_subghz_purpose, "Watch the licence-free sub-GHz bands: "
               "recognise a pattern that repeats, count how often it is "
               "heard, decode it where the encoding is known, and replay a "
               "capture within the transmit limits."),
    .records     = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_subghz_record_note, "one selected pattern - its edges, span, how many times it "
                   "was seen, when it was first and last heard, and the "
                   "decoded payload if there is one"),
    .gps      = LS_APP_GPS_STAMPS,
    .gps_note = LS_TXT(doc_subghz_gps_note, "a kept pattern carries the fix the board had when you kept "
                "it, not where the pattern was first heard"),
};

const ls_app_doc_t ls_doc_mixrf = {
    .purpose = LS_TXT(doc_mixrf_purpose, "The keyboard board's three radios, live together. SUB-GHZ sweeps a "
               "band, stays on a peak, and catches and repeats a burst. 2.4 GHZ "
               "shows where the band is busy and lists packets. NFC sees "
               "readers and cards, and reads and writes tags."),
    .records     = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_mixrf_record_note, "one observation per radio - a card seen, a field "
                   "detected, a 2.4 GHz sweep with its busiest channel, or "
                   "the energy on a sub-GHz channel"),
    .gps      = LS_APP_GPS_STAMPS,
    .gps_note = LS_TXT(doc_mixrf_gps_note, "attached to a kept observation, so a survey can be placed on "
                "the map afterwards"),
};

const ls_app_doc_t ls_doc_diag = {
    .purpose = LS_TXT(doc_diag_purpose, "What the hardware is doing: memory, temperature, the "
               "SD card, the health of every radio including the GPS "
               "receiver's own wire counters, and the error log: each crash, "
               "watchdog or brownout, saved at the next boot with the last "
               "error lines before it."
               " BOOT LOG reads the current and previous startup logs."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_terminal = {
    .purpose = LS_TXT(doc_terminal_purpose, "The serial console's commands, typed on the board: crumb, "
               "heap, safemode and the rest, with their output on the screen "
               "when no laptop is plugged in."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_update = {
    .purpose = LS_TXT(doc_update_purpose, "Updates over WiFi: asks the LakeShark update server for a "
               "newer build, checks LakeShark signed it, writes it to the "
               "other half of the flash and restarts into it. A build that "
               "fails to start puts the last one back."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_packs = {
    .purpose = LS_TXT(doc_packs_purpose, "The frequency data packs on the card: pick countries and states "
               "to install or remove, or INSTALL MY AREA for everything near you. "
               "P25, FM and FREQS list what is near from them, offline."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_NAVIGATES,
    .gps_note = LS_TXT(doc_packs_gps, "INSTALL MY AREA gets the packs around the position; the position "
               "picks among the installed packs."),
};

const ls_app_doc_t ls_doc_settings = {
    .purpose = LS_TXT(doc_settings_purpose, "Volume, brightness, mute and screen lock, with menus for "
               "the display, sounds and alerts, and the keyboard and USB."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_pins = {
    .purpose = "Which header pin each add-on role is on (I2C, UART, SPI, buttons, "
               "LEDs, PWM, ADC), for apps that ask by role. Pins the board uses say "
               "why. Saved to /sdcard/lakeshark/pins.txt; T tests the selected pin.",
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_store = {
    .purpose = "Apps from terminalbay.com: browse by HOME group, install, update "
               "and remove signed apps on the SD card. Each file is checked "
               "(size, SHA-256, store signature) before it replaces anything.",
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_wardrive = {
    .purpose = "One drive, every Wi-Fi network, Bluetooth device, LTE cell and drone heard, "
               "with speed, heading and distance; a 3D view of the route with a pillar per network.",
    .records = LS_APP_RECORDS_MANUAL,
    .record_note = "START logs a WiGLE CSV (WigleWifi-1.6) to /sdcard/wardrive; STOP adds the GPX track.",
    .gps     = LS_APP_GPS_STAMPS,
    .gps_note = "Each find is placed where it was strongest; your position is in both files.",
    .keys = "S start/stop  1 live  2 3D  3 list  4 hunt  5 radio  6 atlas  R radio  D drives  M map  O options",
};

const ls_app_doc_t ls_doc_party = {
    .purpose = "A few LakeShark users on one party code: who is where, what each of them finds "
               "(Flock cameras, drones, police gear, trackers, the same car twice) with a rough place, "
               "small files passed round, and a buzz per class for discretion.",
    .records = LS_APP_RECORDS_AUTOMATIC,
    .record_note = "Profiles in /sdcard/party/profiles.bin; files members send land in /sdcard/party.",
    .gps     = LS_APP_GPS_NAVIGATES,
    .gps_note = "Your position goes to the party as you choose: exact, a 1 km square, or not at all.",
};

const ls_app_doc_t ls_doc_tiles = {
    .purpose = LS_TXT(doc_tiles_purpose, "Install and manage CartoCore map regions on the SD card. Download over WiFi or receive a file from a laptop. OPEN displays the selected map."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_map = {
    .purpose = LS_TXT(doc_map_purpose, "An offline vector map from a .pmtiles archive on the card, "
               "with your position on it and anything the journal recorded a "
               "location for."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps      = LS_APP_GPS_NAVIGATES,
    .gps_note = LS_TXT(doc_map_gps_note, "the map follows a fresh fix; one more than ten seconds old "
                "is hidden rather than drawn in the wrong place"),
};

const ls_app_doc_t ls_doc_gps = {
    .purpose = LS_TXT(doc_gps_purpose, "Where you are, in six ways of writing it, with speed, height, "
               "heading and the day's sun; the sky with every satellite in it; "
               "the trip so far; and the tracks saved on the card as GPX."),
    .records     = LS_APP_RECORDS_AUTOMATIC,
    .record_note = LS_TXT(doc_gps_record_note, "a track point once you have moved ten metres or thirty "
                   "seconds have passed, whichever comes first, to "
                   "/sdcard/lakeshark/track.log - both thresholds adjustable"),
    .gps      = LS_APP_GPS_NAVIGATES,
    .gps_note = LS_TXT(doc_gps_gps_note, "this is the position receiver; SILENT, SEARCHING and FIX are "
                "three different states and the screen never conflates them"),
};

const ls_app_doc_t ls_doc_radios = {
    .purpose = LS_TXT(doc_radios_purpose, "Every radio on the board and whether it is powered: turn one "
               "off to save current or to stop it contending for the bus."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_link = {
    .purpose = LS_TXT(doc_link_purpose, "Join Wi-Fi networks or connect a Flipper running LakeShark. "
               "Bluetooth OPTIONS sets the head pin, name filter and telemetry rate. "
               "Survey is in WIFI SURVEY (RECORD)."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_music = {
    .purpose = LS_TXT(doc_music_purpose, "Play 16-bit PCM WAV tracks with a separate library, touch transport, volume-adjusted output history and an optional warm tone. Landscape uses a side-by-side layout."),
    .records = LS_APP_RECORDS_NOTHING,
    .gps = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_digi = {
    .purpose = LS_TXT(doc_digi_purpose, "Receive FT8, FT4 and WSPR from SSB audio: who is on the band now, "
               "their signal, timing and distance. Slots follow GPS time, or NTP/RTC "
               "without a fix. Receive only; nothing is transmitted."),
    .records = LS_APP_RECORDS_AUTOMATIC,
    .record_note = LS_TXT(doc_digi_record_note, "Each decode is appended to /sdcard/lakeshark/digi/YYYYMMDD.csv: UTC, mode, "
                   "dial, audio offset, SNR, DT, message, call, grid, distance and bearing. "
                   "LOG TO SD in OPTIONS turns it off. EXPORT ADIF saves the stations heard as SWL records."),
    .gps = LS_APP_GPS_NAVIGATES,
    .gps_note = LS_TXT(doc_digi_gps_note, "GPS time slots the decoder; your fix gives distance and bearing to each "
                "station's grid square. Your position is not logged."),
};

const ls_app_doc_t ls_doc_drones = {
    .purpose = LS_TXT(doc_drones_purpose, "Receive-only early warning for drone links: ELRS 900 and 2.4 GHz "
               "control, 900 MHz hoppers, 2.4 GHz wide signals, 5.8 GHz analog "
               "FPV video with a HackRF, and Remote ID over Bluetooth, or Wi-Fi "
               "when you turn it on. Nothing is sent. A Remote ID is what the "
               "drone says of itself, unproven. RSSI ranks strength, not distance. "
               "Wi-Fi can pass for a link at 2.4 GHz, so one found there says "
               "SIGNAL first, which gives no alert. On the test bench a control "
               "link became LIKELY after about one minute at 500 Hz and two and a "
               "half at 250 Hz; one at 50 Hz, or in the middle of much Wi-Fi, "
               "stayed SIGNAL. So does a wide 2.4 GHz signal, shown when Wi-Fi "
               "cannot have its shape."),
    .records = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_drones_record_note, "CONTACT LOG (5) keeps every link after it fades, and alerts heard with "
                   "DRONES closed; SAVE writes it as CSV to /sdcard/lakeshark/drones"),
    .gps = LS_APP_GPS_NAVIGATES,
    .gps_note = LS_TXT(doc_drones_gps_note, "Your GPS fix provides distance and true bearing to a reported "
                "drone position. Without both fixes, radar placement is "
                "illustrative RSSI ranking. Entries expire after 60 seconds. "
                "A saved contact carries your fix at its strongest."),
};

const ls_app_doc_t ls_doc_sweep = {
    .purpose = LS_TXT(doc_sweep_purpose, "Receive nearby BLE and Wi-Fi broadcasts. Signatures and names "
               "are unverified hints. LIST ranks observed contacts; HUNT "
               "follows RSSI and hands a selected address to FIND. Mute and "
               "your selected speaker volume are respected."),
    .records = LS_APP_RECORDS_MANUAL,
    .record_note = LS_TXT(doc_sweep_record_note, "Optional SD alert logging: uptime, MAC, category and RSSI; "
                   "no location or broadcast payload. Off by default."),
    .gps = LS_APP_GPS_NAVIGATES,
    .gps_note = LS_TXT(doc_sweep_gps_note, "GPS contributes movement counts only, never retained "
                "coordinates. Remote ID bearing/distance is derived from "
                "live fixes."),
};

const ls_app_doc_t ls_doc_tmach = {
    .purpose = "Keeps the last half minute of whatever receiver is running, so WHAT WAS "
               "THAT? saves the moment you just missed, and plays a saved clip back "
               "through the pager decoders. TIMELINE lists what every decoder reported.",
    .records = LS_APP_RECORDS_MANUAL,
    .record_note = "WHAT WAS THAT? writes an I/Q clip and a JSON sidecar (REC's fields "
                   "plus rate, format, decoder and GPS) to /sdcard/lakeshark/tmach; "
                   "CLIP EVERY EVENT, off by default, does it for every new event.",
    .gps = LS_APP_GPS_STAMPS,
    .gps_note = "a clip carries the fix the board had when it was saved",
};

const ls_app_doc_t ls_doc_meters = {
    .purpose = "Receive-only list of Itron ERT utility meters (SCM, SCM+, IDM) on "
               "902-928 MHz: ID, reading, use per hour and per day, use as braille "
               "bars, last heard. An SDR listens through REC at one centre or a "
               "scan; the LoRa radio runs LR433's ERT session. Meters heard by "
               "SUB-GHZ WATCH or LR433 appear too. Readings stay in memory; "
               "only pins and names are a setting on the card (meters.json). "
               "REGION EU WM-BUS lists Wireless M-Bus meters on 868 MHz instead, "
               "through the LoRa chip: maker, type, security and signal, with "
               "only the last three ID digits shown and nothing kept.",
    .records = LS_APP_RECORDS_NOTHING,
    .gps = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_chat = {
    .purpose = "Anonymous text chat with everyone: #global, your country and your area. "
               "The relay shows no address; handles are made by the server.",
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_NAVIGATES,
    .gps_note = "Picks the country and area rooms; the position itself is never sent.",
};

const ls_app_doc_t ls_doc_rtltcp = {
    .purpose = "Network SDR: SDR++ or GQRX reads the RTL-SDR or the LoRa radio over rtl_tcp. Off until started.",
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_learn = {
    .purpose = "What a T-Beam 1W with LEARN found on the air: one row for each signal, told once, tuned with a tap.",
    .records = LS_APP_RECORDS_AUTOMATIC,
    .record_note = "Up to 1000 signals in /sdcard/learn: frequency, type, level and times, no location. Never what was said or sent.",
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_routines = {
    .purpose = "Your own rules: when this happens, do that. Off until switched on. Apps they run may send.",
    .records = LS_APP_RECORDS_AUTOMATIC,
    .record_note = "While routines are on, what they hear and where you are goes to "
                   "/sdcard/routines/day for the dry run; three days are kept.",
    .gps     = LS_APP_GPS_NAVIGATES,
    .gps_note = "Rules about places compare them with where you are, on this board only.",
};

const ls_app_doc_t ls_doc_bridge = {
    .purpose = "Relays text between a Meshtastic and a MeshCore channel you pair. Off until armed.",
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_xlate = {
    .purpose = "Mesh lines in other languages, read in English on the board, and phrases to answer with.",
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_t ls_doc_tv = {
    .purpose = "LAKE TV: watch the FLRC television channel a T-Beam 1W2 transmits. Receive only.",
    .records = LS_APP_RECORDS_MANUAL,
    .record_note = "SNAP saves the picture as a JPEG and RECORD the received stream, both in "
                   "/sdcard/tv and only when asked; no location.",
    .gps     = LS_APP_GPS_UNUSED,
};

const ls_app_doc_row_t ls_app_docs_all[] = {
    { "tmach", &ls_doc_tmach },
    { "meters", &ls_doc_meters },
    { "drones", &ls_doc_drones },
    { "sweep", &ls_doc_sweep },
    { "music", &ls_doc_music },
    { "home",    &ls_doc_home    },
    { "p25",     &ls_doc_p25     },
    { "fm",      &ls_doc_fm      },
    { "adsb",    &ls_doc_adsb    },
    { "falls",   &ls_doc_falls   },
    { "cell",    &ls_doc_cell    },
    { "mesh",    &ls_doc_mesh    },
    { "labs",    &ls_doc_labs    },
    { "lorasniff", &ls_doc_lorasniff },
    { "zigbee",  &ls_doc_zigbee  },
    { "dect",    &ls_doc_dect    },
    { "experiments", &ls_doc_experiments },
    { "notes",   &ls_doc_notes   },
    { "freqs",   &ls_doc_freqs   },
    { "compass", &ls_doc_compass },
    { "rfsurvey", &ls_doc_rfsurvey },
    { "fox",     &ls_doc_fox     },
    { "rec",     &ls_doc_rec     },
    { "subghz",  &ls_doc_subghz  },
    { "files",   &ls_doc_files   },
    { "mixrf",   &ls_doc_mixrf   },
    { "diag",    &ls_doc_diag    },
    { "terminal", &ls_doc_terminal },
    { "update",  &ls_doc_update   },
    { "packs",   &ls_doc_packs    },
    { "set",     &ls_doc_settings},
    { "pins",    &ls_doc_pins    },
    { "store",   &ls_doc_store   },
    { "chat",    &ls_doc_chat    },
    { "rtltcp",  &ls_doc_rtltcp  },
    { "learn",   &ls_doc_learn   },
    { "routines", &ls_doc_routines },
    { "tv",      &ls_doc_tv      },
    { "bridge",  &ls_doc_bridge  },
    { "xlate",   &ls_doc_xlate   },
    { "map",     &ls_doc_map     },
    { "tiles",   &ls_doc_tiles   },
    { "gps",     &ls_doc_gps     },
    { "radios",  &ls_doc_radios  },
    { "link",    &ls_doc_link    },
};

const int ls_app_docs_count =
    (int)(sizeof(ls_app_docs_all) / sizeof(ls_app_docs_all[0]));


