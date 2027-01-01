#pragma once
#include <stdint.h>
// The three dyld entry points this project actually uses.
intptr_t _dyld_get_image_vmaddr_slide(uint32_t image_index);
uint32_t _dyld_image_count(void);
const void* _dyld_get_image_header(uint32_t image_index);
