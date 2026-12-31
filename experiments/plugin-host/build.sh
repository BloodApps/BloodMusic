#!/usr/bin/env bash
# Builds build/plugin-host in the repository root. See README.md.
#
# The VST3 C header is not in the repository. It is fetched once into build/vst3api next to this
# script, or copied from the folder in VST3_C_API_DIR, and has to match the checksum below.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
commit=93a116f7c6c52a317ec3aaee9b13789068b5234e
sha256=9f2069dea71abdd49b4b3233e90c7c485f682d1130f8bfa4c51d9fbe26797b6b
header="$here/build/vst3api/vst3_c_api.h"

mkdir -p "$(dirname "$header")"
if [ -n "${VST3_C_API_DIR:-}" ]; then
  cp "$VST3_C_API_DIR/vst3_c_api.h" "$header"
elif [ ! -f "$header" ]; then
  curl -fsSL --retry 3 -o "$header" "https://raw.githubusercontent.com/steinbergmedia/vst3_c_api/$commit/vst3_c_api.h"
fi
if ! echo "$sha256  $header" | sha256sum -c --quiet; then
  echo "$header does not match the pinned commit" >&2
  rm "$header"
  exit 1
fi

blood="$("$here/../../setup.sh")/blood"
cd "$here/../.."
"$blood" build plugin_host.main -o build/plugin-host
