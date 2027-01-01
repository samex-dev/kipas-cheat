// language: C++17, file: config.hpp, target: shared by tweak + menu
// Every class/field/method name the engine touches lives here, so a patch that renames
// internals costs you a JSON edit, not a rebuild.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace kipas {

struct FieldRule {
    std::string target;   // "player" | "ball" | "all_players"
    std::string field;    // managed field name, as it appears in dump.cs
    std::string type;     // "float" | "int" | "double" | "bool" | "long"
    std::string mode;     // "set" | "add" | "mul"
    double value = 0.0;
    bool enabled = true;
};

struct Config {
    std::string assembly = "Assembly-CSharp.dll";

    // Controlled player — the object the engine drives.
    std::string player_namespace;
    std::string player_class;
    std::string player_instance_field;   // static field on player_class, blank => heap scan

    // Ball — needed for magnet + auto dribble positioning.
    std::string ball_namespace;
    std::string ball_class;
    std::string ball_instance_field;

    // Opponent class used for range checks (blank => auto dribble fires on cooldown only).
    std::string defender_namespace;
    std::string defender_class;

    // The game's own dribble / skill-move method, invoked on the player.
    bool dribble_enabled = true;
    std::string dribble_method;
    int dribble_argc = 0;
    int dribble_cooldown_ms = 350;
    float dribble_range = 6.5f;

    // Ball magnet: pins the ball in front of the controlled player.
    bool magnet_enabled = false;
    float magnet_hold_dist = 1.35f;      // only grabs a ball already this close
    float magnet_forward = 0.55f;        // metres ahead of the player
    float magnet_up = 0.12f;

    bool rules_enabled = true;
    std::vector<FieldRule> rules;

    int tick_ms = 50;                    // 20 Hz trainer loop
    int scan_max_hits = 8;
};

}  // namespace kipas
