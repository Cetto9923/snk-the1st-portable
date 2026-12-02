import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class MovieSyncTests(unittest.TestCase):
    def test_extractor_seek_propagates_media_failure(self):
        decoder = (ROOT / 'src/runtime/hle/movie_decoder.cpp').read_text()
        begin = decoder.index('uint32_t extractor_seek_to(')
        seek = decoder[begin:decoder.index('\n}', begin) + 2]
        program = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <mutex>
constexpr uint32_t OK = 0, UNKNOWN = 0x1000, ARGUMENT = 0x100b;
using media_status_t = int;
constexpr media_status_t AMEDIA_OK = 0;
enum { AMEDIAEXTRACTOR_SEEK_CLOSEST_SYNC };
static media_status_t seek_status;
static int seeks;
struct AMediaExtractor {};
media_status_t AMediaExtractor_seekTo(AMediaExtractor *, int64_t, int) {
    ++seeks;
    return seek_status;
}
struct ExtractorImpl { std::mutex mutex; AMediaExtractor *ex = nullptr; };
struct Extractor { void **vtable = nullptr; ExtractorImpl *impl = nullptr; };
''' + seek + r'''
int main() {
    AMediaExtractor extractor;
    ExtractorImpl impl;
    impl.ex = &extractor;
    Extractor self{nullptr, &impl};
    seek_status = AMEDIA_OK;
    assert(extractor_seek_to(&self, 1000) == OK);
    seek_status = -10000;
    assert(extractor_seek_to(&self, 2000) == UNKNOWN);
    assert(seeks == 2);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            source = path / 'movie_seek.cpp'
            source.write_text(program)
            subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', str(source), '-o', str(path / 'test')],
                           check=True, capture_output=True)
            subprocess.run([str(path / 'test')], check=True, capture_output=True)

    def test_extractor_fps_and_cri_milli_fps_remain_distinct(self):
        decoder = (ROOT / 'src/runtime/hle/movie_decoder.cpp').read_text()
        metadata = decoder[decoder.index('enum Kind '):decoder.index('void format_read(')]
        make_format = decoder[decoder.index('AMediaFormat *format_make('):
                              decoder.index('struct Buffer {')]
        begin = decoder.index('bool vp9_configuration(')
        vp9 = decoder[begin:decoder.index('/* main5e16f44', begin)]
        program = r'''
#include <array>
#include <cassert>
#include <climits>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <vector>
struct AMediaFormat { float frame_rate = 0; };
AMediaFormat *AMediaFormat_new() { return new AMediaFormat; }
void AMediaFormat_setFloat(AMediaFormat *format, const char *, float value) {
    format->frame_rate = value;
}
void AMediaFormat_setInt32(AMediaFormat *, const char *, int32_t) {}
void AMediaFormat_setInt64(AMediaFormat *, const char *, int64_t) {}
void AMediaFormat_setString(AMediaFormat *, const char *, const char *) {}
void AMediaFormat_setBuffer(AMediaFormat *, const char *, const void *, size_t) {}
''' + metadata + make_format + vp9 + r'''
int main() {
    MediaData extractor, cri, copied;
    md_ctor(&extractor); md_ctor(&cri);
    md_i32(&extractor, "frame-rate", 30);
    auto *format = format_make(*extractor.impl);
    assert(format->frame_rate == 30.0f); delete format;
    assert(vp9_configuration(1920, 1080, 29970, &cri));
    format = format_make(*cri.impl);
    assert(std::abs(format->frame_rate - 29.97f) < 0.0001f); delete format;
    md_copy(&copied, &cri);
    format = format_make(*copied.impl);
    assert(std::abs(format->frame_rate - 29.97f) < 0.0001f); delete format;
    md_assign(&copied, &extractor);
    format = format_make(*copied.impl);
    assert(format->frame_rate == 30.0f); delete format;
    md_clear(&cri); md_i32(&cri, "frame-rate", 60);
    format = format_make(*cri.impl);
    assert(format->frame_rate == 60.0f); delete format;
    md_dtor(&extractor); md_dtor(&cri); md_dtor(&copied);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            source = path / 'movie_rate.cpp'
            source.write_text(program)
            subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', str(source), '-o', str(path / 'test')],
                           check=True, capture_output=True)
            subprocess.run([str(path / 'test')], check=True, capture_output=True)

    def test_texture_upload_completes_before_publishing_client_sync(self):
        engine = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        begin = engine.index('    provenance_write(image,__LINE__);commands.finish();',
                             engine.index('extern "C" int xbg_game_texture_write_rgba('))
        end = engine.index('\n}', begin)
        upload = engine[begin:end]
        decoder = (ROOT / 'src/runtime/hle/movie_decoder.cpp').read_text()
        begin = decoder.index('        if(xbg_game_texture_write_rgba(&texture,')
        end = decoder.index('        ++d->texture_frames;', begin)
        copy = decoder[begin:end]
        program = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>
static bool completed, fail_upload;
static int signaled, image, sequence;
struct Commands { void finish() { assert(sequence == 1); sequence = 2; } } commands;
void provenance_write(int, int) { assert(sequence == 0); sequence = 1; }
void complete_all() { assert(sequence == 2); completed = true; }
int finish_upload() {
''' + upload + r'''
}
struct Texture { struct { size_t size = 4096; } L; };
struct Decoder { std::vector<uint8_t> video_rgba = std::vector<uint8_t>(16); };
struct Buffer { void *sync; int size; };
int xbg_game_texture_write_rgba(Texture *, const uint8_t *, size_t, uint32_t, uint32_t) {
    return fail_upload ? 1 : finish_upload();
}
void nvn_sync_family_fence(void *sync) { assert(sync && completed); ++signaled; }
int copy_frame(Buffer *out) {
    constexpr int UNKNOWN = 0x1000;
    Texture texture;
    Decoder decoder;
    Decoder *d = &decoder;
    int width = 2, height = 2;
''' + copy + r'''
    return 0;
}
int main() {
    Buffer buffer{&image, 0};
    assert(copy_frame(&buffer) == 0 && completed && signaled == 1 && buffer.size == 4096);
    completed = false; sequence = 0; fail_upload = true;
    assert(copy_frame(&buffer) == 0x1000 && !completed && signaled == 1);
    fail_upload = false; buffer.sync = nullptr;
    assert(copy_frame(&buffer) == 0 && completed && signaled == 1);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            source = path / 'movie_sync.cpp'
            source.write_text(program)
            subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', str(source), '-o', str(path / 'test')],
                           check=True, capture_output=True)
            subprocess.run([str(path / 'test')], check=True, capture_output=True)


if __name__ == '__main__':
    unittest.main()
