// SPDX-License-Identifier: BSL-1.0
//
// What the builds for ThreadSanitizer call instead of two mach functions (the target vspk-tsan-map). No
// report is suppressed.
//
// The sanitizer follows mmap but not mach_vm_map. When the shared memory gets an address that a freed buffer
// had before, it reports the old accesses as a race. So this maps the memory over a region from mmap, whose
// history has been cleared.
//
// It does follow mach_vm_deallocate, but clears its own bookkeeping only after the memory is free (clang 21).
// If another thread gets the same addresses in between, one of the two crashes in __tsan::MetaMap (F-126).
// For munmap it does so before.
#undef mach_vm_map
#undef mach_vm_deallocate

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/mman.h>

kern_return_t vspk_tsan_vm_map(vm_map_t task, mach_vm_address_t *address, mach_vm_size_t size,
                               mach_vm_offset_t mask, int flags, mem_entry_name_port_t object,
                               memory_object_offset_t offset, boolean_t copy, vm_prot_t protection,
                               vm_prot_t max_protection, vm_inherit_t inheritance);

kern_return_t vspk_tsan_vm_map(vm_map_t task, mach_vm_address_t *address, mach_vm_size_t size,
                               mach_vm_offset_t mask, int flags, mem_entry_name_port_t object,
                               memory_object_offset_t offset, boolean_t copy, vm_prot_t protection,
                               vm_prot_t max_protection, vm_inherit_t inheritance) {
    void *const region = mmap(NULL, size, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (region == MAP_FAILED) return KERN_NO_SPACE;
    *address = (mach_vm_address_t)region;
    flags = (flags & ~VM_FLAGS_ANYWHERE) | VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE;
    const kern_return_t kr = mach_vm_map(task, address, size, mask, flags, object, offset, copy,
                                         protection, max_protection, inheritance);
    if (kr != KERN_SUCCESS) munmap(region, size);
    return kr;
}

kern_return_t vspk_tsan_vm_deallocate(vm_map_t task, mach_vm_address_t address, mach_vm_size_t size);

kern_return_t vspk_tsan_vm_deallocate(vm_map_t task, mach_vm_address_t address, mach_vm_size_t size) {
    if (task != mach_task_self()) return mach_vm_deallocate(task, address, size);
    return munmap((void *)address, size) == 0 ? KERN_SUCCESS : KERN_INVALID_ADDRESS;
}
