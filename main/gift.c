#include "gift.h"
#include "esp_partition.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "gift";

void gift_init(gift_info_t *info)
{
    memset(info, 0, sizeof(*info));
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, 0x41, "gift");
    if (!part) {
        ESP_LOGW(TAG, "Gift partition not found");
        return;
    }
    uint8_t buf[32];
    if (esp_partition_read(part, 0, buf, sizeof(buf)) != ESP_OK) {
        ESP_LOGW(TAG, "Failed to read gift partition");
        return;
    }
    if (buf[0] != 0x01) return;           // not enabled
    info->enabled = true;
    memcpy(info->name, &buf[1], 31);
    info->name[31] = '\0';                // ensure null-terminated
}
