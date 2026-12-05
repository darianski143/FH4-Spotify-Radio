# spotify-radio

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
  `spotify-radio/fh4-station.txt` next to `version.dll`.
- Copy `version.dll` (plus the `spotify-radio` folder) into the FH4 folder,
  e.g. `steamapps/common/ForzaHorizon4`. FH4 loads it through `libcef.dll`;
  the bridge only starts inside `ForzaHorizon4.exe`, not the CEF helpers.
- Vehicle speed (Night Runners) comes from Data Out, as on FH5: enable
  Settings > HUD and Gameplay > Data Out, IP `127.0.0.1`, port `5300`.
- Runtime radio logo, startup station nudge and the race restart/stinger menu
  heuristics are not available on FH4 and stay disabled.

## Status

The final public snapshot was build-checked from a clean repository. Runtime
compatibility still depends on the game build and must be verified manually.
Issues and pull requests may not receive a response.

## License

GPL-3.0-only. See `LICENSE` and `THIRD_PARTY_NOTICES.md` for contributor and
third-party terms.

Copyright (c) 2026 matkhl.
