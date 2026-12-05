#pragma once
#include <stdbool.h>
#include <stdint.h>
bool fatInitDefault(void);
bool fatInit(int32_t cache_size_pages, bool set_as_default_device);
