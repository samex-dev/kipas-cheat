// language: C++17, file: cheat.hpp
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

#include "config.hpp"
#include "il2cpp_api.hpp"

namespace kipas {

struct ObjectSlot {
    std::string ns, name, instance_field;
    Il2CppClass* k = nullptr;
    Il2CppObject* obj = nullptr;
    std::string resolved_name;   // what the dump actually gave us, if a fallback matched
    uint64_t last_scan_ms = 0;
    bool scanned = false;
};

class Engine {
public:
    void set_config(const Config& c);
    Config config() const;

    void start();
    void stop();
    bool running() const { return running_.load(); }

    void set_master(bool on) { master_.store(on); }
    bool master() const { return master_.load(); }

    // Menu-facing state.
    struct Status {
        bool unity_bound = false;
        bool player_found = false;
        bool ball_found = false;
        bool dribble_ready = false;
        int rules_applied = 0;
        std::string detail;
    };
    Status status() const;

    // Runs one trainer tick on the calling thread. Exposed for the menu's "apply now".
    void tick();

private:
    void loop();
    bool resolve_all();
    Il2CppObject* acquire(ObjectSlot& slot, bool allow_scan);
    void apply_rules(Il2CppObject* player, Il2CppObject* ball);
    void do_magnet(Il2CppObject* player, Il2CppObject* ball);
    void do_dribble(Il2CppObject* player);
    void attach_thread();

    mutable std::mutex mtx_;
    Config cfg_;
    uint64_t cfg_gen_ = 0;

    ObjectSlot player_, ball_, defender_;
    Il2CppClass* dribble_class_ = nullptr;
    FieldInfo* dribble_field_ = nullptr;
    bool dribble_bound_ = false;
    uint64_t last_dribble_ms_ = 0;

    std::atomic<bool> running_{false};
    std::atomic<bool> master_{false};
    std::atomic<bool> stop_{false};
    std::thread worker_;

    mutable std::mutex status_mtx_;
    Status status_;

    bool attached_ = false;
};

Engine& engine();
uint64_t now_ms();

}  // namespace kipas
