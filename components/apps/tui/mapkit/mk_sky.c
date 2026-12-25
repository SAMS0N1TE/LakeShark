/* The map card's sun, moon and coordinates: a copy of its own when the card is
   a module, so the image carries none. None of the three keeps anything. */
#ifdef LS_MODULE_BUILD
#include "../ls_sun.c"
#include "../ls_suntimes.c"
#include "../ls_coords.c"
#endif
