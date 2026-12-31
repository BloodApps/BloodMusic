/*
 * The PipeWire side of the plugin host: a stereo output stream whose real-time thread runs the
 * plugin, hands its output to Blood (ph_block in host.blood) and counts dropouts.
 * on_process runs in that thread, everything else on the main thread.
 */
#define _GNU_SOURCE /* SCHED_RESET_ON_FORK */
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>

#include "host.h"

/* host.blood */
extern float ph_block(const float *left, size_t left_length, const float *right, size_t right_length,
                      float *out, size_t out_length, float gain);

/* plugin_host.core.Report in core/core.blood: same fields, same order. */
struct report {
    uint32_t rate, quantum_min, quantum_max;
    int32_t sched_policy, sched_priority;
    float peak_before, peak_held, peak_released;
    uint64_t cycles, frames_held, late, gaps, graph_xruns, no_buffer, start_dropouts;
    uint64_t max_plugin_ns, total_plugin_ns, max_callback_ns;
};

static struct {
    struct pw_main_loop *loop;
    struct pw_stream *stream;
    /* set on the main thread, read on the audio thread */
    _Atomic(struct spa_io_position *) position;
    float gain;
    bool failed;

    /* from the main thread to the audio thread */
    atomic_int wanted;
    uint8_t pitch;
    float velocity;

    /* of the audio thread; the main thread reads it after the stream is gone */
    enum note_event note;
    uint64_t next_position, graph_xrun, deadline;
    struct report report;
    atomic_uint_fast64_t held;
} s;

static uint64_t now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

/* Dropouts while the stream starts are kept apart from those with a note. */
static void dropout(uint64_t *counter)
{
    if (s.note == NOTE_NONE) s.report.start_dropouts++;
    else (*counter)++;
}

static void check_clock(void)
{
    const struct spa_io_position *position = atomic_load_explicit(&s.position, memory_order_acquire);
    if (!position) return;
    const struct spa_io_clock *clock = &position->clock;
    struct report *r = &s.report;
    if (r->cycles) {
        if (clock->position != s.next_position) dropout(&r->gaps);
        if (clock->xrun != s.graph_xrun) dropout(&r->graph_xruns);
    }
    /* When the next cycle is due. Read now: a late driver moves it on. SPA_IO_CLOCK_FLAG_XRUN_RECOVER
     * is not relied on: a client stream did not see it for a callback that was late. */
    s.deadline = clock->next_nsec;
    s.next_position = clock->position + clock->duration;
    s.graph_xrun = clock->xrun;

    if (s.note == NOTE_NONE) return;
    uint32_t quantum = (uint32_t)clock->duration;
    if (!r->quantum_min || quantum < r->quantum_min) r->quantum_min = quantum;
    if (quantum > r->quantum_max) r->quantum_max = quantum;
    r->rate = clock->rate.denom;
}

static void on_process(void *data)
{
    (void)data;
    uint64_t start = now();
    struct report *r = &s.report;
    struct pw_buffer *buffer = pw_stream_dequeue_buffer(s.stream);
    if (!buffer) {
        dropout(&r->no_buffer);
        return;
    }
    struct spa_data *d = &buffer->buffer->datas[0];
    const uint32_t stride = 2 * sizeof(float);
    uint32_t frames = d->maxsize / stride;
    if (buffer->requested && buffer->requested < frames) frames = (uint32_t)buffer->requested;
    if (frames > MAX_FRAMES) frames = MAX_FRAMES;
    if (!d->data) {
        dropout(&r->no_buffer);
        pw_stream_queue_buffer(s.stream, buffer);
        return;
    }

    if (!r->cycles) {
        struct sched_param parameters = { 0 };
        sched_getparam(0, &parameters);
        r->sched_policy = sched_getscheduler(0) & ~SCHED_RESET_ON_FORK;
        r->sched_priority = parameters.sched_priority;
    }
    check_clock();

    enum note_event wanted = (enum note_event)atomic_load_explicit(&s.wanted, memory_order_acquire);
    enum note_event event = wanted == s.note ? NOTE_NONE : wanted;
    s.note = wanted;

    const float *left, *right;
    uint64_t before = now();
    plugin_process(frames, event, s.pitch, s.velocity, &left, &right);
    uint64_t plugin_time = now() - before;

    float peak = ph_block(left, frames, right, frames, d->data, (size_t)frames * 2, s.gain);
    float *kept = s.note == NOTE_NONE ? &r->peak_before : s.note == NOTE_ON ? &r->peak_held : &r->peak_released;
    if (peak > *kept) *kept = peak;

    d->chunk->offset = 0;
    d->chunk->stride = (int32_t)stride;
    d->chunk->size = frames * stride;
    pw_stream_queue_buffer(s.stream, buffer);

    r->cycles++;
    if (s.note == NOTE_ON) {
        r->frames_held += frames;
        atomic_store_explicit(&s.held, r->frames_held, memory_order_relaxed);
    }
    uint64_t end = now(), callback_time = end - start;
    r->total_plugin_ns += plugin_time;
    if (plugin_time > r->max_plugin_ns) r->max_plugin_ns = plugin_time;
    if (callback_time > r->max_callback_ns) r->max_callback_ns = callback_time;
    if (s.deadline && end > s.deadline) dropout(&r->late);
}

static void on_io(void *data, uint32_t id, void *area, uint32_t size)
{
    (void)data, (void)size;
    if (id == SPA_IO_Position) atomic_store_explicit(&s.position, area, memory_order_release);
}

static void on_state(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error)
{
    (void)data, (void)old;
    if (state != PW_STREAM_STATE_ERROR) return;
    fprintf(stderr, "stream: %s\n", error ? error : "error");
    s.failed = true;
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS, .process = on_process, .io_changed = on_io, .state_changed = on_state
};

int32_t ph_start(uint32_t rate, uint32_t frames, float gain)
{
    pw_init(NULL, NULL);
    s.gain = gain;
    s.loop = pw_main_loop_new(NULL);
    if (!s.loop) {
        fprintf(stderr, "stream: cannot create a PipeWire loop\n");
        return 1;
    }
    struct pw_properties *properties = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE, "Production",
        PW_KEY_NODE_NAME, "bloodmusic-plugin-host", NULL);
    pw_properties_setf(properties, PW_KEY_NODE_LATENCY, "%u/%u", frames, rate);
    s.stream = pw_stream_new_simple(pw_main_loop_get_loop(s.loop), "BloodMusic plugin host", properties,
                                    &stream_events, NULL);
    uint8_t pod[1024];
    struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(pod, sizeof pod);
    const struct spa_pod *format = spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat,
        &SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_F32, .rate = rate, .channels = 2,
                                 .position = { SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR }));
    if (!s.stream || pw_stream_connect(s.stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
            PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS, &format, 1) < 0) {
        fprintf(stderr, "stream: cannot connect to PipeWire\n");
        return 1;
    }
    return 0;
}

void ph_run(uint32_t milliseconds)
{
    struct pw_loop *loop = pw_main_loop_get_loop(s.loop);
    uint64_t end = now() + (uint64_t)milliseconds * 1000000u;
    pw_loop_enter(loop);
    for (uint64_t t = now(); t < end && !s.failed; t = now())
        pw_loop_iterate(loop, (int)((end - t) / 1000000u) + 1);
    pw_loop_leave(loop);
}

void ph_note_on(uint8_t pitch, float velocity)
{
    s.pitch = pitch;
    s.velocity = velocity;
    atomic_store_explicit(&s.wanted, NOTE_ON, memory_order_release);
}

void ph_note_off(void)
{
    atomic_store_explicit(&s.wanted, NOTE_OFF, memory_order_release);
}

uint64_t ph_held_frames(void)
{
    return atomic_load_explicit(&s.held, memory_order_relaxed);
}

void ph_stop(struct report *out)
{
    if (s.stream) pw_stream_destroy(s.stream);
    if (s.loop) pw_main_loop_destroy(s.loop);
    s.stream = NULL;
    s.loop = NULL;
    pw_deinit();
    *out = s.report;
}
