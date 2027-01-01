// language: C++17, file: il2cpp_api.hpp, target: iOS arm64 (Unity IL2CPP), + Linux-hostable for syntax tests
// Thin resolver over the exported il2cpp_* C API of UnityFramework. No headers shipped by Unity,
// so every entry point is declared here and bound at runtime with dlsym(RTLD_DEFAULT).
#pragma once

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

struct Il2CppDomain;
struct Il2CppAssembly;
struct Il2CppImage;
struct Il2CppClass;
struct Il2CppObject;
struct Il2CppType;
struct Il2CppException;
struct FieldInfo;
struct MethodInfo;

namespace kipas {

// Il2CppObject is {Il2CppClass* klass; void* monitor;} on 64-bit with the default GC layout
// used by Unity's Boehm build, so field 0 of every managed object is the klass pointer.
struct alignas(8) ManagedObject {
    void* klass;
    void* monitor;
};

// Unity's Vector3, layout-matched. Passed by value across the IL2CPP boundary via methodPointer,
// returned in x0/x1 on arm64 (12 bytes -> INTEGER class, two registers).
struct Vec3 {
    float x, y, z;
};

struct Il2CppApi {
    // --- exported functions -------------------------------------------------
    Il2CppDomain* (*domain_get)();
    Il2CppAssembly* (*domain_assembly_open)(Il2CppDomain*, const char*);
    Il2CppImage* (*assembly_get_image)(const Il2CppAssembly*);
    Il2CppClass* (*class_from_name)(const Il2CppImage*, const char*, const char*);
    FieldInfo* (*class_get_field_from_name)(Il2CppClass*, const char*);
    MethodInfo* (*class_get_method_from_name)(Il2CppClass*, const char*, int);
    size_t (*field_get_offset)(FieldInfo*);
    void (*field_get_value)(Il2CppObject*, FieldInfo*, void*);
    void (*field_set_value)(Il2CppObject*, FieldInfo*, void*);
    void (*field_static_get_value)(FieldInfo*, void*);
    void (*field_static_set_value)(FieldInfo*, void*);
    Il2CppObject* (*runtime_invoke)(MethodInfo*, void*, void**, Il2CppException**);
    Il2CppObject* (*object_new)(Il2CppClass*);
    Il2CppClass* (*object_get_class)(Il2CppObject*);
    void* (*thread_attach)(Il2CppDomain*);
    void (*gc_disable)();
    void (*gc_enable)();
    const char* (*class_get_name)(Il2CppClass*);
    const char* (*class_get_namespace)(Il2CppClass*);
    size_t (*image_get_class_count)(const Il2CppImage*);
    Il2CppClass* (*image_get_class)(const Il2CppImage*, size_t);

    bool bound = false;

    // Binds every pointer above. Returns false while UnityFramework is not yet in the process.
    bool bind();
    // Blocks up to timeout_ms waiting for the il2cpp exports to appear (dyld loads
    // UnityFramework after this dylib's constructor runs).
    bool wait_for_unity(int timeout_ms);

    Il2CppDomain* domain = nullptr;
    Il2CppImage* game_image = nullptr;

    bool open_image(const std::string& assembly_name);   // e.g. "Assembly-CSharp.dll"
    Il2CppClass* klass(const std::string& ns, const std::string& name);
    FieldInfo* field(Il2CppClass*, const std::string& name);
    MethodInfo* method(Il2CppClass*, const std::string& name, int argc);
    void* method_ptr(MethodInfo*);

    // Managed field helpers, all null-safe.
    bool read_field(Il2CppObject* obj, FieldInfo*, void* out, size_t sz);
    bool write_field(Il2CppObject* obj, FieldInfo*, const void* in, size_t sz);
    Il2CppObject* read_object_field(Il2CppObject* obj, FieldInfo*);
    void* read_static(FieldInfo*, size_t sz, void* out);

    Il2CppObject* invoke(MethodInfo*, Il2CppObject* self, void** args);
};

Il2CppApi& api();

// True if [addr, addr+len) is readable in this process — every dereference of a scanned
// candidate goes through this first, so a wrong klass hit returns false instead of EXC_BAD_ACCESS.
bool mem_readable(const void* addr, size_t len);

// Heap scan for live managed objects whose klass pointer equals `klass_ptr`.
// Last-resort instance acquisition when the game exposes no static singleton field.
std::vector<Il2CppObject*> scan_instances(Il2CppClass* klass_ptr, size_t max_hits);

// Unity helper: resolution of UnityEngine.Transform / Vector3 accessors, cached.
struct UnityBridge {
    Il2CppClass* transform_class = nullptr;
    Il2CppClass* component_class = nullptr;
    MethodInfo* get_transform = nullptr;
    MethodInfo* get_position = nullptr;
    MethodInfo* set_position = nullptr;
    MethodInfo* get_forward = nullptr;
    MethodInfo* get_transform_gameobject = nullptr;
    bool ready = false;

    bool init();
    Il2CppObject* transform_of(Il2CppObject* component);
    bool position(Il2CppObject* transform, Vec3* out);
    bool set_position_v(Il2CppObject* transform, const Vec3& v);
    bool forward(Il2CppObject* transform, Vec3* out);
};

UnityBridge& unity();

}  // namespace kipas
