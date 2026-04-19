#pragma once
#include <stdbool.h>

typedef struct {
    bool     enabled;
    char     name[32];  // null-terminated
} gift_info_t;

// Read gift info from flash "gift" partition
void gift_init(gift_info_t *info);
