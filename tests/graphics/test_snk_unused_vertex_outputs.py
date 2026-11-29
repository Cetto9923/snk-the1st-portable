import pathlib
import shutil
import struct
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]


def instructions(data):
    words = struct.unpack('<' + 'I' * (len(data) // 4), data)
    offset = 5
    while offset < len(words):
        count = words[offset] >> 16
        yield words[offset] & 65535, words[offset + 1:offset + count]
        offset += count


def vertex(extra_store=''):
    return '''OpCapability Shader
OpCapability ClipDistance
OpCapability CullDistance
OpMemoryModel Logical GLSL450
OpEntryPoint Vertex %main "main" %output
OpDecorate %block Block
OpMemberDecorate %block 0 BuiltIn Position
OpMemberDecorate %block 1 BuiltIn PointSize
OpMemberDecorate %block 2 BuiltIn ClipDistance
OpMemberDecorate %block 3 BuiltIn CullDistance
%void = OpTypeVoid
%function = OpTypeFunction %void
%uint = OpTypeInt 32 0
%zero = OpConstant %uint 0
%one = OpConstant %uint 1
%two = OpConstant %uint 2
%three = OpConstant %uint 3
%seven = OpConstant %uint 7
%eight = OpConstant %uint 8
%float = OpTypeFloat 32
%float_one = OpConstant %float 1
%vec = OpTypeVector %float 4
%position = OpConstantComposite %vec %float_one %float_one %float_one %float_one
%clips = OpTypeArray %float %eight
%culls = OpTypeArray %float %one
%block = OpTypeStruct %vec %float %clips %culls
%block_pointer = OpTypePointer Output %block
%vec_pointer = OpTypePointer Output %vec
%float_pointer = OpTypePointer Output %float
%output = OpVariable %block_pointer Output
%main = OpFunction %void None %function
%entry = OpLabel
%position_pointer = OpAccessChain %vec_pointer %output %zero
OpStore %position_pointer %position
%point_pointer = OpAccessChain %float_pointer %output %one
OpStore %point_pointer %float_one
''' + extra_store + '''OpReturn
OpFunctionEnd
'''


class UnusedVertexOutputTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.prefix = pathlib.Path('/opt/homebrew')
        if not shutil.which('spirv-as') or not shutil.which('spirv-val'):
            raise unittest.SkipTest('SPIRV-Tools executables are required')
        if not (cls.prefix / 'lib/libSPIRV-Tools-opt.dylib').is_file():
            raise unittest.SkipTest('host SPIRV-Tools optimizer library is required')
        cls.temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temporary.cleanup)
        cls.directory = pathlib.Path(cls.temporary.name)
        code = cls.directory / 'trim.cpp'
        code.write_text(r'''
#include "xbg_spirv_inline.h"
#include <cassert>
#include <fstream>
int main(int argc,char **argv){
    assert(argc==3);
    std::vector<uint32_t> invalid;
    assert(xbg_trim_unused_vertex_outputs(invalid)==XbgInlineResult::Invalid);
    std::ifstream input(argv[1],std::ios::binary|std::ios::ate);
    size_t bytes=input.tellg();input.seekg(0);
    std::vector<uint32_t> words(bytes/4);
    input.read(reinterpret_cast<char*>(words.data()),bytes);
    assert(xbg_trim_unused_vertex_outputs(words)!=XbgInlineResult::Invalid);
    const auto first=words;
    assert(xbg_trim_unused_vertex_outputs(words)==XbgInlineResult::Unchanged && words==first);
    std::ofstream output(argv[2],std::ios::binary);
    output.write(reinterpret_cast<const char*>(words.data()),words.size()*4);
}
''')
        cls.executable = cls.directory / 'trim'
        engine = ROOT / 'src/graphics/nvn_vulkan/engine'
        subprocess.run([shutil.which('clang++') or 'c++', '-std=c++17',
                        '-fsanitize=address,undefined', '-I', str(engine),
                        '-I', str(cls.prefix / 'include'), '-L', str(cls.prefix / 'lib'),
                        str(code), str(engine / 'xbg_spirv_inline.cpp'),
                        '-lSPIRV-Tools-opt', '-lSPIRV-Tools', '-o', str(cls.executable)], check=True)

    def check_variant(self, assembly, expected_members):
        source = self.directory / 'input.spvasm'
        source.write_text(assembly)
        original = self.directory / 'input.spv'
        subprocess.run(['spirv-as', '--target-env', 'vulkan1.1', str(source),
                        '-o', str(original)], check=True)
        result = self.directory / 'output.spv'
        subprocess.run([str(self.executable), str(original), str(result)], check=True)
        subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', str(result)], check=True)
        before = list(instructions(original.read_bytes()))
        after = list(instructions(result.read_bytes()))
        structs = {args[0]: args[1:] for op, args in after if op == 30}
        pointers = {args[0]: args[2] for op, args in after if op == 32}
        active = [pointers[args[0]] for op, args in after if op == 59 and args[2] == 3]
        self.assertEqual(len(active), 1)
        self.assertEqual(len(structs[active[0]]), expected_members)
        # Every original pointer calculation and store retains its operands.
        self.assertEqual([item for item in after if item[0] in (62, 65)],
                         [item for item in before if item[0] in (62, 65)])

    def test_unused_distance_members_are_removed_from_active_interface(self):
        self.check_variant(vertex(), 2)

    def test_written_clip_distance_is_preserved(self):
        self.check_variant(vertex('''%clip_pointer = OpAccessChain %float_pointer %output %two %seven
OpStore %clip_pointer %float_one
'''), 3)

    def test_written_cull_distance_preserves_preceding_clip_array(self):
        self.check_variant(vertex('''%cull_pointer = OpAccessChain %float_pointer %output %three %zero
OpStore %cull_pointer %float_one
'''), 4)


if __name__ == '__main__':
    unittest.main()
