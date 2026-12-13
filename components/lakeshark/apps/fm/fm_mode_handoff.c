#include "fm_mode_handoff.h"

static bool mode_valid(int mode)
{
    return mode >= 0 && mode < FM_MODE_COUNT && mode != 6;
}

void fm_mode_handoff_request(fm_mode_handoff_t *handoff, fm_mode_t mode)
{
    if (!handoff || !mode_valid((int)mode)) return;
    __atomic_store_n(&handoff->pending_hz, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&handoff->pending_mode, (int)mode, __ATOMIC_RELEASE);
}

bool fm_mode_handoff_note_tune(fm_mode_handoff_t *handoff, uint32_t hz, fm_mode_t *mode)
{
    if (!handoff || !hz) return false;
    const int pending = __atomic_load_n(&handoff->pending_mode, __ATOMIC_ACQUIRE);
    if (!mode_valid(pending) || pending == (int)FM_MODE_SCAN) return false;
    __atomic_store_n(&handoff->pending_hz, hz, __ATOMIC_RELEASE);
    if (mode) *mode = (fm_mode_t)pending;
    return true;
}

fm_mode_t fm_mode_handoff_landing_mode(const fm_mode_handoff_t *handoff,
                                       fm_mode_t current)
{
    if (!handoff) return current;
    const int pending = __atomic_load_n(&handoff->pending_mode, __ATOMIC_ACQUIRE);
    return mode_valid(pending) ? (fm_mode_t)pending : current;
}

uint32_t fm_mode_handoff_take_tune(fm_mode_handoff_t *handoff)
{
    if (!handoff) return 0;
    return __atomic_exchange_n(&handoff->pending_hz, 0u, __ATOMIC_ACQ_REL);
}

bool fm_mode_handoff_take(fm_mode_handoff_t *handoff, fm_mode_t *mode)
{
    if (!handoff) return false;
    int pending = __atomic_exchange_n(&handoff->pending_mode, -1,
                                      __ATOMIC_ACQ_REL);
    if (!mode_valid(pending)) return false;
    if (mode) *mode = (fm_mode_t)pending;
    return true;
}

fm_mode_t fm_mode_handoff_resolve_entry(fm_mode_handoff_t *handoff,
                                        int retained_mode,
                                        fm_mode_t fallback_mode)
{
    fm_mode_t selected = mode_valid(retained_mode)
                       ? (fm_mode_t)retained_mode : fallback_mode;
    if (!mode_valid((int)selected)) selected = FM_MODE_POCSAG;

    fm_mode_t requested;
    if (fm_mode_handoff_take(handoff, &requested)) selected = requested;
    return selected;
}
