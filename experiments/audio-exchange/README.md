# Data exchange with the audio thread

A throwaway test for [issue #3](https://github.com/BloodApps/BloodMusic/issues/3): how do commands reach PipeWire's real-time thread, and how do levels come back, without locks or allocation there? It is not part of the app.

## Build and run

Linux on x86-64 with PipeWire and Clang 16 or newer. On CachyOS or Arch: `sudo pacman -S --needed pipewire libpipewire clang` (the headers are in `libpipewire`; no JACK package is needed). On Ubuntu 24.04: `sudo apt install clang libpipewire-0.3-dev`.

From the root of the repository:

```sh
PATH="$(./setup.sh):$PATH" blood build audio_exchange.main -o build/audio-exchange
./build/audio-exchange 128 60
```

The arguments are the buffer size in frames and the length in seconds, 128 and 60 by default. The output is always silent: the test signal is measured, then muted. The program first plays for one second, in which the graph may still change its buffer size, and then measures the whole length. PipeWire has limits of its own for the buffer size, often 32 to 2048.

The program prints one line of numbers, and a `problem:` line for each thing that went wrong. It exits with 0 for a clean run, 1 for a run with problems or without audio, and 2 for wrong arguments. The line names the driver's clock, which can contain the name of the sound card.

| Number | Meaning | Problem |
|---|---|---|
| `clock` | Driver and its sample rate | Not 48000 Hz |
| `quantum` | Shortest and longest cycle in frames | Not the size asked for |
| `calls` | Callbacks in the measured time | Fewer than the time needs, less two and 0.1 percent |
| `xruns` | Xruns that the driver reports about itself | Any |
| `dropouts` | Cycles this program missed, or finished after the next one had begun | Any |
| `late` | Callbacks that started more than 1.5 cycles after the one before | Never |
| `clock changes` | Another driver took over, for example another sound card | Any |
| `work` | From the start of the callback until PipeWire has handed the block on | Never |
| `policy` | Scheduling of the audio thread | Not `fifo` or `rr` |
| `allocating blocks` | Callbacks in which the audio thread called `malloc`, `free`, `mmap`, `munmap` or the like, or used Blood's heap, in Blood, C or PipeWire | Any |
| `commands` | Sent, applied, and refused by the full queue | Lost, reordered or changed ones |
| `meter`, `held peak` | Last level, and the highest one seen and rendered | Torn, missing or different ones |

The driver's xruns alone are not enough: a program that stops for a moment leaves them at 0. `dropouts` finds such stops from the clock position, at the start of the callback and once more before the audio thread waits again. It is counted in this program, so it can differ from `ERR` in `pw-top`.

The tests need no audio device:

```sh
PATH="$(./setup.sh):$PATH" blood test experiments/audio-exchange
```

## Design

All shared state is in Blood, in `exchange.blood`. `pipewire.c` only wraps the PipeWire stream, because its API is made of C macros and callbacks, and `allocations.c` counts memory calls, which only a replacement of `malloc` can see. C passes an opaque number to Blood and never sees the queue.

- **Commands:** a bounded queue with one writer and one reader, made of `std.sync.Atomic` cells. Every command has a sequence number. The audio thread takes what is queued at the start of a block, so its loop is never longer than the queue.
- **Full queue:** `Controls.set_gain` answers `false` at once and changes nothing. The accepted commands stay, and the caller decides whether to send again.
- **Meters:** the level of the last block and the number of the last applied command share one 64-bit atomic, so they cannot be torn. A second atomic holds the highest level until the interface takes it, because the interface sees only a few of the blocks. The audio thread needs at most one compare-and-swap and one store for it, and never retries.
- **Timing:** C hands Blood the numbers of each cycle, and `timing.blood` judges them. That way the tests cover it without a device.
- **State of the audio thread:** it lives in a `std.hot` box, and the callback finds it by its number. That replaces a raw pointer and needs no `std.Unsafe`.

`std.sync.Channel` is not used: its receive can fall back to a locked path and wakes waiting senders. `std.sync.Mutex` would make the audio thread wait for the interface.

### What is guaranteed, and by whom

| Property | Who checks it |
|---|---|
| Only data that is safe to share crosses the threads | Compiler (`Shared<T>` takes only `Portable` and `Shareable` types) |
| Commands come from one place at a time | Compiler (`Controls` is linear, and queueing takes it as `mut`) |
| The state is freed exactly once | Compiler for the interface side, `std.hot` at run time for the audio side |
| Only one thread at a time renders, and never with freed state | `std.hot` at run time: `render` answers `REFUSED` and plays silence |
| No memory is allocated or freed in the callback | The test on a plain C thread, and every run for the whole callback (allocations.c). `std.perf.heap_allocs` alone is not enough: it leaves out arenas, and a `std.mem.Arena` in the callback maps memory from the system in every block, because PipeWire's thread has no arena of its own |
| The orderings of the atomics (Release and Acquire on `head` and `tail`) | Nobody but us: reasoning, and the test with two threads |
| The audio thread has stopped before `Controls.close` | Our order of calls; a mistake traps or silences the output instead of corrupting memory |
| No waiting in the C code and in PipeWire | Nobody in this test |

The sanitizers (`blood test --asan`, `--tsan`) do not work here, because allocations.c replaces `malloc`.

## Known limits

- A driver that pauses and then goes on with the same clock position only shows as `late`, which does not fail the run. Read that number too.
- The tests do not reach the C code that connects PipeWire to Blood, so only a run with PipeWire covers it.
- A block that could not be filled during the warm-up second fails the run as well.

x86-64 hides some missing orderings. The test with two threads has to run on ARM as well before the design is trusted there.
