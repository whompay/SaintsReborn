# Contributing

Thanks for helping out. A few ground rules:

- **Never share game files.** Do not attach, upload or link disc images, game
  files, recompiled code (`project/generated`), built executables or memory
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
  folder per topic, applied with `git am` in folder order. Setup leaves the SDK
  checkout `build/rexglue-sdk` on branch `saints-reborn/sdk` with one commit per
  patch. To change a topic, commit there and export that topic's commits again,
  e.g. `git -C build/rexglue-sdk format-patch -o ..\..\tools\sdk015\sdk-patches\10-small <first>^..<last>`,
  then run `setup.bat`, which rebuilds the SDK when the series changes.
- After changing the manifest, run `setup.bat`: the game build recompiles
  `default.xex` by itself when the manifest changes.
- Keep comments short and factual: what a hook does and why it is needed.
