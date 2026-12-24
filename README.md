# witcher-re

Android port of The Witcher: Enhanced Edition (GOG): `witcher.exe` recompiled from x86 to C, a native host in place of Windows, DXVK for Direct3D 9.

No game files are included; your own copy of the game is needed.

- `src/native` - the host: Win32, CRT, Direct3D 9, input, sound
- `android` - the app, touch controls, DXVK patches, `build-apk.sh`
- `tools/recomp`, `re` - recompiler config and function lists
- `third_party/recompkit` - link to a `recompkit` checkout next to this repository (branch `arm-codegen` for the phone build)

The generated C goes to `build/` and is not committed.
