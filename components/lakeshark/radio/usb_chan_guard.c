/* The USB host driver's channel interrupt, without the abort: see usb_chan_guard.h.
 * hcd_dwc.c is compiled to call this in place of usb_dwc_hal_chan_decode_intr()
 * (CMakeLists.txt), so the SDK itself stays as it is. */
#include "usb_chan_guard.h"
#include "hal/usb_dwc_hal.h"
#include "hal/usb_dwc_ll.h"

_Static_assert(LS_USB_CH_DONE == USB_DWC_LL_INTR_CHAN_XFERCOMPL && LS_USB_CH_HALT == USB_DWC_LL_INTR_CHAN_CHHLTD &&
               LS_USB_CH_STALL == USB_DWC_LL_INTR_CHAN_STALL && LS_USB_CH_BABBLE == USB_DWC_LL_INTR_CHAN_BBLEER &&
               LS_USB_CH_NOBUF == USB_DWC_LL_INTR_CHAN_BNAINTR && LS_USB_CH_XACT == USB_DWC_LL_INTR_CHAN_XCS_XACT_ERR,
               "channel interrupt bits");

static uint32_t kept[16];               /* by channel number, 4 bits in the HAL */
static volatile uint32_t late;

uint32_t ls_usb_late_errors(void) { return late; }

usb_dwc_hal_chan_event_t ls_usb_chan_decode_intr(usb_dwc_hal_chan_t *chan);
usb_dwc_hal_chan_event_t ls_usb_chan_decode_intr(usb_dwc_hal_chan_t *chan)
{
    uint32_t intrs = usb_dwc_ll_hcint_read_and_clear_intrs(chan->regs);
    /* an error and its halt are a few clocks apart */
    for (int i = 0; i < 50 && (intrs & LS_USB_CH_ERRORS) && !(intrs & LS_USB_CH_HALT); i++)
        intrs |= usb_dwc_ll_hcint_read_and_clear_intrs(chan->regs);
    /* reported as an error already: a halt that comes after it is no finished transfer */
    if (!chan->flags.active && !chan->flags.halt_requested) return USB_DWC_HAL_CHAN_EVENT_NONE;
    const ls_usb_step_t s = ls_usb_chan_step(intrs, &kept[chan->flags.chan_idx],
                                             usb_dwc_ll_hcchar_chan_is_enabled(chan->regs), chan->flags.halt_requested);
    if (s.late) late = late + 1;
    if (s.disable) usb_dwc_ll_hcchar_disable_chan(chan->regs);
    switch (s.event) {
    case LS_USB_EV_ERROR:
        /* never ..._ERROR_BNA: _buffer_parse_error() in hcd_dwc.c aborts on it */
        chan->error = s.error == LS_USB_CH_STALL ? USB_DWC_HAL_CHAN_ERROR_STALL :
                      s.error == LS_USB_CH_BABBLE ? USB_DWC_HAL_CHAN_ERROR_PKT_BBL :
                      USB_DWC_HAL_CHAN_ERROR_XCS_XACT;
        chan->flags.active = 0;
        return USB_DWC_HAL_CHAN_EVENT_ERROR;
    case LS_USB_EV_HALTED:
        chan->flags.halt_requested = 0;
        chan->flags.active = 0;
        return USB_DWC_HAL_CHAN_EVENT_HALT_REQ;
    case LS_USB_EV_DONE:
        chan->flags.active = 0;
        return USB_DWC_HAL_CHAN_EVENT_CPLT;
    default:
        return USB_DWC_HAL_CHAN_EVENT_NONE;
    }
}
