// language: C++ header, file: probe.hpp
// Dumps what the running process actually looks like around the engine's tuning keys.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Safe to call from any thread; it only reads its own process memory. Never call on main
// directly — run it on a background queue because a full walk takes seconds.
void kipas_probe(const char* tag);

#ifdef __cplusplus
}
#endif
