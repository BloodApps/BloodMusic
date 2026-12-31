# Data exchange with the audio thread

A throwaway test for [issue #3](https://github.com/BloodApps/BloodMusic/issues/3): how do commands reach PipeWire's real-time thread, and how do levels come back, without locks or allocation there? It is not part of the app.

## Build and run

Linux on x86-64 with PipeWire and Clang 16 or newer. On CachyOS or Arch: `sudo pacman -S --needed pipewire libpipewire clang` (the headers are in `libpipewire`; no JACK package is needed). On Ubuntu 24.04: `sudo apt install clang libpipewire-0.3-dev`.

From the root of the repository:

```sh
PATH="$(./setup.sh):$PATH" blood build audio_exchange.main -o build/audio-exchange
./build/audio-exchange 128 60
```

The arguments are the buffer size in frames and the length in seconds, 128 and 60 by default. The output is always silent: the test signal is measured, then muted.

The program prints one line of numbers, and a `problem:` line for each thing that went wrong. It exits with 0 for a clean run, 1 for a run with problems or without audio, and 2 for wrong arguments. These are problems: xruns, skipped cycles, another buffer size than the one asked for, lost or reordered commands, a meter that does not match its command, and memory allocated by Blood in the audio thread. Late callbacks and refused commands are only counted.

`xruns` counts what the driver reports about itself. A dropout of this program alone appears only in `skipped`, the same number as `ERR` in `pw-top`. `policy fifo` or `policy rr` shows that the callback really ran on a real-time thread.

The tests need no audio device:

```sh
PATH="$(./setup.sh):$PATH" blood test experiments/audio-exchange
```

## Design

All shared state is in Blood, in `exchange.blood`. The C file only wraps the PipeWire stream, because its API is made of C macros and callbacks. C passes an opaque number to Blood and never sees the queue.

- **Commands:** a bounded queue with one writer and one reader, made of `std.sync.Atomic` cells. Every command has a sequence number. The audio thread takes what is queued at the start of a block, so its loop is never longer than the queue.
- **Full queue:** `Controls.set_gain` answers `false` at once and changes nothing. The accepted commands stay, and the caller decides whether to send again.
- **Meters:** the level of the last block and the number of the last applied command share one 64-bit atomic, so they cannot be torn. A second atomic holds the highest level until the interface takes it, because the interface sees only a few of the blocks. The audio thread needs at most one compare-and-swap and one store for it, and never retries.
- **State of the audio thread:** it lives in a `std.hot` box, and the callback finds it by its number. That replaces a raw pointer and needs no `std.Unsafe`.

`std.sync.Channel` is not used: its receive can fall back to a locked path and wakes waiting senders. `std.sync.Mutex` would make the audio thread wait for the interface.

### What is guaranteed, and by whom

| Property | Who checks it |
|---|---|
| Only data that is safe to share crosses the threads | Compiler (`Shared<T>` takes only `Portable` and `Shareable` types) |
| Commands come from one place at a time | Compiler (`Controls` is linear, and queueing takes it as `mut`) |
| The state is freed exactly once | Compiler for the interface side, `std.hot` at run time for the audio side |
| Only one thread at a time renders, and never with freed state | `std.hot` at run time: `render` answers `REFUSED` and plays silence |
| No allocation by Blood in the callback | The test and, in every run, the callback itself (`std.perf.heap_allocs`) |
| The orderings of the atomics (Release and Acquire on `head` and `tail`) | Nobody but us: reasoning, and the test with two threads |
| The audio thread has stopped before `Controls.close` | Our order of calls; a mistake traps or silences the output instead of corrupting memory |
| No allocation or waiting in the C code and in PipeWire | Nobody in this test; Blood's counter does not see C |

x86-64 hides some missing orderings. The test with two threads has to run on ARM as well before the design is trusted there.
