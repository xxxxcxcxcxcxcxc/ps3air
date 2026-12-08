#ifndef PS3AIR_IMPORT_H
#define PS3AIR_IMPORT_H

#include <stdbool.h>
#include <stdint.h>

/* nidgen initializes each slot to its own trampoline until the loader binds it. */
#define PS3AIR_DECLARE_IMPORT(name)                   \
    extern const volatile uint32_t name##_stub;      \
    extern const unsigned char __##name[]

static inline bool ps3air_import_bound(uint32_t slot, const void *trampoline)
{
    return slot != 0 && slot != (uintptr_t)trampoline;
}

#define PS3AIR_IMPORT_BOUND(name) ps3air_import_bound(name##_stub, __##name)

#endif
