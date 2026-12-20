// SPDX-License-Identifier: GPL-3.0-only
#include "probe_driver.h"
#include "engine/peanuts/peanuts_memory_probe.h"
static int mode, fd = -1, normal_maps, unmap_tries;
static void *live;
static VkResult alloc(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a, VkDeviceMemory *o) {
    fd = memfd_create("probe-test", 0);
    assert(fd >= 0);
    assert(!ftruncate(fd, size));
    memories++;
    *o = (VkDeviceMemory)1;
    return 0;
}
static void release(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {
    assert(!live);
    close(fd);
    fd = -1;
    memories--;
}
static VkResult map(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize n, VkMemoryMapFlags flags, void **p) {
    normal_maps++;
    if (mode == 5) {
        *p = NULL;
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    assert(!live);
    live = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    assert(live != MAP_FAILED);
    maps++;
    *p = live;
    if (mode == 4 && normal_maps == 2) memset(live, 0, size);
    return 0;
}
static void unmap(VkDevice d, VkDeviceMemory m) {
    assert(live);
    assert(!munmap(live, size));
    live = NULL;
    unmaps++;
}
static VkResult map2(VkDevice d, const VkMemoryMapInfoKHR *i, void **p) {
    if (mode == 1) {
        *p = NULL;
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    assert(!live);
    const VkMemoryMapPlacedInfoEXT *pi = i->pNext;
    live = mmap(mode == 2 ? NULL : pi->pPlacedAddress, size, PROT_READ | PROT_WRITE,
                MAP_SHARED | (mode == 2 ? 0 : MAP_FIXED), fd, 0);
    assert(live != MAP_FAILED);
    maps++;
    *p = live;
    if (mode == 3) memset(live, 0, size);
    return 0;
}
static VkResult unmap2(VkDevice d, const VkMemoryUnmapInfoKHR *i) {
    if (mode == 6 && unmap_tries++ == 0) return VK_ERROR_MEMORY_MAP_FAILED;
    unmap(d, i->memory);
    return 0;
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
                 .vkMapMemory2KHR = map2,
                 .vkUnmapMemory2KHR = unmap2};
    char why[160];
    for (mode = 0; mode <= 6; mode++) {
        normal_maps = unmap_tries = 0;
        int ok = peanuts_placed_probe(&f, (VkDevice)1, 0, 1, 65536, why, sizeof why);
        assert(ok == (mode == 0));
        assert(!buffers && !memories && !live && maps == unmaps);
        if (mode == 1) assert(strstr(why, "placed remap, -5"));
    }
    f.vkMapMemory2KHR = NULL;
    assert(!peanuts_placed_probe(&f, (VkDevice)1, 0, 1, 4096, why, sizeof why));
    puts("placed probe: valid remap and seven failure/cleanup cases passed");
    return 0;
}
