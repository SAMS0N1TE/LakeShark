"""Nobody deletes a task by hand, or lets one made in fixed memory delete itself.

vTaskDelete() on a task that still runs on the other core, and vTaskDelete(NULL), only put the task
on a list for the idle task. Whoever uses its stack and StaticTask_t again before that breaks the
kernel's lists; the crash comes later and somewhere else (24 December 2026, records 36 and 37).
core/ls_static_task.h waits until the task is really gone. This lets no new vTaskDelete(task) in,
and looks at the end of every task made with xTaskCreateStatic*."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_audio_reinit import ROOT, body as function_source

HELPER = 'components/lakeshark/core/ls_static_task.h'
# file: how many vTaskDelete(task) it has, and why each is safe
BY_HAND = {
    HELPER: (1, 'the helper'),
    'components/apps/tui/ls_experiments_hw.c': (1, 'waits until it is suspended'),
    'components/lakeshark/apps/rec/rec_watch_runtime.c': (1, 'waits until it is suspended'),
    'components/lakeshark/core/radio_decode_worker.c': (1, 'only when it is suspended'),
    'components/lakeshark/radio/esp_libusb.c': (1, 'only when it is suspended'),
    'components/meshcore/ls_mesh.cpp': (1, 'returns before it when the task is not suspended'),
    'components/lakeshark/core/ls_flash_task.c': (1, 'its only caller, ls_nvs_safe.c, waits until it is suspended'),
    'components/apps/tui/ls_music_backend.c': (1, 'only when it is blocked in its wait'),
    'components/apps/tui/ls_lap_radio_hw.c': (1, 'the kernel made its memory and frees it'),
    'components/esp32_p4_wifi6_touch_lcd_4b/esp32_p4_wifi6_touch_lcd_4b.c': (1, 'the kernel made its memory and frees it'),
    'components/lakeshark/board/ls_gps.c': (1, 'the kernel made its memory and frees it'),
    'components/lakeshark/nfc/ls_nfc.c': (1, 'the kernel made its memory and frees it'),
}
# tasks in fixed memory that delete themselves and are never made again
ONCE = {('components/apps/tui/ls_drone_watch.c', 'worker')}

MADE = re.compile(r'\b(?:xTaskCreateStatic(?:PinnedToCore)?|ls_flash_task_create_static)\s*\(\s*(\w+)')
SELF = re.compile(r'\bvTaskDelete\s*\(\s*(?:NULL|nullptr|0)\s*\)')
OTHER = re.compile(r'\bvTaskDelete\s*\(\s*(?!NULL\b|nullptr\b|0\s*\)|TaskHandle_t\b)')


def plain(text):
    """The code without comments and strings, line for line."""
    return re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"', lambda m: '""' if m.group(0)[0] == '"' else '\n' * m.group(0).count('\n'), text, flags=re.S)


def body(code, name):
    for m in re.finditer(r'\b%s\s*\([^;{}]*\)\s*\{' % re.escape(name), code):
        depth, i = 1, m.end()
        while depth and i < len(code):
            depth += {'{': 1, '}': -1}.get(code[i], 0)
            i += 1
        return code[m.end():i]
    return None


def look(files):
    """(file, what is wrong) for {name: text}."""
    wrong, by_hand = [], {}
    for name, text in files.items():
        if 'vTaskDelete' not in text and 'reate' not in text:
            continue
        code = plain(text)
        n = len(OTHER.findall(code))
        if n:
            by_hand[name] = n
        if n > BY_HAND.get(name, (0,))[0]:
            wrong.append((name, 'deletes a task by hand: ls_static_task_reap() waits until it is gone'))
        for task in set(MADE.findall(code)):
            end = body(code, task)
            if end and SELF.search(end) and (name, task) not in ONCE:
                wrong.append((name, f'{task}() lives in fixed memory and deletes itself: end it with ls_static_task_park()'))
    return wrong, by_hand


class StaticTasksTest(unittest.TestCase):
    def test_replay_reaps_only_a_parked_worker(self):
        feed = (ROOT / 'components/apps/tui/wardrive/wd_feed_board.c').read_text(encoding='utf-8')
        helper = (ROOT / HELPER).read_text(encoding='utf-8')
        source = '''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
typedef void *TaskHandle_t;
enum { eRunning, eBlocked, eSuspended };
static int state, deletes;
static TaskHandle_t s_replay_task;
#define pdMS_TO_TICKS(n) (n)
#define vTaskDelay(n) assert(0)
#define eTaskGetState(t) (assert(t==&state), state)
#define vTaskDelete(t) (assert(!EXTERNAL && t==&state && state==eSuspended), deletes++)
#define vTaskDeleteWithCaps(t) (assert(EXTERNAL && t==&state && state==eSuspended), deletes++)
''' + function_source(helper, 'static inline bool ls_static_task_reap(') + '\n' + function_source(
            feed, 'bool wd_feed_replay_busy(') + '''
int main(void) {
    assert(!wd_feed_replay_busy());
    s_replay_task = &state;
    for (state=eRunning; state<eSuspended; ++state) {
        assert(wd_feed_replay_busy() && !deletes && s_replay_task==&state);
    }
    assert(!wd_feed_replay_busy() && deletes==1 && !s_replay_task);
    assert(!wd_feed_replay_busy() && deletes==1);
}
'''
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / 'replay.exe'
            for external in (0, 1):
                subprocess.run(['gcc', '-x', 'c', '-', '-o', exe, f'-DEXTERNAL={external}',
                                '-DCONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=EXTERNAL'],
                               text=True, input=source, check=True)
                subprocess.run([exe], timeout=5, check=True)

    def test_the_firmware(self):
        files = {f.relative_to(ROOT).as_posix(): f.read_text(encoding='utf-8', errors='replace')
                 for top in ('main', 'components') for f in (ROOT / top).rglob('*') if f.suffix in ('.c', '.cpp', '.inc', '.h')}
        wrong, by_hand = look(files)
        self.assertEqual(wrong, [])
        self.assertEqual({n: BY_HAND[n][0] for n in BY_HAND}, by_hand, 'BY_HAND names a place that is gone')
        self.assertGreater(sum(len(MADE.findall(plain(t))) for t in files.values()), 30)

    def test_it_sees_the_race(self):
        old = ('static void work(void *a) { done = true; vTaskSuspend(NULL); }\n'
               'void go(void) { t = xTaskCreateStaticPinnedToCore(work, "w", 9, 0, 1, s, &b, 0); while (!done) vTaskDelay(1); %s }')
        self.assertEqual(len(look({'x.c': old % 'vTaskDelete(t);'})[0]), 1)
        self.assertEqual(look({'x.c': old % 'ls_static_task_reap(&t, 9); /* not vTaskDelete(t) */'})[0], [])
        ends = 'static void work(void *a) { if (a) { x(); } vTaskDelete(NULL); }\nvoid go(void) { ls_flash_task_create_static(work, "w"); }'
        self.assertEqual(len(look({'x.c': ends})[0]), 1)
        self.assertEqual(look({'x.c': ends.replace('ls_flash_task_create_static', 'xTaskCreate')})[0], [])


if __name__ == '__main__':
    unittest.main()
