import pathlib
import re
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class TexelGcScheduleTests(unittest.TestCase):
    def test_actual_recording_condition_visits_every_retired_slot(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        condition = re.search(
            r'if\((texel_memo_enabled && .*?)\)\{\s*texel_evict\(slot_index,false\);',
            source).group(1)
        program = r'''
#include <array>
#include <cassert>
#include <cstdint>
bool enabled(bool texel_memo_enabled,uint64_t slot_serial,unsigned slot_count,unsigned slot_index) {
    return ''' + condition + r''';
}
int main() {
    for(unsigned slots=2;slots<=16;++slots) {
        for(unsigned start=0;start<slots;++start) {
            std::array<unsigned,16> visited{};
            for(uint64_t step=0;step<slots*512;++step) {
                unsigned slot=(start+step)%slots;
                assert(!enabled(false,step+1,slots,slot));
                if(enabled(true,step+1,slots,slot))++visited[slot];
            }
            for(unsigned slot=0;slot<slots;++slot)assert(visited[slot]==64);
        }
    }
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'schedule.cpp').write_text(program)
            executable = path / 'schedule'
            built = subprocess.run([
                'clang++', '-std=c++17', '-fsanitize=address,undefined',
                str(path / 'schedule.cpp'), '-o', str(executable),
            ], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            (path / 'schedule.cpp').write_text(program.replace(
                condition, 'texel_memo_enabled && (slot_serial & 15) < 2'))
            subprocess.run(['clang++', '-std=c++17', str(path / 'schedule.cpp'),
                            '-o', str(executable)], check=True)
            negative = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertNotEqual(negative.returncode, 0, 'old schedule passed every-slot contract')


if __name__ == '__main__':
    unittest.main()
