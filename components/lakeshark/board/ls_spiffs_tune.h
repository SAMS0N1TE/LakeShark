/* App storage: which block SPIFFS cleans first.

   Its own weights put a block's age (50) far above the deleted pages in it
   (5), so a storage full of old app versions cleaned blocks that gave little
   back, and one app took a minute or two to go in. With the age left out the
   block with the most deleted pages goes first: 9 passes in place of 76 on a
   board's own storage. New pages still go round every block in turn.

   Included before every SPIFFS source (cmake/ls_spiffs_tune.cmake). */
#pragma once
#include "spiffs_config.h"
#undef SPIFFS_GC_HEUR_W_ERASE_AGE
#define SPIFFS_GC_HEUR_W_ERASE_AGE (0)
