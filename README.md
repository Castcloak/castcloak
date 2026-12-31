# Castcloak

Streaming software for Windows that checks each video frame for wallet recovery words and keys before it goes out.
It is a fork of [OBS Studio](https://github.com/obsproject/obs-studio) 33.1 and is not affiliated with the OBS Project.

- Download and limits: https://castcloak.github.io
- The program that reads the frames: https://github.com/Castcloak/castcloak-scan
- What the fork adds to OBS Studio: `libobs/obs-guard.c` (delay and protection screen), `frontend/utility/Simulcast.cpp`, `frontend/utility/ChatHub.cpp`, `frontend/widgets/OBSBasic_Crypto.cpp`, `frontend/utility/UpdateThread.cpp`

Build it like OBS Studio (`cmake --preset windows-x64`), then copy `castcloak-scan.exe` next to `obs64.exe`. Without it the app only
sends the protection screen. `build-aux/package-windows.ps1` makes the installer and `build-aux/make-update-list.py` signs an update.

Never post recovery words or keys in an issue, not even in a screenshot.

License: GNU GPL version 2 or later, see `COPYING`. The original readme is in `README-OBS.rst`.
