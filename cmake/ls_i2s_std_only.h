/* Every board here opens its speaker and microphone in I2S standard mode. The
   codec library asks the channel for its mode and would bring the drivers for
   PDM and TDM along, 8.6 KB of flash. Included before its data interface
   (CMakeLists.txt); a channel in another mode is then "not supported". */
#pragma once
#include "soc/soc_caps.h"
#undef SOC_I2S_SUPPORTS_PDM
#undef SOC_I2S_SUPPORTS_TDM
