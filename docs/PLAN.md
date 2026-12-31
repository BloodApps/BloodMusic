# BloodMusic: plan

Plan approved on 2026-12-31. Screens approved on 2026-12-31 as a starting point; the theme will still change with BloodTheme.

## Purpose

BloodMusic is a music production app for people who make their own songs: as direct as a step sequencer when you build a beat, and as tidy as a good arrangement view when you work with tracks and effects.

## First version

- Beatmaker (step grid) and piano roll.
- Drag samples in, layer them, fade them in and out with handles.
- Audio editing: slice by transients, by grid or by hand, trim, reverse, send slices to beatmaker pads.
- Tracks in groups (drums, bass, instruments, vocals) with their own colours and icons.
- Projects sorted in folders and searchable.
- Under each track, fold out the mixer strip, the effect chain and automation. Any control becomes an automation with one click.
- VST3 and CLAP plugins (instruments and effects), own effects such as filter and limiter.
- Recording of audio, MIDI keyboard and controller.
- Export as WAV.
- Control through MCP.

**Later:** a live view with clips, Windows and macOS, time stretching, FLAC and MP3 export.

**Not planned:** reading or writing project files of other music apps.

**Rule for the interface:** one main window. Only the windows of third-party plugins are separate, and there is one such window that changes its content (it can be pinned to see two).

## Kind and platforms

A desktop app written in Blood. Linux with PipeWire first, later Windows, and macOS 15 or newer on Apple Silicon. Short audio buffers have been measured to work from Blood on PipeWire: no dropouts at 64, 128 and 256 samples at 48 kHz over 30 seconds of silence with a very small load.

## Audio

- A small C layer between PipeWire (JACK API) and Blood; the real-time thread calls Blood code directly. CoreAudio on macOS, ASIO or WASAPI on Windows.
- Nothing is allocated in the audio thread, and tests check that. The audio engine runs apart from the interface.
- The Blood package `audio` brings filters, synths, a limiter and WAV.
- Not tested yet: passing data between the interface and the audio thread.

## Plugins

- VST3 (MIT licensed since version 3.8) and CLAP. No VST2, because no licences are issued any more.
- The plugin host is our own, in Blood with some C. Plugins run in a process of their own, so a crash does not take the app down.
- Windows plugins on Linux need a bridge ([yabridge](https://github.com/robbert-vdh/yabridge), GPL-3.0, used as a separate program) with a Wine prefix that BloodMusic owns and seals off from the user's files. The last release does not work with Wine 9.22 or newer; the fix is only in its development branch. A first test with that branch worked but not yet on a real desktop session.
- Own effects (filter, limiter) are part of BloodMusic first.

## Control through MCP

Everything that can be clicked is a command in the core; the interface and the MCP server call the same commands, built that way from the start.

- Tools for the project, tracks, notes, samples, mixer, plugin controls, automation and playback.
- Rendering and measuring (loudness, peak level), so an assistant can check its result.
- One request is one undo step.
- Local only and off by default. Deleting, overwriting and exporting to new places ask first.

## Needs, security and languages

- Data stays on the computer: no account, no telemetry. The microphone is used only while recording.
- Interface in English and German.
- Themes and components from BloodTheme (Vein dark in the screens below).

## Stages

1. Throwaway tests: a Windows instrument in a small host, data exchange with the audio thread.
2. Core: audio engine, command layer, project format, playback. The MCP server grows from here.
3. Beats and samples: step grid, layering, fades, WAV export.
4. Mixing: mixer under the track, effects, automation, own filter and limiter.
5. Instruments: piano roll, CLAP and VST3, the Windows plugin bridge.
6. Recording and MIDI.
7. Later: live view, Windows, macOS.

## Done

The first version is done when one can make a whole song in it (beat, layered samples, a plugin instrument, effects, automation, a recording), export it as WAV, play it at 256 samples without dropouts, and an assistant can do the same steps through MCP.

## Risks and open questions

| Risk | How we handle it |
|---|---|
| The plugin bridge is an unreleased state and may have problems with the mouse on a real desktop | Pin the state and test on a real desktop; fallback: an older Wine for plugins only |
| A Wine prefix does not seal plugins off: the drive that shows the whole file system has to stay, and Wine is no sandbox | Open: put the plugin process in a sandbox of its own before BloodMusic claims any seal |
| A plugin that hangs also hangs the program that calls it | Plugins run in their own process, with a time limit on every call |
| `libjack` may not be the one of PipeWire (the test PC has jack2 and no JACK server) | Open: use PipeWire's own API, as the plugin test did, or require PipeWire's JACK library |
| Blood is young and new versions can break code | Pin the version, update on purpose |
| Plugin windows are hard to embed under Wayland | A window of their own, checked in a test |
| Large scope | Stages that are useful on their own |

MIDI is planned without a keyboard at hand: it is tested with virtual MIDI ports first, and the computer keyboard plays notes.

### Windows instrument plugin test (2026-12-31)

A small host in Blood with a C layer ([experiments/plugin-host](../experiments/plugin-host/README.md)) loaded the free synthesizer Surge XT 1.3.4 (Windows VST3) through the bridge and held one note for 30 seconds on a PipeWire output.

- **Result:** the plugin produced the note inside the PipeWire callback (peak above zero, measured before the output was muted; PipeWire itself received silence). Three runs at 256 samples and 48 kHz had no dropouts.
- **Versions:** yabridge `7529c2d6` (development branch), Wine 11.23, PipeWire 1.6.12, Blood 0.0.26, on CachyOS with KDE Plasma on Wayland.
- **Real desktop session:** the runs were made in one, but silent. Still open: a signal that is not silent on the PipeWire output, listening to the note, the plugin's editor window and the mouse in it.
- **Not tested:** 64 and 128 samples, long runs, a loaded system, parameters, saving state, more than one plugin.
- **Note:** asking PipeWire for 256 samples changed the buffer size for all programs while the host ran.

## Screens

All data in the pictures is made up, and plugin names are placeholders.

| Screen | Picture |
|---|---|
| Projects | ![Projects](screens/01-projects.png) |
| Projects, empty | ![No project yet](screens/02-projects-empty.png) |
| Arrangement | ![Arrangement](screens/03-arrangement.png) |
| Beatmaker | ![Beatmaker](screens/04-beatmaker.png) |
| Piano roll | ![Piano roll](screens/05-piano-roll.png) |
| Sample layers | ![Sample layers](screens/06-sample-layers.png) |
| Audio editing and slicing | ![Audio editing](screens/07-audio-editing.png) |
| Plugins, loading and crashed | ![Plugins](screens/08-plugins.png) |
| Recording | ![Recording](screens/09-recording.png) |
| Export, running and failed | ![Export](screens/10-export.png) |
| Settings | ![Settings](screens/11-settings.png) |
