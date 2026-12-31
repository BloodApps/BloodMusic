// The part Blood cannot do: a PipeWire stream, whose API is built from C macros and callbacks.
// It holds no exchange data. It passes a number to Blood and counts how the callbacks went.
// For SCHED_RESET_ON_FORK.
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#define RATE 48000
#define CHANNELS 2
#define STRIDE (CHANNELS * sizeof(float))
// The first cycles run while the graph still changes its buffer size.
#define WARM_UP 100

// Written in Blood, see exchange.blood.
int32_t audio_exchange_render(uint64_t handle, float *out, size_t samples);

// Must match `Stats` in main.blood.
struct stats {
	uint64_t calls, xruns, skipped, late, refused, allocated, work_max_ns, work_total_ns;
	uint32_t quantum_min, quantum_max;
	int32_t policy, priority;
};

// Only the real-time thread writes `stats` while the stream runs, and `audio_exchange_stop` reads it
// after that thread has ended. So it needs no atomics.
static struct stats stats;
static uint64_t handle, cycles, last_start, last_xrun, next_position;
static uint32_t last_clock;
static _Atomic(struct spa_io_position *) position;

static struct pw_thread_loop *loop;
static struct pw_stream *stream;

static uint64_t now_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static void count_cycle(const struct spa_io_position *pos, uint64_t start, uint64_t work)
{
	const struct spa_io_clock *clock = &pos->clock;
	bool measured = cycles > WARM_UP && clock->id == last_clock;

	if (cycles == 0) {
		struct sched_param param;
		pthread_getschedparam(pthread_self(), &stats.policy, &param);
		stats.policy &= ~SCHED_RESET_ON_FORK;
		stats.priority = param.sched_priority;
	}
	if (measured) {
		uint32_t quantum = (uint32_t)clock->duration;
		if (stats.calls == 0 || quantum < stats.quantum_min) stats.quantum_min = quantum;
		if (quantum > stats.quantum_max) stats.quantum_max = quantum;
		stats.calls++;
		// The driver adds the length of every xrun it had.
		if (clock->xrun != last_xrun) stats.xruns++;
		// A gap in the position is made of cycles that went by without this program. `xrun` does not
		// count those. A jump back or by part of a cycle counts as one.
		if (clock->position != next_position) {
			uint64_t missed = clock->position > next_position ? (clock->position - next_position) / quantum : 0;
			stats.skipped += missed > 0 ? missed : 1;
		}
		if ((start - last_start) * RATE > (uint64_t)quantum * 1500000000u) stats.late++;
		if (work > stats.work_max_ns) stats.work_max_ns = work;
		stats.work_total_ns += work;
	}
	cycles++;
	last_clock = clock->id;
	last_start = start;
	last_xrun = clock->xrun;
	next_position = clock->position + clock->duration;
}

static void on_process(void *data)
{
	(void)data;
	uint64_t start = now_ns();
	struct pw_buffer *b = pw_stream_dequeue_buffer(stream);
	if (b == NULL) return;
	struct spa_data *d = &b->buffer->datas[0];
	if (d->data == NULL) {
		pw_stream_queue_buffer(stream, b);
		return;
	}
	uint64_t frames = d->maxsize / STRIDE;
	if (b->requested != 0 && b->requested < frames) frames = b->requested;

	int32_t result = audio_exchange_render(handle, d->data, frames * CHANNELS);
	if (result == 1) stats.refused++;
	if (result == 2) stats.allocated++;

	d->chunk->offset = 0;
	d->chunk->stride = STRIDE;
	d->chunk->size = (uint32_t)(frames * STRIDE);
	pw_stream_queue_buffer(stream, b);

	struct spa_io_position *pos = atomic_load(&position);
	if (pos != NULL) count_cycle(pos, start, now_ns() - start);
}

static void on_io_changed(void *data, uint32_t id, void *area, uint32_t size)
{
	(void)data;
	(void)size;
	if (id == SPA_IO_Position) atomic_store(&position, area);
}

static const struct pw_stream_events events = {
	PW_VERSION_STREAM_EVENTS,
	.process = on_process,
	.io_changed = on_io_changed,
};

void audio_exchange_stop(struct stats *out)
{
	if (loop != NULL) pw_thread_loop_lock(loop);
	// Destroying the stream takes it off the real-time thread and waits for a running callback.
	if (stream != NULL) pw_stream_destroy(stream);
	if (loop != NULL) {
		pw_thread_loop_unlock(loop);
		pw_thread_loop_stop(loop);
		pw_thread_loop_destroy(loop);
	}
	stream = NULL;
	loop = NULL;
	pw_deinit();
	*out = stats;
}

int32_t audio_exchange_start(uint64_t audio_handle, uint32_t frames)
{
	uint8_t space[1024];
	struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(space, sizeof(space));
	const struct spa_pod *params[1];
	int result;

	memset(&stats, 0, sizeof(stats));
	cycles = 0;
	atomic_store(&position, NULL);
	handle = audio_handle;

	pw_init(NULL, NULL);
	loop = pw_thread_loop_new("audio-exchange", NULL);
	if (loop == NULL) return -errno;
	struct pw_properties *props = pw_properties_new(
		PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE, "Production",
		PW_KEY_NODE_NAME, "audio-exchange",
		// Older versions, such as 1.0, only ask for a real-time thread with this configuration.
		PW_KEY_CONFIG_NAME, "client-rt.conf", NULL);
	pw_properties_setf(props, PW_KEY_NODE_LATENCY, "%u/%u", frames, RATE);
	stream = pw_stream_new_simple(pw_thread_loop_get_loop(loop), "audio-exchange", props, &events, NULL);
	if (stream == NULL) return -errno;

	params[0] = spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat,
		&SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_F32, .channels = CHANNELS, .rate = RATE));
	result = pw_stream_connect(stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
		PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS, params, 1);
	if (result < 0) return result;
	return pw_thread_loop_start(loop);
}
