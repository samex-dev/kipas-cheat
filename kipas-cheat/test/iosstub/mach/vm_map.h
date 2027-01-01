#pragma once
#include <mach/mach.h>

kern_return_t vm_protect(vm_map_t target_task, vm_address_t address, vm_size_t size,
                         int set_maximum, int new_protection);
