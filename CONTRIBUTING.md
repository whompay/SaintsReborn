# Contributing

Thanks for helping out. A few ground rules:

- **Never share game files.** Do not attach, upload or link disc images, game
  files, recompiled code (`build/generated`), built executables or memory
  dumps of the game. Issues and pull requests containing them will be removed.
- **Code in this repository must be original.** Hooks may refer to game
  functions by address, but must not contain copied or recompiled game code.

## Reporting bugs

Use the bug report template. Include where in the game it happens, what you
expected, and your GPU and driver version. A screenshot you took yourself is
fine.

## Making changes

- Game-specific behaviour goes in `project/src/stubs.cpp` (function overrides)
  or `project/saintsrow_manifest.toml` (recompiler configuration).
- Changes to the SDK are a patch series in `tools/sdk015/sdk-patches`, one
  folder per topic, applied with `git am` in folder order (see
  `tools/sdk015/README.md`). To change one, commit in the SDK checkout in
  `build/rexglue-sdk` (setup leaves it on the patched commit) and export the
  topic again with `git format-patch`, then run `setup.bat`, which rebuilds the
  SDK when the series changes.
- After changing the manifest, run `setup.bat -Clean` so the code is
  regenerated.
- Keep comments short and factual: what a hook does and why it is needed.
