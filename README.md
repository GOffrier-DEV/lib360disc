# lib360disc

An optical-media SDK for Xbox 360 dashboards and homebrew. Use the feature
archives you need for drive and disc metadata, DVD and audio CD playback,
FLAC/WAV extraction, or online CD lookup. Hosts can supply their own video
and PCM outputs; the native outputs and stock XUI overlays are optional.

The standalone player lives in [360DVD](https://github.com/GOffrier-DEV/360DVD).

## Build

```sh
git clone --recurse-submodules https://github.com/GOffrier-DEV/lib360disc.git
```

Build with RXDK 360 and the Xbox 360 MSBuild integration. For playback and
extraction, build [FFmpeg for RXDK](docs/ffmpeg-rxdk.md) from WSL:

```sh
bash tools/configure-ffmpeg-rxdk.sh --xbox-altivec
make -C build/ffmpeg-rxdk-altivec -j8
```

Then run from PowerShell:

```powershell
.\build.ps1 -DiscInfo
.\build.ps1 -CdExtractOnly
.\build.ps1 -CdPlaybackExample -DvdExamples -PackageSdk
```

The last command stages the Release SDK under `build\sdk\Release`. See the
[SDK guide](docs/SDK.md) for feature link dependencies, examples, and the
legacy playback archive. The [progress log](docs/LIBRARY_PROGRESS.md) records
the hardware validation status.

## Dependencies

The repo pins [libdvdnav](https://github.com/GOffrier-DEV/libdvdnav) and
[libdvdread](https://github.com/GOffrier-DEV/libdvdread) with the Xbox changes,
and uses upstream [libdvdcss](https://code.videolan.org/videolan/libdvdcss),
[FFmpeg](https://github.com/FFmpeg/FFmpeg), and
[BearSSL](https://www.bearssl.org/gitweb/?p=BearSSL) as submodules.
