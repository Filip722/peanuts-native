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
        self.assertEqual(hostsigs.kind('void (*cb)(int)'), 'F')
        self.assertEqual(self.s['_Z1iv'], ('w', 'qwww'))
        self.assertEqual(self.s['_Z1jPFPvmS_ES_'], ('v', 'Fp'))   # a function pointer (by typedef) is F, another pointer typedef p

    def test_narrow_returns(self):   # AAPCS32 has the callee extend a return narrower than a word; AAPCS64 leaves the rest undefined
        self.assertEqual(hostsigs.kind('bool', ret=True), 'b')
        self.assertEqual(hostsigs.kind('uint8_t', ret=True), 'b')
        self.assertEqual(hostsigs.kind('uint8_t flag'), 'w')

    def test_nvn(self):   # NVN's functions: nvn_protos.h with the types of nvn.h
        header = 'typedef uint8_t NVNboolean;\ntypedef uint64_t NVNh;\ntypedef enum {\n    NVN_A = 0x0,\n} NVNfoo;\n' \
                 'typedef struct {\n    int x;\n} NVNbox;\ntypedef void (*PFNX)(NVNh *);\n'
        protos = 'typedef NVNboolean (*NVNT_nvnA)(NVNdev*, NVNfoo, NVNh, float, PFNX, const NVNh*);\n' \
                 'typedef NVNh (*NVNT_nvnB)(const NVNdev*);\ntypedef void (*NVNT_nvnC)(NVNbox);\n'
        self.assertEqual(hostsigs.scan_nvn(protos, header), [('nvnA', 'b', 'pwxfFp'), ('nvnB', 'x', 'p'), ('nvnC', 'v', '?')])
        real = dict((n, (r, p)) for n, r, p in hostsigs.scan_nvn((REPO / hostsigs.NVN_PROTOS).read_text(), (REPO / hostsigs.NVN_HEADER).read_text()))
        self.assertGreater(len(real), 450)
        self.assertEqual(real['nvnDeviceInitialize'], ('b', 'pp'))
        self.assertEqual(real['nvnDeviceGetTextureHandle'], ('x', 'pww'))
        self.assertEqual(real['nvnWindowBuilderSetTextures'], ('v', 'pwA'))        # an array of pointers after its count: 'A'
        self.assertEqual(real['nvnCommandBufferSetRenderTargets'], ('v', 'pwAApp'))   # both counted by the nearest int before them
        self.assertIn('static const a32_hostsig a32_nvnsigs[] = {', hostsigs.c_header([], [('nvnA', 'b', 'p')]))
        # a name the host implements by no NVN() is one of its empty or unimplemented functions: four words in, a word (0) out
        self.assertEqual(hostsigs.with_names([('nvnA', 'b', 'p')], ['nvnA', 'nvnZ', '']), [('nvnA', 'b', 'p'), ('nvnZ', 'w', 'wwww')])

    def test_nvn_implementations(self):   # the host's own definitions: NVN(name, ret, params) and NVN_NOPROTO(...)
        src = 'NVN(nvnX, NVNboolean, NVNdev *d, uint32_t b) { return 1; }\n' \
              'NVN_NOPROTO(nvnY, void, NVNwindowBuilder *b, int n) { (void)b; }\n#define NVN(name, ret, ...) x\n'
        self.assertEqual(hostsigs.scan_nvn_impl([src], 'typedef uint8_t NVNboolean;\n'), [('nvnX', 'b', 'pw'), ('nvnY', 'v', 'pw')])
        real = dict((n, (r, p)) for n, r, p in hostsigs.nvn_sigs(REPO))
        self.assertEqual(real['nvnWindowBuilderSetNumActiveTextures'], ('v', 'pw'))
        self.assertEqual(real['nvnProgramSetShaders'], ('b', 'pwS'))   # NVNshaderData holds a pointer: its array is widened
        self.assertEqual(real['nvnMemoryPoolMapVirtual'], ('b', 'pwM'))   # so does NVNmappingRequest (its physical pool)
        self.assertEqual(real['nvnProgramSetShadersExt'], ('b', 'pwE'))   # and the host's shader_data_ext (NVNshaderData and an extension word)
        self.assertEqual(real['nvnDeviceInitialize'], ('b', 'pp'))
        self.assertEqual(real['nvnWindowBuilderSetTextures'], ('v', 'pwA'))
        self.assertLessEqual(sum('?' in r + p for r, p in real.values()), 6)   # struct-wrapped separate handles only

    def test_header(self):
        h = hostsigs.c_header(sorted((n, r, p) for n, (r, p) in self.s.items()))
        self.assertIn('{"nndiagStartup", "v", ""},', h)
        self.assertIn('static const a32_hostsig a32_hostsigs[] = {', h)

    def test_the_real_host(self):   # every declaration of dm/host is read, none twice with other kinds
        sigs = hostsigs.scan([REPO / 'dm/host'])
        self.assertGreater(len(sigs), 800)
        self.assertIn(('nndiagStartup', 'v', ''), sigs)
        sigs = dict((n, (r, p)) for n, r, p in hostsigs.scan([REPO / d for d in hostsigs.HOST_DIRS]))   # the graphics layer's too
        self.assertEqual(sigs['_ZN2nn2oe18GetDesiredLanguageEv'], ('X', ''))   # a LanguageCode: 8 bytes AAPCS32 returns in memory
        self.assertEqual(sigs['_ZN2nn5audio25GetAudioOutBufferDataSizeEPKNS0_14AudioOutBufferE'], ('x', 'p'))   # an integer
        self.assertEqual(sigs['_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_'], ('v', 'FFFp'))


if __name__ == '__main__':
    unittest.main()
