// The part Blood cannot do: a PipeWire stream, whose API is built from C macros and callbacks.
// It holds no exchange data and judges nothing. It passes numbers to Blood.
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include "audio_exchange.h"

#define RATE 48000
#define CHANNELS 2
#define STRIDE (CHANNELS * sizeof(float))

static uint64_t handle;

// Only the real-time thread uses these while it runs.
static struct spa_io_position *position;
static struct {
	bool open, allocated;
	uint32_t clock;
	uint64_t position;
} cycle;
static uint64_t unfilled;

static pthread_t audio_thread;
// The same thread as the kernel knows it.
static pid_t audio_tid;
static atomic_bool audio_thread_known;

// Only the thread of `loop`, or a caller that holds its lock, uses these.
static struct spa_io_position *main_position;
static struct pw_thread_loop *loop;
static struct pw_stream *stream;
static struct pw_loop *data_loop;
static struct spa_hook data_loop_hook;

static uint64_t now_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

// The driver, another process, may move the clock at any time.
static uint64_t clock_position(const struct spa_io_clock *clock)
{
	return __atomic_load_n(&clock->position, __ATOMIC_ACQUIRE);
}

static void fill_block(void)
{
	struct pw_buffer *b = pw_stream_dequeue_buffer(stream);
	if (b == NULL) {
		unfilled++;
		return;
	}
	struct spa_data *d = &b->buffer->datas[0];
	if (d->data == NULL) {
		unfilled++;
		pw_stream_queue_buffer(stream, b);
		return;
	}
	uint64_t frames = d->maxsize / STRIDE;
	if (b->requested != 0 && b->requested < frames) frames = b->requested;

	int32_t result = audio_exchange_render(handle, d->data, frames * CHANNELS);
	if (result == 1) unfilled++;
	if (result == 2) cycle.allocated = true;

	d->chunk->offset = 0;
	d->chunk->stride = STRIDE;
	d->chunk->size = (uint32_t)(frames * STRIDE);
	pw_stream_queue_buffer(stream, b);
}

static void on_process(void *data)
{
	(void)data;
	uint64_t allocations = audio_exchange_allocations();
	cycle.allocated = false;
	if (!atomic_load_explicit(&audio_thread_known, memory_order_relaxed)) {
		audio_thread = pthread_self();
		audio_tid = gettid();
		atomic_store_explicit(&audio_thread_known, true, memory_order_release);
	}
	if (position != NULL) {
		const struct spa_io_clock *clock = &position->clock;
		// Read first: a delay in this callback must not hide behind a clock that has moved on.
		cycle.position = clock_position(clock);
		cycle.clock = clock->id;
		cycle.open = true;
		audio_exchange_began(handle, clock->id, clock->rate.denom, cycle.position, clock->duration, clock->xrun, now_ns());
	}
	fill_block();
	if (audio_exchange_allocations() != allocations) cycle.allocated = true;
}

// Runs before the real-time thread waits again: only now has PipeWire handed the block on.
static void on_before_wait(void *data)
{
	(void)data;
	// A thread that waits for the real-time thread in `pw_loop_invoke` runs the hooks as well, in PipeWire 1.0.
	if (!atomic_load_explicit(&audio_thread_known, memory_order_acquire)) return;
	if (!pthread_equal(audio_thread, pthread_self())) return;
	if (!cycle.open) return;
	cycle.open = false;
	uint64_t now = cycle.position;
	// Another driver has another position, which says nothing about this cycle.
	if (position != NULL && position->clock.id == cycle.clock) now = clock_position(&position->clock);
	audio_exchange_ended(handle, now, now_ns(), cycle.allocated);
}

// PipeWire 1.0 calls both hooks without asking whether they exist.
static void on_after_wait(void *data) { (void)data; }

static const struct spa_loop_control_hooks hooks = {
	SPA_VERSION_LOOP_CONTROL_HOOKS,
	.before = on_before_wait,
	.after = on_after_wait,
};

static int do_set_position(struct spa_loop *l, bool async, uint32_t seq, const void *data, size_t size, void *user)
{
	(void)l, (void)async, (void)seq, (void)data, (void)size;
	position = user;
	return 0;
}

static int do_add_hook(struct spa_loop *l, bool async, uint32_t seq, const void *data, size_t size, void *user)
{
	(void)l, (void)async, (void)seq, (void)data, (void)size, (void)user;
	pw_loop_add_hook(data_loop, &data_loop_hook, &hooks, NULL);
	return 0;
}

static int do_remove_hook(struct spa_loop *l, bool async, uint32_t seq, const void *data, size_t size, void *user)
{
	(void)l, (void)async, (void)seq, (void)data, (void)size, (void)user;
	spa_hook_remove(&data_loop_hook);
	return 0;
}

static void on_io_changed(void *data, uint32_t id, void *area, uint32_t size)
{
	(void)data;
	if (id != SPA_IO_Position) return;
	if (size < sizeof(struct spa_io_position)) area = NULL;
	main_position = area;
	// PipeWire may unmap the old area after this returns, so wait until the real-time thread has let go of it.
	if (data_loop != NULL) pw_loop_invoke(data_loop, do_set_position, 0, NULL, 0, true, area);
}

static const struct pw_stream_events events = {
	PW_VERSION_STREAM_EVENTS,
	.process = on_process,
	.io_changed = on_io_changed,
};

static struct pw_loop *find_data_loop(void)
{
#if PW_CHECK_VERSION(1, 1, 0)
	return pw_stream_get_data_loop(stream);
#else
	return pw_data_loop_get_loop(pw_context_get_data_loop(pw_core_get_context(pw_stream_get_core(stream))));
#endif
}

int32_t audio_exchange_policy(int32_t *priority)
{
	struct sched_param param = { 0 };
	int policy;
	*priority = 0;
	if (!atomic_load_explicit(&audio_thread_known, memory_order_acquire)) return -1;
	// Asked from here, because the question enters the kernel: not for a real-time thread.
	// The kernel is asked, not pthread_getschedparam: RTKit raises the thread from outside this
	// process, and glibc would still answer with the policy it remembers.
	policy = sched_getscheduler(audio_tid);
	if (policy < 0 || sched_getparam(audio_tid, &param) != 0) return -1;
	*priority = param.sched_priority;
	return policy & ~SCHED_RESET_ON_FORK;
}

uint32_t audio_exchange_clock_name(uint8_t *name, size_t size)
{
	size_t length = 0;
	if (loop == NULL) return 0;
	pw_thread_loop_lock(loop);
	if (main_position != NULL) {
		length = strnlen(main_position->clock.name, SPA_MIN(size, sizeof(main_position->clock.name)));
		memcpy(name, main_position->clock.name, length);
	}
	pw_thread_loop_unlock(loop);
	return (uint32_t)length;
}

uint64_t audio_exchange_stop(void)
{
	if (loop != NULL) pw_thread_loop_lock(loop);
	if (data_loop != NULL) pw_loop_invoke(data_loop, do_remove_hook, 0, NULL, 0, true, NULL);
	// Destroying the stream takes it off the real-time thread and waits for a running callback.
	if (stream != NULL) pw_stream_destroy(stream);
	if (loop != NULL) {
		pw_thread_loop_unlock(loop);
		pw_thread_loop_stop(loop);
		pw_thread_loop_destroy(loop);
	}
	stream = NULL;
	loop = NULL;
	data_loop = NULL;
	pw_deinit();
	return unfilled;
}

int32_t audio_exchange_start(uint64_t audio_handle, uint32_t frames)
{
	uint8_t space[1024];
	struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(space, sizeof(space));
	const struct spa_pod *params[1];
	int result;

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
	// The thread of `loop` does not run yet, so no event has been missed.
	data_loop = find_data_loop();
	if (data_loop == NULL) return -ENODEV;
	pw_loop_invoke(data_loop, do_add_hook, 0, NULL, 0, true, NULL);
	return pw_thread_loop_start(loop);
}
