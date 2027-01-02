// iOS-accurate stub: the signatures the Xcode SDK actually advertises (32-bit mach_vm_*
// entry points do NOT exist on iOS — vm_* is what is available).
#pragma once
#include <stdint.h>
typedef unsigned int mach_port_t;
typedef unsigned int natural_t;
typedef unsigned int mach_msg_type_number_t;
#ifdef __LP64__
typedef unsigned long vm_address_t;
typedef unsigned long vm_size_t;
typedef unsigned long vm_offset_t;
#else
typedef uint32_t vm_address_t;
typedef uint32_t vm_size_t;
typedef uint32_t vm_offset_t;
#endif
typedef int kern_return_t;
typedef mach_port_t vm_map_t;
typedef vm_map_t task_t;
#define KERN_SUCCESS 0
#define KERN_FAILURE 1
#define KERN_INVALID_ADDRESS 1
#define VM_PROT_READ 0x1
#define VM_PROT_EXECUTE 0x4
#define VM_PROT_WRITE 0x2
#define VM_PROT_COPY 0x10
task_t mach_task_self(void);
kern_return_t vm_read_overwrite(vm_map_t target_task, vm_address_t address, vm_size_t size,
                                vm_address_t data, vm_size_t *outsize);
kern_return_t vm_write(vm_map_t target_task, vm_address_t address, vm_address_t data,
                       vm_size_t size);
