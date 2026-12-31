"""Synthetic KIT records only, including a block with a prior-block dictionary."""
import io
from pathlib import Path
import struct
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'formats'))
import ssr_unravel_kit as kit


class Kit(unittest.TestCase):
    def test_second_block_uses_previous_bytes(self):
        try:
            from lz4.block import compress
        except ImportError:
            self.skipTest('no LZ4 module')
        a = b'a' * kit.BLOCK
        b = a[-4096:] + b'xyz' * 40
        blocks = [compress(a, store_size=False), compress(b, store_size=False, dict=a)]
        packed = b''.join(struct.pack('<I', len(s)) + s for s in blocks)
        self.assertEqual(list(kit.contents(io.BytesIO(packed), len(packed), len(a + b))), [a, b])

    def test_numbered_data_belongs_to_its_index(self):
        import os
        ss = SimpleNamespace(os=os, open=open)
        with tempfile.TemporaryDirectory() as d:
            base = Path(d) / 'Data.kit'
            part = str(base) + '.0'
            self.assertIsNone(kit.scan(ss, part, 'Data.kit.0', b'data', (), [], {}))
            base.write_bytes(kit.HEADER.pack(b'kit!', 1, 1, 1, 0, 1, 1) + bytes(1)
                             + kit.ENTRY.pack(0, 0, 1, 4, 4) + b'!tik')
            Path(part).write_bytes(b'data')
            self.assertEqual(kit.scan(ss, part, 'Data.kit.0', b'data', (), [], {}), ('Data.kit.0', {}, set(), {}))
            with self.assertRaisesRegex(ValueError, 'invalid member'):
                kit.scan(ss, str(base), 'Data.kit', b'kit!', (), [], {})

    def test_shader_source_uses_member_name(self):
        phyre = Mock(return_value=[])
        ss = SimpleNamespace(open=open, phyre_shaders=phyre, uniq_keys=dict, var_pairs=set)
        with tempfile.TemporaryDirectory() as d:
            base = Path(d) / 'Data.kit'
            header = kit.HEADER.pack(b'kit!', 1, 1, 1, 4, 1, 1)
            entry = struct.pack('<IIHI2xQQ24x', 0xabcdef, 0, 0, 3, 4, 4)
            base.write_bytes(header + bytes(5) + entry + b'!tik')
            Path(str(base) + '.0').write_bytes(b'...RYHP')
            kit.scan(ss, str(base), 'Data.kit', b'kit!', (), [], {})
        phyre.assert_called_once_with(b'RYHP', '/Data.kit#KIT@00abcdef')

    def test_bad_block_length(self):
        with self.assertRaisesRegex(ValueError, 'invalid KIT block length'):
            list(kit.contents(io.BytesIO(struct.pack('<I', 20)), 4, 64))

    def test_index_extent_matches_exactly(self):
        header = kit.HEADER.pack(b'kit!', 1, 1, 1, 0, 1, 1)
        body = header + bytes(1) + kit.ENTRY.pack(0, 0, 0, 1, 1) + b'!tik'
        self.assertEqual(kit.layout(io.BytesIO(body)), (len(header) + 1, 1, 1))
        self.assertIsNone(kit.layout(io.BytesIO(body[:-1])))
        self.assertIsNone(kit.layout(io.BytesIO(body[:-4] + bytes(4))))


if __name__ == '__main__':
    unittest.main()
