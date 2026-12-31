# Plugin bridge for the host experiment

A native Linux program loads the Windows VST3 instrument Surge XT through
[yabridge](https://github.com/robbert-vdh/yabridge). Everything lives in one work
folder with its own Wine prefix. Below, `$WORK` is that folder.

## Inputs

Downloaded beforehand; `bridge.sh` downloads nothing.

| Input | Version | Expected at |
|---|---|---|
| yabridge, development branch, with the meson subprojects | commit `7529c2d67330f7507649e903ce90782b58153a95` (`5.1.1-72-g7529c2d6`) | `$WORK/src/yabridge` |
| `surge-xt-win64-1.3.4-pluginsonly.zip` | Surge XT 1.3.4, sha256 `564e162c560af07ad4ed47fe1bfcd827cf97a575de30d06c48249aad2e7c35e6` | `$WORK/dl/surge/` |

The last yabridge release does not work with Wine 9.22 or newer, hence the
development branch.

| Subproject | Tag | Commit |
|---|---|---|
| asio | 1.34.2 | `ed6aa8a13d51dfc6c00ae453fc9fb7df5d6ea963` |
| bitsery | v5.2.3 | `d1a47e06e2104b195a19c73b61f1d5c1dceaa228` |
| function2 | 4.2.3 | `9e303865d14f1204f09379e37bbeb30c4375139a` |
| ghc_filesystem | v1.5.14 | `8a2edd6d92ed820521d42c94d179462bf06b5ed3` |
| tomlplusplus | v3.4.0 | `30172438cee64926dc41fdd9c11fb3ba5b2ba9de` |
| VST3 SDK | v3.7.7_build_19-patched | `3ff02a8fb91f8e14f61c4e26130841b51d601575` |

## Run it

```sh
WORK=/absolute/work/folder ./bridge.sh
```

It was run from start to end into an empty folder. The script stops if any of its output already exists. It

1. checks the commits and the checksum,
2. builds yabridge from a copy of the sources (meson patches the VST3 SDK in
   place) with `--wrap-mode=nodownload`, without CLAP and the 32-bit bridge,
3. creates `$WORK/prefix` with `HOME=$WORK/fakehome`, with Mono, Gecko and
   Wine's menu builder disabled,
4. unpacks only `Surge XT.vst3` and copies it to
   `drive_c/Program Files/Common Files/VST3/` in the prefix,
5. lays out the Linux bundle by hand, as yabridgectl would, without using
   yabridgectl,
6. loads the bundle with a small C program and creates the audio module once,
7. checks that no link in the prefix leads into the home folder outside `$WORK`.

## Result

| Path below `$WORK` | Content |
|---|---|
| `plugins/vst3/Surge XT.vst3` | bridged Linux bundle; the host loads this |
| `yabridge/` | `libyabridge-vst3.so`, its chainloader, `yabridge-host.exe` and `.exe.so` |
| `prefix/` | Wine prefix with the Windows plugin |
| `wine-sealed` | starts Wine with `HOME=$WORK/fakehome` and this prefix |
| `env.sh` | the variables the host needs |
| `check/` | the load check and its log |

## What the host needs

Source `$WORK/env.sh` before starting it:

| Variable | Value | Why |
|---|---|---|
| `PATH` | `$WORK/yabridge:$PATH` | the chainloader finds `yabridge-host.exe` and takes the library next to it |
| `WINEPREFIX` | `$WORK/prefix` | the prefix to use |
| `WINELOADER` | `$WORK/wine-sealed` | Wine gets its own home folder; the host's `HOME` stays as it is |

`XDG_RUNTIME_DIR`, and for a window `DISPLAY` and `XAUTHORITY`, come from the
session. Stop a hanging bridge with `WINEPREFIX=$WORK/prefix wineserver -k`; it
ends every process of this prefix. The module's entry points `ModuleEntry` and
`ModuleExit` return a C++ `bool`.

## Tried with

CachyOS (kernel 7.4.0-6-cachyos), KDE Plasma 6.8.4 session on Wayland (Wine uses
X11 through XWayland), Wine 11.23, GCC 16.2.1, glibc 2.44, Meson 1.13.1, Ninja
1.13.2. No other distribution or desktop.

The load check reported three classes (`Surge XT` as audio module, component
controller and plugin compatibility class) and `createInstance: 0`. It was seen
without a display; the host runs had one.

## Limits

- **The `Z:` drive (`/`) stays.** Without it the module still loads and lists its
  classes, but `createInstance` ends in a stack overflow in a Wine thread and
  hangs. The cause was not looked into. With `Z:` back it works.
- **This is no sandbox.** The separate home folder only keeps Wine from linking
  and using your folders by default. The plugin runs with your rights and can
  reach your files.
- **Start Wine for this prefix through `wine-sealed` only.** Plain `wine` uses
  your real home folder and may link it into the prefix.
- **Display, seen once:** a run with a display right after a run without one still
  reported that no display driver could be loaded;
  after the Wine server had exited, the message was gone.
- **Memory lock limit.** At 8 MiB yabridge warned that it may not lock its audio
  buffers. With an unlimited limit (group `realtime`) the warning is gone.
  The measurements of the host are in [README.md](README.md).
- **No factory content.** The "plugins only" archive holds no factory patches or
  wavetables.
- **Not tested:** parameters, saving state and the editor window. The load check
  processes no audio; the [host](README.md) does, and its note was heard.
- `env.sh` holds absolute paths: after moving `$WORK`, run the script again.
- Only the 64-bit VST3 version is bridged.
- The message that `winemenubuilder.exe` could not run (126) is expected, as it
  is disabled.
