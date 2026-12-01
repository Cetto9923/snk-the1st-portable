/* Android's real default output endpoint. Device names are adapter-local
 * identifiers, not claims about the physical speaker/headphone route. */
#include "audio_bridge.h"
#include "audio_transport.h"
#include "nso_host.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <stddef.h>
#include <limits.h>
#include <math.h>
#include <errno.h>
#include <ctype.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <sys/mman.h>
#if defined(__ANDROID__)
#include <aaudio/AAudio.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#endif
static pthread_mutex_t audio_lock = PTHREAD_MUTEX_INITIALIZER;
static void *device_events[8];
static int cached_channels;
/* Exact SDK SHA9dfd1cc6... AudioOutBuffer, passed as0x28bytes atVA1f1eb0.
 * SetInfo1f14e0 writes+8,+16,+24 only; AudioBufferList1f148c clears+0,+32. */
typedef struct { void *next,*data; uint64_t capacity,bytes,offset; } audio_buffer;
_Static_assert(sizeof(audio_buffer)==40&&offsetof(audio_buffer,data)==8&&
    offsetof(audio_buffer,capacity)==16&&offsetof(audio_buffer,bytes)==24&&
    offsetof(audio_buffer,offset)==32,"verified retail AudioOutBuffer ABI");
static char diagnostic_directory[PATH_MAX];
static char platform_directory[PATH_MAX];
static unsigned diagnostic_serial;
/* Opt-in wall-time evidence: PCM alone does not show gaps between writes.
 * Shared mapped records survive force-stop without per-record stdio or a
 * change to the stream's buffering, timeout, or completion behavior. */
typedef struct {
    uint64_t begin_ns,end_ns,written_frames,submitted_frames;
    int32_t event,result;
    uint32_t ask,pending,released,busy,state,tid;
} audio_timing_row;
typedef struct {
    char magic[8];
    uint32_t row_bytes,max_rows,written,dropped;
    uint64_t start_ns,reserved[4];
    audio_timing_row rows[65536];
} audio_timing;
_Static_assert(sizeof(audio_timing_row)==64 && offsetof(audio_timing,rows)==64,
               "audio timing file layout");
typedef struct {
    void *key, *event;
    int channels, rate;
    float volume;
    _Atomic int state;
    _Atomic int device_changed;
    pthread_mutex_t mutex;
    pthread_mutex_t stream_mutex;
    pthread_cond_t condition;
    pthread_t worker;
    pthread_t endpoint_worker;
    int closing, busy;
    int paced,transport_busy,backend_started;
    uint32_t warmup_frames;
    uint64_t warmup_deadline_ns;
    uint64_t endpoint_frames;
    uint64_t endpoint_start_ns,arrival_ns[64];
    ffrs_audio_fifo fifo;
    ffrs_audio_sample_clock sample_clock;
    audio_buffer *pending[64], *released[64], *active;
    unsigned ph, pt, rh, rt;
    uint64_t frames_written;
    struct ffrs_audio_stats stats;
    uint64_t last_log_frames,capture_frames;
    /* Level window: 100 ms of stream time. Records how much of the guest's own
     * PCM was silent and the longest silent run inside the window, which is
     * what a listener hears as a stutter. */
    uint64_t level_window_frames,level_window_nonzero,level_window_max_zero_run,level_zero_run,level_window_peak;
    FILE *capture;
    _Atomic(audio_timing *) timing;
    int idle_silent;
    uint64_t consecutive_silent_frames;
#if defined(__ANDROID__)
    AAudioStream *stream;
#endif
} audio_output;
static uint64_t audio_now_ns(void) {
    struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);
    return (uint64_t)ts.tv_sec*1000000000ull+(uint64_t)ts.tv_nsec;
}
static uint64_t audio_timing_begin(audio_output *out) {
    return atomic_load_explicit(&out->timing,memory_order_acquire)?audio_now_ns():0;
}
/* Called under out->mutex; event1 append,2 take,3 write,4 empty/state wait,5 release. */
static void audio_timing_record(audio_output *out,int event,uint64_t begin,uint64_t end,int result,uint32_t ask) {
    audio_timing *t=atomic_load_explicit(&out->timing,memory_order_acquire);
    if(!t)return;
    uint32_t row=__atomic_load_n(&t->written,__ATOMIC_RELAXED);
    if(row>=t->max_rows){t->dropped++;return;}
    uint32_t tid=0;
#if defined(__ANDROID__)
    tid=(uint32_t)syscall(SYS_gettid);
#endif
    t->rows[row]=(audio_timing_row){begin,end?end:audio_now_ns(),out->stats.frames_written,
        out->stats.submitted_frames,event,result,ask,out->pt-out->ph,out->rt-out->rh,
        (uint32_t)out->busy,(uint32_t)atomic_load(&out->state),tid};
    __atomic_store_n(&t->written,row+1,__ATOMIC_RELEASE);
}
#if defined(__ANDROID__)
static void audio_timing_open(audio_output *out,unsigned serial) {
    char path[PATH_MAX];
    int n=snprintf(path,sizeof path,"%s/audio-timing-%u.bin",diagnostic_directory,serial);
    if(n<0 || (size_t)n>=sizeof path)return;
    int fd=open(path,O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC,0600);if(fd<0)return;
    if(ftruncate(fd,sizeof(audio_timing))){close(fd);return;}
    audio_timing *t=mmap(NULL,sizeof(*t),PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);close(fd);
    if(t==MAP_FAILED)return;
    memcpy(t->magic,"FFAU001",8);t->row_bytes=sizeof(audio_timing_row);
    t->max_rows=65536;t->start_ns=audio_now_ns();
    atomic_store_explicit(&out->timing,t,memory_order_release);
    fprintf(stderr,"[audio] wall timing path=%s rows=%u row_bytes=%u\n",path,t->max_rows,t->row_bytes);
}
#endif
static audio_output *outputs[8];
static audio_output *find_output(const void *key) {
    pthread_mutex_lock(&audio_lock);
    audio_output *found = NULL;
    for (int i = 0; i < 8; i++) if (outputs[i] && outputs[i]->key == key) { found=outputs[i];break; }
    pthread_mutex_unlock(&audio_lock);return found;
}
static void mirror_output(audio_output *out) {
    uint32_t *words=out->key;
    words[0]=out->rate;words[1]=out->channels;words[2]=2;
    /* Horizon AudioOutState: Started=0, Stopped=1. Internal state is a bool. */
    __atomic_store_n(words+3,atomic_load(&out->state)?0u:1u,__ATOMIC_RELEASE);
}
static void release_buffer(audio_output *out,audio_buffer *buffer) {
    if (out->rt-out->rh>=64) {fputs("[audio] released queue overflow\n",stderr);abort();}
    out->released[out->rt++%64]=buffer;
    out->stats.released_buffers++;
}
static void apply_volume(int16_t *pcm,size_t samples,float volume) {
    if(volume==1.0f)return;
    for(size_t i=0;i<samples;++i) {
        double sample=(double)pcm[i]*volume;
        if(sample>INT16_MAX)sample=INT16_MAX;
        if(sample<INT16_MIN)sample=INT16_MIN;
        pcm[i]=(int16_t)sample;
    }
}
static void scan_written(audio_output *out,const int16_t *pcm,uint64_t frames) {
    uint64_t samples=frames*(unsigned)out->channels;
    out->stats.frames_written+=frames;out->stats.samples_written+=samples;
    /* A frame is silent when every channel of it is zero. Counting frames
     * instead of samples keeps the silent-run length a real time gap: with six
     * channels one quiet channel would otherwise look like silence. */
    uint64_t audible=0,max_run=out->level_window_max_zero_run,silent_run=out->level_zero_run,window_peak=out->level_window_peak;
    const uint64_t channels=out->channels;
    for(uint64_t f=0;f<frames;f++){
        uint32_t frame_peak=0;int frame_audible=0;
        for(uint64_t c=0;c<channels;c++){
            int32_t value=pcm[f*channels+c];uint32_t peak=(uint32_t)(value<0?-value:value);
            if(value){out->stats.nonzero_samples++;frame_audible=1;}
            if(peak>frame_peak)frame_peak=peak;
        }
        if(frame_audible){audible++;silent_run=0;}
        else{silent_run++;if(silent_run>max_run)max_run=silent_run;}
        if(frame_peak>out->stats.peak)out->stats.peak=frame_peak;
        if(frame_peak>window_peak)window_peak=frame_peak;
    }
    out->level_zero_run=silent_run;out->level_window_max_zero_run=max_run;out->level_window_peak=window_peak;
    out->level_window_frames+=frames;out->level_window_nonzero+=audible;
    if(out->level_window_frames>=(uint64_t)out->rate/10u){
        fprintf(stderr,"[audio] level key=%p window_ms=%llu audible_frames=%llu frames=%llu max_silent_run_ms=%llu peak=%u\n",
            out->key,(unsigned long long)(out->level_window_frames*1000ull/(uint64_t)out->rate),
            (unsigned long long)out->level_window_nonzero,(unsigned long long)out->level_window_frames,
            (unsigned long long)(out->level_window_max_zero_run*1000ull/(uint64_t)out->rate),(unsigned)out->level_window_peak);
        out->level_window_frames=0;out->level_window_nonzero=0;out->level_window_max_zero_run=0;out->level_window_peak=0;
    }
    /* Three seconds only covered the silent start-up phase, where the title
     * music has not started yet. Capture the first three minutes so the whole
     * audible window can be analysed offline. */
    if(out->capture&&out->capture_frames<180u*(uint64_t)out->rate){
        uint64_t count=180u*(uint64_t)out->rate-out->capture_frames;if(count>frames)count=frames;
        size_t expected=(size_t)(count*out->channels),wrote=fwrite(pcm,sizeof(int16_t),expected,out->capture);
        out->capture_frames+=wrote/(unsigned)out->channels;
        if(wrote!=expected||out->capture_frames==180u*(uint64_t)out->rate){fclose(out->capture);out->capture=NULL;}
    }
}
static void log_stats(audio_output *out,const char *reason) {
#if defined(__ANDROID__)
    pthread_mutex_lock(&out->stream_mutex);
    AAudioStream *stream=out->stream;
    if(!stream){
        pthread_mutex_unlock(&out->stream_mutex);
        fprintf(stderr,"[audio] %s stream unavailable; worker retains queued PCM\n",reason);
        return;
    }
    fprintf(stderr,"[audio] PCM %s key=%p buffers=%llu released=%llu rejected=%llu submitted_frames=%llu written_frames=%llu nonzero=%llu samples=%llu peak=%u AAudio_state=%d device=%d xruns=%d stream_written=%lld played=%lld\n",
        reason,out->key,(unsigned long long)out->stats.appended_buffers,(unsigned long long)out->stats.released_buffers,
        (unsigned long long)out->stats.rejected_buffers,(unsigned long long)out->stats.submitted_frames,
        (unsigned long long)out->stats.frames_written,(unsigned long long)out->stats.nonzero_samples,
        (unsigned long long)out->stats.samples_written,out->stats.peak,AAudioStream_getState(stream),
        AAudioStream_getDeviceId(stream),AAudioStream_getXRunCount(stream),
        (long long)AAudioStream_getFramesWritten(stream),(long long)AAudioStream_getFramesRead(stream));
    int64_t position=0,presentation_ns=0;
    aaudio_result_t timestamp_result=AAudioStream_getTimestamp(stream,CLOCK_MONOTONIC,&position,&presentation_ns);
    uint64_t observed_ns=audio_now_ns();
    fprintf(stderr,"[audio] presentation key=%p result=%d position_frames=%lld timestamp_ns=%lld observed_ns=%llu written_frames=%lld rate=%d fifo_frames=%u\n",
        out->key,timestamp_result,(long long)position,(long long)presentation_ns,
        (unsigned long long)observed_ns,(long long)AAudioStream_getFramesWritten(stream),
        AAudioStream_getSampleRate(stream),out->paced?ffrs_audio_fifo_size(&out->fifo):0);
    pthread_mutex_unlock(&out->stream_mutex);
#else
    (void)out;(void)reason;
#endif
}
#if defined(__ANDROID__)
static aaudio_result_t open_aaudio_stream_locked(audio_output *out) {
    if (out->stream) {
        AAudioStream_close(out->stream);
        out->stream = NULL;
    }
    AAudioStreamBuilder *builder = NULL;
    aaudio_result_t status = AAudio_createStreamBuilder(&builder);
    if (status != AAUDIO_OK) return status;

    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSampleRate(builder, out->rate);
    AAudioStreamBuilder_setChannelCount(builder, out->channels);
    AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setContentType(builder, AAUDIO_CONTENT_TYPE_MUSIC);
    /* Honor ROD2-W69's low-latency MMAP stream kept underrunning while
     * accepting PCM. The default path restored audible output on this device. */
    char model[PROP_VALUE_MAX]={0};
    __system_property_get("ro.product.model",model);
    aaudio_performance_mode_t performance=strcmp(model,"ROD2-W69")
        ?AAUDIO_PERFORMANCE_MODE_LOW_LATENCY:AAUDIO_PERFORMANCE_MODE_NONE;
    AAudioStreamBuilder_setPerformanceMode(builder,performance);
    char mode_path[PATH_MAX];
    int mode_length=snprintf(mode_path,sizeof(mode_path),"%s/audio-performance-mode",platform_directory);
    FILE *mode_file=mode_length>0 && (size_t)mode_length<sizeof(mode_path)?fopen(mode_path,"rb"):NULL;
    if(mode_file){
        int value=fgetc(mode_file);
        if(value=='0' || value=='1')AAudioStreamBuilder_setPerformanceMode(builder,
            value=='0'?AAUDIO_PERFORMANCE_MODE_NONE:AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
        fclose(mode_file);
    }

    status = AAudioStreamBuilder_openStream(builder, &out->stream);
    if(status!=AAUDIO_OK){
        if(out->stream){AAudioStream_close(out->stream);out->stream=NULL;}
        fprintf(stderr,"[audio] low latency open failed=%d; retrying default performance mode\n",status);
        AAudioStreamBuilder_setPerformanceMode(builder,AAUDIO_PERFORMANCE_MODE_NONE);
        status=AAudioStreamBuilder_openStream(builder,&out->stream);
    }
    AAudioStreamBuilder_delete(builder);

    if (status == AAUDIO_OK && out->stream) {
        int32_t burst = AAudioStream_getFramesPerBurst(out->stream);
        int32_t cap = AAudioStream_getBufferCapacityInFrames(out->stream);
        int32_t desired = burst > 0 ? burst * 2 : 1920;
        if (desired < 1920) desired = 1920;
        if (burst > 1024) {
            /* Bluetooth A2DP (burst ~3354 / 70ms): use 2x burst to absorb wireless transmission jitter */
            desired = burst * 2;
        } else {
            /* Speaker / wired headset: cap at 3840 frames (~80ms) for low latency */
            if (desired > 3840) desired = 3840;
        }
        if (cap > 0 && desired > cap) desired = cap;
        if (desired > 0) {
            AAudioStream_setBufferSizeInFrames(out->stream, desired);
        }
        fprintf(stderr, "[audio] real AudioOut stream ready: key=%p rate=%d channels=%u device=%d burst=%d capacity=%d buf=%d performance=%d\n",
                out->key, out->rate, out->channels,
                AAudioStream_getDeviceId(out->stream), burst, cap,
                AAudioStream_getBufferSizeInFrames(out->stream),AAudioStream_getPerformanceMode(out->stream));
    }
    return status;
}
static aaudio_result_t open_aaudio_stream(audio_output *out) {
    pthread_mutex_lock(&out->stream_mutex);
    aaudio_result_t status=open_aaudio_stream_locked(out);
    pthread_mutex_unlock(&out->stream_mutex);
    return status;
}
static aaudio_result_t open_aaudio_stream_and_start(audio_output *out) {
    pthread_mutex_lock(&out->stream_mutex);
    aaudio_result_t status=open_aaudio_stream_locked(out);
    if(status==AAUDIO_OK && out->stream)
        status=AAudioStream_requestStart(out->stream);
    pthread_mutex_unlock(&out->stream_mutex);
    return status;
}
/* requestStart/requestPause return before the stream has moved. Wait outside
 * the output mutex: a device-change callback only needs that lock to wake us. */
static int aaudio_wait_until_started_locked(AAudioStream *stream, const _Atomic int *running) {
    if(!stream || (running && !atomic_load(running))) return 0;
    aaudio_stream_state_t state = AAudioStream_getState(stream);
    if(state == AAUDIO_STREAM_STATE_DISCONNECTED || state == AAUDIO_STREAM_STATE_CLOSED ||
       state == AAUDIO_STREAM_STATE_CLOSING) return -1;
    if(state == AAUDIO_STREAM_STATE_STARTED) return 1;
    if(state == AAUDIO_STREAM_STATE_PAUSING || state == AAUDIO_STREAM_STATE_STOPPING ||
       state == AAUDIO_STREAM_STATE_FLUSHING) {
        uint64_t settle_deadline = audio_now_ns() + 100000000ull;
        while(audio_now_ns() < settle_deadline) {
            if(running && !atomic_load(running)) return 0;
            aaudio_stream_state_t next = AAUDIO_STREAM_STATE_UNINITIALIZED;
            AAudioStream_waitForStateChange(stream, state, &next, 20000000ll);
            if(running && !atomic_load(running)) return 0;
            state = AAudioStream_getState(stream);
            if(state != AAUDIO_STREAM_STATE_PAUSING && state != AAUDIO_STREAM_STATE_STOPPING &&
               state != AAUDIO_STREAM_STATE_FLUSHING) break;
        }
        if(state == AAUDIO_STREAM_STATE_DISCONNECTED || state == AAUDIO_STREAM_STATE_CLOSED ||
           state == AAUDIO_STREAM_STATE_CLOSING) return -1;
    }
    if(state != AAUDIO_STREAM_STATE_STARTED &&
       state != AAUDIO_STREAM_STATE_STARTING) {
        if(running && !atomic_load(running)) return 0;
        aaudio_result_t res = AAudioStream_requestStart(stream);
        if(res != AAUDIO_OK) {
            state = AAudioStream_getState(stream);
            if(res == AAUDIO_ERROR_DISCONNECTED || state == AAUDIO_STREAM_STATE_DISCONNECTED ||
               state == AAUDIO_STREAM_STATE_CLOSED || state == AAUDIO_STREAM_STATE_CLOSING) return -1;
            return 0;
        }
        state = AAudioStream_getState(stream);
    }
    if(state == AAUDIO_STREAM_STATE_STARTING) {
        aaudio_stream_state_t next = AAUDIO_STREAM_STATE_UNINITIALIZED;
        AAudioStream_waitForStateChange(stream, state, &next, 10000000ll);
        if(running && !atomic_load(running)) return 0;
        state = AAudioStream_getState(stream);
    }
    if(state == AAUDIO_STREAM_STATE_DISCONNECTED || state == AAUDIO_STREAM_STATE_CLOSED ||
       state == AAUDIO_STREAM_STATE_CLOSING) return -1;
    return (state == AAUDIO_STREAM_STATE_STARTED || state == AAUDIO_STREAM_STATE_STARTING) ? 1 : 0;
}
static int aaudio_wait_until_started(audio_output *out, const _Atomic int *running) {
    pthread_mutex_lock(&out->stream_mutex);
    int result=aaudio_wait_until_started_locked(out->stream,running);
    pthread_mutex_unlock(&out->stream_mutex);
    return result;
}
static int aaudio_pause_outside_locked(AAudioStream *stream) {
    if(!stream) return 0;
    aaudio_stream_state_t state = AAudioStream_getState(stream);
    if(state == AAUDIO_STREAM_STATE_PAUSED || state == AAUDIO_STREAM_STATE_PAUSING) return 1;
    if(AAudioStream_requestPause(stream) != AAUDIO_OK) return 0;
    aaudio_stream_state_t cur = AAudioStream_getState(stream);
    if(cur != AAUDIO_STREAM_STATE_PAUSED) {
        aaudio_stream_state_t next = AAUDIO_STREAM_STATE_UNINITIALIZED;
        AAudioStream_waitForStateChange(stream, cur, &next, 100000000ll);
        cur = AAudioStream_getState(stream);
    }
    return cur == AAUDIO_STREAM_STATE_PAUSED || cur == AAUDIO_STREAM_STATE_PAUSING;
}
static int aaudio_pause_outside(audio_output *out) {
    pthread_mutex_lock(&out->stream_mutex);
    int result=aaudio_pause_outside_locked(out->stream);
    pthread_mutex_unlock(&out->stream_mutex);
    return result;
}
static void aaudio_stop_if_current(audio_output *out,AAudioStream *expected) {
    pthread_mutex_lock(&out->stream_mutex);
    if(out->stream==expected)AAudioStream_requestStop(expected);
    pthread_mutex_unlock(&out->stream_mutex);
}
static void audio_worker_identity(audio_output *out, const char *name) {
    int name_result = pthread_setname_np(pthread_self(), name);
    errno = 0;
    int inherited_nice = getpriority(PRIO_PROCESS, 0);
    int nice_error = errno;
    fprintf(stderr, "[audio] worker name=%s key=%p rate=%d channels=%d tid=%ld inherited_nice=%d nice_errno=%d setname_result=%d\n",
            name, out->key, out->rate, out->channels, (long)syscall(SYS_gettid),
            inherited_nice, nice_error, name_result);
}
static int audio_source_read_nice(const char *marker, int *requested) {
    if (!marker[0]) return ENOENT;
    int fd = open(marker, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return errno;
    struct stat info;
    int error = 0;
    if (fstat(fd, &info)) error = errno;
    else if (!S_ISREG(info.st_mode)) error = EINVAL;
    char text[64];
    ssize_t bytes = 0;
    if (!error) {
        bytes = read(fd, text, sizeof text - 1);
        if (bytes < 0) error = errno;
        else if (!bytes || bytes == sizeof text - 1 || memchr(text, 0, (size_t)bytes)) error = EINVAL;
    }
    close(fd);
    if (error) return error;
    text[bytes] = 0;
    errno = 0;
    char *end;
    long value = strtol(text, &end, 10);
    if (end == text || errno || value < -20 || value > 19) return EINVAL;
    while (*end && isspace((unsigned char)*end)) end++;
    if (*end) return EINVAL;
    *requested = (int)value;
    return 0;
}
static void audio_source_set_nice(audio_output *out, int requested, int marker_error, int live_marker) {
    errno = 0;
    int result = setpriority(PRIO_PROCESS, 0, requested);
    int set_error = result < 0 ? errno : 0;
    errno = 0;
    int actual = getpriority(PRIO_PROCESS, 0);
    int get_error = errno;
    fprintf(stderr, "[audio] source scheduling key=%p tid=%ld requested_nice=%d actual_nice=%d result=%d errno=%d get_errno=%d marker_errno=%d live_marker=%d\n",
            out->key, (long)syscall(SYS_gettid), requested, actual, result,
            set_error, get_error, marker_error, live_marker);
}
/* The endpoint owns a real sample-rate clock; Android transport notification
 * batching must not pull an entire burst out of the guest in a few microseconds.
 * PCM is transferred verbatim to owned storage after each sampling interval.
 * The physical endpoint adds transport latency; these completions are not
 * assertions that the DAC has already played the samples. */
static void *audio_endpoint_worker(void *argument) {
    audio_output *out=argument;
    audio_worker_identity(out, "ffrs-audio-src");
    char nice_marker[PATH_MAX] = {0};
    pthread_mutex_lock(&audio_lock);
    if (platform_directory[0]) {
        int length = snprintf(nice_marker, sizeof nice_marker, "%s/gfx-audio-worker-nice", platform_directory);
        if (length < 0 || (size_t)length >= sizeof nice_marker) nice_marker[0] = 0;
    }
    pthread_mutex_unlock(&audio_lock);
    int requested_nice = -16;
    int marker_error = audio_source_read_nice(nice_marker, &requested_nice);
    int live_marker = marker_error != ENOENT;
    audio_source_set_nice(out, requested_nice, marker_error, live_marker);
    uint64_t next_nice_check = audio_now_ns() + 1000000000ull;
    pthread_mutex_lock(&out->mutex);
    while(!out->closing){
        while(!out->closing && (!atomic_load(&out->state) || out->ph==out->pt)){
            pthread_cond_wait(&out->condition,&out->mutex);
        }
        if(out->closing)break;
        uint64_t available=out->arrival_ns[out->ph%64];
        if(available<out->endpoint_start_ns)available=out->endpoint_start_ns;
        audio_buffer *buffer=out->pending[out->ph++%64];
        out->active=buffer;out->busy=1;
        uint64_t position=0,frames=buffer->bytes/(2u*out->channels);
        audio_timing_record(out,2,audio_timing_begin(out),0,0,0);
        while(position<frames && atomic_load(&out->state) && !out->closing){
            uint32_t quantum=(uint32_t)out->rate/200u;
            uint32_t chunk=frames-position>quantum?quantum:(uint32_t)(frames-position);
            while(ffrs_audio_fifo_space(&out->fifo)<chunk &&
                    atomic_load(&out->state) && !out->closing){
                pthread_cond_wait(&out->condition,&out->mutex);
            }
            if(!atomic_load(&out->state) || out->closing)break;
            uint64_t begin=audio_now_ns();
            uint64_t deadline=ffrs_audio_clock_reserve(&out->sample_clock,position?0:available,chunk,(uint32_t)out->rate);
            struct timespec when={(time_t)(deadline/1000000000ull),(long)(deadline%1000000000ull)};
            while(atomic_load(&out->state) && !out->closing && audio_now_ns()<deadline)
                pthread_cond_timedwait(&out->condition,&out->mutex,&when);
            if(!atomic_load(&out->state) || out->closing)break;
            if(!ffrs_audio_fifo_push(&out->fifo,(const int16_t*)buffer->data+position*out->channels,chunk))abort();
            position+=chunk;out->endpoint_frames+=chunk;
            audio_timing_record(out,6,begin,0,(int)chunk,chunk);
            pthread_cond_broadcast(&out->condition);
        }
        out->active=NULL;out->busy=0;
        release_buffer(out,buffer);
        audio_timing_record(out,position==frames?5:8,audio_timing_begin(out),0,0,0);
        pthread_cond_broadcast(&out->condition);
        void *event=out->event;
        pthread_mutex_unlock(&out->mutex);
        if(event)nso_host_os_signal_system_event(event);
        if (live_marker && audio_now_ns() >= next_nice_check) {
            marker_error = audio_source_read_nice(nice_marker, &requested_nice);
            audio_source_set_nice(out, requested_nice, marker_error, live_marker);
            next_nice_check = audio_now_ns() + 1000000000ull;
        }
        pthread_mutex_lock(&out->mutex);
    }
    pthread_mutex_unlock(&out->mutex);return NULL;
}
static void *audio_transport_worker(void *argument) {
    audio_output *out=argument;int16_t scratch[1024*8];
    unsigned invalid_writes=0;
    audio_worker_identity(out, "ffrs-audio-out");
    pthread_mutex_lock(&out->mutex);
    while(!out->closing){
        pthread_mutex_lock(&out->stream_mutex);
        AAudioStream *current_stream=out->stream;
        pthread_mutex_unlock(&out->stream_mutex);
        while(!out->closing){
            uint32_t have=ffrs_audio_fifo_size(&out->fifo);
            if(!atomic_load(&out->device_changed) && (!atomic_load(&out->state) || !have)){
                if(!out->backend_started)out->warmup_deadline_ns=0;
                invalid_writes=0;
                pthread_cond_wait(&out->condition,&out->mutex);continue;
            }
            if(!atomic_load(&out->device_changed) && !out->backend_started && have<out->warmup_frames){
                uint64_t now=audio_now_ns();
                if(!out->warmup_deadline_ns)
                    out->warmup_deadline_ns=now+(uint64_t)out->warmup_frames*1000000000ull/(uint32_t)out->rate;
                if(now<out->warmup_deadline_ns){
                    struct timespec when={(time_t)(out->warmup_deadline_ns/1000000000ull),(long)(out->warmup_deadline_ns%1000000000ull)};
                    pthread_cond_timedwait(&out->condition,&out->mutex,&when);continue;
                }
            }
            break;
        }
        if(out->closing)break;
        if(atomic_exchange(&out->device_changed,0) || !current_stream){
            out->backend_started=0;out->idle_silent=0;out->consecutive_silent_frames=0;invalid_writes=0;
            pthread_mutex_unlock(&out->mutex);
            open_aaudio_stream(out);
            pthread_mutex_lock(&out->mutex);
            if(out->closing)break;
            if(!atomic_load(&out->state))continue;
            pthread_mutex_lock(&out->stream_mutex);
            current_stream=out->stream;
            pthread_mutex_unlock(&out->stream_mutex);
        }
        if(current_stream && !out->backend_started){
            pthread_mutex_lock(&out->stream_mutex);
            AAudioStream *starting=out->stream;
            pthread_mutex_unlock(&out->stream_mutex);
            pthread_mutex_unlock(&out->mutex);
            int started=aaudio_wait_until_started(out,&out->state);
            pthread_mutex_lock(&out->mutex);
            if(out->closing)break;
            if(!atomic_load(&out->state)){
                out->backend_started=0;out->idle_silent=0;out->consecutive_silent_frames=0;invalid_writes=0;
                aaudio_stop_if_current(out,starting);
                continue;
            }
            pthread_mutex_lock(&out->stream_mutex);
            int stream_is_starting=out->stream==starting;
            pthread_mutex_unlock(&out->stream_mutex);
            if(stream_is_starting && started<0){
                out->backend_started=0;out->idle_silent=0;out->consecutive_silent_frames=0;invalid_writes=0;
                atomic_store(&out->device_changed,1);
                continue;
            }
            if(stream_is_starting && started>0)out->backend_started=1;
        }
        if(!current_stream || !out->backend_started){
            uint64_t wake=audio_now_ns()+10000000ull;
            struct timespec when={(time_t)(wake/1000000000ull),(long)(wake%1000000000ull)};
            pthread_cond_timedwait(&out->condition,&out->mutex,&when);continue;
        }
        uint32_t ask=ffrs_audio_fifo_peek(&out->fifo,scratch,1024);
        if(!ask)continue;
        int chunk_silent=1;
        uint64_t total_samples=(uint64_t)ask*(uint64_t)out->channels;
        for(uint64_t i=0;i<total_samples;++i){
            if(scratch[i]!=0){chunk_silent=0;break;}
        }
        if(chunk_silent)out->consecutive_silent_frames+=ask;
        else out->consecutive_silent_frames=0;
        int enter_idle=chunk_silent && (out->consecutive_silent_frames>=(uint64_t)out->rate*3u/2u ||
                            (out->stats.nonzero_samples==0 && out->consecutive_silent_frames>=(uint64_t)out->rate));
        int leave_idle=!chunk_silent && out->idle_silent;
        if(enter_idle && !out->idle_silent){
            pthread_mutex_lock(&out->stream_mutex);
            AAudioStream *pausing=out->stream;
            pthread_mutex_unlock(&out->stream_mutex);
            pthread_mutex_unlock(&out->mutex);
            int paused=aaudio_pause_outside(out);
            pthread_mutex_lock(&out->mutex);
            if(out->closing)break;
            if(!atomic_load(&out->state) || atomic_load(&out->device_changed)){
                if(!atomic_load(&out->state)){out->backend_started=0;out->idle_silent=0;out->consecutive_silent_frames=0;invalid_writes=0;}
                continue;
            }
            pthread_mutex_lock(&out->stream_mutex);
            int stream_is_pausing=out->stream==pausing;
            pthread_mutex_unlock(&out->stream_mutex);
            if(stream_is_pausing && paused){
                out->idle_silent=1;invalid_writes=0;
                fprintf(stderr,"[audio] paced key=%p ch=%d entered idle silent mode (consecutive_silent=%llu); stream paused\n",
                        out->key,out->channels,(unsigned long long)out->consecutive_silent_frames);
            }
        }else if(leave_idle){
            pthread_mutex_lock(&out->stream_mutex);
            AAudioStream *resuming=out->stream;
            pthread_mutex_unlock(&out->stream_mutex);
            pthread_mutex_unlock(&out->mutex);
            int started=aaudio_wait_until_started(out,&out->state);
            pthread_mutex_lock(&out->mutex);
            if(out->closing)break;
            if(!atomic_load(&out->state) || atomic_load(&out->device_changed)){
                if(!atomic_load(&out->state)){
                    out->backend_started=0;out->idle_silent=0;out->consecutive_silent_frames=0;invalid_writes=0;
                    aaudio_stop_if_current(out,resuming);
                }
                continue;
            }
            pthread_mutex_lock(&out->stream_mutex);
            int stream_is_resuming=out->stream==resuming;
            pthread_mutex_unlock(&out->stream_mutex);
            if(stream_is_resuming && started<0){
                out->idle_silent=0;out->backend_started=0;out->consecutive_silent_frames=0;invalid_writes=0;
                atomic_store(&out->device_changed,1);
                fprintf(stderr,"[audio] paced key=%p ch=%d stream disconnected on resume; reopening\n",
                        out->key,out->channels);
                continue;
            }
            if(stream_is_resuming){
                out->idle_silent=0;invalid_writes=0;
                out->backend_started=started>0?1:0;
                fprintf(stderr,"[audio] paced key=%p ch=%d audible sample detected; resumed from idle silent started=%d\n",
                        out->key,out->channels,started);
            }
        }
        if(out->idle_silent && chunk_silent){
            if(ffrs_audio_fifo_size(&out->fifo)<ask)continue;
            if(!ffrs_audio_fifo_consume(&out->fifo,ask))abort();
            scan_written(out,scratch,ask);out->frames_written+=ask;
            if(!out->last_log_frames || out->stats.frames_written-out->last_log_frames>=(uint64_t)out->rate){
                log_stats(out,"paced silent");out->last_log_frames=out->stats.frames_written;
            }
            pthread_cond_broadcast(&out->condition);
            uint64_t sleep_ns=(uint64_t)ask*1000000000ull/(uint32_t)out->rate;
            pthread_mutex_unlock(&out->mutex);
            struct timespec ts={(time_t)(sleep_ns/1000000000ull),(long)(sleep_ns%1000000000ull)};
            nanosleep(&ts,NULL);
            pthread_mutex_lock(&out->mutex);
            continue;
        }
        if(!current_stream || !out->backend_started){
            uint64_t wake=audio_now_ns()+2000000ull;
            struct timespec when={(time_t)(wake/1000000000ull),(long)(wake%1000000000ull)};
            pthread_cond_timedwait(&out->condition,&out->mutex,&when);continue;
        }
        if(ffrs_audio_fifo_size(&out->fifo)<ask)continue;
        const char *silent=getenv("SNK_SILENT_OUTPUT");
        apply_volume(scratch,(size_t)ask*out->channels,
            silent && silent[0]=='1' ? 0.0f : out->volume);
        out->transport_busy=1;uint64_t begin=audio_timing_begin(out);
        pthread_mutex_unlock(&out->mutex);
        pthread_mutex_lock(&out->stream_mutex);
        AAudioStream *writing=out->stream;
        aaudio_result_t wrote=writing
            ? AAudioStream_write(writing,scratch,(int32_t)ask,100000000ll)
            : AAUDIO_ERROR_INVALID_STATE;
        aaudio_stream_state_t post_state = wrote == AAUDIO_ERROR_INVALID_STATE
            ? (writing ? AAudioStream_getState(writing) : AAUDIO_STREAM_STATE_UNINITIALIZED)
            : AAUDIO_STREAM_STATE_UNINITIALIZED;
        pthread_mutex_unlock(&out->stream_mutex);
        uint64_t end=begin?audio_now_ns():0;
        pthread_mutex_lock(&out->mutex);
        out->transport_busy=0;out->stats.write_calls++;
        audio_timing_record(out,3,begin,end,wrote,ask);
        if(wrote>0){
            invalid_writes=0;
            if((uint32_t)wrote>ask || !ffrs_audio_fifo_consume(&out->fifo,(uint32_t)wrote))abort();
            scan_written(out,scratch,(uint32_t)wrote);out->frames_written+=(uint32_t)wrote;
            if(!out->last_log_frames || out->stats.frames_written-out->last_log_frames>=(uint64_t)out->rate){
                log_stats(out,"paced progress");out->last_log_frames=out->stats.frames_written;
            }
        }else if(wrote==0 || wrote==AAUDIO_ERROR_TIMEOUT ||
                 (wrote==AAUDIO_ERROR_INVALID_STATE && post_state==AAUDIO_STREAM_STATE_STARTING && invalid_writes<25)){
            out->stats.zero_writes++;
            if(wrote==AAUDIO_ERROR_INVALID_STATE){
                invalid_writes++;
                if(invalid_writes==1){
                    fprintf(stderr,"[audio] paced write deferred while stream is STARTING key=%p\n", out->key);
                }
            }
        }else if(atomic_load(&out->state)){
            invalid_writes=0;
            out->stats.errors++;
            fprintf(stderr,"[audio] paced write error=%d state=%d; retaining FIFO and reopening\n",(int)wrote,(int)post_state);
            out->backend_started=0;out->idle_silent=0;out->consecutive_silent_frames=0;
            atomic_store(&out->device_changed,1);
        }
        pthread_cond_broadcast(&out->condition);
        if(wrote<=0 && atomic_load(&out->state)){
            uint64_t wake=audio_now_ns()+2000000ull;
            struct timespec when={(time_t)(wake/1000000000ull),(long)(wake%1000000000ull)};
            pthread_cond_timedwait(&out->condition,&out->mutex,&when);
        }
    }
    pthread_mutex_unlock(&out->mutex);return NULL;
}
#endif
static void *audio_worker(void *argument) {
    audio_output *out=argument;
#if defined(__ANDROID__)
    if(out->paced)return audio_transport_worker(argument);
#endif
    pthread_mutex_lock(&out->mutex);
    while(!out->closing) {
        while(!out->closing && (!atomic_load(&out->state) || out->ph==out->pt)) {
            uint64_t begin=audio_timing_begin(out);
            pthread_cond_wait(&out->condition,&out->mutex);
            audio_timing_record(out,4,begin,0,0,0);
        }
        if(out->closing)break;
        audio_buffer *buffer=out->pending[out->ph++%64];out->active=buffer;out->busy=1;
        audio_timing_record(out,2,audio_timing_begin(out),0,0,0);
        pthread_mutex_unlock(&out->mutex);
        uint64_t position=0;
#if defined(__ANDROID__)
        uint64_t frames=buffer->bytes/(2u*out->channels);
        int16_t scratch[1024*8];

        pthread_mutex_lock(&out->stream_mutex);
        int have_stream=out->stream!=NULL;
        pthread_mutex_unlock(&out->stream_mutex);
        if (atomic_exchange(&out->device_changed, 0) || !have_stream) {
            if (atomic_load(&out->state)) open_aaudio_stream_and_start(out);
        }

        while(position<frames && atomic_load(&out->state)) {
            pthread_mutex_lock(&out->stream_mutex);
            have_stream=out->stream!=NULL;
            pthread_mutex_unlock(&out->stream_mutex);
            if (!have_stream) {
                if (atomic_load(&out->state)) open_aaudio_stream_and_start(out);
            }
            pthread_mutex_lock(&out->stream_mutex);
            have_stream=out->stream!=NULL;
            pthread_mutex_unlock(&out->stream_mutex);
            if (!have_stream) {
                uint64_t rem = frames - position;
                struct timespec ts;
                ts.tv_sec = (time_t)(rem / (uint64_t)out->rate);
                ts.tv_nsec = (long)((rem % (uint64_t)out->rate) * 1000000000ull / (uint64_t)out->rate);
                nanosleep(&ts, NULL);
                position = frames;
                break;
            }

            int32_t ask=(int32_t)(frames-position>1024?1024:frames-position);
            const int16_t *pcm=(const int16_t*)buffer->data+position*out->channels;
            pthread_mutex_lock(&out->mutex);
            const char *silent=getenv("SNK_SILENT_OUTPUT");
            float volume=silent && silent[0]=='1' ? 0.0f : out->volume;
            pthread_mutex_unlock(&out->mutex);
            if(volume!=1.0f) {
                memcpy(scratch,pcm,(size_t)ask*out->channels*sizeof(*pcm));
                apply_volume(scratch,(size_t)ask*out->channels,volume);
                pcm=scratch;
            }
            int64_t timeout_ns = 100000000ll; /* 100ms: generous for Bluetooth A2DP packet scheduling */

            uint64_t write_begin=audio_timing_begin(out);
            pthread_mutex_lock(&out->stream_mutex);
            AAudioStream *writing=out->stream;
            aaudio_result_t wrote=writing
                ? AAudioStream_write(writing,pcm,ask,timeout_ns)
                : AAUDIO_ERROR_INVALID_STATE;
            pthread_mutex_unlock(&out->stream_mutex);
            uint64_t write_end=write_begin?audio_now_ns():0;
            pthread_mutex_lock(&out->mutex);out->stats.write_calls++;
            audio_timing_record(out,3,write_begin,write_end,wrote,(uint32_t)ask);
            if(wrote == AAUDIO_ERROR_TIMEOUT) {
                out->stats.zero_writes++;
                pthread_mutex_unlock(&out->mutex);
                usleep(2000);
                continue;
            } else if(wrote < 0) {
                fprintf(stderr,"[audio] real AAudio write failed %d; device=%d\n", (int)wrote,
                        writing ? AAudioStream_getDeviceId(writing) : -1);
                out->stats.errors++;
                pthread_mutex_unlock(&out->mutex);

                if (wrote == AAUDIO_ERROR_DISCONNECTED || atomic_exchange(&out->device_changed, 0)) {
                    if (open_aaudio_stream_and_start(out) == AAUDIO_OK &&
                        atomic_load(&out->state)) {
                        continue;
                    }
                }
                uint64_t rem = frames - position;
                struct timespec ts;
                ts.tv_sec = (time_t)(rem / (uint64_t)out->rate);
                ts.tv_nsec = (long)((rem % (uint64_t)out->rate) * 1000000000ull / (uint64_t)out->rate);
                nanosleep(&ts, NULL);
                position = frames;
                break;
            }
            if(wrote==0) {
                out->stats.zero_writes++;
                pthread_mutex_unlock(&out->mutex);
                usleep(1000);
            } else {
                scan_written(out,pcm,(uint32_t)wrote);
                if(wrote>0&&(!out->last_log_frames||out->stats.frames_written-out->last_log_frames>=(uint64_t)out->rate)){
                    log_stats(out,"progress");out->last_log_frames=out->stats.frames_written;
                }
                pthread_mutex_unlock(&out->mutex);
                position+=(uint32_t)wrote;
            }
        }
#endif
        pthread_mutex_lock(&out->mutex);
        out->frames_written+=position;out->active=NULL;out->busy=0;
        release_buffer(out,buffer);
        audio_timing_record(out,5,audio_timing_begin(out),0,0,0);
        pthread_cond_broadcast(&out->condition);
        void *event=out->event;
        pthread_mutex_unlock(&out->mutex);
        if(event)nso_host_os_signal_system_event(event);
        pthread_mutex_lock(&out->mutex);
    }
    pthread_mutex_unlock(&out->mutex);return NULL;
}
static void initialize_parameter(void *parameter) {if(parameter){uint64_t defaults=UINT64_C(0xcafe000000000000);memcpy(parameter,&defaults,8);}}
static uint32_t open_output_event(void *key,void *event,const void *parameter) {
#if defined(__ANDROID__)
    if(!key || !parameter || find_output(key))return 0x2a2;
    int32_t rate;uint16_t channels;
    memcpy(&rate,parameter,4);memcpy(&channels,(const char*)parameter+4,2);
    if(!rate)rate=48000;if(!channels)channels=2;
    if(rate<8000 || rate>192000 || channels>8)return 0x2a2;
    audio_output *out=calloc(1,sizeof(*out));if(!out)return 0x2a2;
    pthread_mutex_init(&out->mutex,NULL);
    pthread_mutex_init(&out->stream_mutex,NULL);
    atomic_init(&out->timing,NULL);
    out->key=key;out->event=event;out->rate=rate;out->channels=channels;out->volume=1.0f;
    pthread_mutex_lock(&audio_lock);
    if(platform_directory[0]){
        char marker[PATH_MAX];int n=snprintf(marker,sizeof marker,"%s/gfx-audio-paced-transport",platform_directory);
        FILE *f=n>0 && (size_t)n<sizeof marker?fopen(marker,"rb"):NULL;
        out->paced=f && fgetc(f)=='1';if(f)fclose(f);
    }
    pthread_mutex_unlock(&audio_lock);
    aaudio_result_t status=open_aaudio_stream(out);
    if(status!=AAUDIO_OK || !out->stream) {
        fprintf(stderr,"[audio] AudioOut refused: rate=%d channels=%u AAudio=%d\n",rate,channels,status);
        pthread_mutex_lock(&out->stream_mutex);
        if(out->stream)AAudioStream_close(out->stream);
        pthread_mutex_unlock(&out->stream_mutex);
        pthread_mutex_destroy(&out->stream_mutex);
        pthread_mutex_destroy(&out->mutex);
        free(out);
        return 0x2a2;
    }
    pthread_condattr_t attr;pthread_condattr_init(&attr);
    int condition_error=out->paced?pthread_condattr_setclock(&attr,CLOCK_MONOTONIC):0;
    if(!condition_error)condition_error=pthread_cond_init(&out->condition,&attr);
    pthread_condattr_destroy(&attr);
    if(condition_error){
        pthread_mutex_lock(&out->stream_mutex);
        if(out->stream)AAudioStream_close(out->stream);
        out->stream=NULL;
        pthread_mutex_unlock(&out->stream_mutex);
        pthread_mutex_destroy(&out->stream_mutex);
        pthread_mutex_destroy(&out->mutex);
        free(out);
        return 0x2a2;
    }
    if(out->paced){
        int32_t size=AAudioStream_getBufferSizeInFrames(out->stream);
        uint64_t capacity=(uint64_t)(size>0?size:1920)*4u;
        if(capacity<(uint32_t)rate/2u)capacity=(uint32_t)rate/2u;
        if(capacity>(uint32_t)rate*2u){
            pthread_cond_destroy(&out->condition);
            pthread_mutex_lock(&out->stream_mutex);
            if(out->stream)AAudioStream_close(out->stream);
            out->stream=NULL;
            pthread_mutex_unlock(&out->stream_mutex);
            pthread_mutex_destroy(&out->stream_mutex);
            pthread_mutex_destroy(&out->mutex);
            free(out);
            return 0x2a2;
        }
        out->fifo=(ffrs_audio_fifo){.capacity=(uint32_t)capacity,.channels=(uint32_t)channels};
        out->fifo.pcm=calloc((size_t)capacity*channels,sizeof(int16_t));
        if(!out->fifo.pcm){
            pthread_cond_destroy(&out->condition);
            pthread_mutex_lock(&out->stream_mutex);
            if(out->stream)AAudioStream_close(out->stream);
            out->stream=NULL;
            pthread_mutex_unlock(&out->stream_mutex);
            pthread_mutex_destroy(&out->stream_mutex);
            pthread_mutex_destroy(&out->mutex);
            free(out);
            return 0x2a2;
        }
        int32_t burst=AAudioStream_getFramesPerBurst(out->stream);
        out->warmup_frames=(uint32_t)(burst>0?burst:rate/100);
        if(out->warmup_frames>out->fifo.capacity)out->warmup_frames=out->fifo.capacity;
        fprintf(stderr,"[audio] paced transport enabled fifo_frames=%u warmup_frames=%u rate=%d; physical latency pending validation\n",out->fifo.capacity,out->warmup_frames,rate);
    }
    pthread_mutex_lock(&audio_lock);int slot=-1;
    for(int i=0;i<8;i++)if(!outputs[i]){slot=i;break;}
    if(slot>=0)outputs[slot]=out;
    pthread_mutex_unlock(&audio_lock);
    int worker_started=0,thread_error=slot<0;
    if(!thread_error){thread_error=pthread_create(&out->worker,NULL,audio_worker,out);worker_started=!thread_error;}
    if(!thread_error && out->paced)thread_error=pthread_create(&out->endpoint_worker,NULL,audio_endpoint_worker,out);
    if(thread_error) {
        if(worker_started){pthread_mutex_lock(&out->mutex);out->closing=1;pthread_cond_broadcast(&out->condition);pthread_mutex_unlock(&out->mutex);pthread_join(out->worker,NULL);}
        pthread_mutex_lock(&audio_lock);if(slot>=0)outputs[slot]=NULL;pthread_mutex_unlock(&audio_lock);
        pthread_mutex_lock(&out->stream_mutex);
        if(out->stream)AAudioStream_close(out->stream);
        out->stream=NULL;
        pthread_mutex_unlock(&out->stream_mutex);
        pthread_cond_destroy(&out->condition);
        pthread_mutex_destroy(&out->stream_mutex);
        pthread_mutex_destroy(&out->mutex);
        free(out->fifo.pcm);
        free(out);
        return 0x2a2;
    }
    if(event)nso_host_os_bind_system_event(event);
    strcpy((char*)key+16,"AAudioDefaultOutput");
    pthread_mutex_lock(&audio_lock);
    if(diagnostic_directory[0]){
        char path[PATH_MAX];int n=snprintf(path,sizeof(path),"%s/audio-%u-%dHz-%dch-s16le.pcm",diagnostic_directory,++diagnostic_serial,rate,channels);
        if(n>0&&(size_t)n<sizeof(path)){int fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);if(fd>=0){out->capture=fdopen(fd,"wb");if(!out->capture)close(fd);}}
        audio_timing_open(out,diagnostic_serial);
    }
    pthread_mutex_unlock(&audio_lock);
    mirror_output(out);
    fprintf(stderr,"[audio] real AudioOut opened key=%p rate=%d channels=%u device=%d frames_per_burst=%d performance=%d capacity_frames=%d usage=%d\n",
            key,rate,channels,AAudioStream_getDeviceId(out->stream),AAudioStream_getFramesPerBurst(out->stream),
            AAudioStream_getPerformanceMode(out->stream),AAudioStream_getBufferCapacityInFrames(out->stream),AAudioStream_getUsage(out->stream));
    return 0;
#else
    (void)key;(void)event;(void)parameter;return 0x2a2;
#endif
}
static uint32_t open_output(void *key,const void *parameter) {return open_output_event(key,NULL,parameter);}
static uint32_t start_output(void *key) {
    audio_output *out=find_output(key);if(!out)return 0x2a2;
    if(out->paced){
        pthread_mutex_lock(&out->mutex);
        if(!atomic_load(&out->state)){
            out->endpoint_start_ns=audio_now_ns();out->sample_clock=(ffrs_audio_sample_clock){0};
        }
        atomic_store(&out->state,1);mirror_output(out);log_stats(out,"start");
        pthread_cond_broadcast(&out->condition);pthread_mutex_unlock(&out->mutex);
        return 0;
    }
#if defined(__ANDROID__)
    pthread_mutex_lock(&out->stream_mutex);
    aaudio_result_t start_status = out->stream
            ? AAudioStream_requestStart(out->stream) : AAUDIO_ERROR_INVALID_STATE;
    pthread_mutex_unlock(&out->stream_mutex);
    if(start_status!=AAUDIO_OK)return 0x2a2;
#endif
    atomic_store(&out->state,1);mirror_output(out);
    pthread_mutex_lock(&out->mutex);log_stats(out,"start");pthread_cond_broadcast(&out->condition);pthread_mutex_unlock(&out->mutex);return 0;
}
static void stop_output(void *key) {
    audio_output *out=find_output(key);if(!out)return;
    atomic_store(&out->state,0);
    if(out->paced){
        pthread_mutex_lock(&out->mutex);pthread_cond_broadcast(&out->condition);
        pthread_mutex_unlock(&out->mutex);
#if defined(__ANDROID__)
        pthread_mutex_lock(&out->stream_mutex);
        AAudioStream *stopping = out->stream;
        if(stopping)AAudioStream_requestStop(stopping);
        pthread_mutex_unlock(&out->stream_mutex);
#endif
        pthread_mutex_lock(&out->mutex);
        while(out->busy || out->transport_busy)pthread_cond_wait(&out->condition,&out->mutex);
        out->fifo.read=out->fifo.write=0;out->sample_clock=(ffrs_audio_sample_clock){0};out->backend_started=0;out->warmup_deadline_ns=0;
        out->idle_silent=0;out->consecutive_silent_frames=0;
        int returned=0;while(out->ph!=out->pt){release_buffer(out,out->pending[out->ph++%64]);returned=1;}
        pthread_mutex_unlock(&out->mutex);mirror_output(out);
        if(returned&&out->event)nso_host_os_signal_system_event(out->event);
        return;
    }
#if defined(__ANDROID__)
    pthread_mutex_lock(&out->stream_mutex);
    AAudioStream *stopping = out->stream;
    if(stopping)AAudioStream_requestStop(stopping);
    pthread_mutex_unlock(&out->stream_mutex);
#endif
    pthread_mutex_lock(&out->mutex);
    while(out->busy)pthread_cond_wait(&out->condition,&out->mutex);
    out->idle_silent=0;out->consecutive_silent_frames=0;
    int returned=0;while(out->ph!=out->pt){release_buffer(out,out->pending[out->ph++%64]);returned=1;}
    pthread_mutex_unlock(&out->mutex);mirror_output(out);if(returned&&out->event)nso_host_os_signal_system_event(out->event);
}
static void close_output(void *key) {
    audio_output *out=find_output(key);if(!out)return;stop_output(key);
    pthread_mutex_lock(&out->mutex);out->closing=1;pthread_cond_broadcast(&out->condition);pthread_mutex_unlock(&out->mutex);
    pthread_join(out->worker,NULL);
    if(out->paced)pthread_join(out->endpoint_worker,NULL);
    log_stats(out,"close");if(out->capture){fclose(out->capture);out->capture=NULL;}
    {audio_timing *t=atomic_exchange(&out->timing,NULL);if(t)munmap(t,sizeof(*t));}
#if defined(__ANDROID__)
    pthread_mutex_lock(&out->stream_mutex);
    if(out->stream)AAudioStream_close(out->stream);
    out->stream=NULL;
    pthread_mutex_unlock(&out->stream_mutex);
#endif
    fprintf(stderr,"[audio] AudioOut closed key=%p real_frames_written=%llu\n",key,(unsigned long long)out->frames_written);
    pthread_mutex_lock(&audio_lock);for(int i=0;i<8;i++)if(outputs[i]==out)outputs[i]=NULL;pthread_mutex_unlock(&audio_lock);
    pthread_cond_destroy(&out->condition);pthread_mutex_destroy(&out->stream_mutex);pthread_mutex_destroy(&out->mutex);free(out->fifo.pcm);free(out);
}
static int get_rate(const void *key) {audio_output *out=find_output(key);return out?out->rate:0;}
static int get_channels(const void *key) {audio_output *out=find_output(key);return out?out->channels:0;}
static int get_format(const void *key) {return find_output(key)?2:0;}
static int get_state(const void *key) {audio_output *out=find_output(key);return out?(atomic_load(&out->state)?0:1):1;}
static unsigned get_buffer_count(const void *key) {
    audio_output *out=find_output(key);
    if(!out)return 0;
    pthread_mutex_lock(&out->mutex);
    unsigned count=out->pt-out->ph+(unsigned)out->busy;
    pthread_mutex_unlock(&out->mutex);
    return count;
}
int ffrs_audio_set_output_volume(const void *key,float volume) {
    audio_output *out=find_output(key);
    if(!out || !isfinite(volume) || volume<0.0f)return -1;
    pthread_mutex_lock(&out->mutex);
    out->volume=volume;
    pthread_mutex_unlock(&out->mutex);
    return 0;
}
static const char *get_name(const void *key) {return find_output(key)?(const char*)key+16:"";}
static void buffer_info(audio_buffer *b,void *data,uint64_t cap,uint64_t bytes) {if(b){b->data=data;b->capacity=cap;b->bytes=bytes;}}
static void *buffer_data(const audio_buffer *b) {return b?b->data:NULL;}
static uint64_t buffer_size(const audio_buffer *b) {return b?b->bytes:0;}
static uint64_t buffer_capacity(const audio_buffer *b) {return b?b->capacity:0;}
static int append_buffer(void *key,audio_buffer *buffer) {
    audio_output *out=find_output(key);
    if(!out)return 0;
    uint64_t append_begin=audio_timing_begin(out);
    pthread_mutex_lock(&out->mutex);
    int ok=buffer&&buffer->data&&buffer->bytes&&buffer->bytes<=buffer->capacity&&
        buffer->bytes%(2u*out->channels)==0&&!out->closing&&
        out->pt-out->ph+out->rt-out->rh+out->busy<64&&out->active!=buffer;
    for(unsigned i=out->ph;ok && i!=out->pt;i++)if(out->pending[i%64]==buffer)ok=0;
    for(unsigned i=out->rh;ok && i!=out->rt;i++)if(out->released[i%64]==buffer)ok=0;
    if(ok){
        buffer->next=NULL;buffer->offset=0; // original AudioBufferList::push_back
        out->stats.appended_buffers++;out->stats.submitted_frames+=buffer->bytes/(2u*out->channels);
        if(out->paced)out->arrival_ns[out->pt%64]=atomic_load(&out->state)?audio_now_ns():0;
        out->pending[out->pt++%64]=buffer;pthread_cond_broadcast(&out->condition);
    }else{
        out->stats.rejected_buffers++;
        if(out->stats.rejected_buffers<=8)fprintf(stderr,"[audio] append rejected key=%p buffer=%p data=%p capacity=%llu bytes=%llu pending=%u released=%u active=%u\n",key,(void*)buffer,buffer?buffer->data:NULL,
            (unsigned long long)(buffer?buffer->capacity:0),(unsigned long long)(buffer?buffer->bytes:0),out->pt-out->ph,out->rt-out->rh,out->busy);
    }
    audio_timing_record(out,1,append_begin,0,ok,0);
    pthread_mutex_unlock(&out->mutex);return ok;
}
static audio_buffer *released_buffer(void *key) {
    audio_output *out=find_output(key);if(!out)return NULL;
    pthread_mutex_lock(&out->mutex);
    audio_buffer *buffer=out->rh!=out->rt?out->released[out->rh++%64]:NULL;
    pthread_mutex_unlock(&out->mutex);return buffer;
}
int ffrs_audio_get_stats(const void *key,struct ffrs_audio_stats *stats,size_t bytes) {
    if(!stats||bytes!=sizeof(*stats))return -1;audio_output *out=find_output(key);if(!out)return -1;
    pthread_mutex_lock(&out->mutex);
    *stats=out->stats;stats->sample_rate=out->rate;stats->channels=out->channels;stats->running=atomic_load(&out->state);
    pthread_mutex_unlock(&out->mutex);
#if defined(__ANDROID__)
    pthread_mutex_lock(&out->stream_mutex);
    if(out->stream) {
        stats->aaudio_state=AAudioStream_getState(out->stream);
        stats->device_id=AAudioStream_getDeviceId(out->stream);
        stats->xruns=AAudioStream_getXRunCount(out->stream);
    }
    pthread_mutex_unlock(&out->stream_mutex);
#endif
    return 0;
}
int ffrs_audio_set_diagnostics(const char *directory) {
    struct stat st;if(directory&&(directory[0]!='/'||strlen(directory)>=sizeof(diagnostic_directory)||stat(directory,&st)||!S_ISDIR(st.st_mode)))return -1;
    pthread_mutex_lock(&audio_lock);if(directory)strcpy(diagnostic_directory,directory);else diagnostic_directory[0]=0;pthread_mutex_unlock(&audio_lock);return 0;
}
int ffrs_audio_set_platform_directory(const char *directory) {
    struct stat st;
    if(!directory || directory[0]!='/' || strlen(directory)>=sizeof platform_directory ||
       stat(directory,&st) || !S_ISDIR(st.st_mode))return -1;
    pthread_mutex_lock(&audio_lock);strcpy(platform_directory,directory);pthread_mutex_unlock(&audio_lock);return 0;
}
/* The directory the host set above, so other HLE modules can look for their own
 * opt-in markers in the same place instead of hardcoding a package path. */
const char *ffrs_audio_platform_directory(void) {return platform_directory[0]?platform_directory:NULL;}
static int output_channels(void) {
    pthread_mutex_lock(&audio_lock);
#if defined(__ANDROID__)
    if (!cached_channels) {
        AAudioStreamBuilder *builder = NULL; AAudioStream *stream = NULL;
        aaudio_result_t result = AAudio_createStreamBuilder(&builder);
        if (result == AAUDIO_OK) {
            AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
            AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
            AAudioStreamBuilder_setChannelCount(builder, 2);
            result = AAudioStreamBuilder_openStream(builder, &stream);
            if (result == AAUDIO_OK) {
                cached_channels = AAudioStream_getChannelCount(stream);
                fprintf(stderr,"[audio] AAudio default endpoint opened: channels=%d rate=%d device=%d (not playing)\n",
                        cached_channels, AAudioStream_getSampleRate(stream), AAudioStream_getDeviceId(stream));
                AAudioStream_close(stream);
            }
            AAudioStreamBuilder_delete(builder);
        }
        if (result != AAUDIO_OK) fprintf(stderr,"[audio] default output unavailable: %d\n", result);
    }
#endif
    int value = cached_channels;
    pthread_mutex_unlock(&audio_lock); return value;
}
static void device_name(char *out) {
    if (!out) return;
    memset(out, 0, 256);
    if (output_channels()) strcpy(out, "AAudioDefaultOutput");
}
static void acquire_device_event(void *event) {
    nso_host_os_bind_system_event(event);
    pthread_mutex_lock(&audio_lock);
    for (int i = 0; i < 8; i++) {
        if (device_events[i] == event) break;
        if (!device_events[i]) { device_events[i] = event; break; }
    }
    pthread_mutex_unlock(&audio_lock);
}
void ffrs_audio_devices_changed(void) {
    pthread_mutex_lock(&audio_lock);
    cached_channels = 0;
    for (int i = 0; i < 8; i++) {
        if (outputs[i]) {
            atomic_store(&outputs[i]->device_changed, 1);
            pthread_mutex_lock(&outputs[i]->mutex);
            pthread_cond_broadcast(&outputs[i]->condition);
            pthread_mutex_unlock(&outputs[i]->mutex);
        }
        if (device_events[i]) nso_host_os_signal_system_event(device_events[i]);
    }
    pthread_mutex_unlock(&audio_lock);
}
/* Retail SDK 0023a1b0: GetSampleByteSize +0x21f740, 40 bytes;
 * table +0x943988 gives signed8/16/24/32/float32 sizes 1,2,3,4,4.
 * Invalid enum follows the SDK abort path, never guesses a successful size. */
static uint64_t sample_byte_size(int format) {
    static const uint64_t bytes[]={1,2,3,4,4};
    if(format<1 || format>5){fprintf(stderr,"[audio] invalid SampleFormat %d\n",format);abort();}
    return bytes[format-1];
}
uint64_t ffrs_audio_lookup(const char *name, unsigned *arguments, unsigned *returns) {
    uint64_t function = 0; unsigned args = 0, rets = 0;
    if (!name) return 0;
    if (!strcmp(name,"_ZN2nn5audio24GetActiveAudioDeviceNameEPNS0_15AudioDeviceNameE")) { function=(uintptr_t)device_name;args=1; }
    else if (!strcmp(name,"_ZN2nn5audio41GetActiveAudioDeviceChannelCountForOutputEv")) { function=(uintptr_t)output_channels;rets=1; }
    else if (!strcmp(name,"_ZN2nn5audio39AcquireAudioDeviceNotificationForOutputEPNS_2os11SystemEventE")) { function=(uintptr_t)acquire_device_event;args=1; }
#define A(n,f,a,r) else if(!strcmp(name,n)){function=(uintptr_t)f;args=a;rets=r;}
    A("_ZN2nn5audio17GetSampleByteSizeENS0_12SampleFormatE",sample_byte_size,1,1)
    A("_ZN2nn5audio27InitializeAudioOutParameterEPNS0_17AudioOutParameterE",initialize_parameter,1,0)
    A("_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutERKNS0_17AudioOutParameterE",open_output,2,1)
    A("_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutEPNS_2os11SystemEventERKNS0_17AudioOutParameterE",open_output_event,3,1)
    A("_ZN2nn5audio13CloseAudioOutEPNS0_8AudioOutE",close_output,1,0)
    A("_ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE",start_output,1,1)
    A("_ZN2nn5audio12StopAudioOutEPNS0_8AudioOutE",stop_output,1,0)
    A("_ZN2nn5audio21GetAudioOutSampleRateEPKNS0_8AudioOutE",get_rate,1,1)
    A("_ZN2nn5audio23GetAudioOutChannelCountEPKNS0_8AudioOutE",get_channels,1,1)
    A("_ZN2nn5audio23GetAudioOutSampleFormatEPKNS0_8AudioOutE",get_format,1,1)
    A("_ZN2nn5audio16GetAudioOutStateEPKNS0_8AudioOutE",get_state,1,1)
    A("_ZN2nn5audio22GetAudioOutBufferCountEPKNS0_8AudioOutE",get_buffer_count,1,1)
    A("_ZN2nn5audio15GetAudioOutNameEPKNS0_8AudioOutE",get_name,1,1)
    A("_ZN2nn5audio21SetAudioOutBufferInfoEPNS0_14AudioOutBufferEPvmm",buffer_info,4,0)
    A("_ZN2nn5audio28GetAudioOutBufferDataPointerEPKNS0_14AudioOutBufferE",buffer_data,1,1)
    A("_ZN2nn5audio25GetAudioOutBufferDataSizeEPKNS0_14AudioOutBufferE",buffer_size,1,1)
    A("_ZN2nn5audio27GetAudioOutBufferBufferSizeEPKNS0_14AudioOutBufferE",buffer_capacity,1,1)
    A("_ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE",append_buffer,2,1)
    A("_ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE",released_buffer,1,1)
#undef A
    if (function) { if (arguments) *arguments=args; if (returns) *returns=rets; }
    return function;
}
