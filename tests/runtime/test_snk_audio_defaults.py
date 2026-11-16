import pathlib
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]


class AudioDefaultTests(unittest.TestCase):
    def test_real_audio_output_precedes_legacy_media_placeholders(self):
        source = (ROOT / 'src/runtime/hle/guest_process.c').read_text()
        audio = source.index('    uint64_t audio = ffrs_audio_lookup(name, NULL, NULL);')
        media = source.index('    uint64_t media = snk_hle_media_lookup(')
        self.assertLess(audio, media)
        self.assertIn('if (audio) return audio;', source[audio:media])

    def test_output_buffer_count_tracks_pending_and_active_buffers(self):
        source = (ROOT / 'src/runtime/hle/audio_bridge.c').read_text()
        begin = source.index('static unsigned get_buffer_count(')
        end = source.index('\n}', begin) + 2
        self.assertIn('A("_ZN2nn5audio22GetAudioOutBufferCountEPKNS0_8AudioOutE",'
                      'get_buffer_count,1,1)', source)
        program = r'''
#include <assert.h>
#include <limits.h>
#include <pthread.h>
typedef struct {
    pthread_mutex_t mutex;
    unsigned ph, pt, rh, rt;
    int busy;
} audio_output;
static audio_output output = {.mutex = PTHREAD_MUTEX_INITIALIZER};
static audio_output *find_output(const void *key) {
    return key == &output ? &output : 0;
}
''' + source[begin:end] + r'''
int main(void) {
    assert(get_buffer_count(0) == 0 && get_buffer_count(&output) == 0);
    output.pt = 3;
    assert(get_buffer_count(&output) == 3);
    output.ph = 1; output.busy = 1;
    assert(get_buffer_count(&output) == 3);
    output.busy = 0; output.rt = 1;
    assert(get_buffer_count(&output) == 2);
    output.ph = 3; output.rt = 3;
    assert(get_buffer_count(&output) == 0);
    output.ph = UINT_MAX - 1; output.pt = 1; output.busy = 1;
    assert(get_buffer_count(&output) == 4);
    pthread_mutex_destroy(&output.mutex);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'count.c').write_text(program)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pthread',
                            '-fsanitize=address,undefined', str(path / 'count.c'),
                            '-o', str(path / 'count')], check=True)
            subprocess.run([str(path / 'count')], check=True)

    def test_output_gain_and_pcm_saturation(self):
        source = (ROOT / 'src/runtime/hle/audio_bridge.c').read_text()
        begin = source.index('static void apply_volume(')
        apply = source[begin:source.index('\n}', begin) + 2]
        begin = source.index('int ffrs_audio_set_output_volume(')
        setter = source[begin:source.index('\n}', begin) + 2]
        program = r'''
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
typedef struct { pthread_mutex_t mutex; float volume; } audio_output;
static audio_output output = {.mutex = PTHREAD_MUTEX_INITIALIZER, .volume = 1.0f};
static audio_output *find_output(const void *key) {
    return key == &output ? &output : 0;
}
''' + apply + setter + r'''
int main(void) {
    assert(ffrs_audio_set_output_volume(0, 0.5f) == -1);
    assert(ffrs_audio_set_output_volume(&output, NAN) == -1);
    assert(ffrs_audio_set_output_volume(&output, INFINITY) == -1);
    assert(ffrs_audio_set_output_volume(&output, -1.0f) == -1);
    assert(output.volume == 1.0f);
    int16_t pcm[] = {INT16_MIN, -100, 0, 100, INT16_MAX};
    apply_volume(pcm, 5, output.volume);
    assert(pcm[0] == INT16_MIN && pcm[4] == INT16_MAX);
    assert(ffrs_audio_set_output_volume(&output, 0.5f) == 0);
    apply_volume(pcm, 5, output.volume);
    assert(pcm[0] == -16384 && pcm[1] == -50 && pcm[2] == 0);
    assert(pcm[3] == 50 && pcm[4] == 16383);
    apply_volume(pcm, 5, 4.0f);
    assert(pcm[0] == INT16_MIN && pcm[4] == INT16_MAX);
    assert(ffrs_audio_set_output_volume(&output, 0.0f) == 0);
    apply_volume(pcm, 5, output.volume);
    for (int i = 0; i < 5; ++i) assert(pcm[i] == 0);
    pthread_mutex_destroy(&output.mutex);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'volume.c').write_text(program)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pthread',
                            '-fsanitize=address,undefined', str(path / 'volume.c'),
                            '-o', str(path / 'volume')], check=True)
            subprocess.run([str(path / 'volume')], check=True)

    def test_fresh_install_and_explicit_disable(self):
        source = (ROOT / 'src/runtime/hle/snk_hle_media.c').read_text()
        start = source.index('static int snk_mix_probe(void) {')
        end = source.index('\nstatic int snk_mix_open_output', start)
        program = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>
static struct { int state; } s_mix;
static uint64_t (*s_mix_open)(void *, void *, const void *);
static uint64_t (*s_mix_start)(void *);
static uint64_t (*s_mix_append)(void *, void *);
static void *(*s_mix_released)(void *);
static const char *directory;
static int bridge_available = 1;
static const char *ffrs_audio_platform_directory(void) { return directory; }
static uint64_t ffrs_audio_lookup(const char *name, unsigned *args, unsigned *rets) {
    (void)name; (void)args; (void)rets;
    return bridge_available ? 1 : 0;
}
''' + source[start:end] + r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    directory = argv[1];
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/snk-audio-mix", directory);
    assert(snk_mix_probe() == 1);
    const char *values[] = {"0", "1", ""};
    for (unsigned i = 0; i < 3; ++i) {
        FILE *file = fopen(path, "wb"); assert(file);
        fputs(values[i], file); fclose(file);
        s_mix.state = 0;
        assert(snk_mix_probe() == (i != 0));
    }
    unlink(path);
    directory = NULL; s_mix.state = 0;
    assert(snk_mix_probe() == 1);
    bridge_available = 0; s_mix.state = 0;
    assert(snk_mix_probe() == 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            (root / 'test.c').write_text(program)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            str(root / 'test.c'), '-o', str(root / 'test')], check=True)
            subprocess.run([str(root / 'test'), directory], check=True)

    def test_honor_output_mode_and_explicit_override(self):
        source = (ROOT / 'src/runtime/hle/audio_bridge.c').read_text()
        begin = source.index('    char model[PROP_VALUE_MAX]={0};')
        end = source.index('    status = AAudioStreamBuilder_openStream', begin)
        body = source[begin:end]
        program = r'''
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#define PROP_VALUE_MAX 92
#define AAUDIO_PERFORMANCE_MODE_NONE 10
#define AAUDIO_PERFORMANCE_MODE_LOW_LATENCY 12
typedef int aaudio_performance_mode_t;
typedef struct { int performance; } Builder;
static const char *device_model, *platform_directory;
static int __system_property_get(const char *key, char *out) {
    assert(!strcmp(key, "ro.product.model"));
    strcpy(out, device_model); return (int)strlen(out);
}
static void AAudioStreamBuilder_setPerformanceMode(Builder *builder, int mode) {
    builder->performance = mode;
}
static int select_mode(const char *name) {
    device_model = name;
    Builder instance = {0}, *builder = &instance;
''' + body + r'''
    return instance.performance;
}
int main(int argc, char **argv) {
    assert(argc == 2); platform_directory = argv[1];
    assert(select_mode("ROD2-W69") == 10);
    assert(select_mode("RG477M") == 12);
    assert(select_mode("OnePlus") == 12);
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/audio-performance-mode", platform_directory);
    const char *settings[] = {"1", "0", ""};
    for (unsigned i = 0; i < 3; ++i) {
        FILE *file = fopen(path, "wb"); assert(file);
        fputs(settings[i], file); fclose(file);
        assert(select_mode("ROD2-W69") == (i == 0 ? 12 : 10));
        assert(select_mode("OnePlus") == (i == 1 ? 10 : 12));
    }
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'mode.c').write_text(program)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            str(path / 'mode.c'), '-o', str(path / 'mode')], check=True)
            subprocess.run([str(path / 'mode'), directory], check=True)
