"""Decode a synthetic 16 kHz mono SILK stream with the production decoder sources."""
import base64
import ctypes
import hashlib
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
# libopus reference encoder: mono VOIP, 12 kb/s, 8 consecutive 20 ms packets.
PACKETS = (
    'SIF8pJDs0ZoEgLujp28X57FlW7ibWQWgDsPA2iJGjGEbLO3J3xvyCfpGjDZmJk+8WnZ97dGgGFNAbdXJ5m5PLA5eBEd0qT0vU2wA6jeVjaaKuaY=',
    'SKSIRyp1UASANh6og1yByOCFIF5O5kjQ0ujL3/Q9viIzwPrZgA==',
    'SJq4C8GkIzAhvrfonBRuiWC9TD666j2Ky8zF4tjtOmqWAjEQ',
    'SJq0si6oqtv94fQpghKA+pbJq+zUDZgxTa2VTuZt37LlICxMKdwOaQSc+iqmBL565DHjEwqdmA==',
    'SJsqxwN4JELgVi8R1IJdlRdxaSMmrvdPNPNOt9qchuRYlvYcvL1O',
    'SJsq0lHhFmJFLhTk5EWjQ38iHAgY5yFSUB9R29mWJY+il/zf0K+KPJN997DUZW/S',
    'SJq4C8GkODzmYjnzWZciR64fWWnBpPuYzDSYvQz4wE4b+6XlDTgs',
    'SJq0si6oqtv5ckI1V9LjTaYsmHBYiUE5rzd4DFk3So9UdOaEJiBuT5hW/Nue4ik5Q/+6s41fVwtnFqGA',
)


class SilkDecoderTest(unittest.TestCase):
    def test_reference_pcm(self):
        opus = ROOT / 'third_party/opus'
        cmake = (ROOT / 'src/android/native/CMakeLists.txt').read_text()
        sources = re.findall(r'"\$\{FFRS_OPUS_DIR\}/([^"]+\.c)"', cmake)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / 'libdecoder.so'
            subprocess.run(['clang', '-dynamiclib' if sys.platform == 'darwin' else '-shared',
                            '-fPIC', '-DFIXED_POINT=1', '-DOPUS_BUILD=1', '-DVAR_ARRAYS=1',
                            *[f'-I{opus / folder}' for folder in ('include', 'src', 'silk', 'celt')],
                            *[opus / source for source in sources], '-o', binary], check=True,
                           capture_output=True)
            lib = ctypes.CDLL(str(binary))
            lib.opus_decoder_create.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_int)]
            lib.opus_decoder_create.restype = ctypes.c_void_p
            lib.opus_decode.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int32,
                                        ctypes.POINTER(ctypes.c_int16), ctypes.c_int, ctypes.c_int]
            lib.opus_decoder_destroy.argtypes = [ctypes.c_void_p]
            error = ctypes.c_int()
            decoder = lib.opus_decoder_create(16000, 1, ctypes.byref(error))
            self.assertTrue(decoder)
            digest = hashlib.sha256()
            try:
                self.assertEqual(error.value, 0)
                for encoded in PACKETS:
                    packet = base64.b64decode(encoded)
                    self.assertLess(packet[0] >> 3, 12)
                    pcm = (ctypes.c_int16 * 320)()
                    self.assertEqual(lib.opus_decode(decoder, packet, len(packet), pcm, 320, 0), 320)
                    digest.update(struct.pack('<320h', *pcm))
            finally:
                lib.opus_decoder_destroy(decoder)
            self.assertEqual(digest.hexdigest(),
                             "f5050b1fc7d1db140e3fbbb4abbe0c1622fe42b33e67597ca94987882702170f")
