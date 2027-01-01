// language: C++ header, file: traits.hpp
// Writes the player's own trait levels.
//
// Log 7 showed the live array: { char* name; int* level } with FANCY_FEET = 4,
// SPEED_DRIBBLER = 4, PHYSICAL_ACCELERATOR = 4 — the traits that decide which
// skill animations a player can perform. This finds that array in memory and sets the
// level on every entry it can prove is an entry.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Finds the trait array if it is not cached yet, then writes `level` into every entry.
// Returns the number of entries written, or -1 when no array has been located.
// Cheap once cached: it is meant to be called a couple of times a second.
int kipas_traits_apply(int level);

// Drops the cache so the next apply rescans (after a match change, for example).
void kipas_traits_reset(void);

// Number of entries currently cached (0 before the first successful scan).
int kipas_traits_count(void);

#ifdef __cplusplus
}
#endif
