"""a32/bridge_names.py: which 32-bit SDK symbols the host's 64-bit replacements (HLE_FORCE) stand for."""
import os, sys, tempfile, unittest
sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))
from a32 import bridge_names as B   # noqa: E402


class BridgeNames(unittest.TestCase):
    def test_force_names_from_sources(self):
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, 'hle_x.c'), 'w') as f:
                f.write('HLE_FORCE("_Z3fooPvm", "why", void, foo, void *p, size_t n) {}\n'
                        'HLE_FORCE_BIG("_Z3barv", "why", void, bar) {}\nHLE("_Z3bazv", void, baz) {}\n')
            self.assertEqual(B.force_names([d]), ['_Z3barv', '_Z3fooPvm'])

    def test_match_exact_and_size_types(self):
        got, ambiguous = B.match(['_Z3fooPvm', '_ZN2nn2os5SleepEv', '_Z3gonev'], {'_Z3fooPvj', '_ZN2nn2os5SleepEv', '_Z3otherv'})
        self.assertEqual(got, {'_Z3fooPvj': '_Z3fooPvm', '_ZN2nn2os5SleepEv': '_ZN2nn2os5SleepEv'})
        self.assertEqual(ambiguous, [])

    def test_ambiguous_is_not_guessed(self):   # m is size_t (j) or uint64_t (y) on 32-bit: both exist, neither is taken
        got, ambiguous = B.match(['_Z3fooPvm'], {'_Z3fooPvj', '_Z3fooPvy'})
        self.assertEqual(got, {}); self.assertEqual(ambiguous, ['_Z3fooPvm'])

    def test_int64_types(self):   # uint64_t / int64_t are m / l on 64-bit, y / x on 32-bit
        got, _ = B.match(['_Z3foolm'], {'_Z3fooxy'})
        self.assertEqual(got, {'_Z3fooxy': '_Z3foolm'})

    def test_identifiers_untouched(self):   # the l and m inside a name are not types
        got, _ = B.match(['_ZN2nn2os5mlistEm'], {'_ZN2nn2os5mlistEj', '_ZN2nn2os5jiistEj'})
        self.assertEqual(got, {'_ZN2nn2os5mlistEj': '_ZN2nn2os5mlistEm'})

    def test_template_number(self):   # Lm16E: the literal 16 of type m, no identifier's length
        got, _ = B.match(['_Z5stateILm16EEvPvm'], {'_Z5stateILj16EEvPvj'})
        self.assertEqual(got, {'_Z5stateILj16EEvPvj': '_Z5stateILm16EEvPvm'})

    def test_unsigned_int_is_not_widened(self):   # a 64-bit j (unsigned int) stays j: only m/l are 64-bit-only
        got, _ = B.match(['_Z3fooj'], {'_Z3fooj'})
        self.assertEqual(got, {'_Z3fooj': '_Z3fooj'})


if __name__ == '__main__':
    unittest.main()
