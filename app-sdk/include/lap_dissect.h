#ifndef LAP_DISSECT_H
#define LAP_DISSECT_H

#include "lakeshark_app.h"

#define LAP_DISSECT_ID "dissect"
#define LAP_DISSECT_CAP_DIR "apps_data/dissect/files/caps/"
#define LAP_DISSECT_HEADER_BYTES 4096u
#define LAP_DISSECT_CAPTURE_ACTION 2
#define LAP_DISSECT_OPEN_ACTION 3

/* Trusted UI launches use notification=0 and a little-endian 32-bit value.
   Notification activations and ordinary launches belong to the caller. */
static inline uint32_t lap_dissect_activation(const lap_launch_data_t *launch, int action)
{
    if (launch->size != sizeof(*launch) || launch->version != 1 || launch->notification ||
        launch->action != action || launch->data_len != 4) return 0;
    const uint8_t *data = launch->data;
    return (uint32_t)data[0] | (uint32_t)data[1] << 8 |
           (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

#endif
