# The Witcher for Android

English | [Русский](README.ru.md)

An unofficial Android port of The Witcher: Enhanced Edition (2007, CD Projekt RED; GOG build). The Windows game
(`witcher.exe`) is statically recompiled from x86 to C with [recompkit](https://github.com/VinTeRuS/recompkit) and runs
natively on arm64. A small native host replaces Windows, and DXVK draws the game's Direct3D 9 through Vulkan.

**No game files are included.** You need your own copy of The Witcher: Enhanced Edition for PC.

> **Status: 0.0.10.** Tested by the author on a Pixel 6, in the prologue. The rest of the game has not been checked on a
> phone yet, so report what breaks in **Issues** and attach `witcher-native.log`.

## Requirements

- arm64 phone with Android 10 or newer and Vulkan 1.1
- About 15 GB of free storage with all languages
- Tested on Pixel 6 (Mali-G78): about 40 fps at 720p while the phone is cool, 25-30 once it is warm
- Snapdragon (Adreno): the Turnip driver is bundled; players have run the game on such phones, the author has none

## Install

1. Install the APK from **Releases**.
2. On the phone's storage make a folder named `The Witcher` (or use `Android/data/com.witcherre.game/files/game`).
3. Copy the `System` and `Data` folders of the installed game from the PC into it.
4. Next to them make a folder named `extra` with three 32-bit Microsoft DLLs from the PC:

   | File | Where it comes from |
   |---|---|
   | `d3dx9_35.dll` | DirectX 9.0c runtime, `C:\Windows\SysWOW64` |
   | `msvcr80.dll`, `msvcp80.dll` | Visual C++ 2005 runtime (x86), in the `x86_microsoft.vc80.crt_...` folder of `C:\Windows\WinSxS` |

5. Start the app, allow access to files if it asks, and tap **Check again**.

The folder should look like this:

    The Witcher/
      Data/
      System/
      extra/

The `.adv` files of the extra adventures can also lie next to `System` and `Data`; they appear under **New adventures**.

The game starts in English. Its text (10 languages) and voices (9 languages) are changed in the game's own **Options**,
on the first tab.

## Controls

| Action | Touch |
|---|---|
| Move | Stick on the left |
| Camera | Drag anywhere else, also from a held button |
| Use, talk, pick up | Tap the object |
| Attack | Turn the camera to the enemy; red corners in the centre mean the blow will reach |
| Combo | Hold **Attack**, or tap it each time it lights up |
| Swords and styles | **Sword** wheel: steel for people, silver for monsters; Strong, Fast, Group |
| Signs | Choose one in the **Signs** wheel, then tap **Sign** |
| Potions | The belt's three quick slots |
| Dodge | Jumps where the stick points |
| Map, hero | Tap the minimap or the wolf medallion |

A gamepad works too, in the game and in most menus:

| Button | Action |
|---|---|
| RT or A | Attack |
| X, Y | Fast style, strong style |
| B | Dodge |
| LT, hold LB | Cast the sign, choose a sign |
| Hold RB | Swords and styles |
| D-pad left, right | Steel sword, silver sword |
| D-pad down, up | Potions, pause |
| Select | Map; hold it for the hero's panels and the quick save |
| L3, R3 | Show items, turn round |
| Start | Menu |

In menus the d-pad jumps from item to item.

The gear button opens the settings: resolution, FPS limit, texture detail, text size, button size and opacity, camera
speed, gyro camera, aim help, overheat guard, battery saver, graphics driver and more. Every button can be moved and
resized. The app's own screens are in English, Russian and Ukrainian.

## Known problems

- The phone gets warm within minutes, and the overheat guard then limits the game to 30 fps. Heavy places run at 23-27.
- Short stutters, and stalls of a second or two while an area loads.
- The game refuses to save during fights and scripted scenes, and the quick save gives no message then. Check that the
  save is in the list before you quit.
- Keep a few GB of storage free: on a full disk the game can lose the save it is overwriting.
- Some of the game's own icons and text are still small on a phone screen.

## How it works

- `witcher.exe` and eight libraries (Miles, Bink, D3DX and others) are recompiled to C ahead of time; no x86 code is
  emulated while playing.
- Direct3D 9 calls run on their own thread, and some of the heaviest engine functions have native versions.
- The app picks the Vulkan driver, the DXVK version (2.x, 1.10 or 1.9) and the CPU build that suit the phone.

| Folder | Contents |
|---|---|
| `src/native/` | The host: Win32, C runtime, Direct3D 9, input, sound, native versions of engine functions |
| `android/` | The app, touch controls, DXVK patches, APK packaging |
| `tools/recomp/`, `re/` | Recompiler settings and function lists |
| `tools/` | Regeneration, debugging and profiling scripts |
| `tests/` | Tests of the host |

## Building

Linux. Needs Python 3 with `capstone` and `pefile`, `gcc`, `rsync`, SDL2, a native DXVK build and the game's own files.
For Android also the SDK, NDK 28 and Android builds of SDL2 and DXVK.

`recompkit` (branch `arm-codegen`) must lie next to this repository; `third_party/recompkit` links to it.

    tools/regen.sh                             # witcher.exe -> build/recomp/all
    tools/regen_extra.sh                       # the libraries -> build/recomp/<name>
    make -C src/native                         # desktop: build/native/witcher-native
    make -C src/native PLATFORM=android        # phone: build/android/arm64-v8a/libmain.so
    android/build-apk.sh                       # build/apk/witcher.apk

Default paths are those of the author's machine. Override them with `WITCHERRE_EXE` (path to `witcher.exe`),
`WITCHERRE_EXTRA_DIR` (the libraries), `WITCHERRE_ICONS` (the game folder, for the app icon), and `DXVK=`, `DEPS=`,
`NDK=` for make; `android/build-apk.sh` lists its own at the top. The expected `witcher.exe` is the one in
`re/target.sha256`.

The desktop build runs with the game folder as its argument:

    build/native/witcher-native "<folder with System and Data>"

## Legal

This repository contains no code or data from The Witcher. The Witcher is a trademark of CD PROJEKT S.A.; this port is
not affiliated with or endorsed by CD PROJEKT RED.
