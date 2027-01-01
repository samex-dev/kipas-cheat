// language: C++17, file: il2cpp_api.cpp, target: iOS arm64 (Unity IL2CPP)
#include "il2cpp_api.hpp"

#include <algorithm>
#include <cstring>
#include <chrono>
#include <thread>

#if defined(__APPLE__)
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/vm_region.h>
#include <mach/vm_map.h>
#else
#include <dlfcn.h>
#endif

namespace kipas {

namespace {

template <typename T>
void bind_sym(T& slot, const char* name, bool& ok) {
    slot = reinterpret_cast<T>(dlsym(RTLD_DEFAULT, name));
    if (!slot) ok = false;
}

}  // namespace

Il2CppApi& api() {
    static Il2CppApi inst;
    return inst;
}

bool Il2CppApi::bind() {
    bool ok = true;
    bind_sym(domain_get, "il2cpp_domain_get", ok);
    bind_sym(domain_assembly_open, "il2cpp_domain_assembly_open", ok);
    bind_sym(assembly_get_image, "il2cpp_assembly_get_image", ok);
    bind_sym(class_from_name, "il2cpp_class_from_name", ok);
    bind_sym(class_get_field_from_name, "il2cpp_class_get_field_from_name", ok);
    bind_sym(class_get_method_from_name, "il2cpp_class_get_method_from_name", ok);
    bind_sym(field_get_offset, "il2cpp_field_get_offset", ok);
    bind_sym(field_get_value, "il2cpp_field_get_value", ok);
    bind_sym(field_set_value, "il2cpp_field_set_value", ok);
    bind_sym(field_static_get_value, "il2cpp_field_static_get_value", ok);
    bind_sym(field_static_set_value, "il2cpp_field_static_set_value", ok);
    bind_sym(runtime_invoke, "il2cpp_runtime_invoke", ok);
    bind_sym(object_new, "il2cpp_object_new", ok);
    bind_sym(object_get_class, "il2cpp_object_get_class", ok);
    bind_sym(thread_attach, "il2cpp_thread_attach", ok);
    bind_sym(gc_disable, "il2cpp_gc_disable", ok);
    bind_sym(gc_enable, "il2cpp_gc_enable", ok);
    bind_sym(class_get_name, "il2cpp_class_get_name", ok);
    bind_sym(class_get_namespace, "il2cpp_class_get_namespace", ok);
    bind_sym(image_get_class_count, "il2cpp_image_get_class_count", ok);
    bind_sym(image_get_class, "il2cpp_image_get_class", ok);

    bound = ok;
    return ok;
}

bool Il2CppApi::wait_for_unity(int timeout_ms) {
    using clock = std::chrono::steady_clock;
    auto deadline = clock::now() + std::chrono::milliseconds(timeout_ms);
    while (clock::now() < deadline) {
        if (dlsym(RTLD_DEFAULT, "il2cpp_domain_get")) {
            if (!bind()) return false;          // symbols exist but the set is incomplete
            domain = domain_get();
            if (domain) return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    return false;
}

bool Il2CppApi::open_image(const std::string& assembly_name) {
    if (!bound || !domain) return false;
    if (game_image) return true;
    Il2CppAssembly* asm_ = domain_assembly_open(domain, assembly_name.c_str());
    if (!asm_) return false;
    game_image = assembly_get_image(asm_);
    return game_image != nullptr;
}

Il2CppClass* Il2CppApi::klass(const std::string& ns, const std::string& name) {
    if (!game_image) return nullptr;
    return class_from_name(game_image, ns.c_str(), name.c_str());
}

FieldInfo* Il2CppApi::field(Il2CppClass* k, const std::string& name) {
    if (!k) return nullptr;
    return class_get_field_from_name(k, name.c_str());
}

MethodInfo* Il2CppApi::method(Il2CppClass* k, const std::string& name, int argc) {
    if (!k) return nullptr;
    return class_get_method_from_name(k, name.c_str(), argc);
}

void* Il2CppApi::method_ptr(MethodInfo* m) {
    if (!m) return nullptr;
    // MethodInfo { void* methodPointer; ... } — stable across Unity 2019..6000.
    return *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(m) + 0x0);
}

bool Il2CppApi::read_field(Il2CppObject* obj, FieldInfo* f, void* out, size_t sz) {
    if (!obj || !f || !out || sz == 0) return false;
    if (!mem_readable(obj, sizeof(void*) * 2)) return false;
    memset(out, 0, sz);
    field_get_value(obj, f, out);
    return true;
}

bool Il2CppApi::write_field(Il2CppObject* obj, FieldInfo* f, const void* in, size_t sz) {
    if (!obj || !f || !in || sz == 0) return false;
    if (!mem_readable(obj, sizeof(void*) * 2)) return false;
    field_set_value(obj, f, const_cast<void*>(in));
    return true;
}

Il2CppObject* Il2CppApi::read_object_field(Il2CppObject* obj, FieldInfo* f) {
    Il2CppObject* out = nullptr;
    if (!read_field(obj, f, &out, sizeof(out))) return nullptr;
    if (!mem_readable(out, sizeof(void*) * 2)) return nullptr;
    return out;
}

void* Il2CppApi::read_static(FieldInfo* f, size_t sz, void* out) {
    if (!f || !out) return nullptr;
    memset(out, 0, sz);
    field_static_get_value(f, out);
    return out;
}

Il2CppObject* Il2CppApi::invoke(MethodInfo* m, Il2CppObject* self, void** args) {
    if (!m) return nullptr;
    Il2CppException* exc = nullptr;
    Il2CppObject* ret = runtime_invoke(m, self, args, &exc);
    // A managed exception here unwinds nothing — drop the return and keep the tick alive.
    if (exc) return nullptr;
    return ret;
}

bool mem_readable(const void* addr, size_t len) {
    if (!addr || len == 0) return false;
#if defined(__APPLE__)
    // iOS SDK exposes the vm_* family only; mach_vm_read_overwrite is macOS-only.
    vm_address_t target = reinterpret_cast<vm_address_t>(addr);
    vm_size_t out = 0;
    kern_return_t kr = vm_read_overwrite(mach_task_self(), target,
                                         static_cast<vm_size_t>(len), target, &out);
    return kr == KERN_SUCCESS && static_cast<size_t>(out) == len;
#else
    return true;  // host test build: no fault model, callers guard with nulls
#endif
}

#if defined(__APPLE__)
namespace {

// Walks readable, non-executable data regions and yields aligned 8-byte word windows.
template <typename Fn>
void for_each_heap_word(Fn&& fn) {
    vm_address_t addr = 0;
    const size_t chunk = 4 * 1024 * 1024;
    std::vector<uint8_t> buf(chunk);

    while (true) {
        vm_size_t region_size = 0;
        vm_region_submap_info_data_64_t info;
        mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
        natural_t depth = 0;
        kern_return_t kr = vm_region_recurse_64(mach_task_self(), &addr, &region_size, &depth,
                                                reinterpret_cast<vm_region_recurse_info_t>(&info),
                                                &count);
        if (kr != KERN_SUCCESS || region_size == 0) break;

        const bool usable = (info.protection & VM_PROT_READ) && !(info.protection & VM_PROT_EXECUTE);

        if (usable) {
            const vm_address_t end = addr + region_size;
            for (vm_address_t cur = addr; cur < end; cur += chunk) {
                const size_t left = static_cast<size_t>(end - cur);
                const vm_size_t want = static_cast<vm_size_t>(std::min(chunk, left));
                vm_size_t got = 0;
                kern_return_t rd = vm_read_overwrite(mach_task_self(), cur, want,
                                                     reinterpret_cast<vm_address_t>(buf.data()), &got);
                if (rd != KERN_SUCCESS || got < sizeof(uint64_t)) continue;
                if (!fn(cur, buf.data(), static_cast<size_t>(got))) return;
            }
        }
        addr += region_size;
        if (addr < region_size) break;  // overflow guard at the top of the address space
    }
}

}  // namespace
#endif

std::vector<Il2CppObject*> scan_instances(Il2CppClass* klass_ptr, size_t max_hits) {
    std::vector<Il2CppObject*> hits;
    if (!klass_ptr || max_hits == 0) return hits;
#if defined(__APPLE__)
    const uint64_t needle = reinterpret_cast<uint64_t>(klass_ptr);
    for_each_heap_word([&](vm_address_t base, const uint8_t* data, size_t len) -> bool {
        for (size_t off = 0; off + sizeof(uint64_t) <= len; off += 8) {
            uint64_t word;
            memcpy(&word, data + off, sizeof(word));
            if (word != needle) continue;
            // Object pointers past the klass field must themselves be readable,
            // otherwise this is a stale or unrelated klass reference.
            auto* obj = reinterpret_cast<Il2CppObject*>(base + off);
            if (!mem_readable(obj, sizeof(void*) * 2)) continue;
            Il2CppClass* self = api().object_get_class(obj);
            if (self != klass_ptr) continue;  // resident-object check rejects dead slots
            hits.push_back(obj);
            if (hits.size() >= max_hits) return false;
        }
        return true;
    });
#endif
    return hits;
}

// ---------------------------------------------------------------- Unity bridge

bool UnityBridge::init() {
    if (ready) return true;
    Il2CppApi& a = api();
    if (!a.game_image) return false;

    transform_class = a.class_from_name(a.game_image, "UnityEngine", "Transform");
    if (!transform_class) {
        // UnityEngine types live in their own image when they are not folded into the game asm.
        Il2CppAssembly* ue = a.domain_assembly_open(a.domain, "UnityEngine.CoreModule.dll");
        Il2CppImage* img = ue ? a.assembly_get_image(ue) : nullptr;
        if (!img) return false;
        transform_class = a.class_from_name(img, "UnityEngine", "Transform");
        component_class = a.class_from_name(img, "UnityEngine", "Component");
    } else {
        component_class = a.class_from_name(a.game_image, "UnityEngine", "Component");
    }
    if (!transform_class) return false;

    get_position = a.class_get_method_from_name(transform_class, "get_position", 0);
    set_position = a.class_get_method_from_name(transform_class, "set_position", 1);
    get_forward = a.class_get_method_from_name(transform_class, "get_forward", 0);

    // Component::get_transform is inherited — walk the game class itself when resolving,
    // Unity also exposes it directly on Transform's base for most builds.
    if (component_class) get_transform = a.class_get_method_from_name(component_class, "get_transform", 0);
    if (!get_transform) get_transform = a.class_get_method_from_name(transform_class, "get_transform", 0);

    ready = get_position && set_position && get_transform;
    return ready;
}

Il2CppObject* UnityBridge::transform_of(Il2CppObject* component) {
    if (!ready || !component) return nullptr;
    auto fn = reinterpret_cast<Il2CppObject* (*)(Il2CppObject*, void*)>(api().method_ptr(get_transform));
    if (!fn) return nullptr;
    Il2CppObject* t = fn(component, nullptr);
    if (!mem_readable(t, sizeof(void*) * 2)) return nullptr;
    return t;
}

bool UnityBridge::position(Il2CppObject* transform, Vec3* out) {
    if (!ready || !transform || !out) return false;
    auto fn = reinterpret_cast<Vec3 (*)(Il2CppObject*, void*)>(api().method_ptr(get_position));
    if (!fn) return false;
    *out = fn(transform, nullptr);
    return true;
}

bool UnityBridge::set_position_v(Il2CppObject* transform, const Vec3& v) {
    if (!ready || !transform) return false;
    auto fn = reinterpret_cast<void (*)(Il2CppObject*, Vec3, void*)>(api().method_ptr(set_position));
    if (!fn) return false;
    fn(transform, v, nullptr);
    return true;
}

bool UnityBridge::forward(Il2CppObject* transform, Vec3* out) {
    if (!ready || !transform || !out || !get_forward) return false;
    auto fn = reinterpret_cast<Vec3 (*)(Il2CppObject*, void*)>(api().method_ptr(get_forward));
    if (!fn) return false;
    *out = fn(transform, nullptr);
    return true;
}

UnityBridge& unity() {
    static UnityBridge inst;
    return inst;
}

}  // namespace kipas
