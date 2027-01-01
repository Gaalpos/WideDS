# WideDS as a libretro core

This is WideDS for RetroArch and any other program that uses [libretro](https://www.libretro.com/) cores: Nintendo DS games on one screen in true 16:9 or 4:3, without stretching.

Ready-made cores for Android (arm64), Linux (x86_64, arm64) and Windows (x86_64) are in the [releases](https://github.com/Gaalpos/WideDS/releases).

## What it needs

- A frontend with hardware rendering: OpenGL 3.3 core, or OpenGL ES 3.2. OpenGL ES 3.0 and 3.1 also work if the driver has `draw_buffers_indexed` and `texture_border_clamp`. There is no software or Vulkan renderer.
- No BIOS files.

It has save memory, save states, cheats (Action Replay codes), memory maps and core options (version 2). It has no Wi-Fi, no multiplayer and no DSi mode.

## Using it in RetroArch

1. Copy `wideds_libretro.dll` / `.so` to RetroArch's `cores` folder and `wideds_libretro.info` to its `info` folder. On Android, use *Load Core → Install or Restore a Core*.
2. Set the video driver to `gl` or `glcore`.

RetroArch itself hasn't been tried yet; the core has been tested with a small libretro host (`coretest`).

## Options

| Option | Values | |
|---|---|---|
| `wideds_aspect` | `16:9`, `4:3` | Picture shape |
| `wideds_resolution` | `1` `2` `3` `4` `5` `6` `8` | Internal resolution, as a multiple of the DS's |
| `wideds_second_screen` | `corner`, `large`, `off`, `touch` | The other screen while playing. `touch` shows it alone |
| `wideds_second_screen_opacity` | percent | |
| `wideds_place` | `auto`, `top_right`, `right`, `bottom_right`, `bottom`, `bottom_left`, `left`, `top_left`, `top` | Where the small second screen goes |
| `wideds_size` | `auto` or percent of the height | Its size when small |
| `wideds_elements_left`, `wideds_elements_right` | `auto`, `edge`, `inside` | Elements of 3D games: at the edge of the wide picture, or where the game puts them |
| `wideds_jit` | `enabled`, `disabled` | Fast CPU emulation, after a restart of the game |

## Buttons

| RetroPad | Nintendo DS |
|---|---|
| D-pad or left stick, A, B, X, Y, L, R, Start, Select | The same |
| L2 | Second screen: corner, large, off, alone |
| Right stick + R2 | Move the pointer, touch |
| L3 | Blow into the microphone |
| Touchscreen or mouse pointer | Touch, wherever the touch screen is in the picture |

## Building

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_QT_SDL=OFF -DENABLE_GDBSTUB=OFF -DBUILD_LIBRETRO=ON
cmake --build build
```

The core is written to `build/`. There are no submodules and nothing is downloaded. GCC and Clang builds have the JIT; Visual Studio builds don't, so they are slower.

For Android, add the NDK's toolchain file (API 26 or later):

```
-DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=26
```

To test a build, add `-DBUILD_CORETEST=ON` and run `python3 tools-wide/test_core.py build/coretest build/wideds_libretro.so`. It makes its own small DS program, so no game is needed.

## Including it in another program

Nothing special is needed beyond a normal libretro frontend with `RETRO_ENVIRONMENT_SET_HW_RENDER`. Worth knowing:

- The picture's size changes when `wideds_aspect` or `wideds_resolution` changes. The core reports it with `SET_SYSTEM_AV_INFO`, with `max_width` / `max_height` equal to the new size.
- `aspect_ratio` is always the picture's real shape. Don't stretch it, and don't split the picture into two DS screens: the core has already arranged them.
- A save state is about 21 MB, which matters for rewind.
- WideDS is GPLv3 or later. A program that ships it has to follow that license for the core, including offering its source.

### Deckard

Deckard builds its cores from source, so WideDS can be added next to melonDS DS:

1. `git submodule add https://github.com/Gaalpos/WideDS native/cores/WideDS`
2. In `native/build-cores.sh`, add `"wideds WideDS"` to `CORES`, and this function:

   ```bash
   # Nintendo DS on one screen in true 16:9 (a melonDS fork), on OpenGL ES 3.2.
   build_wideds() {
     local b="$SRC/WideDS/build-android"
     "$CMAKE" -S "$SRC/WideDS" -B "$b" -G Ninja -DCMAKE_MAKE_PROGRAM="$(dirname "$CMAKE")/ninja" \
       -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
       -DANDROID_ABI=$ABI -DANDROID_PLATFORM=$API -DCMAKE_BUILD_TYPE=Release \
       -DBUILD_QT_SDL=OFF -DENABLE_GDBSTUB=OFF -DBUILD_LIBRETRO=ON >&2
     "$CMAKE" --build "$b" --target wideds_libretro -j"$JOBS" >&2
     echo "$b/wideds_libretro_android.so"
   }
   ```
3. In `BuiltInCores.kt`, add `val wideds = BuiltInCore("wideds", "WideDS", "GPL-3.0", "Nintendo DS")` and put it in `all`.
4. In `Emulators.kt`, add `builtIn(app.deckard.player.BuiltInCores.wideds)` to `"nds"`.

These steps haven't been tried in Deckard yet.

## About the changes

Like the rest of WideDS, this core was written with the help of AI (Claude). Please report its problems [here](https://github.com/Gaalpos/WideDS/issues), not to melonDS or libretro.
