"""dm/host/a32/a32_ctx.h is ctx.py's C view: regenerating it gives the committed file."""
import os, sys, unittest
sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))
from a32 import ctx   # noqa: E402


class CtxHeader(unittest.TestCase):
    def test_current(self):
        with open(os.path.join(os.path.dirname(__file__), '..', '..', 'host', 'a32', 'a32_ctx.h')) as f:
            self.assertEqual(f.read(), ctx.c_header())

    def test_every_offset_is_asserted(self):
        h = ctx.c_header()
        for name, _, off in ctx.C_FIELDS: self.assertIn(f'offsetof(a32_ctx, {name.split("[")[0]}) == {off:#x}', h)


if __name__ == '__main__':
    unittest.main()
