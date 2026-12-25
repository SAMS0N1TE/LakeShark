/* No map to centre and no node heard, for tests that link CHAT without them. */
#include "ls_map.h"
#include "ls_nodes.h"
void ls_map_center(double lat, double lon) { (void)lat; (void)lon; }
bool ls_nodes_get(uint8_t net, uint64_t id, ls_node_t *out) { (void)net; (void)id; (void)out; return false; }
