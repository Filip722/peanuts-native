// SPDX-License-Identifier: GPL-3.0-only
#include "probe_driver.h"
static int alias_mode, backing_fd = -1, export_fd = -1;
static void *mapped;

static VkResult alloc(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a, VkDeviceMemory *o) {
    assert(backing_fd < 0);
    backing_fd = memfd_create("fd-probe-backing", 0);
    assert(backing_fd >= 0);
    assert(!ftruncate(backing_fd, size));
    if (!alias_mode) {
        export_fd = memfd_create("fd-probe-export", 0);
        assert(export_fd >= 0);
        assert(!ftruncate(export_fd, size));
        uint32_t *e = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, export_fd, 0);
        assert(e != MAP_FAILED);
        for (size_t k = 0; k < size / 4; k++)
            e[k] = 0xA5A5A5A5u;
        assert(!munmap(e, size));
    }
    memories++;
    *o = (VkDeviceMemory)1;
    return 0;
}
static void release(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {
    assert(!mapped);
    assert(backing_fd >= 0);
    close(backing_fd);
    backing_fd = -1;
    memories--;
}
static VkResult map(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize n, VkMemoryMapFlags flags, void **p) {
    assert(!mapped);
    mapped = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, backing_fd, 0);
    assert(mapped != MAP_FAILED);
    maps++;
    *p = mapped;
    return 0;
}
static void unmap(VkDevice d, VkDeviceMemory m) {
    assert(mapped);
    assert(!munmap(mapped, size));
    mapped = NULL;
    unmaps++;
}
static VkResult getfd(VkDevice d, const VkMemoryGetFdInfoKHR *i, int *fd) {
    assert(i->handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT);
    *fd = dup(alias_mode ? backing_fd : export_fd);
    assert(*fd >= 0);
    return 0;
}
static void ext(VkPhysicalDevice pd, const VkPhysicalDeviceExternalBufferInfo *i, VkExternalBufferProperties *o) {
    assert(i->handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT);
    o->externalMemoryProperties.externalMemoryFeatures = VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT;
}
int main(void) {
    vka_fns f = {.vkCreateBuffer = create,
                 .vkDestroyBuffer = destroy,
                 .vkGetBufferMemoryRequirements = req,
                 .vkAllocateMemory = alloc,
                 .vkFreeMemory = release,
                 .vkBindBufferMemory = bind,
                 .vkMapMemory = map,
                 .vkUnmapMemory = unmap,
                 .vkGetMemoryFdKHR = getfd,
                 .vkGetPhysicalDeviceExternalBufferProperties = ext};
    VkPhysicalDeviceMemoryProperties mp = {0};
    mp.memoryTypeCount = 1;
    mp.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    char why[160];
    for (alias_mode = 0; alias_mode <= 1; alias_mode++) {
        int ok = vka_fd_probe(&f, (VkPhysicalDevice)1, (VkDevice)1, &mp, 0, 0, why, sizeof why);
        assert(ok == alias_mode);
        assert(strcmp(why, alias_mode ? "passed bidirectional fixed alias and mprotect"
                                      : "failed bidirectional fixed alias and mprotect") == 0);
        assert(!buffers && !memories && maps == unmaps && !mapped && backing_fd < 0);
        if (!alias_mode) {
            uint32_t *e = mmap(NULL, size, PROT_READ, MAP_SHARED, export_fd, 0);
            assert(e != MAP_FAILED);
            for (size_t k = 0; k < size / 4; k++)
                assert(e[k] == 0xA5A5A5A5u);
            assert(!munmap(e, size));
            close(export_fd);
            export_fd = -1;
        }
    }
    puts("fd alias probe: aliased and non-aliased exports handled without writes to a non-alias fd");
    return 0;
}
