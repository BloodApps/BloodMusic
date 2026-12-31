/* What vst3.c and stream.c share. */
#include <stdint.h>

/* The largest block the plugin is set up for; PipeWire's limit for a quantum. */
#define MAX_FRAMES 8192

enum note_event { NOTE_NONE, NOTE_ON, NOTE_OFF };

/*
 * Runs the plugin for one block of `frames` frames, at most MAX_FRAMES, with `event` at its first
 * sample. Sets `left` and `right` to the main output. For the audio thread.
 */
void plugin_process(uint32_t frames, enum note_event event, uint8_t pitch, float velocity,
                    const float **left, const float **right);
