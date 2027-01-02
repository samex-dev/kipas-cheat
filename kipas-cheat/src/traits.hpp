// language: C++ header, file: traits.hpp
// Writes the player's own trait levels.
//
// Log 7 showed the live array: { char* name; int* level } with FANCY_FEET = 4,
// SPEED_DRIBBLER = 4, PHYSICAL_ACCELERATOR = 4 — the traits that decide which
// skill animations a player can perform. Log 8 proved the module finds that array in
// a real match (the label reported "traits 0" = validated, nothing to change, because
// the levels were already 4). So the level is now a menu control, and every trait block
// in memory is written, not just the longest one.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Finds the trait arrays if they are not cached yet, then writes `level` into every entry.
// Returns the number of entries actually changed, or -1 when no array has been located yet.
// Cheap once cached: it is meant to be called a couple of times a second.
int kipas_traits_apply(int level);

// Drops the cache so the next apply rescans (after a match change, for example).
void kipas_traits_reset(void);

// Total cached entries across all arrays (0 before the first successful scan).
int kipas_traits_count(void);

// Number of distinct trait arrays currently cached.
int kipas_traits_arrays(void);

// MB of writable memory read by the current/last sweep — the difference between "still
// looking" and "looked everywhere and there is nothing there".
long kipas_traits_scanned_mb(void);

// Completed sweeps since the last reset.
int kipas_traits_sweeps(void);

// How many applies in a row had to write something: high means the game is overwriting us,
// which is also proof that it reads these values.
int kipas_traits_contest(void);

#ifdef __cplusplus
}
#endif
