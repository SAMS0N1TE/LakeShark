/* One command at a time through the console.

   esp_console_run copies the line into a single static buffer and splits it
   there, so the UART REPL and TERMINAL's runner running at once would hand a
   command the other one's arguments. Every call comes through here (the
   link wraps esp_console_run) and waits its turn. Recursive, for a command
   that runs another. */

#include "esp_console.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

esp_err_t __real_esp_console_run(const char *cmdline, int *cmd_ret);

static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;

/* Before app_main, so neither caller can be first to an unmade lock. */
__attribute__((constructor)) static void console_lock_init(void)
{
    s_lock = xSemaphoreCreateRecursiveMutexStatic(&s_lock_buf);
}

static volatile uint32_t s_line_ms;     /* the last line from anywhere */
/* How long nobody has sent a line: an install over the serial port is a row of them. */
uint32_t ls_console_quiet_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000) - s_line_ms; }

esp_err_t __wrap_esp_console_run(const char *cmdline, int *cmd_ret)
{
    if (*cmdline == '@') cmdline++;     /* asks console_fast.c for no echo; every other way in only drops it */
    if (s_lock) xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    s_line_ms = (uint32_t)(esp_timer_get_time() / 1000);
    const esp_err_t e = __real_esp_console_run(cmdline, cmd_ret);
    s_line_ms = (uint32_t)(esp_timer_get_time() / 1000);
    if (s_lock) xSemaphoreGiveRecursive(s_lock);
    return e;
}
