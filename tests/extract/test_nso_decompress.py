import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts/extract'))
from nso_decompress import decompress_module, parse_header


class NsoDecompressTests(unittest.TestCase):
    def test_bss_size_does_not_overwrite_an_instruction(self):
        text = bytes(range(24))
        segments = (text, b'rodata', b'data')
        memory_offsets = (0, 0x1000, 0x2000)
        module_name = b'fixture\0'
        bss_size = 4  # This is also a valid address inside the text segment.
        stored = (b'\xf0\x09' + text, segments[1], segments[2])
        header = bytearray(0x100)
        header[:4] = b'NSO0'
        struct.pack_into('<I', header, 0x0C, 0x39)
        file_offset = 0x100 + len(module_name)
        for index, (mem, data, encoded, extra) in enumerate(zip(
                memory_offsets, segments, stored, (0x100, len(module_name), bss_size))):
            struct.pack_into('<IIII', header, 0x10 + 16 * index, file_offset, mem, len(data), extra)
            struct.pack_into('<I', header, 0x60 + 4 * index, len(encoded))
            digest_offset = 0xA0 + 32 * index
            header[digest_offset:digest_offset + 32] = hashlib.sha256(data).digest()
            file_offset += len(encoded)
        with tempfile.TemporaryDirectory() as tmpdir:
            source, output, round_trip = (Path(tmpdir) / name for name in ('main', 'main.nso', 'copy.nso'))
            source.write_bytes(header + module_name + b''.join(stored))
            info = decompress_module(source, output)
            self.assertEqual(info['module_name'], 'fixture')
            converted = output.read_bytes()
            self.assertEqual(struct.unpack_from('<I', converted, 0x0C)[0], 0x38)
            self.assertEqual([entry['aux'] for entry in parse_header(converted)], [0x100, 0, bss_size])
            for segment, expected in zip(parse_header(converted), segments):
                start = segment['file']
                self.assertEqual(converted[start:start + segment['size']], expected)
            self.assertEqual(decompress_module(output, round_trip)['module_name'], '')
            self.assertEqual(round_trip.read_bytes(), converted)


if __name__ == '__main__':
    unittest.main()
