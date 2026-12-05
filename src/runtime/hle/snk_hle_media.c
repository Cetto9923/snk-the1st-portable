/* Host implementations for the nn::audio, nn::codec, nn::image and movie
 * imports of Sora no Kiseki the 1st that the nnSdk module would answer.
 *
 * The register contract is taken from the nnSdk exports themselves: the
 * import gateway is a pass-through thunk, so the host function sees the
 * guest registers live and must leave a defined value in x0.
 *
 * The layouts and the arithmetic below are copied from the disassembly of
 * the nnSdk module (see .local/nca/nso/sdk.bin), not guessed:
 *   nn::audio::InitializeAudioRendererParameter  module offset 0x20e260
 *   nn::audio::IsValidAudioRendererParameter      module offset 0x20e160
 *   nn::audio::GetRequiredBufferSizeForPerformanceFrames  0x214cd0
 *   nn::audio::PerformanceInfo::SetBuffer          module offset 0x214e48
 *   nn::audio::PerformanceInfo::MoveToNextFrame     module offset 0x214f2c
 *   nn::audio::PerformanceInfo::GetTotalProcessingTime   0x214ec8
 *   nn::image::PngDecoder::GetDimension             module offset 0x739bc
 */
#include "snk_hle_media.h"
#include "opus.h"

#define STBI_ONLY_PNG
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_SIMD
#include "../../../third_party/stb/stb_image.h"

#include "sdk_component.h"

#include <pthread.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ====================================================================== */
/* nn::audio                                                               */
/* ====================================================================== */

/* The nnSdk AudioRendererParameter is 0x38 bytes. The field names stay
 * offset based because the SDK only proves what each slot holds. */
struct snk_audio_parameter {
    uint32_t slot_00;          /* sample rate: 48000 or 32000 */
    uint32_t slot_04;          /* voice count: 240 or 160 */
    uint32_t slot_08;
    uint32_t slot_0c;
    uint32_t slot_10;
    uint32_t slot_14;
    uint32_t slot_18;
    uint32_t slot_1c;
    uint8_t  slot_20;
    uint8_t  pad_21[3];
    uint32_t slot_24;
    uint32_t slot_28;
    uint32_t slot_2c;
    uint32_t slot_30;
    uint32_t slot_34;          /* device id */
};

#define SNK_AUDIO_DEVICE_ID 0u
#define SNK_AUDIO_SAMPLE_RATE 48000u
#define SNK_AUDIO_VOICE_COUNT 240u

/* The renderer object the guest handle points at. nn::audio::GetAudioRendererState
 * reads the state from handle + 0x14, so the state lives there. */
struct snk_audio_renderer {
    uint64_t magic;
    uint64_t reserved_08;
    uint32_t reserved_10;
    uint32_t state;            /* 0x14: 0 stopped, 1 started */
    uint32_t closed;
    uint32_t reserved_1c;
};

#define SNK_AUDIO_RENDERER_MAGIC 0x534e4b4155444f58ull
#define SNK_AUDIO_RENDERER_COUNT 8

static pthread_mutex_t s_audio_lock = PTHREAD_MUTEX_INITIALIZER;
static struct snk_audio_renderer s_audio_renderers[SNK_AUDIO_RENDERER_COUNT];

uint64_t snk_audio_initialize_renderer_parameter(void *parameter) {
    if (!parameter) return 0;
    struct snk_audio_parameter *p = (struct snk_audio_parameter *)parameter;
    memset(p, 0, sizeof(*p));
    p->slot_00 = SNK_AUDIO_SAMPLE_RATE;
    p->slot_04 = SNK_AUDIO_VOICE_COUNT;
    p->slot_08 = 1;
    p->slot_10 = 1;
    p->slot_14 = 1;
    p->slot_34 = SNK_AUDIO_DEVICE_ID;
    return 0;
}

uint64_t snk_audio_is_valid_renderer_parameter(const void *parameter) {
    const struct snk_audio_parameter *p = (const struct snk_audio_parameter *)parameter;
    if (!p) return 0;
    uint32_t low = p->slot_2c;
    uint32_t high = p->slot_30;
    if (!(low == 1u || (low == 0u && high == 0u))) return 0;
    if (p->slot_34 != SNK_AUDIO_DEVICE_ID) return 0;
    if (p->slot_00 != 48000u && p->slot_00 != 32000u) return 0;
    if (p->slot_04 != 240u && p->slot_04 != 160u) return 0;
    uint32_t expected = (uint32_t)((((p->slot_00 >> 3) * 0x147bu) >> 17) & 0xffffffffu);
    if (p->slot_04 != expected) return 0;
    if (p->slot_08 < 1u) return 0;
    if (p->slot_10 < 1u) return 0;
    if (p->slot_14 < 1u) return 0;
    if (p->slot_18 & 0x80000000u) return 0;
    return 1;
}

uint64_t snk_audio_renderer_work_buffer_size(const void *parameter) {
    (void)parameter;
    return 0x10000u;
}

uint64_t snk_audio_renderer_config_work_buffer_size(const void *parameter) {
    (void)parameter;
    return 0x1000u;
}

uint64_t snk_audio_performance_frames_buffer_size(const void *parameter) {
    const struct snk_audio_parameter *p = (const struct snk_audio_parameter *)parameter;
    if (!p) return 0;
    uint64_t frames = (uint64_t)p->slot_0c + (uint64_t)p->slot_10 +
                      (uint64_t)p->slot_14 + (uint64_t)p->slot_18 + 1u;
    uint64_t size = frames * 0x18u + 0x990u;
    size *= (uint64_t)p->slot_1c;
    if (size != 0) size += 0x30u;
    size = (size + 0x3fu) & ~(uint64_t)0x3fu;
    return size;
}

uint64_t snk_audio_open_renderer(void **handle_out, void *system_event,
                                        const void *parameter, void *work_buffer,
                                        size_t work_size) {
    (void)system_event;
    (void)parameter;
    (void)work_buffer;
    (void)work_size;
    if (!handle_out) return 0;
    struct snk_audio_renderer *renderer = NULL;
    pthread_mutex_lock(&s_audio_lock);
    for (size_t i = 0; i < SNK_AUDIO_RENDERER_COUNT; i++) {
        if (s_audio_renderers[i].magic != SNK_AUDIO_RENDERER_MAGIC) {
            memset(&s_audio_renderers[i], 0, sizeof(s_audio_renderers[i]));
            s_audio_renderers[i].magic = SNK_AUDIO_RENDERER_MAGIC;
            renderer = &s_audio_renderers[i];
            break;
        }
    }
    pthread_mutex_unlock(&s_audio_lock);
    if (!renderer) {
        fprintf(stderr, "[snk-media] OpenAudioRenderer: no free renderer slot\n");
        return 0;
    }
    /* The guest handle is two pointers; both point at the renderer object so
     * that the state stays at renderer + 0x14 where nnSdk keeps it. */
    handle_out[0] = renderer;
    handle_out[1] = renderer;
    fprintf(stderr, "[snk-media] OpenAudioRenderer: renderer=%p\n", (void *)renderer);
    return 0;
}

uint64_t snk_audio_start_renderer(void *renderer, void *state_object) {
    (void)renderer;
    struct snk_audio_renderer *renderer_state = (struct snk_audio_renderer *)state_object;
    if (!renderer_state) return 0;
    pthread_mutex_lock(&s_audio_lock);
    renderer_state->state = 1u;
    pthread_mutex_unlock(&s_audio_lock);
    return 0;
}

uint64_t snk_audio_renderer_state(void *renderer, void *state_object) {
    (void)renderer;
    struct snk_audio_renderer *renderer_state = (struct snk_audio_renderer *)state_object;
    if (!renderer_state) return 0;
    pthread_mutex_lock(&s_audio_lock);
    uint32_t state = renderer_state->state;
    pthread_mutex_unlock(&s_audio_lock);
    return state;
}

uint64_t snk_audio_stop_renderer(void *renderer, void *state_object) {
    (void)renderer;
    struct snk_audio_renderer *renderer_state = (struct snk_audio_renderer *)state_object;
    if (!renderer_state) return 0;
    pthread_mutex_lock(&s_audio_lock);
    renderer_state->state = 0u;
    pthread_mutex_unlock(&s_audio_lock);
    return 0;
}

uint64_t snk_audio_close_renderer(void *renderer, void *state_object) {
    (void)renderer;
    struct snk_audio_renderer *renderer_state = (struct snk_audio_renderer *)state_object;
    if (!renderer_state) return 0;
    pthread_mutex_lock(&s_audio_lock);
    renderer_state->state = 0u;
    renderer_state->closed = 1u;
    pthread_mutex_unlock(&s_audio_lock);
    return 0;
}


/* nn::audio::AcquireVoiceSlot
 *
 * The nnSdk export allocates a VoiceType object, writes the pointer into the
 * second argument and answers with a bool (module offset 0x2161b4:
 * "cmp x21,#0; cset w0,ne"). The ninth argument, the
 * VoiceType::BehaviorOptions pointer, arrives on the guest stack at SP+0
 * (module offset 0x216024: "ldr x26,[x29,#0x60]"), so the host entry
 * declares all nine arguments and the import gateway rebuilds that slot. */
/* Horizon OS nn::audio::WaveBuffer layout (0x38 bytes). */
struct snk_wave_buffer {
    const void *buffer;
    uint64_t size;
    int32_t start_sample_offset;
    int32_t end_sample_offset;
    uint8_t is_looping;
    uint8_t is_end_of_stream;
    uint8_t pad[6];
    const void *context;
    uint64_t context_size;
};

#define SNK_VOICE_MAX_BUFFERS 16

struct snk_audio_voice {
    uint64_t magic;
    uint32_t state;            /* 0 Started, 1 Stopped, 2 Paused (nn::audio::VoiceType::PlayState) */
    uint32_t channel;
    uint32_t sample_format;
    uint32_t sample_rate;
    uint64_t wave_buffer;
    uint64_t wave_buffer_size;
    float volume;
    uint32_t frac_q16;
    const struct snk_wave_buffer *pending[SNK_VOICE_MAX_BUFFERS];
    uint32_t p_head, p_tail;
    int32_t cursor_sample;
    const struct snk_wave_buffer *released[SNK_VOICE_MAX_BUFFERS];
    uint32_t r_head, r_tail;
    uint64_t played_samples;
};

#define SNK_AUDIO_VOICE_MAGIC 0x534e4b4155564f58ull
#define SNK_AUDIO_VOICE_SLOT_COUNT 64

static struct snk_audio_voice s_audio_voices[SNK_AUDIO_VOICE_SLOT_COUNT];

extern int snk_audio_bridge_ensure(int rate, unsigned channels);
extern int snk_audio_bridge_submit(const int16_t *pcm, size_t frames);

static struct snk_audio_voice *snk_resolve_voice(void *voice_ptr) {
    if (!voice_ptr) return NULL;
    uintptr_t base = (uintptr_t)s_audio_voices;
    uintptr_t end = base + sizeof(s_audio_voices);
    uintptr_t p = (uintptr_t)voice_ptr;
    if (p >= base && p < end && ((p - base) % sizeof(s_audio_voices[0])) == 0) {
        struct snk_audio_voice *v = (struct snk_audio_voice *)voice_ptr;
        return v->magic == SNK_AUDIO_VOICE_MAGIC ? v : NULL;
    }
    /* Guest passes VoiceType* whose first 8 bytes store our slot pointer. */
    void *inner = *(void **)voice_ptr;
    uintptr_t ip = (uintptr_t)inner;
    if (ip >= base && ip < end && ((ip - base) % sizeof(s_audio_voices[0])) == 0) {
        struct snk_audio_voice *v = (struct snk_audio_voice *)inner;
        return v->magic == SNK_AUDIO_VOICE_MAGIC ? v : NULL;
    }
    return NULL;
}

uint64_t snk_audio_acquire_voice_slot(void *config, void *voice_out,
                                       int sample_rate, int channel_count,
                                       int sample_format, int priority,
                                       const void *wave_buffer,
                                       size_t wave_buffer_size,
                                       void *behavior_options) {
    (void)config;
    (void)priority;
    (void)behavior_options;
    struct snk_audio_voice *voice = NULL;
    pthread_mutex_lock(&s_audio_lock);
    for (size_t i = 0; i < SNK_AUDIO_VOICE_SLOT_COUNT; i++) {
        if (s_audio_voices[i].magic != SNK_AUDIO_VOICE_MAGIC) {
            memset(&s_audio_voices[i], 0, sizeof(s_audio_voices[i]));
            s_audio_voices[i].magic = SNK_AUDIO_VOICE_MAGIC;
            s_audio_voices[i].state = 1u; /* Stopped until SetVoicePlayState(Started) */
            s_audio_voices[i].sample_rate = (uint32_t)(sample_rate > 0 ? sample_rate : 48000);
            s_audio_voices[i].channel = (uint32_t)(channel_count > 0 ? channel_count : 1);
            s_audio_voices[i].sample_format = (uint32_t)sample_format;
            s_audio_voices[i].wave_buffer = (uint64_t)(uintptr_t)wave_buffer;
            s_audio_voices[i].wave_buffer_size = (uint64_t)wave_buffer_size;
            s_audio_voices[i].volume = 1.0f;
            voice = &s_audio_voices[i];
            break;
        }
    }
    pthread_mutex_unlock(&s_audio_lock);
    if (!voice) {
        fprintf(stderr, "[snk-media] AcquireVoiceSlot: no free voice slot\n");
        return 0;
    }
    {
        static unsigned log_n = 0;
        if (log_n++ < 8) {
            fprintf(stderr, "[snk-media] AcquireVoiceSlot: guest=%p slot=%p rate=%d ch=%d fmt=%d\n",
                    voice_out, (void *)voice, sample_rate, channel_count, sample_format);
        }
    }
    if (voice_out) *(void **)voice_out = voice;
    return 1;
}

uint64_t snk_audio_release_voice_slot(void *config, void *voice_ptr) {
    (void)config;
    struct snk_audio_voice *v = snk_resolve_voice(voice_ptr);
    if (!v) return 0;
    pthread_mutex_lock(&s_audio_lock);
    v->magic = 0;
    pthread_mutex_unlock(&s_audio_lock);
    if (voice_ptr && voice_ptr != (void *)v) *(void **)voice_ptr = NULL;
    return 0;
}

uint64_t snk_audio_is_voice_valid(const void *voice_ptr) {
    return snk_resolve_voice((void *)voice_ptr) != NULL ? 1 : 0;
}

uint64_t snk_audio_get_wave_buffer_count(const void *voice_ptr) {
    struct snk_audio_voice *v = snk_resolve_voice((void *)voice_ptr);
    if (!v) return 0;
    pthread_mutex_lock(&s_audio_lock);
    uint64_t cnt = (uint64_t)(v->p_tail - v->p_head);
    pthread_mutex_unlock(&s_audio_lock);
    return cnt;
}

uint64_t snk_audio_flush_wave_buffers(void *voice_ptr) {
    struct snk_audio_voice *v = snk_resolve_voice(voice_ptr);
    if (!v) return 0;
    pthread_mutex_lock(&s_audio_lock);
    while (v->p_head != v->p_tail) {
        const struct snk_wave_buffer *wb = v->pending[v->p_head++ % SNK_VOICE_MAX_BUFFERS];
        if (wb && v->r_tail - v->r_head < SNK_VOICE_MAX_BUFFERS) {
            v->released[v->r_tail++ % SNK_VOICE_MAX_BUFFERS] = wb;
        }
    }
    v->cursor_sample = 0;
    v->frac_q16 = 0;
    pthread_mutex_unlock(&s_audio_lock);
    return 0;
}

uint64_t snk_audio_get_voice_played_sample_count(const void *voice_ptr) {
    struct snk_audio_voice *v = snk_resolve_voice((void *)voice_ptr);
    if (!v) return 0;
    pthread_mutex_lock(&s_audio_lock);
    uint64_t cnt = v->played_samples;
    pthread_mutex_unlock(&s_audio_lock);
    return cnt;
}

uint64_t snk_audio_get_memory_pool_state(const void *pool) {
    (void)pool;
    return 3u; /* nn::audio::MemoryPoolType::State_Attached */
}

uint64_t snk_audio_copy_memory_pool_data(const void *pool, void *dst, const void *src, size_t size) {
    (void)pool;
    if (dst && src && size > 0) memcpy(dst, src, size);
    return 0;
}

uint64_t snk_audio_get_mix_buffer_count(const void *mix) {
    (void)mix;
    return 2u;
}

uint64_t snk_audio_append_wave_buffer(void *voice_ptr, const void *wb_ptr) {
    struct snk_audio_voice *v = snk_resolve_voice(voice_ptr);
    const struct snk_wave_buffer *wb = (const struct snk_wave_buffer *)wb_ptr;
    if (!v || !wb) return 0;
    {
        static unsigned log_n = 0;
        if (log_n++ < 8) {
            fprintf(stderr, "[snk-media] AppendWaveBuffer: guest=%p slot=%p buf=%p sz=%llu start=%d end=%d loop=%u state=%u fmt=%u rate=%u ch=%u\n",
                    voice_ptr, (void *)v, wb->buffer, (unsigned long long)wb->size, wb->start_sample_offset,
                    wb->end_sample_offset, (unsigned)wb->is_looping, v->state, v->sample_format,
                    v->sample_rate, v->channel);
        }
    }
    pthread_mutex_lock(&s_audio_lock);
    if (v->p_tail - v->p_head >= SNK_VOICE_MAX_BUFFERS) {
        pthread_mutex_unlock(&s_audio_lock);
        return 0;
    }
    if (v->p_tail == v->p_head) {
        v->cursor_sample = wb->start_sample_offset;
        v->frac_q16 = 0;
    }
    v->pending[v->p_tail++ % SNK_VOICE_MAX_BUFFERS] = wb;
    pthread_mutex_unlock(&s_audio_lock);
    return 1;
}

uint64_t snk_audio_get_released_wave_buffer(void *voice_ptr) {
    struct snk_audio_voice *v = snk_resolve_voice(voice_ptr);
    if (!v) return 0;
    pthread_mutex_lock(&s_audio_lock);
    const struct snk_wave_buffer *wb = NULL;
    if (v->r_head != v->r_tail) {
        wb = v->released[v->r_head++ % SNK_VOICE_MAX_BUFFERS];
    }
    pthread_mutex_unlock(&s_audio_lock);
    return (uint64_t)(uintptr_t)wb;
}

uint64_t snk_audio_set_voice_play_state(void *voice_ptr, int play_state) {
    struct snk_audio_voice *v = snk_resolve_voice(voice_ptr);
    if (!v) return 0;
    {
        static unsigned st_log = 0;
        if (st_log++ < 16) {
            fprintf(stderr, "[snk-media] SetVoicePlayState: guest=%p slot=%p %u->%d\n",
                    voice_ptr, (void *)v, v->state, play_state);
        }
    }
    pthread_mutex_lock(&s_audio_lock);
    v->state = (uint32_t)play_state;
    pthread_mutex_unlock(&s_audio_lock);
    return 0;
}

uint64_t snk_audio_set_voice_volume(void *voice_ptr, float volume) {
    struct snk_audio_voice *v = snk_resolve_voice(voice_ptr);
    if (!v) return 0;
    pthread_mutex_lock(&s_audio_lock);
    v->volume = volume < 0.0f ? 0.0f : (volume > 4.0f ? 4.0f : volume);
    pthread_mutex_unlock(&s_audio_lock);
    return 0;
}

uint64_t snk_audio_set_voice_mix_volume(void *voice_ptr, void *mix, float volume,
                                        int source_channel, int dest_channel) {
    (void)mix; (void)source_channel; (void)dest_channel; (void)volume; (void)voice_ptr;
    return 0;
}

uint64_t snk_audio_request_update_renderer(void *renderer, void *state_object,
                                                   const void *config) {
    (void)renderer; (void)state_object; (void)config;
    if (!snk_audio_bridge_ensure(48000, 2)) return 0;
    int32_t acc[240 * 2];
    memset(acc, 0, sizeof(acc));
    pthread_mutex_lock(&s_audio_lock);
    for (size_t i = 0; i < SNK_AUDIO_VOICE_SLOT_COUNT; i++) {
        struct snk_audio_voice *v = &s_audio_voices[i];
        if (v->magic != SNK_AUDIO_VOICE_MAGIC || v->state != 0u) continue;
        size_t pos = 0;
        uint32_t ch = v->channel ? v->channel : 1u;
        uint32_t rate = v->sample_rate ? v->sample_rate : 48000u;
        uint32_t step_q16 = (uint32_t)(((uint64_t)rate << 16) / 48000u);
        if (step_q16 == 0) step_q16 = 1u << 16;
        while (pos < 240 && v->p_head != v->p_tail) {
            const struct snk_wave_buffer *wb = v->pending[v->p_head % SNK_VOICE_MAX_BUFFERS];
            if (!wb || !wb->buffer || wb->end_sample_offset <= v->cursor_sample) {
                if (wb && wb->is_looping && wb->end_sample_offset > wb->start_sample_offset) {
                    v->cursor_sample = wb->start_sample_offset;
                    v->frac_q16 = 0;
                    continue;
                }
                v->p_head++;
                if (wb && v->r_tail - v->r_head < SNK_VOICE_MAX_BUFFERS) {
                    v->released[v->r_tail++ % SNK_VOICE_MAX_BUFFERS] = wb;
                }
                if (v->p_head != v->p_tail) {
                    v->cursor_sample = v->pending[v->p_head % SNK_VOICE_MAX_BUFFERS]->start_sample_offset;
                    v->frac_q16 = 0;
                }
                continue;
            }
            if (v->sample_format != 1u && v->sample_format != 2u &&
                v->sample_format != 4u && v->sample_format != 5u) {
                /* Unsupported format (e.g. ADPCM): advance silently and release buffer. */
                int32_t avail = wb->end_sample_offset - v->cursor_sample;
                int32_t step = (int32_t)(240 - pos);
                if (step > avail) step = avail;
                v->cursor_sample += step;
                pos += (size_t)step;
                continue;
            }
            float vol = v->volume;
            while (pos < 240 && v->cursor_sample < wb->end_sample_offset) {
                int32_t s_idx = v->cursor_sample * (int32_t)ch;
                int32_t l = 0, r = 0;
                if (v->sample_format == 2u) {
                    const int16_t *src = (const int16_t *)wb->buffer;
                    l = src[s_idx];
                    r = (ch >= 2) ? src[s_idx + 1] : l;
                } else if (v->sample_format == 5u) {
                    const float *src = (const float *)wb->buffer;
                    float fl = src[s_idx] * 32767.0f;
                    float fr = (ch >= 2) ? src[s_idx + 1] * 32767.0f : fl;
                    l = (int32_t)fl;
                    r = (int32_t)fr;
                } else if (v->sample_format == 4u) {
                    const int32_t *src = (const int32_t *)wb->buffer;
                    l = src[s_idx] >> 16;
                    r = (ch >= 2) ? (src[s_idx + 1] >> 16) : l;
                } else {
                    const int8_t *src = (const int8_t *)wb->buffer;
                    l = (int32_t)src[s_idx] << 8;
                    r = (ch >= 2) ? ((int32_t)src[s_idx + 1] << 8) : l;
                }
                acc[pos * 2 + 0] += (int32_t)(l * vol);
                acc[pos * 2 + 1] += (int32_t)(r * vol);
                pos++;
                v->played_samples++;
                v->frac_q16 += step_q16;
                v->cursor_sample += (int32_t)(v->frac_q16 >> 16);
                v->frac_q16 &= 0xffffu;
            }
        }
    }
    pthread_mutex_unlock(&s_audio_lock);
    int16_t out_pcm[240 * 2];
    int32_t peak = 0;
    for (size_t i = 0; i < 240 * 2; i++) {
        int32_t s = acc[i];
        if (s > 32767) s = 32767;
        else if (s < -32768) s = -32768;
        int32_t a = s < 0 ? -s : s;
        if (a > peak) peak = a;
        out_pcm[i] = (int16_t)s;
    }
    {
        static unsigned mix_log = 0;
        static unsigned mix_calls = 0;
        size_t started = 0, queued = 0;
        int first_i = -1;
        uint32_t f_state = 0, f_fmt = 0, f_ch = 0, f_rate = 0;
        int32_t f_cur = 0, f_start = 0, f_end = 0;
        float f_vol = 0.0f;
        const void *f_buf = NULL;
        for (size_t i = 0; i < SNK_AUDIO_VOICE_SLOT_COUNT; i++) {
            if (s_audio_voices[i].magic == SNK_AUDIO_VOICE_MAGIC) {
                if (s_audio_voices[i].state == 0u) started++;
                if (s_audio_voices[i].p_head != s_audio_voices[i].p_tail) {
                    queued++;
                    if (first_i < 0) {
                        first_i = (int)i;
                        f_state = s_audio_voices[i].state;
                        f_fmt = s_audio_voices[i].sample_format;
                        f_ch = s_audio_voices[i].channel;
                        f_rate = s_audio_voices[i].sample_rate;
                        f_cur = s_audio_voices[i].cursor_sample;
                        f_vol = s_audio_voices[i].volume;
                        const struct snk_wave_buffer *wb = s_audio_voices[i].pending[s_audio_voices[i].p_head % SNK_VOICE_MAX_BUFFERS];
                        if (wb) { f_buf = wb->buffer; f_start = wb->start_sample_offset; f_end = wb->end_sample_offset; }
                    }
                }
            }
        }
        if ((started > 0 || queued > 0 || peak > 0) &&
            (mix_log < 3 || (mix_calls++ % 200) == 0) && mix_log < 32) {
            mix_log++;
            int16_t bpk = 0;
            if (f_buf && f_fmt == 2 && f_end > 0 && f_end <= 16384) {
                const int16_t *p = (const int16_t *)f_buf;
                for (int32_t k = 0; k < f_end * (int32_t)(f_ch ? f_ch : 1); k++) {
                    int16_t a = p[k] < 0 ? (int16_t)-p[k] : p[k];
                    if (a > bpk) bpk = a;
                }
            }
            fprintf(stderr, "[snk-media] mix#%u: started=%zu queued=%zu peak=%d v[%d](st=%u fmt=%u ch=%u rt=%u vol=%.2f cur=%d buf=%p %d..%d bpk=%d)\n",
                    mix_log, started, queued, peak, first_i, f_state, f_fmt, f_ch, f_rate, f_vol, f_cur, f_buf, f_start, f_end, (int)bpk);
        }
    }
    snk_audio_bridge_submit(out_pcm, 240);
    return 0;
}

/* nn::audio::PerformanceInfo is 0x28 bytes of guest memory. */
#define SNK_AUDIO_PERFORMANCE_INFO_SIZE 0x28
#define SNK_AUDIO_PERFORMANCE_MAGIC 0x46524550u

uint64_t snk_audio_performance_info_ctor(void *self) {
    if (self) memset(self, 0, SNK_AUDIO_PERFORMANCE_INFO_SIZE);
    return 0;
}

uint64_t snk_audio_performance_info_dtor(void *self) {
    (void)self;
    return 0;
}

uint64_t snk_audio_performance_info_set_buffer(void *self, const void *data,
                                                      size_t size) {
    if (!self) return 0;
    unsigned char *bytes = (unsigned char *)self;
    *(const void **)(bytes + 0x00) = data;
    *(uint64_t *)(bytes + 0x08) = (uint64_t)size;
    *(const void **)(bytes + 0x10) = data;
    if (!data) return 0;
    uint32_t magic = *(const uint32_t *)data;
    if (magic != SNK_AUDIO_PERFORMANCE_MAGIC) return 0;
    uint32_t count = *(const uint32_t *)((const unsigned char *)data + 4);
    uint32_t flag = *(const uint32_t *)((const unsigned char *)data + 8);
    const unsigned char *frames = (const unsigned char *)data + 0x30;
    *(const void **)(bytes + 0x18) = count ? (const void *)frames : NULL;
    const unsigned char *table = frames + (size_t)(int64_t)count * 0x18u;
    *(const void **)(bytes + 0x20) = flag ? (const void *)table : NULL;
    return 1;
}

uint64_t snk_audio_performance_info_next_frame(void *self) {
    if (!self) return 0;
    unsigned char *bytes = (unsigned char *)self;
    const unsigned char *frame = *(const unsigned char *const *)(bytes + 0x10);
    if (!frame) return 0;
    uint32_t size = *(const uint32_t *)(frame + 0x0c);
    if (size < 1u) return 0;
    frame += size;
    *(const unsigned char **)(bytes + 0x00) = frame;
    *(const unsigned char **)(bytes + 0x10) = frame;
    uint32_t magic = *(const uint32_t *)frame;
    if (magic != SNK_AUDIO_PERFORMANCE_MAGIC) return 0;
    uint32_t count = *(const uint32_t *)(frame + 4);
    uint32_t flag = *(const uint32_t *)(frame + 8);
    const unsigned char *frames = frame + 0x30;
    *(const void **)(bytes + 0x18) = count ? (const void *)frames : NULL;
    const unsigned char *table = frames + (size_t)(int64_t)count * 0x18u;
    *(const void **)(bytes + 0x20) = flag ? (const void *)table : NULL;
    return 1;
}

uint64_t snk_audio_performance_info_total_time(const void *self) {
    if (!self) return 0;
    const unsigned char *bytes = (const unsigned char *)self;
    const unsigned char *frame = *(const unsigned char *const *)(bytes + 0x10);
    if (!frame) return 0;
    return *(const uint32_t *)(frame + 0x10);
}

/* ====================================================================== */
/* nn::codec (Opus)                                                       */
/* ====================================================================== */

struct snk_opus_state {
    void *owner;
    int sample_rate;
    int channels;
    OpusDecoder *decoder;
};

static pthread_mutex_t s_opus_lock = PTHREAD_MUTEX_INITIALIZER;
static struct snk_opus_state s_opus_states[16];

static struct snk_opus_state *snk_opus_find(void *owner, bool create) {
    if (!owner) return NULL;
    pthread_mutex_lock(&s_opus_lock);
    struct snk_opus_state *found = NULL;
    for (size_t i = 0; i < sizeof(s_opus_states) / sizeof(s_opus_states[0]); i++) {
        if (s_opus_states[i].owner == owner) {
            found = &s_opus_states[i];
            break;
        }
    }
    if (!found && create) {
        for (size_t i = 0; i < sizeof(s_opus_states) / sizeof(s_opus_states[0]); i++) {
            if (!s_opus_states[i].owner) {
                memset(&s_opus_states[i], 0, sizeof(s_opus_states[i]));
                s_opus_states[i].owner = owner;
                found = &s_opus_states[i];
                break;
            }
        }
    }
    pthread_mutex_unlock(&s_opus_lock);
    return found;
}

uint64_t snk_opus_work_buffer_size(int channels, int sample_rate, int extra) {
    (void)channels;
    (void)sample_rate;
    (void)extra;
    return 0x10000u;
}

uint64_t snk_opus_initialize(void *owner, int sample_rate, int channels,
                                    void *work_buffer, size_t work_size, int extra) {
    (void)work_buffer;
    (void)work_size;
    (void)extra;
    struct snk_opus_state *state = snk_opus_find(owner, true);
    if (!state) return 1;
    int err = OPUS_OK;
    int sr = sample_rate > 0 ? sample_rate : 48000;
    int ch = channels > 0 ? channels : 2;
    OpusDecoder *dec = opus_decoder_create(sr, ch, &err);
    pthread_mutex_lock(&s_opus_lock);
    if (state->decoder) opus_decoder_destroy(state->decoder);
    state->decoder = (err == OPUS_OK) ? dec : NULL;
    state->sample_rate = sr;
    state->channels = ch;
    pthread_mutex_unlock(&s_opus_lock);
    if (err != OPUS_OK && dec) opus_decoder_destroy(dec);
    fprintf(stderr, "[snk-media] InitializeOpusDecoder: rate=%d channels=%d dec=%p err=%d\n",
            sr, ch, (void *)state->decoder, err);
    return (err == OPUS_OK && state->decoder) ? 0 : 1;
}

uint64_t snk_opus_finalize(void *owner) {
    pthread_mutex_lock(&s_opus_lock);
    for (size_t i = 0; i < sizeof(s_opus_states) / sizeof(s_opus_states[0]); i++) {
        if (s_opus_states[i].owner == owner) {
            if (s_opus_states[i].decoder) opus_decoder_destroy(s_opus_states[i].decoder);
            memset(&s_opus_states[i], 0, sizeof(s_opus_states[i]));
            break;
        }
    }
    pthread_mutex_unlock(&s_opus_lock);
    return 0;
}

uint64_t snk_opus_sample_rate(const void *owner) {
    struct snk_opus_state *state = snk_opus_find((void *)owner, false);
    if (!state) return 48000u;
    pthread_mutex_lock(&s_opus_lock);
    int sample_rate = state->sample_rate;
    pthread_mutex_unlock(&s_opus_lock);
    return (uint64_t)(uint32_t)sample_rate;
}

uint64_t snk_opus_channel_count(const void *owner) {
    struct snk_opus_state *state = snk_opus_find((void *)owner, false);
    if (!state) return 2u;
    pthread_mutex_lock(&s_opus_lock);
    int channels = state->channels;
    pthread_mutex_unlock(&s_opus_lock);
    return (uint64_t)(uint32_t)channels;
}

uint64_t snk_opus_reset(void *owner) {
    struct snk_opus_state *state = snk_opus_find(owner, false);
    if (state && state->decoder) {
        pthread_mutex_lock(&s_opus_lock);
        if (state->decoder) opus_decoder_ctl(state->decoder, OPUS_RESET_STATE);
        pthread_mutex_unlock(&s_opus_lock);
    }
    return 0;
}

uint64_t snk_opus_decode(void *owner, size_t *consumed, int *frames, short *output,
                                 size_t output_bytes, const void *input, size_t input_size) {
    struct snk_opus_state *state = snk_opus_find(owner, false);
    int ch = state && state->channels > 0 ? state->channels : 2;
    int max_frames = (int)(output_bytes / (sizeof(short) * (size_t)ch));
    if (max_frames <= 0) {
        if (consumed) *consumed = 0;
        if (frames) *frames = 0;
        return 1;
    }
    if (!state || !state->decoder || !input || input_size == 0 || !output) {
        if (consumed) *consumed = input_size;
        if (frames) *frames = 960;
        if (output && output_bytes > 0) memset(output, 0, output_bytes);
        return 0;
    }
    const unsigned char *p = (const unsigned char *)input;
    const unsigned char *pkt = p;
    opus_int32 pkt_len = (opus_int32)input_size;
    size_t used = input_size;
    if (input_size >= 8) {
        uint32_t be_sz = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
        if (be_sz > 0 && (size_t)be_sz + 8 <= input_size &&
            opus_packet_get_nb_frames(p + 8, (opus_int32)be_sz) > 0) {
            pkt = p + 8;
            pkt_len = (opus_int32)be_sz;
            used = (size_t)be_sz + 8;
        }
    }
    pthread_mutex_lock(&s_opus_lock);
    int decoded = state->decoder ? opus_decode(state->decoder, pkt, pkt_len, output, max_frames, 0) : -1;
    pthread_mutex_unlock(&s_opus_lock);
    {
        static unsigned dec_log = 0;
        static unsigned dec_calls = 0;
        if (dec_calls++ < 3 || (dec_calls % 100) == 0) {
            if (dec_log++ < 12) {
                int16_t pk = 0;
                if (decoded > 0) {
                    for (int i = 0; i < decoded * ch; i++) {
                        int16_t a = output[i] < 0 ? (int16_t)-output[i] : output[i];
                        if (a > pk) pk = a;
                    }
                }
                fprintf(stderr, "[snk-media] OpusDecode#%u: out=%p in=%zu used=%zu max_f=%d decoded=%d peak=%d b0..3=%02x%02x%02x%02x\n",
                        dec_calls, (void *)output, input_size, used, max_frames, decoded, (int)pk,
                        p[0], input_size > 1 ? p[1] : 0, input_size > 2 ? p[2] : 0, input_size > 3 ? p[3] : 0);
            }
        }
    }
    if (decoded < 0) {
        if (consumed) *consumed = used;
        if (frames) *frames = 960;
        memset(output, 0, (size_t)960 * (size_t)ch * sizeof(short));
        return 0;
    }
    if (consumed) *consumed = used;
    if (frames) *frames = decoded;
    return 0;
}

/* Fallback symbols for trimmed third_party/opus (encoder-only / unused SILK helpers). */
void ec_enc_icdf16(void *enc, int s, const unsigned *icdf, unsigned ftb) { (void)enc; (void)s; (void)icdf; (void)ftb; }
void ec_enc_uint(void *enc, uint32_t fl, uint32_t ft) { (void)enc; (void)fl; (void)ft; }
void ec_enc_bit_logp(void *enc, int val, unsigned logp) { (void)enc; (void)val; (void)logp; }
void ec_enc_bits(void *enc, uint32_t fl, unsigned bits) { (void)enc; (void)fl; (void)bits; }
void ec_encode_bin(void *enc, unsigned fl, unsigned fh, unsigned bits) { (void)enc; (void)fl; (void)fh; (void)bits; }
void ec_enc_icdf(void *enc, int s, const unsigned char *icdf, unsigned ftb) { (void)enc; (void)s; (void)icdf; (void)ftb; }
void ec_encode(void *enc, unsigned fl, unsigned fh, unsigned ft) { (void)enc; (void)fl; (void)fh; (void)ft; }
void silk_LPC_analysis_filter(int16_t *out, const int16_t *in, const int16_t *B, int32_t len, int32_t d, int arch) { (void)out; (void)in; (void)B; (void)len; (void)d; (void)arch; }
const int8_t silk_CB_lags_stage2[5][12] = {{0}};
const int8_t silk_CB_lags_stage2_10_ms[5][3] = {{0}};
const int8_t silk_CB_lags_stage3[5][34] = {{0}};
const int8_t silk_CB_lags_stage3_10_ms[5][12] = {{0}};
void silk_NLSF_unpack(int16_t *ec_ix, uint8_t *pred_Q8, const void *psNLSF_CB, int CB1_index) { (void)ec_ix; (void)pred_Q8; (void)psNLSF_CB; (void)CB1_index; }
void silk_NLSF_stabilize(int16_t *NLSF_Q15, const int16_t *NDeltaMin_Q15, int L) { (void)NLSF_Q15; (void)NDeltaMin_Q15; (void)L; }
void silk_gains_dequant(int32_t *gain_Q16, const int8_t *ind, int8_t *prev_ind, int conditional, int nb_subfr) { (void)gain_Q16; (void)ind; (void)prev_ind; (void)conditional; (void)nb_subfr; }
void silk_NLSF2A(int16_t *a_Q12, const int16_t *NLSF, int d, int arch) { (void)a_Q12; (void)NLSF; (void)d; (void)arch; }
void silk_stereo_MS_to_LR(void *state, int16_t *x1, int16_t *x2, const int32_t *pred_Q13, int fs_kHz, int frame_length) { (void)state; (void)x1; (void)x2; (void)pred_Q13; (void)fs_kHz; (void)frame_length; }
int32_t silk_LPC_inverse_pred_gain_c(const int16_t *A_Q12, int order) { (void)A_Q12; (void)order; return 0; }

/* ====================================================================== */
/* nn::image (PNG)                                                         */
/* ====================================================================== */

struct snk_png_state {
    void *owner;
    const void *data;
    size_t size;
    uint32_t width;
    uint32_t height;
    int analyzed;
};

static pthread_mutex_t s_png_lock = PTHREAD_MUTEX_INITIALIZER;
static struct snk_png_state s_png_states[8];

static struct snk_png_state *snk_png_find(void *owner, bool create) {
    if (!owner) return NULL;
    pthread_mutex_lock(&s_png_lock);
    struct snk_png_state *found = NULL;
    for (size_t i = 0; i < sizeof(s_png_states) / sizeof(s_png_states[0]); i++) {
        if (s_png_states[i].owner == owner) {
            found = &s_png_states[i];
            break;
        }
    }
    if (!found && create) {
        for (size_t i = 0; i < sizeof(s_png_states) / sizeof(s_png_states[0]); i++) {
            if (!s_png_states[i].owner) {
                memset(&s_png_states[i], 0, sizeof(s_png_states[i]));
                s_png_states[i].owner = owner;
                found = &s_png_states[i];
                break;
            }
        }
    }
    pthread_mutex_unlock(&s_png_lock);
    return found;
}

uint64_t snk_png_decoder_ctor(void *self) {
    snk_png_find(self, true);
    return 0;
}

uint64_t snk_png_decoder_dtor(void *self) {
    pthread_mutex_lock(&s_png_lock);
    for (size_t i = 0; i < sizeof(s_png_states) / sizeof(s_png_states[0]); i++) {
        if (s_png_states[i].owner == self) {
            memset(&s_png_states[i], 0, sizeof(s_png_states[i]));
            break;
        }
    }
    pthread_mutex_unlock(&s_png_lock);
    return 0;
}

uint64_t snk_png_decoder_initialize(void *self, void *allocator, void *allocator_context,
                                           void *deallocator, void *deallocator_context) {
    (void)allocator;
    (void)allocator_context;
    (void)deallocator;
    (void)deallocator_context;
    snk_png_find(self, true);
    return 0;
}

uint64_t snk_png_decoder_set_image_data(void *self, const void *data, size_t size) {
    struct snk_png_state *state = snk_png_find(self, true);
    if (!state) return 0;
    pthread_mutex_lock(&s_png_lock);
    state->data = data;
    state->size = size;
    state->analyzed = 0;
    state->width = 0;
    state->height = 0;
    pthread_mutex_unlock(&s_png_lock);
    return 0;
}

uint64_t snk_png_decoder_set_pixel_format(void *self, int format) {
    (void)format;
    snk_png_find(self, true);
    return 0;
}

uint64_t snk_png_decoder_analyze(void *self) {
    struct snk_png_state *state = snk_png_find(self, true);
    if (!state || !state->data || state->size < 24u) return 0;
    static const unsigned char signature[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    const unsigned char *data = (const unsigned char *)state->data;
    if (memcmp(data, signature, sizeof(signature))) return 0;
    if (memcmp(data + 12, "IHDR", 4)) return 0;
    uint32_t width = ((uint32_t)data[16] << 24) | ((uint32_t)data[17] << 16) |
                     ((uint32_t)data[18] << 8) | (uint32_t)data[19];
    uint32_t height = ((uint32_t)data[20] << 24) | ((uint32_t)data[21] << 16) |
                      ((uint32_t)data[22] << 8) | (uint32_t)data[23];
    pthread_mutex_lock(&s_png_lock);
    state->width = width;
    state->height = height;
    state->analyzed = 1;
    pthread_mutex_unlock(&s_png_lock);
    fprintf(stderr, "[snk-media] PngDecoder::Analyze: %ux%u\n", width, height);
    return 1;
}

uint64_t snk_png_decoder_decode(void *self, void *output, size_t stride, size_t size) {
    struct snk_png_state *state = snk_png_find(self, false);
    if (!state || !state->data || state->size == 0 || !output) return 2; /* nn::Result error */

    pthread_mutex_lock(&s_png_lock);
    const void *src_data = state->data;
    size_t src_size = state->size;
    uint32_t expected_w = state->width;
    uint32_t expected_h = state->height;
    pthread_mutex_unlock(&s_png_lock);

    if (src_size > INT_MAX) return 2;
    int w = 0, h = 0, channels = 0;
    unsigned char *decoded = stbi_load_from_memory((const stbi_uc *)src_data, (int)src_size,
                                                   &w, &h, &channels, 4);
    if (!decoded) {
        fprintf(stderr, "[snk-media] PngDecoder::Decode: stbi_load_from_memory failed\n");
        return 2;
    }

    if (expected_w == 0 || expected_h == 0) {
        expected_w = (uint32_t)w;
        expected_h = (uint32_t)h;
    }

    if (w <= 0 || h <= 0 || (uint32_t)w != expected_w || (uint32_t)h != expected_h ||
        (size_t)w > SIZE_MAX / 4u) {
        stbi_image_free(decoded);
        return 2;
    }
    size_t row_bytes = (size_t)w * 4u;
    size_t dst_stride = stride ? stride : row_bytes;
    if (dst_stride < row_bytes || (size_t)(h - 1) > (SIZE_MAX - row_bytes) / dst_stride ||
        size < (size_t)(h - 1) * dst_stride + row_bytes) {
        stbi_image_free(decoded);
        return 2;
    }

    unsigned char *dst = (unsigned char *)output;
    for (int y = 0; y < h; y++) {
        memcpy(dst + (size_t)y * dst_stride, decoded + (size_t)y * ((size_t)w * 4u), row_bytes);
    }

    stbi_image_free(decoded);
    fprintf(stderr, "[snk-media] PngDecoder::Decode: %dx%d decoded successfully\n", w, h);
    return 0; /* nn::ResultSuccess */
}

uint64_t snk_png_decoder_dimension(const void *self) {
    struct snk_png_state *state = snk_png_find((void *)self, false);
    if (!state) return 0;
    pthread_mutex_lock(&s_png_lock);
    uint64_t dimension = ((uint64_t)state->height << 32) | (uint64_t)state->width;
    pthread_mutex_unlock(&s_png_lock);
    return dimension;
}

uint64_t snk_png_decoder_row_stride(const void *self) {
    struct snk_png_state *state = snk_png_find((void *)self, false);
    if (!state) return 0;
    pthread_mutex_lock(&s_png_lock);
    uint64_t stride = (uint64_t)state->width * 4u;
    pthread_mutex_unlock(&s_png_lock);
    return stride;
}

uint64_t snk_png_encoder_ctor(void *self) {
    (void)self;
    return 0;
}

uint64_t snk_png_encoder_dtor(void *self) {
    (void)self;
    return 0;
}

uint64_t snk_png_encoder_initialize(void *self, void *allocator, void *allocator_context,
                                           void *deallocator, void *deallocator_context) {
    (void)self;
    (void)allocator;
    (void)allocator_context;
    (void)deallocator;
    (void)deallocator_context;
    return 0;
}

uint64_t snk_png_encoder_set_pixel_data(void *self, const void *data, size_t size,
                                                int format, uint64_t dimension, size_t stride) {
    (void)self;
    (void)data;
    (void)size;
    (void)format;
    (void)dimension;
    (void)stride;
    return 0;
}

uint64_t snk_png_encoder_encode(void *self, size_t *size_out, void *output,
                                       size_t capacity) {
    (void)self;
    (void)output;
    (void)capacity;
    if (size_out) *size_out = 0u;
    return 0;
}

uint64_t snk_png_encoder_size_max(const void *self) {
    (void)self;
    return 0x10000u;
}

/* ====================================================================== */
/* libc                                                                    */
/* ====================================================================== */

struct snk_div_result snk_libc_div(int numerator, int denominator) {
    struct snk_div_result result;
    result.quotient = numerator / denominator;
    result.remainder = numerator % denominator;
    return result;
}

float snk_libc_strtof(const char *text, char **end) {
    return strtof(text, end);
}

/* ====================================================================== */
/* The lookup                                                              */
/* ====================================================================== */

uint64_t snk_media_generic_true(void) {
    return 1u;
}

uint64_t snk_hle_media_lookup(const char *name, unsigned *gp_arguments,
                               unsigned *fp_arguments, unsigned *gp_returns,
                               unsigned *fp_returns, unsigned *stack_bytes) {
    if (!name) return 0;
    /* SNK_NATIVE_AUDIO=1: let sdk.nso's own nn::audio AudioRenderer run.  The
     * table above only has host stubs, and those stubs leave the SDK's
     * AudioRendererConfig/memory pool uninitialised, so AcquireSubMix always
     * fails.  Returning "not found" makes the import resolver use the native
     * sdk export instead. */
    static int native_audio = -1;
    if (native_audio < 0) {
        const char *value = getenv("SNK_NATIVE_AUDIO");
        native_audio = value && value[0] == '1';
        fprintf(stderr, "[snk-media] native nn::audio=%d (SNK_NATIVE_AUDIO)\n", native_audio);
    }
    if (native_audio && !strncmp(name, "_ZN2nn5audio", 12)) {
        /* sdk.nso does not export these pure helpers (its own imports need
         * them), so keep the host implementations.  Every renderer object
         * operation runs natively. */
        static const char *keep[] = {
            "_ZN2nn5audio15PerformanceInfo",
            "_ZN2nn5audio32InitializeAudioRendererParameter",
            "_ZN2nn5audio29IsValidAudioRendererParameter",
            "_ZN2nn5audio30GetAudioRendererWorkBufferSize",
            "_ZN2nn5audio36GetAudioRendererConfigWorkBufferSize",
            "_ZN2nn5audio41GetRequiredBufferSizeForPerformanceFrames",
        };
        bool keep_hle = false;
        for (size_t k = 0; k < sizeof(keep) / sizeof(keep[0]); k++)
            if (!strncmp(name, keep[k], strlen(keep[k]))) { keep_hle = true; break; }
        /* Only hand the symbol to the native image when the image really
         * exports it. ffrs_sdk_component_lookup exposes the eight DSP and
         * vibration symbols it validated, not the whole sdk.nso export table,
         * so e.g. OpenAudioRenderer would stay unresolved and the import slot
         * would keep its trap. Fall back to the host stub in that case. */
        if (!keep_hle && ffrs_sdk_component_lookup(name, NULL, NULL)) return 0;
    }
    for (size_t i = 0; i < snk_media_entry_count; i++) {
        if (strcmp(name, snk_media_entries[i].name)) continue;
        if (gp_arguments) *gp_arguments = snk_media_entries[i].gp_arguments;
        if (fp_arguments) *fp_arguments = snk_media_entries[i].fp_arguments;
        if (gp_returns) *gp_returns = snk_media_entries[i].gp_returns;
        if (fp_returns) *fp_returns = snk_media_entries[i].fp_returns;
        if (stack_bytes) *stack_bytes = snk_media_entries[i].stack_bytes;
        return snk_media_entries[i].function;
    }
    return 0;
}
