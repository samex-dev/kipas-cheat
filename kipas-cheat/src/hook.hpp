// language: C++ header, file: hook.hpp
#pragma once

#include <stddef.h>   // size_t

#ifdef __cplusplus
extern "C" {
#endif

// Rebinds the engine's action-name compare PLT slot to our logger. Idempotent; safe to call
// repeatedly (the menu does, because the slot can be overwritten by lazy binding).
void kipas_hook_install(void);

// Writes everything observed to kipas_cheat.log.
void kipas_hook_dump(void);

// How many distinct (site, key) pairs the hook has recorded. The hook is armed from the
// first tick onward — this is only so the panel can show that it is alive.
size_t kipas_hook_distinct(void);

#ifdef __cplusplus
}
#endif
