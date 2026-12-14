# SpatialDesk plugin for VLC

Source code of the VLC 3.0 plugin (`libspatialdesk_plugin.dll`) that SpatialDesk
for Windows installs. It is free software under the GNU Lesser General Public
License 2.1 or later (see [COPYING](COPYING)), because VLC modules link VLC's
`libvlccore`.

The plugin has two modules:

- **"SpatialDesk" control interface** (VLC: Preferences > Interface > Control
  interfaces > SpatialDesk). When VLC plays a local 360° or 180° movie, it
  offers the file to the SpatialDesk host on the same PC, which plays it on
  Apple Vision Pro. Play, pause, seek and rate stay in sync both ways, and VLC
  mutes itself while the headset plays. Flat videos are ignored. It talks to
  the host only over loopback HTTP (`127.0.0.1`, option `spatialdesk-port`,
  default 19842).
- **"spatialdesk" video filter** (development): exports one decoded frame and
  the video's projection metadata to `%TEMP%\spatialdesk-vlc`.

## Build

Needs Visual Studio with the C++ desktop workload, CMake 3.25 or later, and the
VLC 3.0.24 SDK: the `sdk` folder of VideoLAN's `vlc-3.0.24-win64.7z`.

```powershell
cmake -S . -B build -A x64 "-DVLC_SDK=C:\path\to\vlc-3.0.24\sdk"
cmake --build build --config Release
```

Copy `build\Release\libspatialdesk_plugin.dll` to VLC's `plugins\control`
folder, run VLC's `vlc-cache-gen.exe` on its `plugins` folder, and turn on the
interface with `extraintf=spatialdesk` in VLC's settings (or the Preferences
page above).

## Relationship to SpatialDesk

These files are the same as the plugin in SpatialDesk's own source tree, and
each SpatialDesk release checks that they match before it is built. SpatialDesk
itself is proprietary software of Max Power IT, LLC; only this plugin is
published here.

Copyright (C) 2026 Max Power IT, LLC
