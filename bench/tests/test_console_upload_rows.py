"""A line with @ in front is answered without echo and prompt; every other line keeps both.

Runs main/console_fast.c's own line runner and main/console_lock.c's wrapper. An echoed upload row is
more than twice as long as its answer, which held an app upload at half the serial port's speed (60 KB
in 50 s). The @ belongs to one line: an old installer sees its echo as before, and nothing stays off
when an upload breaks off."""
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

from test_audio_reinit import ROOT, body

HARNESS = r'''
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NOT_FOUND 1
#define ESP_ERR_INVALID_ARG 2
#define LS_PRINTF(name, ...) printf(__VA_ARGS__)
static const char *esp_err_to_name(int e) { (void)e; return "?"; }
static char s_buf[512];
static size_t s_len, s_pos;
static char s_prompt[48] = "\x1b[0;32mlakeshark> \x1b[0m";
static bool s_prompted = true;
static esp_err_t __real_esp_console_run(const char *line, int *ret) {
    *ret = 0;
    if (!strncmp(line, "app data ", 9)) printf("APP OK data next=1 received=72\n");
    else if (!strncmp(line, "mod data ", 9)) printf("mod: 144\n");
    else if (!strncmp(line, "sd put ", 7)) printf("+90 bytes -> f\n");
    else if (!strncmp(line, "term ev ", 8)) {}
    else if (!strcmp(line, "app end")) printf("APP OK end x\n");
    else return ESP_ERR_NOT_FOUND;
    return ESP_OK;
}
#define SemaphoreHandle_t int
#define xSemaphoreTakeRecursive(l, t) ((void)(l))
#define xSemaphoreGiveRecursive(l) ((void)(l))
#define esp_timer_get_time() 0ll
static int s_lock; static volatile unsigned s_line_ms;
#define uint32_t unsigned
#define esp_console_run __wrap_esp_console_run
static bool eol(char c) { return c == '\r' || c == '\n'; }
@BODY@
int main(void) {
    fputs(s_prompt, stdout);
    char line[300];
    while (fgets(line, sizeof line, stdin)) {
        s_len = strlen(strcpy(s_buf, line)); s_pos = 0;
        run_lines();
    }
    return 0;
}
'''

# The whole reader against a UART whose bytes come 40 at a time, 3.5 ms apart (FIFO_FULL at 115200).
# A tick is 1 ms here. Each row takes the board 5 ms, so the next one's start has come by then.
READER = HARNESS[:HARNESS.index('int main(void)')].replace(
    'printf("APP OK data next=1 received=72\\n");', '{ printf("APP OK data next=1 received=72\\n"); s_now += 5; }').replace(
    'static char s_buf[512];', r'''#include <stdlib.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#define _setmode(fd, mode) ((void)0)
#endif
typedef int TickType_t;
static double s_now; static char s_in[70000]; static size_t s_total, s_taken, s_piece = 40;
#define UART 0
#define QUIET_MS 15
#define portMAX_DELAY 0x7fffffff
#define pdMS_TO_TICKS(ms) (ms)
#define xTaskGetTickCount() ((int)s_now)
#define vTaskDelay(n) (s_now += (n))
static bool s_at_start = true; static int s_leaked;
static size_t come(void) {
    const size_t n = (size_t)(s_now / 3.5) * s_piece;
    return (n > s_total ? s_total : n) - s_taken;
}
static void done(void) { fflush(stdout); fprintf(stderr, "%d\n", s_leaked); exit(0); }
static int uart_get_buffered_data_len(int u, size_t *n) { (void)u; *n = come(); return 0; }
static int uart_read_bytes(int u, void *dst, size_t n, int wait) {
    (void)u;
    if (s_taken == s_total) done();
    while (wait && !come()) s_now += 1;
    if (n > come()) n = come();
    memcpy(dst, s_in + s_taken, n); s_taken += n;
    return (int)n;
}
#define read(fd, dst, n) ((void)(fd), uart_read_bytes(UART, dst, n, portMAX_DELAY))
static char s_buf[512];''') + r'''
int main(void) {
    _setmode(0, _O_BINARY);
    s_total = fread(s_in, 1, sizeof s_in, stdin);
    for (char c;;) if (fast_read(0, &c, 1) == 1) s_leaked++;   /* what linenoise would echo by the byte */
}
'''


class UploadRows(unittest.TestCase):
    def read_all(self, text):
        """(what the board says, bytes that went to linenoise)"""
        src = (ROOT / 'main/console_fast.c').read_text(encoding='utf-8')
        lock = (ROOT / 'main/console_lock.c').read_text(encoding='utf-8')
        code = '\n'.join([body(lock, 'esp_err_t __wrap_esp_console_run('), body(src, 'static void gather('),
                          body(src, 'static bool run_lines('), body(src, 'static ssize_t fast_read(')])
        with tempfile.TemporaryDirectory() as t:
            c, exe = pathlib.Path(t) / 'b.c', pathlib.Path(t) / 'b.exe'
            c.write_text(READER.replace('@BODY@', code))
            subprocess.run([shutil.which('gcc'), '-std=gnu11', '-Wall', '-Werror', '-Wno-unused-function', str(c), '-o', str(exe)], check=True)
            r = subprocess.run([str(exe)], input=text.encode(), capture_output=True, check=True, timeout=20)
            return r.stdout.decode(), int(r.stderr)

    def test_rows_back_to_back_never_reach_linenoise(self):
        rows = ['@app data %d %s' % (i, 'A' * 96) for i in range(50)]
        for end in ('\r\n', '\r', '\n'):
            out, leaked = self.read_all(end.join(rows) + end)
            self.assertEqual((out.count('APP OK data'), leaked), (50, 0), repr(end))
            self.assertNotIn('app data', out)
        # A typist's half line still goes to linenoise at once, also behind a tool's line.
        self.assertEqual(self.read_all('ver')[1], 3)
        self.assertEqual(self.read_all(rows[0] + '\r\nver')[1], 3)

    def test_only_a_marked_line_loses_its_echo(self):
        src = (ROOT / 'main/console_fast.c').read_text(encoding='utf-8')
        lock = (ROOT / 'main/console_lock.c').read_text(encoding='utf-8')
        code = body(lock, 'esp_err_t __wrap_esp_console_run(') + '\n' + body(src, 'static bool run_lines(')
        b64 = 'A' * 96
        rows = ['@app data %d %s' % (i, b64) for i in range(50)]
        with tempfile.TemporaryDirectory() as t:
            c, exe = pathlib.Path(t) / 'a.c', pathlib.Path(t) / 'a.exe'
            c.write_text(HARNESS.replace('@BODY@', code))
            subprocess.run([shutil.which('gcc'), '-std=gnu11', '-Wall', '-Werror', str(c), '-o', str(exe)], check=True)
            say = lambda lines: subprocess.run([str(exe)], input='\n'.join(lines) + '\n', capture_output=True,
                                               text=True, check=True).stdout
            out = say(rows + ['nonsense', '@mod data ' + b64, 'app data 0 ' + b64, 'app end'])
            plain = re.sub(r'\x1b\[[0-9;]*m', '', out).split('\n')
            answer = 'APP OK data next=1 received=72'
            # Each answer starts a line, the first one after the prompt as well.
            self.assertEqual(plain.count(answer), 51, out)
            self.assertEqual(plain[:3], ['lakeshark> ', answer, answer])
            # The upload broke off there: the next line has its echo and prompt again.
            self.assertEqual(plain[51:], ['nonsense', 'Unrecognized command', 'lakeshark> ', 'mod: 144',
                                          'app data 0 ' + b64, answer, 'lakeshark> app end', 'APP OK end x',
                                          'lakeshark> '])
            # The way back is now shorter than the way in, which sets the speed.
            self.assertLess(len(say(rows)), len('\n'.join(rows)) / 2)


if __name__ == '__main__':
    unittest.main()
