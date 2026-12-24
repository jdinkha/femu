# femu    <img width="308" height="154" alt="image" src="https://github.com/user-attachments/assets/632820f6-cc29-4fbf-afc4-76f148a6a2d8" />

An NES emulator written from scratch in C++17, by Jacob Dinkha and Frank Zombre

## Download (Windows)

1. Grab `femu-windows-x64.zip` from the [latest release](https://github.com/jdinkha/femu/releases/latest).
2. Unzip it anywhere (Desktop, Downloads, a USB stick...) and run `femu.exe`. Nothing to install.
3. Open a game: drag a `.nes` file onto the window, or use **Games > Browse for ROM...**. Choosing a ROMs folder lists every game in it.

femu doesn't include any games; you'll need your own `.nes` ROM files. It supports about 80 cartridge types (mappers), including NROM, MMC1-MMC5, the Konami VRC chips (with VRC6/VRC7 expansion audio), Namco 163 and Sunsoft FME-7, which covers most of the NES library. If a game uses a mapper femu doesn't support yet, it tells you which one.

**"Windows protected your PC"?** The exe isn't code-signed yet, so SmartScreen warns about it on first launch. Click **More info > Run anyway**.

### Default controls

| NES | Keyboard |
|---|---|
| D-pad | Arrow keys |
| A / B | Z / X |
| Start / Select | Enter / Right Shift |

| Action | Key |
|---|---|
| Menu / back to game | Esc |
| Fullscreen | F11 |
| Quick save / load state | F5 / F7 |

Everything is rebindable in the **Controls** and **Hotkeys** tabs.

### Where femu keeps files

- **Settings** (`femu_config.txt`, `imgui.ini`) are stored next to `femu.exe` when that folder is writable, so the whole thing stays portable. Otherwise they go to `%APPDATA%\femu\femu`.
- **Battery saves** (`.sav`) and **savestates** (`.state`) are stored next to each ROM.

## Building from source

You'll need:

- **Git**
- **CMake 3.16+**
- **A C++17 compiler** - GCC, Clang, or MSVC
- **SDL3's own build dependencies**, which vary by OS since SDL3 is built from source as a submodule rather than installed as a system package.

Clone with submodules (or update them afterward if you forgot):

```bash
git clone --recurse-submodules https://github.com/jdinkha/femu.git femu
cd femu
# If you already cloned without --recurse-submodules:
git submodule update --init --recursive
```

### Linux / macOS

```bash
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
cmake --build .
```

`-DCMAKE_BUILD_TYPE=Release` matters here - Makefile/Ninja-based builds default to no optimization otherwise, and this is a real-time emulator that needs the headroom.

### Windows (Visual Studio)

Either open the project folder directly in Visual Studio (it detects `CMakeLists.txt` and configures automatically via its built-in CMake support), or from the command line:

```powershell
mkdir build
cd build
cmake ..
cmake --build . --config Release
```

Visual Studio's generator is multi-config, so `--config Release` is required at build time (unlike the single-config Makefile/Ninja case above).

On Windows the build produces a single self-contained `femu.exe`, with SDL3 and the C++ runtime linked statically. To link SDL3 as a DLL instead, configure with `-DFEMU_STATIC=OFF`. That option defaults to OFF on Linux/macOS.

### Running from the command line

```bash
./femu                  # opens to the GUI menu - browse for a ROM from there
./femu path/to/game.nes # launches straight into that ROM
```

### FPS test

```bash
./femu --fps-test [seconds] path/to/game.nes
```

Runs the game normally (you can play it) while timing every frame, then after `seconds` (default 60), or when you close the window, prints a report and exits with 0 on pass and 1 on fail. The report covers average fps against a real NTSC NES (60.0988 fps), 1% and 0.1% low fps, slow frames, how much of each frame's 16.6 ms budget went to emulation and rendering, and the slowest frames with their likely cause. It passes if the average is within 0.1% of a real NES and the 1% low is at least 95% of it. Use a Release build, or the numbers mean little.

On Windows, femu is a windowed app, so a terminal doesn't wait for it to finish unless its output is captured. In PowerShell, pipe it: `.\femu.exe --fps-test 60 game.nes | Out-Host` (or `| Out-File report.txt`), then check `$LASTEXITCODE`. In cmd, `femu.exe --fps-test 60 game.nes > report.txt` works.

## Releasing

Every push and pull request is built by GitHub Actions (`.github/workflows/build.yml`), and the zip is attached to the run as an artifact. To publish a release:

1. Bump `project(femu VERSION x.y.z)` in `CMakeLists.txt` and commit.
2. `git tag vx.y.z && git push origin vx.y.z`

The workflow checks that the tag matches the CMake version, builds the zip, and creates the GitHub Release.

The app icon is generated from pixel art in `res/make_icon.py`. Edit the grid and run `python res/make_icon.py` to regenerate `res/femu.ico`.
