#if defined(LS_MODULE_BUILD)
#include <stdio.h>
#include <stdlib.h>
#define exit(code) ((void)(code))
#include "../../../p25_phase2/upstream/mbelib.c"
#include "../../../p25_phase2/upstream/ambe.c"
#else
typedef int nxdn_mbe_unused_t;
#endif
