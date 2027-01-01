// language: C++17, file: cheat.cpp, target: iOS arm64 (Unity IL2CPP)
#include "cheat.hpp"

#include <chrono>
#include <cmath>
#include <cstring>

namespace kipas {

uint64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

Engine& engine() {
    static Engine inst;
    return inst;
}

void Engine::set_config(const Config& c) {
    std::lock_guard<std::mutex> lk(mtx_);
    cfg_ = c;
    ++cfg_gen_;
    // Force re-resolution: the dump may have changed every name in the file.
    player_.k = ball_.k = defender_.k = nullptr;
    player_.obj = ball_.obj = defender_.obj = nullptr;
    player_.scanned = ball_.scanned = defender_.scanned = false;
    dribble_class_ = nullptr;
    dribble_bound_ = false;
    unity().ready = false;
}

Config Engine::config() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return cfg_;
}

Engine::Status Engine::status() const {
    std::lock_guard<std::mutex> lk(status_mtx_);
    return status_;
}

void Engine::start() {
    if (running_.exchange(true)) return;
    stop_.store(false);
    worker_ = std::thread([this] { loop(); });
}

void Engine::stop() {
    if (!running_.exchange(false)) return;
    stop_.store(true);
    if (worker_.joinable()) worker_.join();
}

void Engine::attach_thread() {
    if (attached_) return;
    Il2CppApi& a = api();
    if (a.thread_attach && a.domain) {
        a.thread_attach(a.domain);
        attached_ = true;
    }
}

void Engine::loop() {
    Il2CppApi& a = api();

    // A first launch of this game downloads ~3 GB before Unity is up. Waiting on a fixed
    // timeout used to kill the trainer for the whole session — keep polling instead, and only
    // say something in the status line once.
    while (!stop_.load()) {
        if (!a.bound || !a.domain) {
            if (!a.wait_for_unity(5000)) {
                {
                    std::lock_guard<std::mutex> lk(status_mtx_);
                    if (status_.detail.empty())
                        status_.detail = "waiting for UnityFramework il2cpp_* exports";
                }
                std::this_thread::sleep_for(std::chrono::seconds(2));
                continue;
            }
            std::lock_guard<std::mutex> lk(status_mtx_);
            status_.detail = "unity bound";
        }

        attach_thread();

        int interval;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            interval = cfg_.tick_ms < 10 ? 10 : cfg_.tick_ms;
        }
        if (master_.load()) tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(interval));
    }
    running_.store(false);
}

bool Engine::resolve_all() {
    Config cfg;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        cfg = cfg_;
    }

    Il2CppApi& a = api();
    if (!a.game_image && !a.open_image(cfg.assembly)) return false;

    bool ok = true;
    if (!player_.k) {
        player_.ns = cfg.player_namespace;
        player_.name = cfg.player_class;
        player_.instance_field = cfg.player_instance_field;
        player_.k = a.klass(cfg.player_namespace, cfg.player_class);
        if (!player_.k) ok = false;
    }
    if (!ball_.k && !cfg.ball_class.empty()) {
        ball_.ns = cfg.ball_namespace;
        ball_.name = cfg.ball_class;
        ball_.instance_field = cfg.ball_instance_field;
        ball_.k = a.klass(cfg.ball_namespace, cfg.ball_class);
    }
    if (!defender_.k && !cfg.defender_class.empty()) {
        defender_.ns = cfg.defender_namespace;
        defender_.name = cfg.defender_class;
        defender_.k = a.klass(cfg.defender_namespace, cfg.defender_class);
    }
    if (!dribble_bound_ && !cfg.dribble_method.empty()) {
        Il2CppClass* k = a.klass(cfg.player_namespace, cfg.player_class);
        if (k) {
            dribble_field_ = nullptr;
            dribble_class_ = k;
            dribble_bound_ = true;   // method resolved lazily by name+argc each tick
        }
    }
    unity().init();

    std::lock_guard<std::mutex> lk(status_mtx_);
    status_.unity_bound = true;
    status_.dribble_ready = dribble_bound_;
    return ok;
}

Il2CppObject* Engine::acquire(ObjectSlot& slot, bool allow_scan) {
    Il2CppApi& a = api();
    if (!slot.k) return nullptr;

    // Fast path: the cached object is still alive and still of the right class.
    if (slot.obj) {
        if (mem_readable(slot.obj, sizeof(void*) * 2) && a.object_get_class(slot.obj) == slot.k)
            return slot.obj;
        // The object died (round ended, scene reloaded). Forget the "already scanned" flag
        // so the next call is allowed to look again instead of returning nothing forever.
        slot.obj = nullptr;
        slot.scanned = false;
    }

    // Static singleton field (the cheapest and most stable source when the game has one).
    if (!slot.instance_field.empty()) {
        FieldInfo* f = a.field(slot.k, slot.instance_field);
        Il2CppObject* found = nullptr;
        if (f) {
            a.read_static(f, sizeof(found), &found);
            if (mem_readable(found, sizeof(void*) * 2) && a.object_get_class(found) == slot.k) {
                slot.obj = found;
                return slot.obj;
            }
        }
    }

    if (!allow_scan || slot.scanned) return nullptr;
    if (now_ms() - slot.last_scan_ms < 2000) return nullptr;
    slot.last_scan_ms = now_ms();

    int hits;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        hits = cfg_.scan_max_hits;
    }
    auto found = scan_instances(slot.k, static_cast<size_t>(hits));
    slot.scanned = true;
    if (found.empty()) return nullptr;
    slot.obj = found.front();
    return slot.obj;
}

void Engine::apply_rules(Il2CppObject* player, Il2CppObject* ball) {
    Config cfg;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        cfg = cfg_;
    }
    if (!cfg.rules_enabled || cfg.rules.empty()) return;

    Il2CppApi& a = api();
    int applied = 0;

    for (const auto& rule : cfg.rules) {
        if (!rule.enabled) continue;
        bool is_ball = (rule.target == "ball");
        ObjectSlot& slot = is_ball ? ball_ : player_;
        Il2CppObject* target = is_ball ? ball : player;
        if (!slot.k) continue;
        FieldInfo* f = a.field(slot.k, rule.field);
        if (!f) continue;
        if (!target && !rule.target.empty()) continue;  // instance field needs a live object

        auto read_num = [&](double* out) -> bool {
            if (rule.type == "float") { float v = 0; if (!a.read_field(target, f, &v, sizeof v)) return false; *out = v; }
            else if (rule.type == "double") { double v = 0; if (!a.read_field(target, f, &v, sizeof v)) return false; *out = v; }
            else if (rule.type == "bool") { bool v = false; if (!a.read_field(target, f, &v, sizeof v)) return false; *out = v ? 1.0 : 0.0; }
            else if (rule.type == "long") { int64_t v = 0; if (!a.read_field(target, f, &v, sizeof v)) return false; *out = static_cast<double>(v); }
            else { int32_t v = 0; if (!a.read_field(target, f, &v, sizeof v)) return false; *out = v; }
            return true;
        };
        auto write_num = [&](double in) -> bool {
            if (rule.type == "float") { float v = static_cast<float>(in); return a.write_field(target, f, &v, sizeof v); }
            if (rule.type == "double") { double v = in; return a.write_field(target, f, &v, sizeof v); }
            if (rule.type == "bool") { bool v = in != 0.0; return a.write_field(target, f, &v, sizeof v); }
            if (rule.type == "long") { int64_t v = static_cast<int64_t>(in); return a.write_field(target, f, &v, sizeof v); }
            int32_t v = static_cast<int32_t>(in);
            return a.write_field(target, f, &v, sizeof v);
        };

        double out = rule.value;
        if (rule.mode == "add" || rule.mode == "mul") {
            double cur = 0;
            if (!read_num(&cur)) continue;
            out = (rule.mode == "add") ? cur + rule.value : cur * rule.value;
        }
        // "mul" against a value already scaled compounds every tick — clamp the obvious
        // runaway so a 1.5x speed rule does not become 1e30 in two seconds.
        if (rule.mode == "mul" && rule.type == "float" && std::fabs(out) > 1e6f) continue;
        if (write_num(out)) ++applied;
    }

    std::lock_guard<std::mutex> lk(status_mtx_);
    status_.rules_applied = applied;
}

void Engine::do_magnet(Il2CppObject* player, Il2CppObject* ball) {
    if (!player || !ball) return;
    float hold, fwd, up;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!cfg_.magnet_enabled) return;
        hold = cfg_.magnet_hold_dist;
        fwd = cfg_.magnet_forward;
        up = cfg_.magnet_up;
    }

    UnityBridge& u = unity();
    Il2CppObject* pt = u.transform_of(player);
    Il2CppObject* bt = u.transform_of(ball);
    if (!pt || !bt) return;

    Vec3 ppos, fw, bpos;
    if (!u.position(pt, &ppos) || !u.forward(pt, &fw) || !u.position(bt, &bpos)) return;

    const float dx = bpos.x - ppos.x, dy = bpos.y - ppos.y, dz = bpos.z - ppos.z;
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (dist > hold) return;   // never teleport a ball you do not already control

    Vec3 goal{ppos.x + fw.x * fwd, ppos.y + fw.y * fwd + up, ppos.z + fw.z * fwd};
    u.set_position_v(bt, goal);
}

void Engine::do_dribble(Il2CppObject* player) {
    if (!player) return;
    Config cfg;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        cfg = cfg_;
    }
    if (!cfg.dribble_enabled || cfg.dribble_method.empty()) return;
    if (now_ms() - last_dribble_ms_ < static_cast<uint64_t>(cfg.dribble_cooldown_ms)) return;

    // Range gate: only fire the move when a defender is actually near enough to matter.
    if (!cfg.defender_class.empty() && defender_.k) {
        Il2CppObject* def = acquire(defender_, true);
        if (def) {
            UnityBridge& u = unity();
            Il2CppObject* dt = u.transform_of(def);
            Il2CppObject* pt = u.transform_of(player);
            Vec3 dp, pp;
            if (dt && pt && u.position(dt, &dp) && u.position(pt, &pp)) {
                const float dx = dp.x - pp.x, dy = dp.y - pp.y, dz = dp.z - pp.z;
                if (std::sqrt(dx * dx + dy * dy + dz * dz) > cfg.dribble_range) return;
            }
        }
    }

    // Some builds expose several overloads; try the exact arg count first, then 0..2.
    int argc = cfg.dribble_argc;
    MethodInfo* m = api().method(dribble_class_, cfg.dribble_method, argc);
    if (!m) {
        for (int i = 0; i <= 2 && !m; ++i) {
            m = api().method(dribble_class_, cfg.dribble_method, i);
            if (m) argc = i;
        }
    }
    if (!m) return;

    // runtime_invoke dereferences every parameter slot, so a zero-arg call is the only case
    // that may pass nullptr. Give each slot real storage holding a zeroed default.
    argc = argc < 0 ? 0 : (argc > 4 ? 4 : argc);
    uint64_t storage[4] = {0, 0, 0, 0};
    void* argv[4] = {nullptr, nullptr, nullptr, nullptr};
    for (int i = 0; i < argc; ++i) argv[i] = &storage[i];

    api().invoke(m, player, argc ? argv : nullptr);
    last_dribble_ms_ = now_ms();
}

void Engine::tick() {
    if (!resolve_all()) return;
    attach_thread();

    Il2CppObject* player = acquire(player_, true);
    Il2CppObject* ball = ball_.k ? acquire(ball_, true) : nullptr;

    {
        std::lock_guard<std::mutex> lk(status_mtx_);
        status_.player_found = player != nullptr;
        status_.ball_found = ball != nullptr;
    }

    apply_rules(player, ball);
    do_magnet(player, ball);
    do_dribble(player);
}

}  // namespace kipas
