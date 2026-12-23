# lib360disc refactoring progress

## Prism DVD playback prototype

- DVD-enabled Prism builds require the lib360disc XAM eject compatibility
  patch. Prism attempts installation at startup and blocks First Play if
  the patch is unavailable, while leaving the dashboard running.

- The sibling Prism Release project links the split drive, DVD navigation,
  decode, native output and disc-overlay archives with the existing RXDK
  FFmpeg and DVD C libraries. The original Back + Y prototype started
  authored First Play on Prism's D3D9 device. Double-tap B returns to the
  existing library screen.
  Prism pauses artwork scheduling and waits for in-flight jobs before opening
  playback, suspends dashboard audio, and restores graphics state on exit.
- `build.cmd Release` linked and packaged `Prism.xex`; `build.cmd Debug`
  packaged the dashboard with DVD support disabled.
- On console build 17559, Prism installed the XAM eject patch, loaded the
  cached Black Ops II cover, and published all 14 covers and 14 icons after
  removing the render-thread artwork counter's interrupt-masking atomic.
  The cache pass took 317 ms with one hit; a single worker took about
  100 seconds to finish the remaining downloads. The three-worker pool
  has been restored with texture creation and publication still on the
  render thread.
- Subsequent console logs show all 28 artwork jobs publishing in about
  37 seconds after the empty-cache pass with three workers. A cached restart
  then loaded 28/28 assets in 2.66 seconds. The user confirmed authored DVD
  First Play on console; the log reports a successful session open.
- Back opens Prism's own XUI transport panel. It uses the dashboard's navy,
  violet and cyan palette and shows chapter, time, and the current media
  settings. A console screenshot confirmed the panel and focus render over
  the movie but the initial native XUI text did not appear. The rebuilt
  Release draws labels from Prism's resident Open Sans atlas over the XUI
  panel, within the existing playback loop and with one Present per frame.
  The user confirmed the Open Sans labels render on console.
- OSD input, authored menus, physical eject, B-button handling, and D3D9
  restoration still need console validation.
- [OSD_DESIGN.md](OSD_DESIGN.md) documents the YouTube TV reference
  measurements and Prism's redesigned transport and settings layout.
  The first redesign failed to open on console with `0x80070057`.
  After converting the outlines to closed cubic Bézier paths, the rebuilt
  Release was captured on console showing the redesigned transport over
  paused video: rounded controls, Open Sans labels, cyan Play focus, and
  a segmented chapter timeline. The upper fade has a visible horizontal
  edge. Timeline seek alignment, settings, and input still need hardware
  validation. The Release DVD navigation, decode, and session examples
  also linked and packaged.
- Console screenshots also show Settings and Playback information beside
  the DVD preview with subtitles. The next Release build uses Open Sans
  baked at the OSD's display sizes, larger labels, and redrawn XUI icons
  for transport and settings. The Release XEX linked and packaged; host
  checks confirmed the new labels fit their controls and the icon
  outlines have consistent winding without crossings. This visual pass
  still needs a fresh console capture.
- Prism now probes for DVD-Video off the render thread and offers Play in
  a top-right notification. Browsing or pressing B returns focus to the
  library; the disc card can be selected again from cover or list view.
  The dashboard shows an opening state while artwork work drains, and
  the watcher releases the drive before the authored First Play session
  takes over. The new `disc360_dvd_probe()` API in `dvd_info.h` checks the
  video manager without walking titles or starting playback.
  With transport hidden, A opens the OSD unless an authored DVD menu
  has active buttons; Back also opens it. Release `-DiscInfo` and Prism
  Release/Debug linked and packaged. A host test with simulated media
  verified card focus, cancel, timeout, drive handoff, replay, eject,
  and game-disc filtering. Physical media detection and OSD input still
  need console verification.
- The DVD notification now shows a spinning, text-free disc while the
  background watcher identifies inserted media, then crossfades to the
  DVD-Video logo for recognized DVD-Video discs. The logo is embedded as a
  small white alpha-mask texture at build time. The reusable media-toast
  renderer adds a soft focus glow and can accept a future CD logo. Prism
  Release and Debug linked with this update; the animation has not yet been
  captured on console.
- When focus returns to the library from the DVD notification, the logo
  immediately starts shrinking to half size in the top right. Reselecting
  the disc expands the logo again; ejecting dismisses it.

## Prism Audio CD playback

- Prism uses one optical watcher for DVD-Video and Audio CDs. The Audio CD
  probe requires both a valid TOC and a successful raw audio read. CDDA
  revalidates the physical TOC on its playback handle before starting.
- The Compact Disc wordmark opens a native XUI frameless player after an
  explicit selection. Play/Pause, Previous and Next appear only while it
  has focus; the passive overlay leaves the library usable during playback.
- The drive API reads Latin-1/ASCII CD-TEXT and optional subchannel MCN/ISRC.
  Prism checks an exact MusicBrainz Disc ID match against the disc's MCN and
  first audio track ISRC when available. An ambiguous result is resolved
  only when all other candidates conflict and the remaining candidate has
  positive MCN or ISRC evidence. Optional GnuDB checks the FreeDB layout
  to corroborate an accepted MusicBrainz result. CD-TEXT or track numbers cover absent,
  conflicting, mixed-mode, and ambiguous online results.
- AccurateRip CRC verification remains in the extraction workflow. CTDB and
  AcoustID are not wired into the Prism player.
- Earlier console captures show CD progress, passive mode, paused transport,
  and track metadata, but also corrupted disc textures and clipped text.
  The native XUI Bézier and measured-text replacement linked and packaged in
  Prism Release. The test XEX was staged at
  `E:\Homebrew\Prism-CD-Native-Test.xex`; rendering and live identifier
  filtering still need console validation. The Release SDK build also
  packaged `cd-playback-smoke.xex` and `cd-lookup-smoke.xex`.

## Feature-selective SDK

- Selected-release cover downloads now prefer the original image, up to
  8 MiB, and fall back to 1200, 500, and 250 px thumbnails. The edition
  picker still requests 250 px previews. Release CD examples linked and
  the SDK was restaged; the new download path has not been tested on console.

- The user confirmed CD audio works on hardware after the smoke app
  stopped polling media through a second drive handle during playback.
  FLAC extraction on this build is still being tested.

- The standalone `-CdExtractOnly` target links a headless FLAC/WAV
  extractor without any DVD, XUI, D3D9, XAudio2 or online lookup archive.
  The extraction plan accepts physical track numbers and basenames; its
  reports carry the applied drive offset, CRCs, and disc identity. Optional
  online comparison reports v1/v2 confidence separately from database status.
- CD lookup and DVD navigation, decode, D3D9, XAudio2, and stock XUI have
  separate archives. The DVD VM example links without FFmpeg, and the
  decoded-frame/PCM example links without the native outputs. CDDA also
  accepts host PCM output. The legacy combined archive remains available.
- The drive watcher exposes physical tray state, media presence, and
  generation changes. `disc-info`, CD playback, extraction, and DVD
  sessions use it. `disc-info`, the CD playback and extraction examples,
  and the DVD session example explicitly call the separate XAM eject patch
  at startup and log its result.
- The Release split samples and reference player linked, standalone
  extraction linked in Debug and Release, and the SDK was staged under
  `build/sdk/Release`. The configured Xbox debug target was unreachable;
  mixed-mode discs, physical eject during ripping, multi-angle titles,
  and cover previews still need console validation. See `SDK.md`.

## Project location

Library development now lives in the sibling `lib360disc` directory.
Its 360DVD project files are a local reference consumer and build fixture.
The original `360DVD` checkout is maintained separately. The four `deps/`
repositories here are independent copies at the original revisions, with
the local DVD source changes carried over.

## Milestone 1 — baseline audit

Baseline: `1fe176f39b15bfd4963f9592adfd33e46de847ff` plus the existing
`-PlaybackLibrary` working-tree changes. The checkout is not a pristine
reproduction of that commit: `deps/libdvdnav` has local changes to
`src/dvdnav.c` and `src/vm/vm.c`, and `deps/libdvdread` has a local change to
`src/ifo_read.c`. Leave those changes in place and record their diffs along
with the executable revision before collecting comparative console results.

| Source or target | Current responsibility and coupling |
|---|---|
| `src/XboxDvdStream.*` | Owns the kernel drive handle, synchronous I/O, aligned buffering, media presence check, CD TOC parsing and raw CD reads. The same header and object also contain the libdvdread/libdvdcss callback adapters. Debug optical tracing calls DVD/FFmpeg-side logging. |
| `src/FfmpegFileIo.*` | Opens the optical DVD, feeds libdvdnav-selected sectors into custom FFmpeg AVIO, handles VM events and prefetches disc data on a reader thread. |
| `src/DvdFrameProbe.*`, `src/FfmpegAudio.*` | Decoder queues, FFmpeg slice decoding and deinterlacing, D3D9 upload/draw, XAudio2 and the audio-mastered clock. Subtitle and DVD menu-highlight drawing depend on `PlaybackOsd`. |
| `src/main.cpp` | Owns D3D9, XUI, controller input, the frame loop, disc-change policy and CDDA playback. The standalone title also has its own eject compatibility behavior. |
| `src/CdRip.*` | Drive identification, CDDA extraction and offset correction, FFmpeg WAV/tag handling, BearSSL and Xbox networking, AccurateRip and metadata/edition selection. |
| `src/PlaybackOsd.*`, `src/DvdEmbeddedResources.*`, `tools/embed-resources.ps1` | XUI playback controls and embedded assets. The library build omits the standalone idle and animation assets but still embeds the playback assets. |

The only current public library entry point is `Dvd360PlayDisc()` in
`src/Dvd360Playback.h`. It blocks, owns D3D/XUI/input during the call, and
links the player and its dependencies as a unit. It is a useful comparison
target, but cannot drive a dashboard-owned render loop or link CDDA alone.
The modular APIs in `LIBRARY_PLAN.md` are proposals.

### Build and dependency baseline

- `build.ps1` builds the upstream DVD C code in RXDK pure-Clang mode as
  `build\libdvd360.a` and separately builds `build\libbearssl360.a`. The
  player uses XDK-header mode. `-PlaybackLibrary` runs the player compile
  target and archives its `.o` files with `llvm-ar`; the normal target
  links and packs an XEX.
- The player uses the AltiVec `avformat`, `avcodec`, `avfilter`, `swresample`
  and `avutil` archives from `build\ffmpeg-rxdk-altivec`, RXDK compiler
  helpers, and XDK imports for D3D9/D3DX9, XUI, XAudio2, the kernel and
  related runtimes. See `360DVD.vcxproj` for configuration-specific names.
- Gitlinks: FFmpeg `74e4393`, libdvdcss `811ce97`, libdvdnav `abc995d`,
  libdvdread `5fa40cb`. The libdvdread revision listed in
  `docs/dependencies.md` predates the current gitlink.
- The root license is GPL-2.0-or-later. The local FFmpeg configuration has
  `CONFIG_GPL=0`, `CONFIG_VERSION3=0`, `CONFIG_NONFREE=0`, and
  `HAVE_ALTIVEC=1` with native threads enabled. This is a build
  observation, not a full redistribution audit. Check the DVD libraries,
  the external BearSSL checkout, and any
  assets independently before publishing an SDK package.

With XDK/RXDK and MSBuild installed, prepare FFmpeg in WSL using
`bash tools/configure-ffmpeg-rxdk.sh --xbox-altivec` and
`make -C build/ffmpeg-rxdk-altivec -j8`. From PowerShell:

```powershell
.\build.ps1 -Configuration Release -BearSslRoot <BearSSL-source-directory>
.\build.ps1 -Configuration Release -PlaybackLibrary -BearSslRoot <BearSSL-source-directory>
```

In the baseline checkout the Release XEX rebuilt, the Release playback
archive built, and a separate RXDK XEX linked a call to `Dvd360PlayDisc()`.
MSBuild emitted `MSB8003` (`WindowsSDKDir` unset); it did not prevent the
Xbox builds. This is build/link evidence only. No new console or Debug
validation was performed.

### Console regression checklist

Use the same console, drive, output refresh, build flags and physical
discs before and after each extraction. Record the console and drive model,
disc identifiers, log configuration, the test sequence and the raw logs.

- Empty tray, data disc, CD, mixed-mode CD, DVD-Video and repeat
  insertion/removal. Check reinsert and repeated open/close.
- Read known DVD sectors, including a read across the 2 GiB boundary;
  compare the bytes and check invalid alignment, out-of-range and short reads.
  Verify CD TOC/track boundaries and raw PCM from known sectors.
- DVD First Play, menus and stills, chapter and time seeks, audio and
  subtitle changes, pause/resume and eject. Test progressive and interlaced
  material and a disc with a multi-segment transition.
- CD track changes, pause/resume and end-of-disc behavior; rip cancellation
  and WAV output. Compare PCM checksums, offset behavior and AccurateRip
  results separately for offline and online runs.
- Compare First Play time, displayed/missed frames, queue underruns,
  A/V sync, memory and ripping throughput. Use matching Debug or Release
  `-VideoPerfLogging` builds and save `game:\360DVD.log` and
  `game:\360DVD-pacing.csv` after playback stops. No fresh measurements are
  available; `docs/ffmpeg-rxdk.md` describes the instrumentation and
  expected buffering behavior.

### Next milestone — drive only

1. Extract drive-handle ownership, aligned sector I/O, presence checking,
   TOC and raw CD reads behind an opaque C-compatible `disc360_` interface.
   Start with read-only operations already exercised by 360DVD; preserve
   2,048-byte cooked sectors, 128 KiB initial batching and its existing
   fallback behavior. Raw CD reads return 2,352-byte sectors and currently
   cap a request at 55 sectors. Define the LBA units, byte-count outputs,
   handle ownership and synchronous calling contract in the public header.
   The current `DriveReportsNoMedia()` boolean cannot distinguish
   an I/O error from media presence; keep its behavior for existing
   callers and expose a distinct error in the new API. Keep DVD-Video
   content detection in a higher layer if it needs filesystem or
   navigation dependencies.
2. Move the libdvdread/libdvdcss callbacks to a separate adapter. Preserve
   callback identity and the retained device-handle lifetime used by the
   existing DVD libraries. Move or inject Debug logging so the drive module
   does not depend on the player.
3. Build a standalone RXDK drive archive and a disc-info example. Link
   the example without FFmpeg, DVD dependencies, networking, D3D9,
   XAudio2, or XUI. Rebuild 360DVD against the extracted core and compare
   media, TOC and sector reads on hardware before advancing.

## Milestone 2 — drive and disc-info

- `XboxOpticalDrive` now owns the existing transport and TOC parser.
  `XboxDvdStream` keeps the DVD/CSS callbacks and connects the existing
  Debug trace sink. Both 360DVD build variants compile the extracted core.
- `include/lib360disc/drive.h` exposes synchronous C-compatible open,
  close, presence, inquiry, TOC, cooked sector and CDDA operations. DVD
  content identification and tray controls are outside this interface.
- `.\build.ps1 -DiscInfo` built `lib360disc-drive.a` and `disc-info.xex`
  in Release and Debug. The archive has only the drive implementation
  and C API objects. The XEX import manifests list `xboxkrnl.exe` and
  `xam.xex`; no player archives were linked. The public drive header
  also passed a C11 syntax check using RXDK Clang.
- At the user's request, the existing build-checked XAM eject patch moved
  to `src/Disc360Xam.cpp` with a callable C interface in
  `include/lib360disc/xam.h`. The standalone app invokes it at startup,
  and the playback archive exposes it to hosts. `disc-info` also
  explicitly calls it at startup, before probing media. It links the
  separate `lib360disc-xam.a` archive and logs the result; an unsupported
  build does not prevent disc inspection. This configuration built in
  Debug and Release.
- The Release standalone XEX linked with the extracted drive and XAM
  sources. The Release playback archive was rebuilt and contains both
  objects.
- Console tests for inquiry, TOC, sector reads and eject are pending.
- The 17559 console log confirmed patch installation and identified the
  PLDS DG-16D4S (0401) with no media. The one-shot example then exited.
  `disc-info` now stays running and displays diagnostics via D3D9 in the
  example only. It rescans on tray notifications, polls the drive once
  per second as a fallback, and supports a manual rescan.
  Rendering, disc-profile detection and eject remain to be tested on hardware.

## DVD-Video metadata preview

- The console screenshot showed a present DVD with no usable media
  profile and a CD TOC error (`D0000010`). `disc-info` now falls back to
  DVD-Video IFO inspection when the CD probe cannot identify the medium.
- `include/lib360disc/dvd_info.h` exposes the metadata snapshot in a
  separate archive. The example shows an estimated main title and its
  authored stream attributes; duration sums unique referenced program
  chains and can differ from navigation-selected playback time.
- `-DiscInfo` built in Release and Debug with the DVD C dependency archive.
  A console screenshot confirmed recognition of one PAL DVD-Video:
  title 1 of 17, estimated 1:36:20, 27 chapters, MPEG-2 720×576 at 16:9,
  two AC-3 audio streams, and four subtitle streams.

### DVD title browsing

- `disc360_dvd_read_titles()` returns a caller-selected range of one-based
  title snapshots and the estimated main title in one IFO pass. An empty
  snapshot marks an unavailable title. `disc360_dvd_read_info()` retains
  its main-title-only behavior; archive dependencies are unchanged.
- `disc-info` starts on the estimated main title. D-pad Left/Right browses
  titles, while Up/Down pages through the selected title's stream details.
  Each title summary includes estimated duration, chapter count and angles.
- `.\build.ps1 -DiscInfo` passed in Release and Debug. The user confirmed
  title browsing works. Episodic and branching discs remain to be verified.

## Host-driven DVD playback

- `include/lib360disc/dvd_session.h` connects selected title/chapter startup
  and authored First Play to the existing libdvdnav and FFmpeg pipeline in
  `libdvd360playback.a`. The configured decoders cover MPEG-2 video,
  AC-3, MP2, DVD LPCM, DTS and DVD subpictures.
- The host supplies its D3D9 device, wall-clock updates and navigation
  commands, and controls presentation. The session outputs audio via
  XAudio2 and delivers indexed subtitle/menu bitmaps to an optional host
  callback. It does not initialize the playback OSD. The current archive
  still shares build and link dependencies with the legacy player.
- State includes the reader's title/chapter position, menu highlight and
  still duration. Title/chapter can lead the displayed frame because of
  read-ahead. Terminal status reflects the DVD VM completing playback.
- The Release playback archive built with
  `.\build.ps1 -PlaybackLibrary -BearSslRoot <source> -FfmpegBuildDir <build>`.
  The sibling project's Release reference player also rebuilt.
  An independent Xbox host linked and packed as
  `build/session-smoke/dvd-session-smoke.xex`. It requests title 1,
  chapter 2, draws video and logs navigation state and subtitle bitmap
  delivery. The user confirmed on-console playback starts with visible
  video and audible audio, and that chapter jumping works. Exact chapter
  landing, sustained A/V sync, menu and still-frame transitions, and
  subtitle delivery remain to be verified.
- The rebuilt smoke host draws menu subpictures, the selected-button
  outline and subtitle track 1 through the optional D3D9 overlay adapter.
  It flushes command results and focus coordinates to
  `game:\dvd-session-smoke.txt` when the title directory is writable.
- The user confirmed the overlay works. The smoke host now defaults to
  authored First Play so the DVD VM chooses the startup sequence and
  subsequent transitions. Hold LB while launching to repeat the direct
  title 1, chapter 2 test.
- `include/lib360disc/dvd_osd.h` exposes the original 360DVD Playback and
  Display XUI panels as an explicit opt-in. The host passes button edges
  and receives actions; it retains device, frame-loop and input control.
  The OSD owns XUI while open. The Release playback archive and smoke
  XEX built with the OSD enabled in the example. Console verification is
  pending at that point. Aspect and zoom remain exposed as host actions
  that the smoke host does not apply.
- A console screenshot confirmed the stock OSD renders. The opt-in
  adapter now scales the 720×480 layout to the host back buffer, including
  both panels and track popups. Release archive and smoke XEX rebuilt;
  scaled positioning remains to be checked on console.
- The smoke host now applies the stock Audio action using the session's
  asynchronous track switch API and supplies live audio/subtitle language
  labels to the Display panel and track popups. Labels come from the
  decoder's stream metadata and DVD navigation tables. The Release archive
  and smoke XEX rebuilt; track switching and labels await console testing.
- The user confirmed audio switching and labels work. Auditing both stock
  DVD panels found four remaining controls: Display Mode, Zoom, Camera
  Angle and Loop. The smoke host now applies display changes to video and
  disc overlays together, and routes angle cycling and A–B repeat through
  DVD navigation. Loop markers are scoped to a title program chain and
  DVD seek boundaries are approximate. The user reported the updated
  controls work on console; no per-disc angle or loop timing results
  were recorded.

## Host-driven audio CD playback

- `include/lib360disc/cdda.h` exposes a TOC and a background XAudio2
  playback session with physical track selection, track-relative sector
  seeks, pause, track progression and end-of-disc state. Mixed-mode data
  tracks are skipped. The standalone CDDA archive links with the drive
  archive and does not need DVD, FFmpeg, XUI, ripping or network code.
- `include/lib360disc/cd_osd.h` exposes the stock 360DVD CD transport
  as an opt-in XUI adapter. The host supplies input and gets previous,
  play/pause and next actions. The panel shows the track and elapsed time
  in its status label; ripping is not part of the CDDA session.
- `-DiscInfo` and `-PlaybackLibrary -CdPlaybackExample` built the archives
  and `cd-playback-smoke.xex` in Release and Debug. The user confirmed
  CD playback and controls work on console.

## AccurateRip and MusicBrainz

- `include/lib360disc/cd_lookup.h` exposes cancellable, asynchronous
  TOC-based lookups. AccurateRip reports database coverage separately
  from checksum verification and per-track match confidence. MusicBrainz
  exposes album/track tags, host-selected editions and optional cover art.
- The services reuse the legacy client's HTTPS transport and parsers.
  CD playback remains independent. The CD smoke host starts lookups
  only on Back and can select a MusicBrainz edition while audio plays.
  It does not extract audio or claim checksum verification.
- The Release playback archive and CD smoke XEX rebuilt. The user
  confirmed live online lookup works on console.

## Audio CD extraction to FLAC

- `include/lib360disc/cd_extract.h` exposes a cancellable background job
  that checks the inserted TOC and writes one 44.1 kHz, 16-bit stereo
  `.flac` per audio track. It shares the legacy CD reader's retry and
  sample-offset correction code and publishes per-track AccurateRip
  checksums independently of the encoder.
- The job accepts a caller-supplied output directory, sample offset and
  optional MusicBrainz tags. Tracks are finalized from a `.part` file;
  errors or cancellation keep completed tracks and preserve existing files.
- The CD smoke host closes playback before extracting, displays progress,
  and logs checksums plus confidence when an AccurateRip record is available.
  It resolves the read offset using a compiled drive table before starting
  extraction; PLDS DG-16D4S firmware 0401 and PBDS VAD6038-64930C use +6,
  and unknown drives use zero. The Release FFmpeg FLAC build, playback archive and
  CD smoke XEX built; disc extraction and playback of exported files remain
  to be tested on hardware.

- The Y workflow now looks up metadata before extraction. FLAC tags
  include release and recording IDs, artwork and additional edition
  fields. GnuDB is an optional HTTPS CDDB fallback requiring a contact
  email. The Release smoke build passed; live GnuDB access on Xbox
  remains unverified.

- FLAC tagging now includes artist IDs and sort names, genres, original
  release date and type, disc count and subtitle, and multiple labels,
  catalog numbers and ISRCs. A second MusicBrainz request for the chosen
  release adds recording and work credits when available. Both request
  formats returned data for the test album from the desktop; the Release
  smoke build passed. The resulting tags still need an Xbox rip check.
- The MusicBrainz edition picker requests a 250-pixel front cover for the
  highlighted release and draws it above the CD panel. Hosts can request
  and copy previews through `cd_lookup.h`. The Release smoke build passed;
  preview rendering on Xbox remains unverified.

## BearSSL update (2026-11-30)

- `deps/bearssl` moved from v0.6 (`8ef7680`) to upstream master `7bea48e`, the
  source Prism already used, so hosts can link one `build\libbearssl360.a`.
  It brings record length, elliptic-curve point and carry propagation fixes.
- The archive is built with `BR_64=0`, `BR_USE_UNIX_TIME=1`,
  `BR_USE_WIN32_TIME=0` and speed optimization.

## CD playback volume and play order (2026-12-03)

- `cdda.h` adds `disc360_cdda_set_volume` (linear gain on queued PCM) and
  `disc360_cdda_set_mode` (shuffle, repeat). Prism's 9199 Now Playing screen
  uses both, and extracts selected tracks to FLAC through `cd_extract.h`.
- `build.ps1` Release, `build.ps1 -DiscInfo` Release and Prism's Release build
  succeeded. Volume, play order and extraction from Prism are untested on a
  console.

## CD ripping for a dashboard module (2026-12-23)

- `cd_extract.h` and `CdRip.cpp`: Opus beside WAV and FLAC, encoding on several
  threads while the drive goes on reading, no idle time between tracks, more
  careful reading of damaged discs. `cd_lookup.h`: editions from CUETools'
  database when MusicBrainz is busy, similar discs, better metadata.
- `configure-ffmpeg-rxdk.sh --cd-extract` builds the small scalar FFmpeg for it.
- NXEfix's `cdrip.xex` is built from these sources and has ripped a CD on a
  console. Damaged discs, and a disc ejected during a rip, are untested there.
- `build.ps1` Release succeeds.
