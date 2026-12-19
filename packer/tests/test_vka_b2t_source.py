"""A texture upload can read two placed buffers while their pool join is still pending."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from packer.tests.test_vk_android_vwin import VKA, c_function


PRELUDE = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>

#define VLOG(...) ((void)0)
typedef uint64_t VkBuffer, VkDeviceSize;
typedef struct { VkDeviceSize srcOffset, dstOffset, size; } VkBufferCopy;
typedef struct { VkBuffer buf; void *ptr; VkDeviceSize off; } vka_span;
enum { PART = 16 << 20, FIRST = 1, SECOND, SCRATCH, SCRATCH_OFFSET = 256 };
static int g_cb, second_placed = 1, copies, barriers, scratch_allocs;
static struct { VkBuffer buf; VkBufferCopy region; } recorded[2];

static uint64_t vka_gpu_addr_run(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off) {
    if (addr >= 2 * PART || (addr >= PART && !second_placed)) return 0;
    *buf = addr < PART ? FIRST : SECOND;
    *off = addr % PART;
    return len < PART - *off ? len : PART - *off;
}
static int vka_scratch(VkDeviceSize bytes, VkDeviceSize align, vka_span *out) {
    assert(bytes == 262144 && SCRATCH_OFFSET % align == 0);
    *out = (vka_span){SCRATCH, 0, SCRATCH_OFFSET};
    scratch_allocs++;
    return 1;
}
static void record_copy(int cb, VkBuffer from, VkBuffer to, unsigned count, const VkBufferCopy *r) {
    assert(cb == g_cb && to == SCRATCH && count == 1 && copies < 2 && barriers == 1);
    recorded[copies].buf = from;
    recorded[copies++].region = *r;
}
static struct { void (*vkCmdCopyBuffer)(int, VkBuffer, VkBuffer, unsigned, const VkBufferCopy *); } vk = {record_copy};
static void vka_barrier(int cb) { assert(cb == g_cb); barriers++; }
'''

MAIN = r'''
int main(void) {
    VkBuffer buf;
    VkDeviceSize off;
    assert(b2t_source(1024, 1024, 256, &buf, &off) && buf == FIRST && off == 1024);
    assert(copies == 0 && barriers == 0 && scratch_allocs == 0);

    const uint64_t first_bytes = 36864, span = 262144;
    assert(!vka_gpu_addr(PART - first_bytes, span, &buf, &off));
    assert(b2t_source(PART - first_bytes, span, 256, &buf, &off));
    assert(buf == SCRATCH && off == SCRATCH_OFFSET && copies == 2 && barriers == 2 && scratch_allocs == 1);
    assert(recorded[0].buf == FIRST && recorded[0].region.srcOffset == PART - first_bytes);
    assert(recorded[0].region.dstOffset == off && recorded[0].region.size == first_bytes);
    assert(recorded[1].buf == SECOND && recorded[1].region.srcOffset == 0);
    assert(recorded[1].region.dstOffset == off + first_bytes && recorded[1].region.size == span - first_bytes);

    second_placed = 0;
    assert(!b2t_source(PART - first_bytes, span, 256, &buf, &off));
    assert(copies == 2 && barriers == 2 && scratch_allocs == 1);
    return 0;
}
'''


class BufferToTextureSource(unittest.TestCase):
    def test_straddling_source_is_gathered_in_queue_order(self):
        cc = shutil.which('cc')
        if not cc:
            self.skipTest('needs a C compiler')
        functions = c_function(VKA / 'vka_mem.c', 'int vka_gpu_addr(') + c_function(VKA / 'vka_exec.c', 'static int b2t_source(')
        with tempfile.TemporaryDirectory() as tmp:
            source, exe = Path(tmp) / 'source.c', Path(tmp) / 'source'
            source.write_text(PRELUDE + functions + MAIN)
            build = subprocess.run([cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fno-sanitize-recover=all', str(source), '-o', str(exe)],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
