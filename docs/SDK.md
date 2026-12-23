# lib360disc SDK integration

The libraries target Xbox 360 RXDK Clang in XDK-header mode. Use the same
configuration (Debug or Release), C++ runtime, FFmpeg build and compiler
helpers as the examples. Public functions return HRESULT-compatible
`disc360_result` values; `S_FALSE` is meaningful where documented.

## Build

Run from the source root:

```powershell
.\build.ps1 -CdExtractOnly
.\build.ps1 -DiscInfo
.\build.ps1 -PlaybackLibrary -CdPlaybackExample -DvdExamples -PackageSdk
```

`-CdExtractOnly` builds the drive and extractor archives and
`cd-extract-smoke.xex`. It needs the RXDK FFmpeg build with FLAC encoder and
FLAC/WAV muxer support. It does not compile the DVD, XUI or BearSSL sources.
The smoke app explicitly links and installs the separate XAM eject patch
so it can observe eject during a rip. The extractor archive itself does not
link XAM patching.
`-DiscInfo` builds drive, CDDA, XAM, DVD metadata, and DVD navigation without
FFmpeg or BearSSL.
Pass `-Configuration Debug` to each command for Debug artifacts.

`-PackageSdk` stages public headers, lib360disc archives, example sources and
the project license in `build\sdk\<Configuration>`. Third-party dependencies
and Xbox SDK imports come from the build environment. The stock XUI
archive is available in the local build output and is excluded from the
staged package because it embeds stock artwork and interface resources.
See `docs/dependencies.md` in the source tree for dependency sources; review
their redistribution terms before distributing a linked application.

## Link dependencies

Archives are in `build\<Configuration>`. Prefix the names in the table
with `lib360disc-` and append `.a`. All targets need the normal RXDK/XDK
runtime and kernel imports; FFmpeg targets also use the RXDK ABI helpers
created by `build.ps1`.

| Feature | Archive | Additional dependencies |
|---|---|---|
| Drive, TOC, raw CDDA and tray/media watcher | `drive` | Xbox system notification APIs for the watcher |
| CD playback with a host mixer | `cdda` | `drive`; use `disc360_cdda_open_with_output()` |
| CD playback with stock XAudio2 | `cdda` | `drive`, `xaudio2.lib`; use `disc360_cdda_open()` |
| Artwork, metadata and AccurateRip lookup | `cd-lookup` | BearSSL, FFmpeg `avutil`, `xnet.lib`; no optical drive handle |
| FLAC, WAV or Opus extraction | `cd-extract` | `drive`, FFmpeg `avformat`, `avcodec`, `swresample`, `avutil` |
| DVD metadata | `dvd-info` | `drive`, configuration-matched `libdvd360.a` |
| DVD VM and program stream reads | `dvd-nav` | `drive`, configuration-matched `libdvd360.a`; no FFmpeg |
| Decoded DVD frames and PCM | `dvd-decode` | `dvd-nav` and its dependencies; FFmpeg `avformat`, `avcodec`, `avfilter`, `swresample`, `avutil` |
| D3D9 video output | `d3d9` | `dvd-decode`, configuration-matched D3D9 and D3DX9 imports |
| XAudio2 PCM output | `xaudio2` | `xaudio2.lib`; can be passed to either CD or DVD playback |
| Original DVD session open with D3D9 and XAudio2 | `dvd-native` | `d3d9`, `xaudio2` and their dependencies |
| Stock CD/DVD panels and DVD overlay drawing | `xui-osd` | Configuration-matched XUI, D3D9 and D3DX9 imports. Session overlay drawing also needs `dvd-decode` and a D3D9 session. |
| Explicit XAM eject compatibility | `xam` | Opt-in, independent of playback and extraction |

`libdvd360playback.a` is still provided for older consumers. New code can
link just the listed feature archives. Use normal archive member selection
rather than force-loading every member of compatibility archives.

## Integration patterns

- **Open a previously identified CD:** Read the physical TOC on a worker, then
  pass that snapshot to `disc360_cdda_open_checked()`. It re-reads the TOC
  on the playback handle before starting audio and reports a media change
  if the TOC differs. While you own the drive and before playback, you can
  optionally read lead-in CD-TEXT, a media catalog number or an ISRC with the
  `disc360_drive_read_cd_*` functions. Missing or unsupported metadata does
  not change whether the disc can play.
- **Rip a CD:** Read a TOC with `drive.h`, close playback, and open a job
  with `disc360_cd_extract_open()` or `disc360_cd_extract_open_plan()`.
  The plan chooses FLAC, PCM WAV or Ogg Opus and can list physical audio track
  numbers and destination basenames. Use `disc360_drive_cd_read_offset()`
  for the compiled drive/firmware offset. Track reports are in extraction order
  and include the original audio TOC index, applied offset, and checksums.
  Online verification is optional: compare a report against the lookup
  for that TOC using `disc360_cd_extract_verify_track()`. A downloaded
  database record with zero confidence is distinct from no record.
- **Drive changes:** Poll `disc360_media_watch_poll()` in the host loop. A
  generation change invalidates previous TOC and metadata snapshots, so
  close the old operation and reopen after the tray settles. The watcher
  exposes physical tray state, presence, and raw notification. CD playback
  and extraction workers check for changes; DVD sessions check on update. A
  replacement is detectable even when presence remains true if the system
  delivers a tray notification; polling alone cannot guarantee that.
  On builds where XAM exits the title on eject, opt in at host startup with
  `disc360_xam_install_eject_patch()` from `xam.h`. `disc-info` and the CD
  and DVD playback/rip smoke apps log the result.
- **Host-owned output:** Open DVD playback with
  `disc360_dvd_session_open_sinks()` and call `disc360_dvd_session_update()`
  on your render thread. YUV planes are borrowed during the video callback.
  Pass your mixer through `disc360_pcm_output` for DVD (48 kHz) or CD
  (44.1 kHz). Both use signed 16-bit native-endian stereo. The mixer must
  start paused, report consumed frames and queued buffers, and release
  outstanding PCM storage before its close callback returns. A host may
  still use the D3D9 adapter by calling `disc360_dvd_session_open_d3d()`.
- **DVD navigation only:** `dvd_nav.h` exposes the authored VM and
  program stream bytes. `S_FALSE` at a read can be a WAIT, still, or end.
  After draining the preceding program data, acknowledge WAIT explicitly.
  Repeat A–B relies on the presented video timestamp and is available on
  the playback session, not the byte-stream interface.

## Examples and on-console checks

| Example | What it exercises |
|---|---|
| `cd-extract-smoke` | Extracts all audio tracks to FLAC. Hold **X** at launch to extract the first audio track to `game:\wav\sample.wav`. No DVD, lookup or graphics archives. |
| `cd-lookup-smoke` | MusicBrainz and AccurateRip without a player, extraction or graphics archives |
| `cd-playback-smoke` | CD transport, metadata and cover picker, rip workflow, media-change rescan |
| `dvd-nav-smoke` | Authored First Play and raw VM reads with no decoder |
| `dvd-decode-smoke` | Decoded YUV callbacks and a host-owned PCM timing sink; no native graphics/audio |
| `dvd-session-smoke` | Native D3D9/XAudio2 session, menu overlays and stock controls |
| `disc-info` | Tray event/presence diagnostics and CD/DVD metadata |

Physical-console regression cases are recorded in `LIBRARY_PROGRESS.md`.
In particular: use a mixed-mode CD to check that playback and ripping skip
the data track; eject during a rip and verify completed outputs survive
and the partial file is removed; use a known multi-angle title and verify
that changing angles changes the picture; and browse MusicBrainz editions
with and without front artwork.
