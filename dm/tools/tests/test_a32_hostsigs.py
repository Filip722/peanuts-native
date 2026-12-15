"""dm/tools/a32/hostsigs.py: the host's HLE_FORCE declarations as kinds the 32-bit bridge places arguments by (dm/host/a32/a32_bridge.c)."""
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools'))
from a32 import hostsigs   # noqa: E402

C = r'''
typedef void *(*alloc_fn)(unsigned long size, void *user);
typedef struct thing *thing_ptr;
HLE_FORCE("_Z1jPFPvmS_ES_", "a typedef'd function pointer", void, h_j, alloc_fn a, thing_ptr t) { }
HLE_FORCE("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", "read", Result, h_read, size_t *out, FileHandle f, int64_t off, void *buf, size_t n) { return 0; }
HLE_FORCE("nndiagStartup", "log", void, h_diag, void) { }
HLE_FORCE_BIG("_ZN2nn2oe15GetOperationModeEv", "mode", int, h_mode,
          void) { return 0; }
HLE_FORCE("_Z1fPPvPyfd", "kinds", uint64_t, h_f, void **pp, uint64_t *q, float a, double b) { return 0; }
HLE_FORCE("_Z1gv", "a pointer", const char *, h_g, void) { return 0; }
HLE_FORCE("_Z1hz", "varargs", int, h_h, const char *fmt, ...) { return 0; }
HLE_FORCE("_Z1iv", "comment", // PEANUTS: on the big host stack
          int, h_i, unsigned long *n, uint8_t b, bool c, uint16_t d) { return 0; }
'''


class Kinds(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.TemporaryDirectory(); (Path(self.d.name) / 'hle_x.c').write_text(C)
        self.s = {n: (r, p) for n, r, p in hostsigs.scan([self.d.name])}

    def tearDown(self): self.d.cleanup()

    def test_kinds(self):
        self.assertEqual(self.s['_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm'], ('w', 'q?xpz'))   # FileHandle: a struct by value, unknown
        self.assertEqual(self.s['nndiagStartup'], ('v', ''))
        self.assertEqual(self.s['_ZN2nn2oe15GetOperationModeEv'], ('w', ''))
        self.assertEqual(self.s['_Z1fPPvPyfd'], ('x', 'rQfd'))
        self.assertEqual(self.s['_Z1gv'], ('p', ''))
        self.assertEqual(self.s['_Z1hz'], ('w', 'p.'))
        self.assertEqual(self.s['_Z1iv'], ('w', 'qwww'))
        self.assertEqual(self.s['_Z1jPFPvmS_ES_'], ('v', 'pp'))   # typedefs of a function pointer and of a pointer: pointers

    def test_header(self):
        h = hostsigs.c_header(sorted((n, r, p) for n, (r, p) in self.s.items()))
        self.assertIn('{"nndiagStartup", "v", ""},', h)
        self.assertIn('static const a32_hostsig a32_hostsigs[] = {', h)

    def test_the_real_host(self):   # every declaration of dm/host is read, none twice with other kinds
        sigs = hostsigs.scan([REPO / 'dm/host'])
        self.assertGreater(len(sigs), 800)
        self.assertIn(('nndiagStartup', 'v', ''), sigs)
        sigs = dict((n, (r, p)) for n, r, p in hostsigs.scan([REPO / d for d in hostsigs.HOST_DIRS]))   # the graphics layer's too
        self.assertEqual(sigs['_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_'], ('v', 'pppp'))


if __name__ == '__main__':
    unittest.main()
