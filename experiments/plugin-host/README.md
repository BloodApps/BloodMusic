# Plugin host experiment

Throwaway test code: a small host of our own, in Blood with a C layer, that loads a VST3 instrument,
plays one note on a PipeWire stereo output and reports peak level and dropouts at 256 frames and
48 kHz.

| Part | Does |
|---|---|
| `host.blood` | the run from start to end, and the Blood function that the audio thread calls |
| `core/` | the logic without C: options, the audio block, the verdict; it has the tests |
| `vst3.c` | loads the module, sets the plugin up, calls `process`, shuts it down |
| `stream.c` | the PipeWire stream, the note on and off, the dropout counters |

## Build

Needs x86-64 Linux, Clang 16 or newer, the PipeWire headers in `/usr/include/pipewire-0.3` and
`/usr/include/spa-0.2`, and `curl`. From the repository root:

```sh
./experiments/plugin-host/build.sh
```

It fetches the VST3 C API header at a pinned commit and checks its checksum. With the file already on
disk, set `VST3_C_API_DIR` to its folder instead.

`./check.sh` does not compile the C code, so it runs without PipeWire. That is why this package has
no tests of its own: `blood test` compiles the C code of a package that has some.

## Run

The instrument is a bridged Windows plugin, set up as [BRIDGE.md](BRIDGE.md) describes. In bash, with
`WORK` set to the bridge's work folder:

```sh
(. "$WORK/env.sh" && ./build/plugin-host "$WORK/plugins/vst3/Surge XT.vst3")
```

The note is held for 30 seconds (`--seconds N` changes that). **The run is silent:** the output is
written as zeros, and the peak is measured from the plugin's output before that. `--audible` plays at
a low level (the output is limited to 0.1 of full scale). The maintainer ran it for 3 seconds on 2026-12-31 and
heard the note.

Exit status 0 means that the run passed, 1 that it did not and 2 that it could not start.

## What is counted as a dropout

| Counter | Means |
|---|---|
| `late` | the callback ended after the next cycle of the graph was due |
| `gaps` | the graph position jumped, so cycles were skipped |
| `graph_xruns` | the graph's own xrun time changed, for example because the sound device ran dry |
| `no_buffer` | PipeWire had no buffer to write to |

`SPA_IO_CLOCK_FLAG_XRUN_RECOVER` is not used: a counter based on it did not react to a callback that was
late on purpose, so the host compares with the deadline instead.

## Results

Three runs with Surge XT 1.3.4 through yabridge, 30 seconds of held note each, on 2026-12-31:

| | Run 1 | Run 2 | Run 3 |
|---|---|---|---|
| Graph rate and quantum | 48000 Hz, 256 | 48000 Hz, 256 | 48000 Hz, 256 |
| Frames with the note held | 1441792 | 1442048 | 1441792 |
| Peak before / held / released | 0 / 0.268 / 0.175 | 0 / 0.268 / 0.194 | 0 / 0.269 / 0.214 |
| `late`, `gaps`, `graph_xruns`, `no_buffer` | all 0 | all 0 | all 0 |
| `process`, average / longest | 38 / 2025 µs | 38 / 1837 µs | 37 / 1889 µs |
| Longest callback (one quantum is 5333 µs) | 2028 µs | 1840 µs | 1892 µs |
| Plugin's reported latency | 0 frames | 0 frames | 0 frames |

A further run with the final code, against a bridge that `bridge.sh` had just set up in an empty folder, passed
with all four counters at 0 (longest `process` call 1892 µs, peak held 0.268).

`pw-top` showed no errors for the host's node. The released peak is that of the note's tail.

The longest `process` call is the first one. In a separate instrumented run of 10 seconds it took
2157 µs, the call with note on 130 µs and no other call more than 461 µs.

Positive control: a callback delayed by 8 ms on purpose was counted as `late=1` and failed the run.
The other three counters had no such control, so their zeros say less.

### Limits of the process that ran them

| | |
|---|---|
| `ulimit -l` (locked memory) | unlimited |
| `ulimit -r` (real-time priority) | 98 |
| Group `realtime` | yes, the user is a member and the process had it |
| Scheduling of the audio thread | `SCHED_FIFO`, priority 83 |
| Scheduling of yabridge's audio thread in Wine | `SCHED_FIFO`, priority 83 |

A login session that started before the user joined `realtime` had a locked memory limit of 8 MiB,
and yabridge warned about it. This host was not run under that limit.

System: CachyOS (kernel 7.4.0-6-cachyos), KDE Plasma on Wayland, PipeWire 1.6.12, Wine 11.23, a USB
audio interface, 32 hardware threads. The PC was in normal desktop use, with little load.

### Allocations on the audio thread

Counted once by wrapping `malloc` and its relatives in the host process: two allocations, both during
the first `process` call and inside yabridge's library (thread-local setup), and one `free` when the
thread ended. None came from the Blood or C code of the host. The Wine process was not checked.
A test in `core/` checks that the Blood block function allocates nothing.

## Findings

- **JACK is not a safe way to PipeWire.** The test PC has `libjack` from jack2, not the one of
  PipeWire, and no JACK server. The host therefore uses PipeWire's own API (`pw_stream`).
  [The plan](../../docs/PLAN.md) still names the JACK API.
- **Asking for 256 frames changes the whole graph.** It ran at 512 or 1024 frames without the host
  and at 256 while it was connected, for all programs.
- **A hung plugin hangs the host.** Without the `Z:` drive in the Wine prefix, creating the instrument
  never returned. The host has no time limit on calls into a plugin.

## Limits

- x86-64 Linux, one instrument (the first audio module of the bundle), its main output only.
- No editor window, parameters or saved state.
- No `IMessage` objects for plugins: one whose component and controller talk through the host would
  miss them. Surge XT behind yabridge did not need them.
- A host that is killed leaves yabridge's socket folder in `$XDG_RUNTIME_DIR`.
- Not tested: 64 and 128 frames, runs longer than 30 seconds, a loaded system, other
  distributions, desktops or sound devices, X11.
