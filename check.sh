#!/usr/bin/env bash
# Runs every check, the same way in CI and by hand.
set -euo pipefail
cd "$(dirname "$0")"
PATH="$(./setup.sh):$PATH"

# The workspace first: the checks of the single files below then reuse its results, which is much faster.
blood check
# Blood silently skips files outside the packages in `members`, unless they are named.
while IFS= read -r file; do
  blood check "${file#./}" </dev/null >/dev/null || { echo "${file#./} has an error or is in no package of workspace.blood" >&2; exit 1; }
done < <(find . -path ./build -prune -o -name '*.blood' ! -name package.blood ! -name workspace.blood -print)
# A package without its own `caps` gets every right.
while IFS= read -r manifest; do
  grep -q '^    caps:' "$manifest" || { echo "${manifest#./} has no caps" >&2; exit 1; }
done < <(find . -path ./build -prune -o -name package.blood -print)
blood lint
# experiments/audio-exchange links PipeWire, which only Linux has.
if [ "$(uname -s)" = Linux ]; then
  blood test
  blood build audio_exchange.main -o build/audio-exchange
else
  echo "Skipping the tests and the build of experiments/audio-exchange: Linux only" >&2
  blood test app
  # The part of the plugin host without C code.
  blood test experiments/plugin-host/core
fi
# Only a build links the program.
blood build app.main -o build/bloodmusic
echo "All checks passed"
