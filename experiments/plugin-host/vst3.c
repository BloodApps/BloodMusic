/*
 * The VST3 side of the plugin host: one module, one instrument, on Linux.
 * Everything runs on the main thread, except plugin_process.
 */
#include <dlfcn.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vst3_c_api.h>

#include "host.h"

#define MAX_BUSES 16
#define MAX_CHANNELS 64

#define FAIL(...) do { fprintf(stderr, "plugin: " __VA_ARGS__); fputc('\n', stderr); return 1; } while (0)

/* ---- what the plugin can call ------------------------------------------------------------- */

/* The host objects live as long as the program, so they do not count references. */
static Steinberg_uint32 keep(void *self) { (void)self; return 1; }

static Steinberg_tresult query(void *self, const Steinberg_TUID own, const Steinberg_TUID wanted, void **obj)
{
    if (memcmp(wanted, own, sizeof(Steinberg_TUID)) && memcmp(wanted, Steinberg_FUnknown_iid, sizeof(Steinberg_TUID))) {
        *obj = NULL;
        return Steinberg_kNoInterface;
    }
    *obj = self;
    return Steinberg_kResultOk;
}

#define QUERY(name, iid) \
    static Steinberg_tresult name(void *self, const Steinberg_TUID wanted, void **obj) { return query(self, iid, wanted, obj); }

QUERY(application_query, Steinberg_Vst_IHostApplication_iid)
QUERY(handler_query, Steinberg_Vst_IComponentHandler_iid)
QUERY(events_query, Steinberg_Vst_IEventList_iid)
QUERY(changes_query, Steinberg_Vst_IParameterChanges_iid)
QUERY(stream_query, Steinberg_IBStream_iid)

static Steinberg_tresult application_name(void *self, Steinberg_Vst_String128 name)
{
    const char *text = "BloodMusic plugin host";
    size_t i = 0;
    (void)self;
    for (; text[i]; i++) name[i] = (Steinberg_Vst_TChar)text[i];
    name[i] = 0;
    return Steinberg_kResultOk;
}

/* No IMessage objects: a plugin whose two halves talk through the host would need them. */
static Steinberg_tresult application_create(void *self, Steinberg_TUID cid, Steinberg_TUID iid, void **obj)
{
    (void)self, (void)cid, (void)iid;
    *obj = NULL;
    return Steinberg_kNotImplemented;
}

static Steinberg_Vst_IHostApplicationVtbl application_vtbl = {
    application_query, keep, keep, application_name, application_create
};
static Steinberg_Vst_IHostApplication application = { &application_vtbl };

/* The plugin may call these from any thread. */
static atomic_int restart_flags;

static Steinberg_tresult handler_edit(void *self, Steinberg_Vst_ParamID id) { (void)self, (void)id; return Steinberg_kResultOk; }
static Steinberg_tresult handler_perform(void *self, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue value)
{
    (void)self, (void)id, (void)value;
    return Steinberg_kResultOk;
}
static Steinberg_tresult handler_restart(void *self, Steinberg_int32 flags)
{
    (void)self;
    atomic_fetch_or(&restart_flags, flags);
    return Steinberg_kResultOk;
}

static Steinberg_Vst_IComponentHandlerVtbl handler_vtbl = {
    handler_query, keep, keep, handler_edit, handler_perform, handler_edit, handler_restart
};
static Steinberg_Vst_IComponentHandler handler = { &handler_vtbl };

/* The events of the current block: one note on or note off, or nothing. */
static struct Steinberg_Vst_Event event;
static Steinberg_int32 event_count;

static Steinberg_int32 events_count(void *self) { (void)self; return event_count; }
static Steinberg_tresult events_get(void *self, Steinberg_int32 index, struct Steinberg_Vst_Event *out)
{
    (void)self;
    if (index < 0 || index >= event_count) return Steinberg_kInvalidArgument;
    *out = event;
    return Steinberg_kResultOk;
}
static Steinberg_tresult events_add(void *self, struct Steinberg_Vst_Event *in) { (void)self, (void)in; return Steinberg_kResultFalse; }

static Steinberg_Vst_IEventListVtbl events_vtbl = { events_query, keep, keep, events_count, events_get, events_add };
static Steinberg_Vst_IEventList events = { &events_vtbl };

/* No parameter changes, but plugins may expect the list to exist. */
static Steinberg_int32 changes_count(void *self) { (void)self; return 0; }
static struct Steinberg_Vst_IParamValueQueue *changes_get(void *self, Steinberg_int32 index) { (void)self, (void)index; return NULL; }
static struct Steinberg_Vst_IParamValueQueue *changes_add(void *self, const Steinberg_Vst_ParamID *id, Steinberg_int32 *index)
{
    (void)self, (void)id, (void)index;
    return NULL;
}

static Steinberg_Vst_IParameterChangesVtbl changes_vtbl = { changes_query, keep, keep, changes_count, changes_get, changes_add };
static Steinberg_Vst_IParameterChanges changes = { &changes_vtbl };

/* A stream in memory, to hand the state of the component to the edit controller. */
struct memory_stream {
    Steinberg_IBStream base;
    char *data;
    Steinberg_int64 size, position;
};

static Steinberg_tresult stream_read(void *self, void *buffer, Steinberg_int32 bytes, Steinberg_int32 *done)
{
    struct memory_stream *s = self;
    Steinberg_int64 n = s->size - s->position;
    if (n > bytes) n = bytes;
    if (n < 0) n = 0;
    if (n) memcpy(buffer, s->data + s->position, (size_t)n);
    s->position += n;
    if (done) *done = (Steinberg_int32)n;
    return Steinberg_kResultOk;
}
static Steinberg_tresult stream_write(void *self, void *buffer, Steinberg_int32 bytes, Steinberg_int32 *done)
{
    struct memory_stream *s = self;
    if (bytes < 0) return Steinberg_kInvalidArgument;
    if (s->position + bytes > s->size) {
        char *data = realloc(s->data, (size_t)(s->position + bytes));
        if (!data) return Steinberg_kOutOfMemory;
        memset(data + s->size, 0, (size_t)(s->position + bytes - s->size));
        s->data = data;
        s->size = s->position + bytes;
    }
    if (bytes) memcpy(s->data + s->position, buffer, (size_t)bytes);
    s->position += bytes;
    if (done) *done = bytes;
    return Steinberg_kResultOk;
}
static Steinberg_tresult stream_seek(void *self, Steinberg_int64 to, Steinberg_int32 mode, Steinberg_int64 *result)
{
    struct memory_stream *s = self;
    if (mode == Steinberg_IBStream_IStreamSeekMode_kIBSeekCur) to += s->position;
    if (mode == Steinberg_IBStream_IStreamSeekMode_kIBSeekEnd) to += s->size;
    if (to < 0) return Steinberg_kInvalidArgument;
    s->position = to;
    if (result) *result = to;
    return Steinberg_kResultOk;
}
static Steinberg_tresult stream_tell(void *self, Steinberg_int64 *position)
{
    *position = ((struct memory_stream *)self)->position;
    return Steinberg_kResultOk;
}

static Steinberg_IBStreamVtbl stream_vtbl = { stream_query, keep, keep, stream_read, stream_write, stream_seek, stream_tell };

/* ---- the plugin --------------------------------------------------------------------------- */

static struct {
    void *module;
    bool (*module_exit)(void);
    Steinberg_IPluginFactory *factory;
    Steinberg_Vst_IComponent *component;
    Steinberg_Vst_IAudioProcessor *processor;
    Steinberg_Vst_IEditController *controller;
    Steinberg_Vst_IConnectionPoint *component_point, *controller_point;
    bool component_ready, controller_ready, separate_controller, active;

    struct Steinberg_Vst_AudioBusBuffers inputs[MAX_BUSES], outputs[MAX_BUSES];
    float *channels[2][MAX_BUSES][MAX_CHANNELS];
    struct Steinberg_Vst_ProcessContext context;
    struct Steinberg_Vst_ProcessData data;
} plugin;

static void *query_plugin(void *object, const Steinberg_TUID iid)
{
    Steinberg_FUnknown *unknown = object;
    void *result = NULL;
    if (unknown->lpVtbl->queryInterface(unknown, iid, &result) != Steinberg_kResultOk) return NULL;
    return result;
}

static void release_plugin(void *object)
{
    Steinberg_FUnknown *unknown = object;
    if (unknown) unknown->lpVtbl->release(unknown);
}

static void *create(const Steinberg_TUID cid, const Steinberg_TUID iid)
{
    void *object = NULL;
    if (plugin.factory->lpVtbl->createInstance(plugin.factory, cid, iid, &object) != Steinberg_kResultOk) return NULL;
    return object;
}

static int open_module(const char *path)
{
    plugin.module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!plugin.module) FAIL("%s", dlerror());
    bool (*entry)(void *) = (bool (*)(void *))dlsym(plugin.module, "ModuleEntry");
    bool (*leave)(void) = (bool (*)(void))dlsym(plugin.module, "ModuleExit");
    Steinberg_IPluginFactory *(*factory)(void) = (Steinberg_IPluginFactory *(*)(void))dlsym(plugin.module, "GetPluginFactory");
    if (!entry || !leave || !factory) FAIL("not a VST3 module for Linux");
    if (!entry(plugin.module)) FAIL("ModuleEntry failed");
    plugin.module_exit = leave;
    plugin.factory = factory();
    if (!plugin.factory) FAIL("no plugin factory");

    Steinberg_IPluginFactory3 *third = query_plugin(plugin.factory, Steinberg_IPluginFactory3_iid);
    if (third) {
        third->lpVtbl->setHostContext(third, (struct Steinberg_FUnknown *)&application);
        release_plugin(third);
    }
    return 0;
}

static int create_component(void)
{
    Steinberg_int32 classes = plugin.factory->lpVtbl->countClasses(plugin.factory);
    for (Steinberg_int32 i = 0; i < classes; i++) {
        struct Steinberg_PClassInfo info;
        if (plugin.factory->lpVtbl->getClassInfo(plugin.factory, i, &info) != Steinberg_kResultOk) continue;
        if (strncmp(info.category, "Audio Module Class", sizeof info.category)) continue;
        plugin.component = create(info.cid, Steinberg_Vst_IComponent_iid);
        if (!plugin.component) FAIL("cannot create the component");
        printf("plugin: %.64s\n", info.name);
        break;
    }
    if (!plugin.component) FAIL("the module has no audio plugin");
    if (plugin.component->lpVtbl->initialize(plugin.component, (struct Steinberg_FUnknown *)&application) != Steinberg_kResultOk)
        FAIL("the component does not initialize");
    plugin.component_ready = true;
    plugin.processor = query_plugin(plugin.component, Steinberg_Vst_IAudioProcessor_iid);
    if (!plugin.processor) FAIL("the component cannot process audio");
    return 0;
}

/* The edit controller is the other half of a plugin. It is set up even without its window. */
static int create_controller(void)
{
    plugin.controller = query_plugin(plugin.component, Steinberg_Vst_IEditController_iid);
    if (!plugin.controller) {
        Steinberg_TUID cid;
        if (plugin.component->lpVtbl->getControllerClassId(plugin.component, cid) != Steinberg_kResultOk) return 0;
        plugin.controller = create(cid, Steinberg_Vst_IEditController_iid);
        if (!plugin.controller) FAIL("cannot create the edit controller");
        plugin.separate_controller = true;
        if (plugin.controller->lpVtbl->initialize(plugin.controller, (struct Steinberg_FUnknown *)&application) != Steinberg_kResultOk)
            FAIL("the edit controller does not initialize");
        plugin.controller_ready = true;
    }
    plugin.controller->lpVtbl->setComponentHandler(plugin.controller, &handler);
    if (!plugin.separate_controller) return 0;

    plugin.component_point = query_plugin(plugin.component, Steinberg_Vst_IConnectionPoint_iid);
    plugin.controller_point = query_plugin(plugin.controller, Steinberg_Vst_IConnectionPoint_iid);
    if (plugin.component_point && plugin.controller_point) {
        plugin.component_point->lpVtbl->connect(plugin.component_point, plugin.controller_point);
        plugin.controller_point->lpVtbl->connect(plugin.controller_point, plugin.component_point);
    }

    struct memory_stream state = { { &stream_vtbl }, NULL, 0, 0 };
    if (plugin.component->lpVtbl->getState(plugin.component, &state.base) == Steinberg_kResultOk) {
        state.position = 0;
        plugin.controller->lpVtbl->setComponentState(plugin.controller, &state.base);
    }
    free(state.data);
    return 0;
}

/* Gives every audio bus its own buffers, silent ones for the inputs. */
static int make_buffers(Steinberg_Vst_BusDirection direction, struct Steinberg_Vst_AudioBusBuffers *buses,
                        Steinberg_int32 *count)
{
    *count = plugin.component->lpVtbl->getBusCount(plugin.component, Steinberg_Vst_MediaTypes_kAudio, direction);
    if (*count < 0 || *count > MAX_BUSES) FAIL("too many audio buses");
    for (Steinberg_int32 bus = 0; bus < *count; bus++) {
        struct Steinberg_Vst_BusInfo info;
        if (plugin.component->lpVtbl->getBusInfo(plugin.component, Steinberg_Vst_MediaTypes_kAudio, direction, bus, &info) != Steinberg_kResultOk)
            FAIL("cannot read an audio bus");
        if (info.channelCount < 0 || info.channelCount > MAX_CHANNELS) FAIL("too many channels");
        float **channels = plugin.channels[direction][bus];
        for (Steinberg_int32 i = 0; i < info.channelCount; i++) {
            channels[i] = calloc(MAX_FRAMES, sizeof(float));
            if (!channels[i]) FAIL("out of memory");
        }
        buses[bus].numChannels = info.channelCount;
        buses[bus].Steinberg_Vst_AudioBusBuffers_channelBuffers32 = channels;
    }
    return 0;
}

static int set_up_processing(uint32_t rate)
{
    Steinberg_Vst_IComponent *c = plugin.component;
    Steinberg_Vst_IAudioProcessor *p = plugin.processor;
    if (c->lpVtbl->getBusCount(c, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kInput) < 1)
        FAIL("the plugin takes no notes");
    if (p->lpVtbl->canProcessSampleSize(p, Steinberg_Vst_SymbolicSampleSizes_kSample32) != Steinberg_kResultOk)
        FAIL("the plugin cannot process 32-bit samples");

    struct Steinberg_Vst_ProcessData *d = &plugin.data;
    if (make_buffers(Steinberg_Vst_BusDirections_kInput, plugin.inputs, &d->numInputs)) return 1;
    if (make_buffers(Steinberg_Vst_BusDirections_kOutput, plugin.outputs, &d->numOutputs)) return 1;
    if (d->numOutputs < 1 || plugin.outputs[0].numChannels < 1) FAIL("the plugin has no audio output");

    struct Steinberg_Vst_ProcessSetup setup = {
        Steinberg_Vst_ProcessModes_kRealtime, Steinberg_Vst_SymbolicSampleSizes_kSample32, MAX_FRAMES, rate
    };
    if (p->lpVtbl->setupProcessing(p, &setup) != Steinberg_kResultOk) FAIL("setupProcessing failed");
    c->lpVtbl->activateBus(c, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kOutput, 0, 1);
    c->lpVtbl->activateBus(c, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kInput, 0, 1);
    if (c->lpVtbl->setActive(c, 1) != Steinberg_kResultOk) FAIL("setActive failed");
    plugin.active = true;
    /* Some plugins answer "not implemented" here, so the result does not matter. */
    p->lpVtbl->setProcessing(p, 1);

    plugin.context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid
        | Steinberg_Vst_ProcessContext_StatesAndFlags_kTimeSigValid;
    plugin.context.sampleRate = rate;
    plugin.context.tempo = 120;
    plugin.context.timeSigNumerator = 4;
    plugin.context.timeSigDenominator = 4;

    d->processMode = Steinberg_Vst_ProcessModes_kRealtime;
    d->symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
    d->inputs = plugin.inputs;
    d->outputs = plugin.outputs;
    d->inputParameterChanges = &changes;
    d->inputEvents = &events;
    d->processContext = &plugin.context;

    printf("plugin: latency=%u frames, audio buses in=%d out=%d, main output channels=%d\n",
           p->lpVtbl->getLatencySamples(p), d->numInputs, d->numOutputs, plugin.outputs[0].numChannels);
    fflush(stdout);
    return 0;
}

int32_t ph_load(const char *path, uint32_t rate)
{
    return open_module(path) || create_component() || create_controller() || set_up_processing(rate);
}

void plugin_process(uint32_t frames, enum note_event note, uint8_t pitch, float velocity,
                    const float **left, const float **right)
{
    event_count = note != NOTE_NONE;
    if (note == NOTE_ON) {
        event.type = Steinberg_Vst_Event_EventTypes_kNoteOnEvent;
        event.Steinberg_Vst_Event_noteOn = (struct Steinberg_Vst_NoteOnEvent){ .pitch = pitch, .velocity = velocity, .noteId = -1 };
    } else if (note == NOTE_OFF) {
        event.type = Steinberg_Vst_Event_EventTypes_kNoteOffEvent;
        event.Steinberg_Vst_Event_noteOff = (struct Steinberg_Vst_NoteOffEvent){ .pitch = pitch, .noteId = -1 };
    }

    /* A plugin that writes nothing must not repeat the block before. */
    for (Steinberg_int32 bus = 0; bus < plugin.data.numOutputs; bus++) {
        plugin.outputs[bus].silenceFlags = 0;
        for (Steinberg_int32 i = 0; i < plugin.outputs[bus].numChannels; i++)
            memset(plugin.channels[Steinberg_Vst_BusDirections_kOutput][bus][i], 0, frames * sizeof(float));
    }

    plugin.data.numSamples = (Steinberg_int32)frames;
    plugin.processor->lpVtbl->process(plugin.processor, &plugin.data);
    plugin.context.projectTimeSamples += frames;

    float **main_output = plugin.channels[Steinberg_Vst_BusDirections_kOutput][0];
    *left = main_output[0];
    *right = main_output[plugin.outputs[0].numChannels > 1 ? 1 : 0];
}

/* Undoes ph_load in reverse order, as far as it got. */
void ph_unload(void)
{
    if (plugin.active) {
        plugin.processor->lpVtbl->setProcessing(plugin.processor, 0);
        plugin.component->lpVtbl->setActive(plugin.component, 0);
    }
    if (plugin.component_point && plugin.controller_point) {
        plugin.component_point->lpVtbl->disconnect(plugin.component_point, plugin.controller_point);
        plugin.controller_point->lpVtbl->disconnect(plugin.controller_point, plugin.component_point);
    }
    release_plugin(plugin.component_point);
    release_plugin(plugin.controller_point);
    if (plugin.controller) {
        plugin.controller->lpVtbl->setComponentHandler(plugin.controller, NULL);
        if (plugin.controller_ready) plugin.controller->lpVtbl->terminate(plugin.controller);
        release_plugin(plugin.controller);
    }
    release_plugin(plugin.processor);
    if (plugin.component_ready) plugin.component->lpVtbl->terminate(plugin.component);
    release_plugin(plugin.component);
    release_plugin(plugin.factory);
    if (plugin.module_exit) plugin.module_exit();
    if (plugin.module) dlclose(plugin.module);
    for (int direction = 0; direction < 2; direction++)
        for (int bus = 0; bus < MAX_BUSES; bus++)
            for (int i = 0; i < MAX_CHANNELS; i++) free(plugin.channels[direction][bus][i]);
    memset(&plugin, 0, sizeof plugin);

    int flags = atomic_exchange(&restart_flags, 0);
    if (flags) printf("plugin: asked for a restart, flags=0x%x\n", (unsigned)flags);
}
