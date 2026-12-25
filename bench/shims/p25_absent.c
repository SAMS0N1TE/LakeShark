/* TALK's quiet page asks P25 how the control channel is read. A test that draws
   the shell and links no P25 receiver has none: nothing is heard. */
#include "../../components/lakeshark/apps/p25/p25_health.h"
#include "../../components/lakeshark/apps/p25/p25_state.h"
p25_state_t P25;
bool p25_health_read(p25_health_snapshot_t *out) { (void)out; return false; }
