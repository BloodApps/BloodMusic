# Contributing

The [guidelines of BloodApps](https://github.com/BloodApps/BloodApps.github.io/blob/main/GUIDELINES.md) hold here.

- Everything in this repository is in English.
- Code is written in [Blood](https://blood-lang.org/). Themes and shared components come from [BloodTheme](https://github.com/BloodApps/BloodTheme).
- Run `./check.sh` before every pull request. It installs the pinned Blood version into `build/`, then checks, lints, tests and builds; CI runs the same script. It needs x86-64 Linux, a Mac with Apple Silicon or Git Bash on x86-64 Windows, and Clang 16 or newer. On Linux it also needs the PipeWire development files (`libpipewire` on Arch, `libpipewire-0.3-dev` on Ubuntu); on other systems it skips `experiments/audio-exchange`. So far it is only run on Linux.
- The interface speaks at least English and German.
- Once per clone, run `sh .githooks/install.sh`. The hooks check the commit format and look for private data before every push.
- Commits and pull request titles follow [Conventional Commits](https://www.conventionalcommits.org/en/v1.0.0/). Keep pull requests small. They are merged with squash. A pull request is merged only after the maintainer's OK, even when every check is green. After that OK, the maintainer or the agent may squash-merge, once CI is green.
- Never put project files, samples, lists of installed plugins or presets of a real user into the repository, an issue or a pull request. Tests use invented data.
