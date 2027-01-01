#pragma once
#include <mach/mach.h>
typedef struct {
    unsigned int protection;
    unsigned int user_tag;
    unsigned long long offset;
} vm_region_submap_info_data_64_t;
typedef vm_region_submap_info_data_64_t *vm_region_recurse_info_t;
#define VM_REGION_SUBMAP_INFO_COUNT_64 9
kern_return_t vm_region_recurse_64(vm_map_t target_task, vm_address_t *address, vm_size_t *size,
                                   natural_t *nesting_depth, vm_region_recurse_info_t info,
                                   mach_msg_type_number_t *infoCnt);
