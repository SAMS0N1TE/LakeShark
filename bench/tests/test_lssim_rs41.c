/* Production RS41 list, detail, options, recovery and MAP through the native simulator. */
#include "ls_test.h"
#include "lssim_drawn.h"
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#define popen _popen
#define pclose _pclose
#endif
static char output[32768];
static bool seed_empty;
static void run(const char *app,const char *options,bool landscape)
{
#ifdef _WIN32
    _putenv_s("LSSIM_RS41", "1");
    _putenv_s("LSSIM_LORA", "lr2021");
    _putenv_s("LSSIM_RS41_EMPTY", seed_empty ? "1" : "");
#else
    setenv("LSSIM_RS41", "1", 1);
    setenv("LSSIM_LORA", "lr2021", 1);
    if (seed_empty) setenv("LSSIM_RS41_EMPTY", "1", 1); else unsetenv("LSSIM_RS41_EMPTY");
#endif
    char command[1200];
    snprintf(command,sizeof(command),"\"%s\" %s -o \"%s\" -d -f 5 %s %s 2>&1",
        LSSIM_EXE,app,RS41_RENDER,landscape ? "-l" : "",options);
#ifdef _WIN32
    /* cmd.exe resolves the program path with native separators. */
    for(char *c=command+1;*c && *c!='"';c++) if(*c=='/') *c='\\';
#endif
#ifdef _WIN32
    char wrapped[1204];
    snprintf(wrapped,sizeof(wrapped),"\"%s\"",command);
    FILE *pipe=popen(wrapped,"r");
#else
    FILE *pipe=popen(command,"r");
#endif
    LS_CHECK(pipe!=NULL);
    if (!pipe) return;
    size_t used=0;char line[512];
    while(fgets(line,sizeof(line),pipe)) {
        size_t n=strlen(line);
        if(used+n<sizeof(output)) { memcpy(output+used,line,n);used+=n; }
    }
    output[used]=0;
    int rc=pclose(pipe);
    LS_CHECK_MSG(rc==0,"simulator failed (%d): %s",rc,output);
}
/* The third argument of a -x tap: the column and row where `text` starts. */
static void tap_at(const char *text, char *out, size_t n)
{
    out[0] = 0;
    for (const char *line = output; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        const char *end = strchr(line, '\n'), *at = strstr(line, text);
        int row;
        if (!at || (end && at > end) || sscanf(line, " %d", &row) != 1) continue;
        snprintf(out, n, "-x %d:%d", (int)(at - line) - 4, row);
        return;
    }
}
LS_CASE(the_sonde_page_shows_the_flight_and_where_it_lands_in_both_postures)
{
    for (int wide = 0; wide < 2; ++wide) {
        run("experiments","",wide);
        LS_CHECK(strstr(output,"RS41  N1234560")); LS_CHECK(strstr(output,"N1234561")); LS_CHECK(strstr(output,"N1234562"));
        LS_CHECK(strstr(output,"FALLS 1,594 ft/min")); LS_CHECK(strstr(output,"FROM HERE")); LS_CHECK(strstr(output,"BATTERY 3.1 V"));
        LS_CHECK(strstr(output,"THE SKY FROM ABOVE")); LS_CHECK(strstr(output,"WHERE IT COMES DOWN"));
        LS_CHECK(strstr(output,"BURST AT 98,080 ft"));
        /* A falling one is met where it lands. */
        run("experiments","-x +g",wide);
        LS_CHECK(strstr(output,"SONDE TARGET N1234560 LANDING 41.008076 -73.615771 / ROUTE off"));
    }
}
LS_CASE(touch_picks_another_sonde_in_both_postures)
{
    for (int wide = 0; wide < 2; ++wide) {
        char tap[24];
        run("experiments","",wide);
        LS_CHECK(!strstr(output,"RS41  N1234561"));
        tap_at("O N1234561",tap,sizeof(tap));
        LS_CHECK(tap[0]);
        run("experiments",tap,wide);
        LS_CHECK(strstr(output,"RS41  N1234561"));
        run("experiments","-x @down,@down",wide);
        LS_CHECK(strstr(output,"RS41  N1234562"));
    }
}
LS_CASE(layered_frequency_uses_ten_khz_steps)
{
    for (int wide = 0; wide < 2; ++wide) {
        run("experiments","-k o -x @down,@enter,@right",wide);
        LS_CHECK(strstr(output,"PRESET MHZ"));
        const char *frequency = strstr(output,"403.010");
        const char *preset = frequency ? strstr(frequency,"custom") : NULL;
        const char *end = frequency ? strchr(frequency,'\n') : NULL;
        LS_CHECK(preset && end && preset < end);
        run("experiments","-k o -x @down,@enter,@right,@left",wide); LS_CHECK(strstr(output,"403.000"));
        run("experiments","-k o -x @down,@down,@enter,@right",wide); LS_CHECK(strstr(output,"KEEP HOURS")); LS_CHECK(strstr(output,"7 h"));
    }
}
/* Opens LAYERS, taps the group and the layer in it, checks what the key says then, and closes both sheets. */
static void layer_off(const char *group, const char *layer)
{
    int gc = 0, gr = 0, lc = 0, lr = 0;
    char taps[120];
    run("map", "-k l", false); LS_CHECK(drawn_at(output, group, &gc, &gr));
    snprintf(taps, sizeof(taps), "-k l -x %d:%d", gc, gr);
    run("map", taps, false); LS_CHECK(drawn_value(output, layer, " on ")); LS_CHECK(drawn_at(output, layer, &lc, &lr));
    snprintf(taps, sizeof(taps), "-k l -x %d:%d,%d:%d", gc, gr, lc, lr);
    run("map", taps, false); LS_CHECK(drawn_value(output, layer, " off "));
    snprintf(taps, sizeof(taps), "-k l -x %d:%d,%d:%d,@esc,@esc", gc, gr, lc, lr);
    run("map", taps, false); LS_CHECK(!strstr(output, "LAYERS >"));
}
LS_CASE(sonde_map_labels_and_layer_toggle)
{
    for (int wide = 0; wide < 2; ++wide) {
        run("map","",wide); LS_CHECK(strstr(output,"N123456")); LS_CHECK(strstr(output,"RS41"));
    }
    layer_off("STATIONS","SONDE");
    LS_CHECK(!strstr(output,"N123456")); LS_CHECK(strstr(output,"UAL442"));
}

LS_CASE(recovery_replaces_active_route_guidance)
{
    run("experiments","-g \"" RS41_ROUTE "\" -x +g",false);
    LS_CHECK(strstr(output,"SONDE TARGET N1234560 LANDING 41.008076 -73.615771 / ROUTE off"));
}

LS_CASE(with_no_sonde_yet_the_page_shows_the_band_and_the_next_launch)
{
    seed_empty = true;
    for (int wide = 0; wide < 2; ++wide) {
        /* lssim starts the receiver, so it is running here. */
        run("experiments","",wide);
        LS_CHECK(strstr(output,"No balloon on this channel yet")); LS_CHECK(strstr(output,"LISTENING"));
        LS_CHECK(strstr(output,"THE BAND, MHz")); LS_CHECK(strstr(output,"NEXT LAUNCH"));
        run("experiments","-k s",wide);
        LS_CHECK(!strstr(output,"LISTENING"));
    }
    seed_empty = false;
}

LS_CASE(the_grid_opens_a_page_by_tap_and_esc_comes_back)
{
    char tap[40];
    for (int wide = 0; wide < 2; ++wide) {
        run("experiments","-k b",wide);
        LS_CHECK(strstr(output,"AVIATION")); LS_CHECK(strstr(output,"Z-WAVE")); LS_CHECK(!strstr(output,"(13)"));
        tap_at("Z-WAVE",tap + 6,sizeof(tap) - 6);
        LS_CHECK(tap[6]);
        memcpy(tap,"-k b  ",6);
        run("experiments",tap,wide);
        LS_CHECK(strstr(output,"Z-WAVE FRAMES")); LS_CHECK(strstr(output,"WHAT A PACKET SAYS OPENLY")); LS_CHECK(!strstr(output,"AVIATION"));
        strcat(tap,",@esc");
        run("experiments",tap,wide);
        LS_CHECK(strstr(output,"AVIATION")); LS_CHECK(!strstr(output,"WHAT A PACKET SAYS OPENLY"));
    }
}
