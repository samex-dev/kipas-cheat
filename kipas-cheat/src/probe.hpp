// language: C++ header, file: probe.hpp
// Dumps what the running process actually looks like around the engine's tuning keys.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Safe to call from any thread; it only reads its own process memory. Never call on main
// directly — run it on a background queue because a full walk takes seconds.
void kipas_probe(const char* tag);

// 1 while a scan is in flight. The menu needs this: its status label is rewritten by a
// timer every tick, which silently ate the "probing…" message and left no way to tell
// whether a scan had finished.
int kipas_probe_running(void);

// Milliseconds since the last scan ended, or -1 if none has run in this session.
long long kipas_probe_last_done_ms(void);

#ifdef __cplusplus
}
#endif
