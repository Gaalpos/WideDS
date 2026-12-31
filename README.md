# WideDS

A Nintendo DS emulator that plays games on **one screen in true 16:9 (or 4:3), without stretching**. The extra width is not a zoom or a crop: the emulator renders more of the game world.

WideDS is an unofficial fork of [melonDS](https://github.com/melonDS-emu/melonDS), which does all the actual DS emulation. It is not affiliated with or supported by the melonDS team or Nintendo.

It comes in two forms:

- **A libretro core**, for RetroArch and other emulator programs on Android, Linux and Windows. Get it from the [releases](https://github.com/Gaalpos/WideDS/releases), and see [its guide](src/frontend/libretro/README.md) for using it or including it in your own program.
- **A program for Windows**, also in the [releases](https://github.com/Gaalpos/WideDS/releases) and described below.

See [COMPATIBILITY.md](COMPATIBILITY.md) for the games that have been tried.

## How it works

- The 3D view is widened from 256x192 to 342x192, at a higher internal resolution. The center matches the original picture.
- The second screen becomes an overlay while playing, and sits next to the main screen in menus. If a screen is empty, it isn't shown.
- A small profile per game moves the HUD to the edges and tells the game's own camera about the wider view, so objects don't pop in at the sides. Games without a profile use an automatic mode, which works well for many 3D games.
- Games drawn in 2D have no extra world to show, so both screens are placed next to each other.

## The Windows program

You need 64-bit Windows 10 or 11 and a graphics driver with OpenGL 4.3. Download `WideDS-program-windows-x86_64` from the [releases](https://github.com/Gaalpos/WideDS/releases), extract it into a folder of its own, open `WideDS.exe` and choose a game. The program isn't signed, so Windows may show a warning the first time.

Saves go in the `data` folder next to `WideDS.exe`, so keep that folder when you update.

No games are included. Use dumps of cartridges you own.

### Building it

You need Visual Studio with the C++ desktop tools (including CMake).

```
tools-wide\build.bat
```

The program is written to `WideDS\WideDS.exe`.

### Controls

| Key | Action |
|---|---|
| Arrows, `X` / `Z` / `S` / `A` | D-pad, A / B / X / Y |
| `Q` / `W`, `Enter`, right `Shift` | L / R, Start, Select |
| Mouse on the second screen | Touch |
| `Tab` | Second screen: small, large, off, or shown alone |
| `F1` | Switch between 16:9 and 4:3 |
| `F5` / `F7` | Save / load state |
| `F11` | Fullscreen |

Xbox-style controllers are supported in the code, but haven't been tested yet. Start with `--mute` to turn the sound off.

## Limitations

- No multiplayer, Wi-Fi or microphone.
- Save states are not compatible with melonDS.
- When a game spreads its world over both screens, only one of them is shown large.

## About the changes

The WideDS changes were written with the help of AI (Claude). melonDS does not accept AI contributions, so **please don't submit code from this fork to melonDS, and don't report WideDS problems there**.

## License

GPLv3 or later, the same as melonDS. See [LICENSE](LICENSE). The original README is kept in [README-melonDS.md](README-melonDS.md).
