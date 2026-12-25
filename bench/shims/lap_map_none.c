/* The app API without a MAP: no kit is loaded and a reading has nowhere to go. */
#include "ls_mapkit.h"
#include "../../app-sdk/include/lakeshark_app.h"
const ls_mapkit *ls_mapkit_now;
int lap_observe_v1(const lap_observation_t *o)
{
    return o && o->size == sizeof(*o) ? LAP_RX_EUNSUPPORTED : LAP_RX_EINVAL;
}
