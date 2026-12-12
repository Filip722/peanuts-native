"""The command encoder's ring (engine/gfx/vk_android/vka_enc.c) has room past its end that no record uses: Qualcomm's driver reads past the end of a call's arrays,
and a record that ended at the ring's last bytes had it read the allocator's guard page (SIGSEGV in vulkan.adreno.so on the vk-enc thread;
peanuts-docs/reference/rendering.md, "Qualcomm's driver reads past the command encoder's ring (Android)")."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ENC = REPO / 'engine/gfx/vk_android/vka_enc.c'


class EncoderRing(unittest.TestCase):
    def setUp(self):
        self.src = ENC.read_text(encoding='utf-8')

    def body(self, head):
        i = self.src.index(head)
        return self.src[i:self.src.index('\n}\n', i)]

    def test_room_size(self):
        m = re.search(r'enum \{ RING_ROOM = (\d+) \};', self.src)
        self.assertIsNotNone(m, 'RING_ROOM is defined')
        self.assertGreaterEqual(int(m.group(1)), 64, 'room for a driver read of several 16-byte pieces past the last array')

    def test_allocation_has_the_room_zeroed(self):
        up = self.body('static int up(void) {')
        self.assertIn('malloc(RING + RING_ROOM)', up)
        self.assertNotIn('malloc(RING)', up)
        self.assertIn('memset(g_ring + RING, 0, RING_ROOM)', up)

    def test_records_stay_inside_the_ring(self):
        # rec_alloc wraps at RING, not at RING + RING_ROOM: the room is never handed to a record
        alloc = self.body('static void *rec_alloc(uint32_t id, size_t n) {')
        self.assertIn('if (pos + n > RING) {', alloc)
        self.assertNotIn('RING_ROOM', alloc)
        self.assertIn('g_ring + t % RING', self.src, 'the encoder thread reads records modulo RING')

    @unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
    def test_optional_arrays_use_only_the_bytes_copied(self):
        src = self.src
        header = src[src.index('typedef struct { uint32_t id, size; } hdr;'):src.index('static long fwait(')]
        records = src[src.index('#define CB_FIELD'):src.index('static inline int mine(')]
        copy = src[src.index('static inline uint8_t *cpy('):src.index('#define END()')]
        render = self.body('static void VKAPI_CALL e_vkCmdBeginRendering(') + '\n}\n'
        bind = self.body('static void VKAPI_CALL e_vkCmdBindVertexBuffers2(') + '\n}\n'
        code = r'''
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
''' + header + records + copy + r'''
static size_t reserved;
#define rec_alloc(id, n) (reserved = (n), malloc(reserved))
#define DIRECT(...) ((void)0)
#define FALLBACK(...) abort()
#define END() do { assert(at == (uint8_t *)r + reserved); free(r); } while (0)
''' + render + bind + r'''
int main(void) {
    VkRenderingAttachmentInfo color = {0}, depth = {0};
    VkRenderingInfo ri = {.colorAttachmentCount = 1, .pColorAttachments = &color};
    e_vkCmdBeginRendering(NULL, &ri);
    ri.pDepthAttachment = &depth;
    e_vkCmdBeginRendering(NULL, &ri);
    ri.pStencilAttachment = &depth;
    e_vkCmdBeginRendering(NULL, &ri);
    VkBuffer b[2] = {0};
    VkDeviceSize o[2] = {0}, sz[2] = {32, 48}, st[2] = {4, 8};
    e_vkCmdBindVertexBuffers2(NULL, 0, 2, b, o, sz, NULL);
    e_vkCmdBindVertexBuffers2(NULL, 0, 2, b, o, NULL, NULL);
    e_vkCmdBindVertexBuffers2(NULL, 0, 2, b, o, sz, st);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'record'
            subprocess.run(['cc', '-std=c11', '-I', str(REPO / 'third_party/vulkan-headers/include'),
                            '-x', 'c', '-', '-o', str(exe)], input=code, encoding='utf-8', check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    unittest.main()
