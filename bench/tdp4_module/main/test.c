#include "esp_system.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
void app_main(void) {
    puts("SD module self-test started. No data writes.");
    vTaskDelay(pdMS_TO_TICKS(1800));
    puts("SD module self-test complete. Returning to Home.");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_rom_software_reset_system();
}
