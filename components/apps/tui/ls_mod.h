/* Firmware modules: built-in apps that live in the internal app storage
   (/spiffs/apps/<id>.lsm) instead of the app slot.

   A module is the app's own source files, linked as a shared ELF against the
   firmware's internal symbols. That is only valid for the firmware it was
   built with, so the firmware carries the SHA-256 of each of its modules and
   loads nothing else. The app's screen symbol (ls_scr_<x>) stays in the
   firmware as a proxy: HOME, the app table and the router see no difference.
   The first time it is shown the module is read into PSRAM and linked, and it
   stays loaded, so coming back is quick. When PSRAM runs short the closed
   modules go again, the one used longest ago first, but only when nothing on
   the board still points into them (ls_mod_refs.h); the next visit loads the
   module again, with its statics as after a boot. modules.json says which
   modules may go ("unload") and why the others may not ("stays").

   After a firmware update the stored modules no longer match; they are
   fetched again by hash (ls_mod_poll) or taken from /sdcard/apps.

   components/apps/modules/modules.json lists the modules;
   build_modules.py builds them and generates the tables. */
#ifndef LS_MOD_H
#define LS_MOD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_MOD_MAGIC 0x314d534cu /* "LSM1" */

typedef struct {
    const char *name;
    void *addr;
} ls_mod_sym_t;

/* What a module's entry point returns. */
typedef struct {
    uint32_t magic;
    const void *const *screens; /* const ls_tui_screen_t *[] */
    uint32_t nscreens;
    void (*init)(void);         /* once, right after linking; may be NULL */
    const ls_mod_sym_t *syms;   /* what the firmware may call by name */
    uint32_t nsyms;
    /* Asked before the module is taken out: false, it is still at work. It
       ends what only waits (a parked worker) and takes back what it registered.
       The module may stay after all, so it must work on from there; init is
       then called again. May be NULL. */
    bool (*release)(void);
} ls_mod_desc_t;

/* A function (or object) of module `id` by name. With `load` the module is
   brought in first if it is on the board (blocks for the read: console
   verbs); without, NULL until the user has opened the app. Use the address at
   once and do not keep it: a kept one keeps the module in memory. Callers that
   ask often use LS_MOD_FN. */
void *ls_mod_sym(const char *id, const char *name, bool load);
/* Pin a module across a call or a task. A task whose entry point is in the
   module must release its pin from firmware, after leaving module code. */
bool ls_mod_hold(const char *id);
void *ls_mod_hold_sym(const char *id, const char *name, bool load);
void ls_mod_drop(const char *id);
void ls_mod_task_exit(const char *id, bool psram) __attribute__((noreturn));

/* Somebody works with it by name: it stays for the next minute. */
void ls_mod_used(const char *id);
/* Changes each time a module comes or goes. */
unsigned ls_mod_generation(void);
/* ls_mod_sym, looked up again only after a module came or went. The address is
   kept inverted, so that it does not count as somebody holding the module. */
#define LS_MOD_FN(mod, sym, load)                                                              \
    ({                                                                                         \
        static uintptr_t not_;                                                                 \
        static unsigned gen_;                                                                  \
        const unsigned now_ = ls_mod_generation();                                             \
        uintptr_t p_ = __atomic_load_n(&gen_, __ATOMIC_ACQUIRE) == now_                        \
                           ? ~__atomic_load_n(&not_, __ATOMIC_RELAXED) : 0;                    \
        if (!p_ && (p_ = (uintptr_t)ls_mod_sym(mod, #sym, load)) != 0) {                       \
            __atomic_store_n(&gen_, 0, __ATOMIC_RELEASE);                                      \
            __atomic_store_n(&not_, ~p_, __ATOMIC_RELEASE);                                    \
            __atomic_store_n(&gen_, now_, __ATOMIC_RELEASE);                                   \
        }                                                                                      \
        if (load) ls_mod_used(mod);                                                            \
        (void *)p_;                                                                            \
    })

/* Whether module `id` is loaded. */
bool ls_mod_loaded(const char *id);
void ls_mod_want(const char *id);   /* a preloaded module this app works with: load it soon */

/* Once a UI tick: fetches modules that are missing or stale (after a
   firmware update) when the network is up. Cheap when there is nothing to do. */
void ls_mod_poll(void);

/* Memory for somebody else (ls_psram_room.c): closed modules go until `bytes`
   are free. Waits up to wait_ms; what is not done by then goes on. Any task. */
bool ls_mod_give_back(size_t bytes, int wait_ms);

/* `mod` console verb: list, load <id>, unload <id>|all, fetch. */
int ls_mod_command(int argc, char **argv);

#ifdef __cplusplus
}
#endif
#endif /* LS_MOD_H */
