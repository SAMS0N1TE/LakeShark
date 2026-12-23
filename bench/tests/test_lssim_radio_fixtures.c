/* Radio fixtures exercised together through the production simulator. */
#include "ls_test.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define popen _popen
#define pclose _pclose
#endif

static char output[32768];

static void run(const char *app, const char *options, bool landscape,
                const char *tone)
{
#ifdef _WIN32
    _putenv_s("LSSIM_DMR", "1");
    _putenv_s("LSSIM_TONE", tone);
    _putenv_s("LSSIM_RS41", "1");
    _putenv_s("LSSIM_LORA", "lr2021");
#else
    setenv("LSSIM_DMR", "1", 1);
    setenv("LSSIM_TONE", tone, 1);
    setenv("LSSIM_RS41", "1", 1);
    setenv("LSSIM_LORA", "lr2021", 1);
#endif
    char command[1200];
    snprintf(command, sizeof(command), "\"%s\" %s -o \"%s\" -d %s %s 2>&1",
             LSSIM_EXE, app, RADIO_RENDER, landscape ? "-l" : "", options);
#ifdef _WIN32
    /* cmd.exe needs native separators and outer quotes around this command. */
    for (char *c = command + 1; *c && *c != '"'; ++c)
        if (*c == '/') *c = '\\';
    char wrapped[1204];
    snprintf(wrapped, sizeof(wrapped), "\"%s\"", command);
    FILE *pipe = popen(wrapped, "r");
#else
    FILE *pipe = popen(command, "r");
#endif
    LS_CHECK(pipe != NULL);
    if (!pipe) return;
    size_t used = 0;
    char line[512];
    while (fgets(line, sizeof(line), pipe)) {
        size_t n = strlen(line);
        if (used + n < sizeof(output)) {
            memcpy(output + used, line, n);
            used += n;
        }
    }
    output[used] = 0;
    int rc = pclose(pipe);
    LS_CHECK_MSG(rc == 0, "simulator failed (%d): %s", rc, output);
#ifdef _WIN32
    _putenv_s("LSSIM_DMR", "");
    _putenv_s("LSSIM_TONE", "");
    _putenv_s("LSSIM_RS41", "");
    _putenv_s("LSSIM_LORA", "");
#else
    unsetenv("LSSIM_DMR");
    unsetenv("LSSIM_TONE");
    unsetenv("LSSIM_RS41");
    unsetenv("LSSIM_LORA");
#endif
}

LS_CASE(fm_tone_fixture_survives_with_dmr_enabled)
{
    for (int wide = 0; wide < 2; ++wide) {
        run("fm", "", wide, "13");
        LS_CHECK(strstr(output, "TONE"));
        LS_CHECK(strstr(output, "100.0 Hz"));
        run("fm", "", wide, "258");
        LS_CHECK(strstr(output, "D754I"));
    }
}

LS_CASE(dmr_fixture_survives_with_fm_tone_enabled)
{
    for (int wide = 0; wide < 2; ++wide) {
        run("p25", "-k 6", wide, "13");
        LS_CHECK(strstr(output, "TG 2051"));
        LS_CHECK(strstr(output, "SRC 1234567"));
        LS_CHECK(strstr(output, "CLEAR"));
        LS_CHECK(strstr(output, "TG 16777215"));
        LS_CHECK(strstr(output, "SRC 1234568"));
        LS_CHECK(strstr(output, "ENCRYPTED / MUTED"));
    }
}

LS_CASE(sonde_fixture_survives_with_dmr_and_fm_tone_enabled)
{
    for (int wide = 0; wide < 2; ++wide) {
        /* The one it shows heads the page; the list of all has a row for each. */
        run("experiments", "", wide, "13");
        LS_CHECK(strstr(output, "RS41  N1234560"));
        LS_CHECK(strstr(output, "O N1234560") && strstr(output, "O N1234561") && strstr(output, "O N1234562"));
        run("map", "", wide, "13");
        LS_CHECK(strstr(output, "N123456"));
        LS_CHECK(strstr(output, "RS41"));
        /* An aircraft inside the view; the touch keys narrow it in landscape. */
        LS_CHECK(strstr(output, "FDX903"));
    }
}

LS_CASE(labs_options_step_frequency_and_fsk_send_stays_on_the_screen)
{
    run("labs", "-k o -x @right", false, "13");
    LS_CHECK(strstr(output, "910.5500"));
    for (int wide = 0; wide < 2; wide++) {
        run("labs", "-k 2dt", wide, "13");
        LS_CHECK(strstr(output, "GFSK"));
        LS_CHECK(strstr(output, "SEND ONE LORA PACKET") == NULL);
        run("labs", "-k 2o", wide, "13");
        LS_CHECK(strstr(output, "SYNC WORD"));
        LS_CHECK(strstr(output, "INVERT IQ") == NULL);
    }
}
LS_CASE(labs_page_history_wraps_the_suffix_and_touch_reaches_oldest_page)
{
#ifdef _WIN32
    _putenv_s("LSSIM_LABS_PAGES", "1");
#else
    setenv("LSSIM_LABS_PAGES", "1", 1);
#endif
    for (int wide = 0; wide < 2; wide++) {
        run("labs", "-k 3", wide, "13");
        LS_CHECK(strstr(output, "TAILVISIBLE"));
        LS_CHECK(strstr(output, "1 of 8"));
        run("labs", "-k 3 -x @down,@down,@down,@down,@down,@down,@down", wide, "13");
        LS_CHECK(strstr(output, "8 of 8"));
        LS_CHECK(strstr(output, "TAILVISIBLE"));
    }
    /* NEXT > seven times reaches the last page; a tap on a page's row
       picks it. Positions as LORA LABS lays them out now: NEXT under the
       list (portrait row 25, landscape row 18), the pages from row 17. */
    run("labs", "-k 3 -x 28:25,28:25,28:25,28:25,28:25,28:25,28:25", false, "13");
    LS_CHECK(strstr(output, "8 of 8"));
    run("labs", "-k 3 -x 61:18,61:18,61:18,61:18,61:18,61:18,61:18", true, "13");
    LS_CHECK(strstr(output, "8 of 8"));
    run("labs", "-k 3 -x 5:18", false, "13");
    LS_CHECK(strstr(output, "2 of 8"));
#ifdef _WIN32
    _putenv_s("LSSIM_LABS_PAGES", "");
#else
    unsetenv("LSSIM_LABS_PAGES");
#endif
}
