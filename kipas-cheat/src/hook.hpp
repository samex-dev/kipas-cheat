// language: C++ header, file: hook.hpp
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Rebinds the engine's action-name compare PLT slot to our logger. Idempotent; safe to call
// repeatedly (the menu does, because the slot can be overwritten by lazy binding).
void kipas_hook_install(void);

// Writes everything observed to kipas_cheat.log.
void kipas_hook_dump(void);

#ifdef __cplusplus
}
#endif
