import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class WriteTrackHookTests(unittest.TestCase):
    def test_probe_catches_write_and_restores_region(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        start = source.index('constexpr size_t min_bytes=', source.index('namespace wtrack {'))
        tracker = source[start:source.index('void handler(', start)]
        start = source.index('extern "C" void xbg_wtrack_bind_host_hooks(')
        hooks = source[start:source.index('extern "C" void xbg_wtrack_prepare(', start)]
        start = source.index('static const char *xbg_wtrack_probe(')
        probe = source[start:source.index('#endif', start)]
        program = r'''
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <new>
#include <signal.h>
#include <string>
#include <sys/mman.h>
#include <unistd.h>

namespace wtrack {
''' + tracker + r'''
}
static std::string last_log;
static void xbg_logf(const char *format, ...) {
    char line[128];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    last_log = line;
}
''' + hooks + r'''
static volatile sig_atomic_t faults = 0;
static void fault(int, siginfo_t *info, void *) {
    if (!xbg_wtrack_fault(info->si_addr)) _exit(101);
    ++faults;
}
static int check_before_unmap(void *page, size_t bytes) {
    assert(faults == 1);
    const auto &region = wtrack::regions[1];
    assert(wtrack::nregions.load() == 1);
    assert(!region.begin.load() && !region.end.load() && !region.dirty);
    assert(!xbg_wtrack_fault(page));
    auto *target = static_cast<volatile uint8_t *>(page);
    assert(*target == 0xa5);
    *target = 0x3c;
    assert(*target == 0x3c && faults == 1);
    return munmap(page, bytes);
}
#define munmap check_before_unmap
''' + probe + r'''
#undef munmap

int main(int argc, char **argv) {
    assert(argc == 2);
    const std::string base = argv[1];
    const std::string marker_path = base + "/gfx-wtrack-probe";
    wtrack::enabled = false;
    wtrack::marker = -1;
    xbg_wtrack_bind_host_hooks();
    assert(wtrack::installed && wtrack::host_hooks);
    assert(last_log == "NVN wtrack host hooks bound");
    last_log.clear();
    wtrack::nregions.store(1); // A prior inactive slot must stay allocated.

    struct sigaction action{}, previous_segv{}, previous_bus{};
    action.sa_flags = SA_SIGINFO;
    action.sa_sigaction = fault;
    sigemptyset(&action.sa_mask);
    assert(sigaction(SIGSEGV, &action, &previous_segv) == 0);
    // Darwin may report a write to a read-only mapping as SIGBUS.
    assert(sigaction(SIGBUS, &action, &previous_bus) == 0);
    xbg_wtrack_run_probe(base);
    assert(last_log.empty() && !faults);
    for (const char *content : {"01", "10"}) {
        FILE *file = fopen(marker_path.c_str(), "wb");
        assert(file && fputs(content, file) >= 0 && fclose(file) == 0);
        xbg_wtrack_run_probe(base);
        if (content[0] == '0') assert(last_log.empty() && !faults);
    }
    assert(last_log == "NVN wtrack probe pass" && faults == 1);
    assert(!wtrack::enabled && wtrack::marker == -1);
    assert(sigaction(SIGBUS, &previous_bus, nullptr) == 0);
    assert(sigaction(SIGSEGV, &previous_segv, nullptr) == 0);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            code = path / 'wtrack.cpp'
            executable = path / 'wtrack'
            code.write_text(program)
            subprocess.run(['clang++', '-std=c++17', '-O2', '-fsanitize=address,undefined',
                            str(code), '-o', str(executable)], check=True)
            subprocess.run([str(executable), directory], check=True, timeout=15)


if __name__ == '__main__':
    unittest.main()
