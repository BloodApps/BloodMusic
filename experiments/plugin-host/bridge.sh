#!/usr/bin/env bash
# Builds yabridge from downloaded sources and bridges the Windows VST3 instrument
# Surge XT in a Wine prefix of its own. Downloads nothing and writes only below
# WORK, apart from the sockets yabridge puts in XDG_RUNTIME_DIR. See BRIDGE.md.
#
#   WORK=/absolute/work/folder ./bridge.sh
#
# Optional: YABRIDGE_SRC (default $WORK/src/yabridge), SURGE_ZIP (default
# $WORK/dl/surge/<file>), WINE_DIR (folder with wine, wineboot and wineserver).
set -euo pipefail

die() { echo "bridge.sh: $*" >&2; exit 1; }

work=${WORK:?set WORK to the work folder}
yabridge_src=${YABRIDGE_SRC:-$work/src/yabridge}
surge_zip=${SURGE_ZIP:-$work/dl/surge/surge-xt-win64-1.3.4-pluginsonly.zip}
wine_dir=${WINE_DIR:-/usr/bin}

yabridge_commit=7529c2d67330f7507649e903ce90782b58153a95
surge_sha256=564e162c560af07ad4ed47fe1bfcd827cf97a575de30d06c48249aad2e7c35e6
# The pinned dependencies of that yabridge commit, as folder below subprojects and commit.
dependencies=(
    asio:ed6aa8a13d51dfc6c00ae453fc9fb7df5d6ea963
    bitsery:d1a47e06e2104b195a19c73b61f1d5c1dceaa228
    function2:9e303865d14f1204f09379e37bbeb30c4375139a
    ghc_filesystem:8a2edd6d92ed820521d42c94d179462bf06b5ed3
    tomlplusplus:30172438cee64926dc41fdd9c11fb3ba5b2ba9de
    vst3:3ff02a8fb91f8e14f61c4e26130841b51d601575
    vst3/base:ea2bac9a109cce69ced21833fa6ff873dd6e368a
    vst3/pluginterfaces:bc5ff0f87aaa3cd28c114810f4f03c384421ad2c
    vst3/public.sdk:bbb0538535b171e805c8a8b612c2cd8a5f95738b
)

# The paths below end up in PATH and in shell files.
[[ $work == /* ]] || die "WORK must be an absolute path"
[[ $work != *[:\'\"\$\`\\]* && $work != *$'\n'* ]] || die "WORK has a character that shell files or PATH cannot take"

for tool in git meson ninja gcc unzip sha256sum realpath timeout \
    "$wine_dir/wine" "$wine_dir/wineboot" "$wine_dir/wineserver" wineg++; do
    command -v "$tool" >/dev/null || die "missing tool: $tool"
done
[[ -n ${XDG_RUNTIME_DIR:-} ]] || die "XDG_RUNTIME_DIR is not set; run this in a user session"

# Never write over an earlier run or anything else.
for output in build/yabridge-src build/yabridge-build yabridge prefix fakehome unpack \
    "plugins/vst3/Surge XT.vst3" wine-sealed env.sh check; do
    [[ ! -e $work/$output && ! -L $work/$output ]] || die "already there, remove it or use another WORK: $work/$output"
done

[[ $(git -C "$yabridge_src" rev-parse HEAD) == "$yabridge_commit" ]] || die "yabridge is not at $yabridge_commit"
[[ -z $(git -C "$yabridge_src" status --porcelain --untracked-files=no) ]] || die "the yabridge sources have local changes"
for dependency in "${dependencies[@]}"; do
    folder=$yabridge_src/subprojects/${dependency%:*}
    [[ $(git -C "$folder" rev-parse HEAD) == "${dependency#*:}" ]] || die "wrong commit in $folder"
    [[ -z $(git -C "$folder" diff HEAD --name-only --ignore-submodules) ]] || die "local changes in $folder"
done
echo "$surge_sha256  $surge_zip" | sha256sum --check --quiet || die "wrong checksum: $surge_zip"

# Build from a copy: meson patches the VST3 SDK in place.
mkdir -p "$work/build"
cp -a --reflink=auto "$yabridge_src" "$work/build/yabridge-src"
meson setup "$work/build/yabridge-build" "$work/build/yabridge-src" \
    --cross-file "$work/build/yabridge-src/cross-wine.conf" --buildtype=release \
    --wrap-mode=nodownload --force-fallback-for=asio,bitsery,function2,ghc_filesystem,tomlplusplus \
    -Dclap=false -Dbitbridge=false
ninja -C "$work/build/yabridge-build"

mkdir "$work/yabridge"
for file in libyabridge-vst3.so libyabridge-chainloader-vst3.so yabridge-host.exe yabridge-host.exe.so; do
    cp "$work/build/yabridge-build/$file" "$work/yabridge/"
done

# Every Wine call for the prefix gets a home folder of its own, so Wine links the
# user folders there. Disabled: the Mono and Gecko downloads and the menu entries.
overrides='mscoree,mshtml=;winemenubuilder.exe=d'
sealed=(env -i "PATH=$wine_dir:/usr/bin" "USER=$(id -un)" LANG=C.UTF-8 "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR"
    "HOME=$work/fakehome" "WINEPREFIX=$work/prefix" "WINEDLLOVERRIDES=$overrides")

mkdir "$work/fakehome" "$work/prefix"
# Only the wineserver of the prefix made just now.
trap 'status=$?; if ((status)); then "${sealed[@]}" wineserver -k || true; fi' EXIT
"${sealed[@]}" wineboot --init
"${sealed[@]}" wineserver -w
# Keep the overrides when somebody starts Wine on this prefix without them.
for library in mscoree mshtml winemenubuilder.exe; do
    "${sealed[@]}" wine reg add 'HKCU\Software\Wine\DllOverrides' /v "$library" /t REG_SZ /d '' /f
done
"${sealed[@]}" wineserver -w
# The Z: drive (/) stays: without it Surge XT hangs when the host creates it.

# The archive is untrusted: into a new folder, and only the VST3 bundle.
mkdir "$work/unpack"
unzip -q "$surge_zip" 'Surge XT.vst3/*' -d "$work/unpack"
vst3_dir="$work/prefix/drive_c/Program Files/Common Files/VST3"
mkdir -p "$vst3_dir"
cp -a "$work/unpack/Surge XT.vst3" "$vst3_dir/"

# The bundle yabridge expects: its chainloader under the plugin's name, next to a
# link to the Windows module. Relative link, so it stays inside WORK.
bundle="$work/plugins/vst3/Surge XT.vst3/Contents"
mkdir -p "$bundle/x86_64-linux" "$bundle/x86_64-win"
cp "$work/yabridge/libyabridge-chainloader-vst3.so" "$bundle/x86_64-linux/Surge XT.so"
ln -s "../../../../../prefix/drive_c/Program Files/Common Files/VST3/Surge XT.vst3/Contents/x86_64-win/Surge XT.vst3" \
    "$bundle/x86_64-win/Surge XT.vst3"

# yabridge starts its host through WINELOADER, which gives it the same seal.
{
    cat <<'EOF'
#!/bin/sh
# Start Wine for the bridge with its own home folder, so it does not link to the real one.
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ -z "${XAUTHORITY:-}" ] && [ -f "${HOME:-}/.Xauthority" ]; then
    export XAUTHORITY="$HOME/.Xauthority"
fi
export HOME="$here/fakehome"
export WINEPREFIX="$here/prefix"
export WINEDLLOVERRIDES="mscoree,mshtml=;winemenubuilder.exe=d"
unset XDG_DATA_HOME XDG_CONFIG_HOME XDG_CACHE_HOME XDG_STATE_HOME
EOF
    printf 'exec "%s/wine" "$@"\n' "$wine_dir"
} >"$work/wine-sealed"
chmod +x "$work/wine-sealed"

cat >"$work/env.sh" <<EOF
# Source this before starting the host.
export PATH="$work/yabridge:\$PATH"
export WINEPREFIX="$work/prefix"
export WINELOADER="$work/wine-sealed"
EOF

# Load check: do what a host does, without a window and without processing audio.
mkdir "$work/check"
cat >"$work/check/probe.c" <<'EOF'
/* Load a Linux VST3 module as a host would, list its classes and create the audio module once. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct { unsigned char cid[16]; int32_t cardinality; char category[32]; char name[64]; } ClassInfo;
typedef struct Factory Factory;
typedef struct {
    int32_t (*query_interface)(void *, const unsigned char *, void **);
    uint32_t (*add_ref)(void *);
    uint32_t (*release)(void *);
} Unknown;
typedef struct {
    Unknown unknown;
    int32_t (*get_factory_info)(Factory *, void *);
    int32_t (*count_classes)(Factory *);
    int32_t (*get_class_info)(Factory *, int32_t, ClassInfo *);
    int32_t (*create_instance)(Factory *, const unsigned char *, const unsigned char *, void **);
} FactoryVtbl;
struct Factory { const FactoryVtbl *vtbl; };

/* Steinberg::Vst::IComponent */
static const unsigned char component_iid[16] = {0xE8, 0x31, 0xFF, 0x31, 0xF2, 0xD5, 0x43, 0x01,
                                                0x92, 0x8E, 0xBB, 0xEE, 0x25, 0x69, 0x78, 0x02};

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 2) return 2;
    void *module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!module) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 1; }
    int (*entry)(void *) = (int (*)(void *))dlsym(module, "ModuleEntry");
    int (*leave)(void) = (int (*)(void))dlsym(module, "ModuleExit");
    Factory *(*get_factory)(void) = (Factory *(*)(void))dlsym(module, "GetPluginFactory");
    if (!entry || !leave || !get_factory) { fprintf(stderr, "missing VST3 entry point\n"); return 1; }
    /* The entry points return a C++ bool: only the lowest byte is defined. */
    if (!(entry(module) & 0xff)) { fprintf(stderr, "ModuleEntry failed\n"); return 1; }
    Factory *factory = get_factory();
    if (!factory) { fprintf(stderr, "no plugin factory\n"); return 1; }
    int32_t count = factory->vtbl->count_classes(factory);
    printf("classes: %d\n", count);
    int created = 0;
    for (int32_t i = 0; i < count; i++) {
        ClassInfo info;
        memset(&info, 0, sizeof info);
        if (factory->vtbl->get_class_info(factory, i, &info) != 0) return 1;
        printf("  %.64s (%.32s)\n", info.name, info.category);
        if (strncmp(info.category, "Audio Module Class", 32) == 0) {
            void *object = NULL;
            int32_t result = factory->vtbl->create_instance(factory, info.cid, component_iid, &object);
            printf("  createInstance: %d\n", result);
            if (result != 0 || !object) return 1;
            (*(const Unknown **)object)->release(object);
            created = 1;
        }
    }
    factory->vtbl->unknown.release(factory);
    leave();
    dlclose(module);
    return created ? 0 : 1;
}
EOF
gcc -std=c11 -Wall -Wextra -O1 -o "$work/check/probe" "$work/check/probe.c" -ldl
status=0
(
    . "$work/env.sh"
    env -u DISPLAY -u WAYLAND_DISPLAY timeout 120 "$work/check/probe" "$bundle/x86_64-linux/Surge XT.so"
) >"$work/check/probe.log" 2>&1 || status=$?
grep -E '^(classes:|  )' "$work/check/probe.log" || true
((status == 0)) || die "load check failed with status $status, see $work/check/probe.log"
timeout 60 "${sealed[@]}" wineserver -w

# Nothing in the prefix may lead into the home folder. Z: leads to /, see BRIDGE.md.
work_real=$(realpath -- "$work")
home_real=$(realpath -- "$HOME")
while IFS= read -r -d '' link; do
    target=$(realpath -m -- "$link")
    case $target/ in
        "$work_real"/*) ;;
        "$home_real"/*) die "link into the home folder: $link -> $target" ;;
    esac
done < <(find "$work/prefix" -type l -print0)

echo "Bridged: $work/plugins/vst3/Surge XT.vst3"
echo "Before starting the host: . $work/env.sh"
