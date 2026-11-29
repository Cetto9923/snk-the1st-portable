import pathlib
import shutil
import struct
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]


def instructions(words):
    offset = 5
    while offset < len(words):
        count = words[offset] >> 16
        yield offset, words[offset] & 65535, words[offset + 1:offset + count]
        offset += count


class ExposureFloatReadTests(unittest.TestCase):
    def test_typed_load_keeps_uint_register_bits_and_rejects_changed_shapes(self):
        if not shutil.which('spirv-as') or not shutil.which('spirv-val'):
            self.skipTest('spirv-as and spirv-val are required')
        assembly = '''OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %48 "main"
OpExecutionMode %48 LocalSize 1 1 1
OpDecorate %37 DescriptorSet 0
OpDecorate %37 Binding 17
%1 = OpTypeInt 32 0
%4 = OpTypeFloat 32
%5 = OpTypeVector %4 4
%6 = OpTypeInt 32 1
%7 = OpConstant %6 0
%8 = OpTypeVector %6 2
%4808 = OpConstantComposite %8 %7 %7
%4809 = OpTypeVector %1 4
%34 = OpTypeImage %1 2D 0 0 0 2 R32ui
%35 = OpTypePointer UniformConstant %34
%37 = OpVariable %35 UniformConstant
%46 = OpTypeVoid
%47 = OpTypeFunction %46
%48 = OpFunction %46 None %47
%49 = OpLabel
%4804 = OpLoad %34 %37
%4810 = OpImageRead %4809 %4804 %4808 None
%4811 = OpCompositeExtract %1 %4810 0
OpReturn
OpFunctionEnd
'''
        driver = r'''
#include "src/graphics/nvn_vulkan/engine/xbg_spirv_stencil.h"
#include <cassert>
#include <fstream>
int main(int argc,char **argv){
    assert(argc==3);
    std::ifstream input(argv[1],std::ios::binary|std::ios::ate);
    const size_t bytes=input.tellg();input.seekg(0);
    std::vector<uint32_t> words(bytes/4);
    input.read(reinterpret_cast<char*>(words.data()),bytes);
    const auto original=words;
    assert(xbg_snk_exposure_float_read(words));
    auto rewritten=words;
    assert(!xbg_snk_exposure_float_read(words) && words==rewritten);
    std::ofstream output(argv[2],std::ios::binary);
    output.write(reinterpret_cast<const char*>(words.data()),words.size()*4);
    for(size_t site=5;site<original.size();){
        const uint32_t count=original[site]>>16,op=original[site]&65535u;
        if(op==25 || op==59 || op==61 || op==98){
            auto changed=original;changed[site+count-1]^=1;
            const auto before=changed;
            assert(!xbg_snk_exposure_float_read(changed) && changed==before);
            auto duplicated=original;
            duplicated.insert(duplicated.end(),original.begin()+site,original.begin()+site+count);
            const auto duplicate_before=duplicated;
            assert(!xbg_snk_exposure_float_read(duplicated) && duplicated==duplicate_before);
        }
        site+=count;
    }
    words=original;words[3]=UINT32_MAX;
    assert(!xbg_snk_exposure_float_read(words));
    words=original;words.push_back(0);
    const auto malformed=words;
    assert(!xbg_snk_exposure_float_read(words) && words==malformed);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / 'input.spvasm'
            source.write_text(assembly)
            original = root / 'input.spv'
            subprocess.run(['spirv-as', '--target-env', 'vulkan1.1', '--preserve-numeric-ids',
                            str(source), '-o', str(original)], check=True)
            subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', str(original)], check=True)
            code = root / 'patch.cpp'
            code.write_text(driver)
            executable = root / 'patch'
            subprocess.run([shutil.which('clang++') or 'c++', '-std=c++17',
                            '-fsanitize=address,undefined', '-I', str(ROOT), str(code),
                            '-o', str(executable)], check=True)
            output = root / 'output.spv'
            subprocess.run([str(executable), str(original), str(output)], check=True)
            subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', str(output)], check=True)
            data = output.read_bytes()
            words = struct.unpack('<' + 'I' * (len(data) // 4), data)
            parsed = list(instructions(words))
            image_type = next(args for _, op, args in parsed if op == 25)
            self.assertEqual(image_type, (34, 4, 1, 0, 0, 0, 2, 6))
            read = next(args for _, op, args in parsed if op == 98)
            self.assertEqual(read[0], 5)
            bitcasts = [args for _, op, args in parsed if op == 124]
            self.assertEqual(len(bitcasts), 1)
            bitcast = bitcasts[0]
            self.assertEqual(bitcast, (4809, 4810, read[1]))
            # The image read feeds the original uint register through a bitcast.
            # It never introduces a numeric float-to-integer conversion.
            self.assertFalse(any(op in (109, 110, 111, 112) for _, op, _ in parsed))
            self.assertTrue(any(op == 17 and args == (49,) for _, op, args in parsed))


if __name__ == '__main__':
    unittest.main()
