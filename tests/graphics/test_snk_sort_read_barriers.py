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


def sorting_phases(divergent_first_read=False):
    lines = ['''OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %43 "main" %38
OpExecutionMode %43 LocalSize 1024 1 1
OpDecorate %38 BuiltIn LocalInvocationIndex
%1 = OpTypeInt 32 0
%2 = OpConstant %1 4096
%5 = OpConstant %1 0
%6 = OpTypeBool
%7 = OpConstantTrue %6
%8 = OpConstant %1 1
%10 = OpTypeVoid
%11 = OpTypeFunction %10
%31 = OpTypeArray %1 %2
%32 = OpTypePointer Workgroup %31
%34 = OpVariable %32 Workgroup
%36 = OpTypePointer Input %1
%38 = OpVariable %36 Input
%5348 = OpTypePointer Workgroup %1
%5436 = OpConstant %1 2
%5437 = OpConstant %1 264
%43 = OpFunction %10 None %11
%44 = OpLabel
%5000 = OpLoad %1 %38
%5001 = OpBitwiseXor %1 %5000 %8
''']
    for index in range(66):
        read_pointer, read, write_pointer, then, merge = range(6000 + index * 10, 6005 + index * 10)
        lines.append('OpControlBarrier %5436 %5436 %5437\n')
        if divergent_first_read and index == 0:
            lines.append(f'''OpSelectionMerge %{merge} None
OpBranchConditional %7 %{then} %{merge}
%{then} = OpLabel
''')
        lines.append(f'''%{read_pointer} = OpAccessChain %5348 %34 %5001
%{read} = OpLoad %1 %{read_pointer}
''')
        if not (divergent_first_read and index == 0):
            lines.append(f'''OpSelectionMerge %{merge} None
OpBranchConditional %7 %{then} %{merge}
%{then} = OpLabel
''')
        lines.append(f'''%{write_pointer} = OpAccessChain %5348 %34 %5000
OpStore %{write_pointer} %{read}
OpBranch %{merge}
%{merge} = OpLabel
''')
    # The actual kernel ends with a conditional read-only phase.
    lines.append('''OpControlBarrier %5436 %5436 %5437
OpSelectionMerge %8001 None
OpBranchConditional %7 %8000 %8001
%8000 = OpLabel
%8002 = OpAccessChain %5348 %34 %5000
%8003 = OpLoad %1 %8002
OpBranch %8001
%8001 = OpLabel
OpReturn
OpFunctionEnd
''')
    return ''.join(lines)


class SortReadBarrierTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not shutil.which('spirv-as') or not shutil.which('spirv-val'):
            raise unittest.SkipTest('SPIRV-Tools executables are required')
        cls.temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temporary.cleanup)
        cls.directory = pathlib.Path(cls.temporary.name)
        code = cls.directory / 'rewrite.cpp'
        code.write_text(r'''
#include "src/graphics/nvn_vulkan/engine/xbg_spirv_stencil.h"
#include <cassert>
#include <fstream>
int main(int argc,char **argv){
    assert(argc==4);
    std::ifstream input(argv[1],std::ios::binary|std::ios::ate);
    size_t bytes=input.tellg();input.seekg(0);
    std::vector<uint32_t> words(bytes/4);
    input.read(reinterpret_cast<char*>(words.data()),bytes);
    const auto original=words;
    bool changed=xbg_snk_sort_read_barriers(words);
    assert(changed==(argv[3][0]=='1'));
    if(!changed)assert(words==original);
    const auto first=words;
    assert(!xbg_snk_sort_read_barriers(words) && words==first);
    std::ofstream output(argv[2],std::ios::binary);
    output.write(reinterpret_cast<const char*>(words.data()),words.size()*4);
}
''')
        cls.executable = cls.directory / 'rewrite'
        subprocess.run([shutil.which('clang++') or 'c++', '-std=c++17',
                        '-fsanitize=address,undefined', '-I', str(ROOT), str(code),
                        '-o', str(cls.executable)], check=True)

    def rewrite(self, assembly, expected):
        source = self.directory / 'input.spvasm'
        source.write_text(assembly)
        original = self.directory / 'input.spv'
        subprocess.run(['spirv-as', '--target-env', 'vulkan1.1', '--preserve-numeric-ids',
                        str(source), '-o', str(original)], check=True)
        subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', str(original)], check=True)
        output = self.directory / 'output.spv'
        subprocess.run([str(self.executable), str(original), str(output), str(int(expected))], check=True)
        subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', str(output)], check=True)
        return original.read_bytes(), output.read_bytes()

    def test_all_reads_complete_before_conditional_writes(self):
        before, after = self.rewrite(sorting_phases(), True)
        before = list(instructions(before))
        after = list(instructions(after))
        self.assertEqual(sum(op == 224 for op, _ in before), 67)
        self.assertEqual(sum(op == 224 for op, _ in after), 133)
        self.assertEqual([item for item in before if item[0] != 224],
                         [item for item in after if item[0] != 224])
        shared_reads = [index for index, (op, args) in enumerate(after)
                        if op == 61 and args[1] in range(6001, 6660, 10)]
        self.assertEqual(len(shared_reads), 66)
        for index in shared_reads:
            self.assertEqual(after[index + 1], (224, (5436, 5436, 5437)))

    def test_divergent_read_phase_is_rejected_without_changes(self):
        before, after = self.rewrite(sorting_phases(True), False)
        self.assertEqual(before, after)

    def test_changed_phase_count_or_memory_scope_is_rejected(self):
        assembly = sorting_phases()
        variants = [assembly.replace('OpControlBarrier %5436 %5436 %5437\n', '', 1),
                    assembly.replace('%5436 = OpConstant %1 2', '%5436 = OpConstant %1 3'),
                    assembly.replace('%5437 = OpConstant %1 264', '%5437 = OpConstant %1 260')]
        for variant in variants:
            with self.subTest(variant=variant[:60]):
                before, after = self.rewrite(variant, False)
                self.assertEqual(before, after)


if __name__ == '__main__':
    unittest.main()
