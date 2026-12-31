/* Production AIS list, detail, options and MAP through the native simulator. */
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
static void run(const char *app,const char *options,bool landscape)
{
#ifdef _WIN32
    _putenv_s("LSSIM_AIS", "1");
#else
    setenv("LSSIM_AIS", "1", 1);
#endif
    char command[1200];
    snprintf(command,sizeof(command),"\"%s\" %s -o \"%s\" -d -f 5 %s %s 2>&1",
        LSSIM_EXE,app,AIS_RENDER,landscape ? "-l" : "",options);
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
LS_CASE(vessel_list_and_detail_fit_both_postures)
{
    for (int wide = 0; wide < 2; ++wide) {
        /* Nearest first, each with its speed, how far and which way. */
        run("fm", "-k 2", wide);
        LS_CHECK(strstr(output, "4 heard")); LS_CHECK(strstr(output, "HARBOUR"));
        LS_CHECK(strstr(output, "16.5 kn")); LS_CHECK(strstr(output, "0.68 mi 014 N") || strstr(output, "0.69 mi 014 N") || strstr(output, "0.70 mi 014 N"));   /* it sails on while the page opens */
        LS_CHECK(strstr(output, "moored"));
        run("fm", "-k 2a", wide);
        LS_CHECK(strstr(output, "366123451")); LS_CHECK(strstr(output, "HDG 115"));
        LS_CHECK(strstr(output, "PLEASURE 37")); LS_CHECK(strstr(output, "DEST BOSTON"));
    }
}
LS_CASE(touch_opens_the_selected_vessel_in_both_postures)
{
    for (int wide = 0; wide < 2; ++wide) {
        int col = 0, row = 0;
        run("fm", "-k 2", wide);
        LS_CHECK(drawn_at(output, "LITTLE TERN", &col, &row));
        char tap[96];
        snprintf(tap, sizeof(tap), "-k 2 -x %d:%d,%d:%d", col, row, col, row);
        run("fm", tap, wide);
        LS_CHECK(strstr(output, "DEST BOSTON")); LS_CHECK(strstr(output, "366123453"));
    }
}
LS_CASE(layered_options_step_in_both_directions_with_keys_and_touch)
{
    for (int wide = 0; wide < 2; ++wide) {
        run("fm", "-k 2o -x @enter,@right", wide); LS_CHECK(strstr(output, "35 min"));
        run("fm", "-k 2o -x @enter,@right,@left", wide); LS_CHECK(strstr(output, "30 min"));
    }
    int uc = 0, ur = 0, dc = 0, dr = 0;
    char taps[96];
    run("fm", "-k 2o -x @enter", false); LS_CHECK(drawn_value(output, "KEEP FOR", "30 min"));
    LS_CHECK(drawn_end(output, "KEEP FOR", '+', &uc, &ur)); LS_CHECK(drawn_end(output, "KEEP FOR", '-', &dc, &dr));
    snprintf(taps, sizeof(taps), "-k 2o -x @enter,%d:%d", uc, ur);
    run("fm", taps, false); LS_CHECK(drawn_value(output, "KEEP FOR", "35 min"));
    snprintf(taps, sizeof(taps), "-k 2o -x @enter,%d:%d,%d:%d", uc, ur, dc, dr);
    run("fm", taps, false); LS_CHECK(drawn_value(output, "KEEP FOR", "30 min"));
    run("fm", "-k 2o -x @down,@enter,@enter,@esc,@esc", false);
    LS_CHECK(strstr(output, "366123453")); LS_CHECK(!strstr(output, "SEA TEST"));
}
LS_CASE(map_shows_received_vessel_labels_in_both_postures)
{
    for (int wide = 0; wide < 2; ++wide) {
        run("map", "", wide); LS_CHECK(strstr(output, "SEA TEST"));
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
LS_CASE(map_layer_toggle_hides_vessels_without_hiding_other_layers)
{
    layer_off("STATIONS", "AIS VESSELS");
    LS_CHECK(!strstr(output, "SEA TEST")); LS_CHECK(strstr(output, "UAL442"));
}
