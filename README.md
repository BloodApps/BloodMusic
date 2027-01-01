# BloodMusic

BloodMusic is a desktop music app to make beats, layer samples, play VST3 and CLAP plugins and mix a whole song, built in Blood.

## State

Planned and designed, not built yet. There is nothing to install or run. The plan and the approved screens are in [docs/PLAN.md](docs/PLAN.md).

The two folders in [`experiments/`](experiments) are throwaway tests for the plan: the data exchange with the audio thread, and a small VST3 host. The program in `app/` only prints its name.

## Systems

Linux with PipeWire first, later Windows, and macOS 15 or newer on Apple Silicon.

## Website

[`site/`](site) holds the texts and pictures of the website, in English and German, at [bloodmusic.bloodapps.org](https://bloodmusic.bloodapps.org/). Every push to `main` publishes it. The layout comes from the template of [BloodTheme](https://github.com/BloodApps/BloodTheme/tree/main/web). Build it with `sh site/build.sh`, then look at it with `python3 -m http.server -d _site`.

## Contributing and security

See [CONTRIBUTING.md](CONTRIBUTING.md) and [SECURITY.md](SECURITY.md). Licensed under the [MIT License](LICENSE).
