# koa_pak_hook

A `dinput8.dll` proxy + inline hook scaffold for `koa.exe` that injects additional pak mounts using a user-defined load order file.

## What it hooks

- Mount function at `RVA 0x00C54D20` (VA `0x01054D20` with image base `0x00400000`) for the current KOA build.
- On the first mount trigger (`/data/patch_0.pak` or `/dlcdata/dlc_mit_0.pak` at `/gamebuild`), it mounts all entries from `mods/load_order.txt`.

## Manifest format

`mods/load_order.txt` lines:

`priority;mount_point;pak_path;flags`

Example:

`100;/gamebuild;/mods/core_fix.pak;-2`

`110;/sound;/mods/core_fix.pak;-2`

- Lower `priority` mounts first.
- `flags` is optional, default is `-2`.

## Build

This is a 32-bit Windows DLL project.

### With MinGW-w64 (example)

```bash
cmake -S koa_pak_hook -B build-koahook -G Ninja \
  -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_C_COMPILER=i686-w64-mingw32-gcc \
  -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++
cmake --build build-koahook
```

Output should be `build-koahook/dinput8.dll`.

## Install

1. Copy `dinput8.dll` to the same directory as `koa.exe`.
2. Create `mods/load_order.txt` beside `koa.exe` (or copy `koa_pak_hook/config/load_order.txt` there).
3. Launch the game.

Log output is written to:

`mods/koa_pak_hook.log`

## Important notes

- This hook is address-based for your current binary and may break after game updates.
- If another mod already provides `dinput8.dll`, you'll need to chain/proxy manually.
- The game must load `dinput8.dll` from the game directory for this to work.
