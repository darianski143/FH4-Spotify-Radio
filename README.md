# spotify-radio

> **Forza Horizon 4 fork:** https://github.com/darianski143/FH4-Spotify-Radio
> Based on [matkhl/FH6-Spotify-Radio](https://github.com/matkhl/FH6-Spotify-Radio).
> Adds Forza Horizon 4 support (see [Forza Horizon 4](#forza-horizon-4)) and a
> Spotify thin client for developer-app logins (see
> [Spotify thin client](#spotify-thin-client-developer-app)).
>
> **Download:** [latest release](https://github.com/darianski143/FH4-Spotify-Radio/releases/latest)
> (prebuilt `dinput8.dll` + `spotify-radio` folder, install steps in `INSTALL.txt`).

An unofficial source-only Forza Horizon 4/5/6 mod that replaces the Streamer
Mode radio audio path with Spotify Connect, AirPlay, local files, or internet
radio. Playback is controlled from a LAN web interface.

The LAN control API has no authentication. Run it only on a trusted local
network and do not expose its port to the internet.

This repository is published as an archival, unmaintained release. It is not
affiliated with Microsoft, Playground Games, Spotify, or Apple. Game updates
can invalidate build-specific integration points. Use it at your own risk.

## Build

Requirements: Windows 10/11, Visual Studio 2022 with the v143 C++ toolset,
Windows SDK, Node.js, and clean Release/x64 builds of:

- [librespotclib](https://github.com/matkhl/librespotclib)
- [airplayclib](https://github.com/matkhl/airplayclib)

The mod links both libraries statically. Build all three projects with the v143
toolset and the static multithreaded runtime (`/MT`); mixing CRT variants is not
supported.

The easiest manual Visual Studio setup is:

1. Open and build `librespotclib.sln` in `Release|x64`.
2. Open and build `airplayclib.sln` in `Release|x64`.
3. Copy the resulting public headers and static libraries into this repository:

```text
librespotclib/include/librespotc/librespotc.h -> bridge/vendor/librespotc/librespotc.h
librespotclib/bin/librespotc.lib               -> bridge/vendor/lib/librespotc.lib
airplayclib/include/airplayc/airplayc.h        -> bridge/vendor/airplayc/airplayc.h
airplayclib/bin/airplayc.lib                   -> bridge/vendor/lib/airplayc.lib
```

Those destination directories are present in a clean checkout and already
configured as include and library search paths. The copied headers and binaries
remain ignored by Git.

If all three repositories are cloned side by side under the same parent
directory, copying is unnecessary: the project also searches the two library
repositories' `include` and `bin` directories by default. Arbitrary layouts can
use `LibrespotcRoot` and `AirplaycRoot` overrides.

```powershell
cd bridge/ui
npm ci
npm run build

cd ../..
msbuild bridge/bridge.sln /m /p:Configuration=Release /p:Platform=x64 `
  /p:LibrespotcRoot=C:\path\to\librespotclib `
  /p:AirplaycRoot=C:\path\to\airplayclib
```

Each overridden root must contain the library's public `include` directory and
a Release/x64 static library in `bin` (`librespotc.lib` or `airplayc.lib`). For
nonstandard output directories, also set `LibrespotcLibDir` or
`AirplaycLibDir`.

The DLL is written to `bridge/bin/version.dll`. No compiled dependencies or
game files are included in this source repository.

## Forza Horizon 4

FH4 (Steam build 1.478.564.0) is supported in media-free mode. Differences:

- FH4 has no "Streamer Mode" radio station (it is only a settings toggle), so
  the mod takes over a regular station. Default: **Timeless FM**. To pick a
  different one, put its exact in-game name on the first line of
  `spotify-radio/fh4-station.txt` in the game folder.
- FH4 never loads `version.dll` from the game folder (system DLLs pull the
  System32 copy first), so copy `bridge/bin/version.dll` into the FH4 folder
  (e.g. `steamapps/common/ForzaHorizon4`) **renamed to `dinput8.dll`**, plus
  the `spotify-radio` folder. The same binary forwards both DLLs' exports.
  The bridge only starts inside `ForzaHorizon4.exe`, not the CEF helpers.
- Vehicle speed (Night Runners) comes from Data Out, as on FH5: enable
  Settings > HUD and Gameplay > Data Out, IP `127.0.0.1`, port `5300`.
- Runtime radio logo, startup station nudge and the race restart/stinger menu
  heuristics are not available on FH4 and stay disabled.

## Spotify thin client (developer app)

If librespot playback fails (for example `AES_KEY_ERROR` from Spotify's
audio key service), register your own app at developer.spotify.com and paste
its Client ID in the web UI (Spotify > Developer app). With a custom Client ID
the bridge stops using librespot and runs Spotify's official **Web Playback
SDK** in a hidden WebView2 instead:

- Developer app settings: redirect URI `http://127.0.0.1:8103/login`, APIs
  "Web API" and "Web Playback SDK", and your Spotify account added under
  User Management (development mode). Spotify Premium is required.
- Log in with Spotify from the web UI, then pick the "FH4 Radio" (or FH5/FH6)
  device in Spotify Connect.
- Needs the Microsoft Edge WebView2 Runtime (preinstalled on Windows 11) and
  `spotify-radio/WebView2Loader.dll` (from `bridge/vendor/wv2`).
- Audio is captured with WASAPI process loopback from the WebView2 process
  tree only and fed into the radio station. The browser's own output is
  attenuated (-60 dB) through its audio session volume and boosted back in
  the capture. `spotify-radio/thin-audio.txt` overrides this: `attenuate -40`,
  `mute`, or `none`.
- Audio enhancement APOs (Nahimic, Sonic Studio, "Audio enhancements") can
  gate very quiet streams. The log warns when NahimicService runs and when
  Spotify plays but nothing is captured; the attenuation is then relaxed in
  steps. If the radio stays silent, turn audio enhancements off for the
  output device.
- Log lines are prefixed `[thin]` in `spotify-radio.log`.

## Status

The final public snapshot was build-checked from a clean repository. Runtime
compatibility still depends on the game build and must be verified manually.
Issues and pull requests may not receive a response.

## License

GPL-3.0-only. See `LICENSE` and `THIRD_PARTY_NOTICES.md` for contributor and
third-party terms.

Copyright (c) 2026 matkhl.
