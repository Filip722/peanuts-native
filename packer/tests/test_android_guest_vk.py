# the Android loader advertises and consumes Android WSI, never Switch VI.
import hashlib
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
import pack_android   # noqa: E402


class GuestVulkan(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_extension_translation(self):
        root = Path(__file__).resolve().parents[2]
        code = r'''
#include <assert.h>
#include <stdarg.h>
#include "vka_guest_crop.h"
#include "vka_guest_ext.h"
#include "vka_guest_spirv.h"
#include "vka_guest_wsi.h"
static void check_hagi_indexing(void) {
    VkPhysicalDeviceDescriptorIndexingFeatures indexing = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES};
    VkPhysicalDeviceVulkan12Features v12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 first = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &v12};
    VkDeviceCreateInfo info = {.pNext = &first};
    assert(!guest_hagi_indexing(&info, &indexing) && info.pNext == &first && first.pNext == &v12);
    first.pNext = &indexing;
    assert(!guest_hagi_indexing(&info, &indexing) && info.pNext == &first && !indexing.pNext);
    first.pNext = NULL;
    assert(guest_hagi_indexing(&info, &indexing) && info.pNext == &indexing && indexing.pNext == &first);
    const char *names[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME};
    info = (VkDeviceCreateInfo){.enabledExtensionCount = 2, .ppEnabledExtensionNames = names};
    assert(!guest_hagi_indexing(&info, &indexing) && info.pNext == &indexing && !indexing.pNext);
}

static void check_hagi_surface(void) {
    const char *layer = "VK_LAYER_NN_vi_swapchain";
    VkInstanceCreateInfo ci = {.enabledLayerCount = 1, .ppEnabledLayerNames = &layer};
    guest_hagi_instance(&ci);
    assert(!ci.enabledLayerCount && !ci.ppEnabledLayerNames);
    layer = "VK_LAYER_KHRONOS_validation";
    ci.enabledLayerCount = 1;
    ci.ppEnabledLayerNames = &layer;
    guest_hagi_instance(&ci);
    assert(ci.enabledLayerCount == 1 && ci.ppEnabledLayerNames == &layer);

    VkSurfaceCapabilitiesKHR caps = {.minImageCount = 4, .maxImageCount = 8,
        .supportedCompositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR | VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR};
    guest_hagi_surface(&caps);
    assert(caps.minImageCount == 2 && caps.maxImageCount == 8);
    assert(caps.supportedCompositeAlpha == (VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR |
        VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR | VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR));

    caps.minImageCount = 1;
    caps.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    guest_hagi_surface(&caps);
    assert(caps.minImageCount == 1 && caps.supportedCompositeAlpha == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR);
}

#define SPV(op, n) ((uint32_t)(n) << 16 | (op))
static void check_nonuniform_ubo_index(void) {
    enum { DYNAMIC_POINTER = 20, CONSTANT_POINTER = 22, NONUNIFORM = 5300 };
    // Vertex shader adds two vec4s from a UBO array: one selected by a vertex input, one by a constant.
    const uint32_t src[] = {
        0x07230203, 0x00010000, 0, 25, 0,
        SPV(17, 2), 1, SPV(17, 2), 28,                  // OpCapability Shader, UniformBufferArrayDynamicIndexing
        SPV(14, 3), 0, 1, SPV(15, 7), 0, 17, 0x6e69616d, 0, 12, 14,
        SPV(71, 3), 6, 2, SPV(72, 5), 6, 0, 35, 0,      // Block and member Offset
        SPV(71, 4), 10, 34, 0, SPV(71, 4), 10, 33, 0,    // DescriptorSet and Binding
        SPV(71, 4), 12, 30, 0, SPV(71, 4), 14, 11, 0,    // Input Location and output BuiltIn Position
        SPV(19, 2), 1, SPV(33, 3), 2, 1, SPV(21, 4), 3, 32, 0,
        SPV(22, 3), 4, 32, SPV(23, 4), 5, 4, 4, SPV(30, 3), 6, 5,
        SPV(43, 4), 3, 7, 2, SPV(28, 4), 8, 6, 7, SPV(32, 4), 9, 2, 8,
        SPV(59, 4), 9, 10, 2, SPV(32, 4), 11, 1, 3, SPV(59, 4), 11, 12, 1,
        SPV(32, 4), 13, 3, 5, SPV(59, 4), 13, 14, 3,
        SPV(32, 4), 15, 2, 5, SPV(43, 4), 3, 16, 0,
        SPV(54, 5), 1, 17, 0, 2, SPV(248, 2), 18, SPV(61, 4), 3, 19, 12,
        SPV(65, 6), 15, DYNAMIC_POINTER, 10, 19, 16,      // dynamic descriptor, constant member
        SPV(61, 4), 5, 21, DYNAMIC_POINTER,
        SPV(66, 6), 15, CONSTANT_POINTER, 10, 16, 16,     // constant descriptor and member
        SPV(61, 4), 5, 23, CONSTANT_POINTER,
        SPV(129, 5), 5, 24, 21, 23, SPV(62, 3), 14, 24, SPV(253, 1), SPV(56, 1),
    };
    size_t bytes = sizeof src;
    uint32_t *out = guest_ubo_indices(src, &bytes);
    assert(out && bytes > sizeof src);
    unsigned shader_cap = 0, ubo_cap = 0, extension = 0, decorate = 0;
    const char name[] = "SPV_EXT_descriptor_indexing";
    for (size_t i = 5; i < bytes / sizeof *out;) {
        unsigned n = out[i] >> 16;
        assert(n && n <= bytes / sizeof *out - i);
        if (out[i] == SPV(17, 2)) {
            shader_cap += out[i + 1] == 5301;
            ubo_cap += out[i + 1] == 5306;
        }
        if (out[i] == SPV(10, 1 + (sizeof name + 3) / 4))
            extension += memcmp(out + i + 1, name, sizeof name) == 0;
        if (out[i] == SPV(71, 3) && out[i + 2] == NONUNIFORM) {
            assert(out[i + 1] == DYNAMIC_POINTER);
            ++decorate;
        }
        i += n;
    }
    assert(shader_cap == 1 && ubo_cap == 1 && extension == 1 && decorate == 1);
    size_t patched_bytes = bytes;
    assert(!guest_ubo_indices(out, &bytes) && bytes == patched_bytes);
    free(out);
}
#undef SPV

static int submit_crop(struct ANativeWindow *win, int op, ...) {
    assert(win && op == 3);
    va_list ap; va_start(ap, op);
    const guest_crop_rect *r = va_arg(ap, const guest_crop_rect *);
    va_end(ap);
    if (!r) return 0;
    assert(r->left == 384 && r->top == 216 && r->right == 1536 && r->bottom == 864);
    return 1;
}
int main(void) {
    check_hagi_indexing();
    check_hagi_surface();
    check_nonuniform_ubo_index();
    guest_window_prefix window = {.magic = 0x5f776e64, .version = sizeof window, .perform = submit_crop};
    struct ANativeWindow *win = (struct ANativeWindow *)&window;
    guest_crop_rect r = guest_buffer_crop((int[]){384,216,1152,648}, 1920, 1080);
    assert(guest_set_buffer_crop(win, &r) == 1);
    r = guest_buffer_crop((int[]){0,0,1920,1080}, 1920, 1080);
    assert(guest_set_buffer_crop(win, &r) == 0);  // reset after cropping
    r = guest_buffer_crop((int[]){480,270,960,540}, 1280, 720);
    assert(guest_set_buffer_crop(win, &r) == 0);  // outside this swapchain
    window.version = 8;
    assert(guest_set_buffer_crop(win, &r) < 0);  // no call through a truncated producer
    assert(guest_title_selected("010090C022978001", "010090C022978001"));
    assert(!guest_title_selected("010090C022978001", "010090C022978003"));
    assert(guest_title_selected("010090C022978003", "010090C022978003"));
    assert(!guest_title_selected("010090C022978003", "010090C022978000"));
    assert(!guest_title_selected("1", "010090C022978003"));
    assert(!guest_title_selected(NULL, "010090C022978003"));
    assert(guest_title_selected("abcd:hagi", "abcd") && guest_hagi_selected("abcd:hagi", "abcd"));
    assert(!guest_hagi_selected("abcd", "abcd"));
    assert(!guest_title_selected("abcd:hagi", "abce"));
    assert(!guest_title_selected("abcd:other", "abcd"));
    guest_window_state w = {0};
    guest_window_invalidate(&w); w.available = 1;
    uint64_t old_surface = w.epoch, old_swap = w.epoch;
    assert(guest_window_enter(&w, old_swap));  // one present is in the driver
    guest_window_invalidate(&w);
    assert(w.users == 1 && !guest_window_enter(&w, old_swap));  // teardown drains, no new present or acquire
    --w.users;
    assert(!guest_window_enter(&w, old_surface));
    guest_window_invalidate(&w); w.available = 1;  // Android supplies another window
    assert(!guest_window_enter(&w, old_surface) && !guest_window_enter(&w, old_swap));
    assert(guest_window_enter(&w, w.epoch));  // a newly bound guest surface/swapchain works
    VkExtensionProperties props[] = {{"VK_KHR_surface", 25}, {"VK_KHR_android_surface", 6}};
    guest_extension_names(props, 2);
    assert(!strcmp(props[0].extensionName, "VK_KHR_surface") && props[0].specVersion == 25);
    assert(!strcmp(props[1].extensionName, "VK_NN_vi_surface") && props[1].specVersion == 1);
    assert(!strcmp(android_extension_name(props[1].extensionName), "VK_KHR_android_surface"));
    assert(android_extension_name(props[0].extensionName) == props[0].extensionName);
    VkApplicationInfo app_out;
    const VkApplicationInfo *app = guest_instance_app_info(NULL, VK_API_VERSION_1_3, &app_out);
    assert(app == &app_out && app->sType == VK_STRUCTURE_TYPE_APPLICATION_INFO && app->pNext == NULL);
    assert(app->pApplicationName == NULL && app->apiVersion == VK_API_VERSION_1_1);
    VkApplicationInfo a0 = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "KH1", .applicationVersion = 7, .pEngineName = "eng", .engineVersion = 3, .apiVersion = 0};
    app = guest_instance_app_info(&a0, VK_API_VERSION_1_4, &app_out);
    assert(app == &app_out && app->apiVersion == VK_API_VERSION_1_1);
    assert(!strcmp(app->pApplicationName, "KH1") && app->applicationVersion == 7 && !strcmp(app->pEngineName, "eng") && app->engineVersion == 3);
    VkApplicationInfo a10 = a0; a10.apiVersion = VK_MAKE_API_VERSION(0, 1, 0, 299);
    app = guest_instance_app_info(&a10, VK_API_VERSION_1_1, &app_out);
    assert(app == &app_out && app->apiVersion == VK_API_VERSION_1_1);
    VkApplicationInfo a11 = a0; a11.apiVersion = VK_API_VERSION_1_1;
    assert(guest_instance_app_info(&a11, VK_API_VERSION_1_4, &app_out) == &a11);
    VkApplicationInfo a12 = a0; a12.apiVersion = VK_API_VERSION_1_2;
    assert(guest_instance_app_info(&a12, VK_API_VERSION_1_4, &app_out) == &a12);
    assert(guest_instance_app_info(NULL, VK_API_VERSION_1_0, &app_out) == NULL);
    assert(guest_instance_app_info(&a10, VK_API_VERSION_1_0, &app_out) == &a10);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / 'wsi.c', Path(tmp) / 'wsi'
            src.write_text(code)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-I', str(root / 'engine/gfx/vk_android'),
                            '-I', str(root / 'third_party/vulkan-headers/include'), str(src), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_packer_bank(self):
        # pack_android.verified_guest_bank: a profile without guest_spirv keeps the NVN path; a wrong build, range or digest stops the pack.
        class G:
            def __init__(self, rows): self.rows = rows
            def values(self, key): return self.rows if key == 'guest_spirv' else []
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / 'main.patched.bin').write_bytes(b'head' + b'bank' + b'tail')
            want = hashlib.sha256(b'bank').hexdigest()
            self.assertFalse(pack_android.verified_guest_bank(G([]), out, 'aa'))
            self.assertTrue(pack_android.verified_guest_bank(G([['aa', '4', '4', want]]), out, 'aa'))
            for rows, main in (([['aa', '4', '4', want]], 'bb'), ([['aa', '5', '4', want]], 'aa'), ([['aa', '8', '8', want]], 'aa'),
                               ([['aa', 'x', '4', want]], 'aa'), ([['aa', '4', '4', want]] * 2, 'aa'), ([['aa', '4', '0', want]], 'aa')):
                with self.assertRaises(pack_android.Error):
                    pack_android.verified_guest_bank(G(rows), out, main)

    def test_packer_guest_vulkan_row(self):
        # Hades: guest_vulkan <main build>: SPIR-V from RomFS files; the main build is checked, with an optional Hagi selector.
        class G:
            def __init__(self, rows): self.rows = rows
            def values(self, key): return self.rows if key == 'guest_vulkan' else []
            def builds(self): return {'v589824': {'display': '1.0.38233', 'main': 'aa'}, '0': {'display': '1.0.0', 'main': 'cc'}}
            def get(self, key, default=None): return 'Hades' if key == 'name' else default
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            self.assertTrue(pack_android.verified_guest_bank(G([['aa']]), out, 'aa'))
            self.assertTrue(pack_android.verified_guest_bank(G([['aa', 'hagi']]), out, 'aa'))
            for rows, main in (([['aa', 'hagi']], 'bb'), ([['aa']], 'bb'), ([['aa'], ['aa']], 'aa'), ([['aa', 'bb']], 'aa'), ([['aa']], None), ([['']], '')):
                with self.assertRaises(pack_android.Error):
                    pack_android.verified_guest_bank(G(rows), out, main)
        # another main build (#2184, Hades' base game) is refused with the version the row's build is, which the launcher's card shows
        self.assertIsNone(pack_android.guest_vulkan_main(G([]), 'bb'))
        self.assertEqual(pack_android.guest_vulkan_main(G([['aa']]), 'aa'), 'aa')
        with self.assertRaises(pack_android.Error) as e:
            pack_android.guest_vulkan_main(G([['aa']]), 'bb')
        self.assertTrue(str(e.exception).startswith(f'Hades {pack_android.GUEST_VULKAN_ONLY} version 1.0.38233 (v589824); the main build packed here is bb,'), str(e.exception))
        with self.assertRaises(pack_android.Error) as e:
            pack_android.guest_vulkan_main(G([['dd']]), 'bb')   # no build row has the row's main: the build is named instead
        self.assertIn(f'{pack_android.GUEST_VULKAN_ONLY} version of main build dd;', str(e.exception))
        # it runs before the rewrite (and before --keep-code's checks): the rewrite of Hades' base game took 13 minutes on a phone before the pack refused it
        src = (Path(__file__).resolve().parents[2] / 'scripts/pack_android.py').read_text(encoding='utf-8')
        body = src[src.index('def main():'):]
        early = body.index("guest_vulkan_main(g, ids.get('main'))")
        self.assertLess(body.index('ids = {m: nso_build_id(srcs[m]) for m in mods}'), early)
        self.assertLess(early, body.index('if a.keep_code:'))
        self.assertLess(early, body.index('rewrite(sys.executable, srcs | nros, out'))
        # the Hades profile's row names its v589824 main build
        root = Path(__file__).resolve().parents[2]
        rows = [l.split('\t') for l in (root / 'games/0100535012974000/game.tsv').read_text().splitlines() if l.startswith('guest_vulkan\t')]
        builds = [l for l in (root / 'games/0100535012974000/game.tsv').read_text().splitlines() if l.startswith('build\t')]
        self.assertEqual(len(rows), 1)
        self.assertTrue(any(f'main={rows[0][1]}' in b for b in builds))
        with self.assertRaises(pack_android.Error) as e:   # the base game's main of #2184's build log, with the real profile
            pack_android.guest_vulkan_main(pack_android.game.load('0100535012974000'), 'c7c02b758c0e18407e87f68971d26c7f')
        self.assertIn(f'Hades {pack_android.GUEST_VULKAN_ONLY} version 1.0.38233 (v589824); ', str(e.exception))

    def test_present_frame_limit(self):
        # Hades: the guest's present waits for the host's frame limit before it holds the window, and a guest Vulkan profile gets the limit rows.
        root = Path(__file__).resolve().parents[2]
        src = (root / 'engine/gfx/vk_android/vka_guest.c').read_text()
        body = src[src.index('static VkResult guest_vkQueuePresentKHR('):]
        body = body[:body.index('\n}\n')]
        self.assertIn('dm_fps_lock_tick();', body)
        self.assertLess(body.index('dm_fps_lock_tick();'), body.index('vka_guest_begin_wsi('))
        rows = dict(l.split('\t', 1) for l in (root / 'games/0100535012974000/game.tsv').read_text().splitlines() if l and not l.startswith('#') and '\t' in l)
        self.assertEqual(rows.get('fps_limit'), '60')

    def test_swapchain_minimum_for_the_guest(self):
        # The guest is told a minimum of at most 3 images (Android 15 and later surfaces say 4), gets its images in turn, and each present
        # goes to the Android image its acquire took: an Android swapchain with more images never hands the guest an index past its own.
        src = (Path(__file__).resolve().parents[2] / 'engine/gfx/vk_android/vka_guest.c').read_text()
        def body(head):
            b = src[src.index(head):]
            return b[:b.index('\n}\n')]
        caps = body('static VkResult guest_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(')
        self.assertIn('out->minImageCount > 3', caps)
        self.assertIn('out->minImageCount = 3;', caps)
        acquire = body('static VkResult guest_vkAcquireNextImageKHR(')
        self.assertIn('s->turn++ % s->n', acquire)
        self.assertIn('s->real_of[i] = j;', acquire)
        self.assertIn('j = s->real_of[i]', body('static VkResult guest_vkQueuePresentKHR('))

    def test_instance_api_version_floor(self):
        # Android 17's libvulkan.so dereferences NULL in vkGetPhysicalDeviceSurfaceFormatsKHR when a Vulkan 1.0 instance runs on Mesa/Turnip.
        src = (Path(__file__).resolve().parents[2] / 'engine/gfx/vk_android/vka_guest.c').read_text()
        def body(head):
            b = src[src.index(head):]
            return b[:b.index('\n}\n')]
        open_fn = body('static void open_loader(void) {')
        self.assertIn('gipa(NULL, "vkEnumerateInstanceVersion")', open_fn)
        self.assertLess(open_fn.index('if (!gipa || !create_instance'), open_fn.index('gipa(NULL, "vkEnumerateInstanceVersion")'))
        create_fn = body('static VkResult create(')
        self.assertIn('guest_instance_app_info(in->pApplicationInfo, loader_api, &app)', create_fn)
        self.assertIn('enumerate_instance_version(&loader_api) != VK_SUCCESS', create_fn)


if __name__ == '__main__':
    unittest.main()
