/* These experiment fixtures have no active I/Q consumer to stop. */
#include "lr_wf_session.h"

bool lr_wf_stop_if(lr_wf_consumer_t consume, void *ctx)
{
    (void)consume;
    (void)ctx;
    return false;
}
