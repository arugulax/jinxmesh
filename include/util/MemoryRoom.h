#pragma once
#include <cstddef>

#if defined(ARDUINO_ARCH_ESP32)
#include <esp_heap_caps.h>
#endif

/**
 * Whether the memory has a free piece of that size, with a little to spare. Asked before a std::string or std::vector
 * grows by what a server or a file says: where there is none, they do not fail, they end the program.
 */
inline bool memoryRoom(size_t bytes)
{
#if defined(ARDUINO_ARCH_ESP32)
    return heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) > bytes + 16 * 1024;
#else
    (void)bytes;
    return true;
#endif
}
