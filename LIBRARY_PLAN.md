# 360DVD — modular library refactoring plan

## Goal

Extract the reusable optical-media engine from 360DVD into a modular Xbox 360 homebrew SDK (working name: lib360disc). Keep 360DVD as a reference application consuming only documented public interfaces. Developers should be able to use individual features or the full engine without depending on the application's XUI assets, controller input, or main loop.

This is an architectural proposal, not an exhaustive audit. Verify all source locations, symbols, dependencies, licenses, and build assumptions against the current checkout before changing code. Proposed APIs below do not exist yet. Preserve functioning behavior at each milestone; avoid a big-bang rewrite.

## Architecture

Three levels: low-level optical drive access; independent CDDA, DVD navigation, decoding, ripping, metadata and verification components; high-level player/ripper sessions. The Xbox 360 platform layer provides device access, threading and native primitives. Direct3D and XAudio2 output are optional adapters. Application UI and assets stay outside the library.

| Module | Responsibility |
|---|---|
| core | Common types, lifecycle, errors, logging |
| drive | Drive identification, media detection, tray status, raw sector reads, TOC |
| cdda | Track information and raw PCM extraction |
| dvd | DVD reading, navigation, chapters, titles and menus |
| decode | FFmpeg decoding and Xenon optimizations |
| player | Playback state, synchronization, buffering, seeking |
| rip | CD extraction, retry policy, offsets, WAV export |
| accuraterip | Offline checksums and optional online verification |
| metadata | Album/track information, editions, artwork |
| xaudio2 | Optional native audio output |
| d3d9 | Optional native video rendering |
| xam | Explicitly opt-in, build-validated compatibility patches |

Produce independently linkable static archives and a convenient full-featured SDK configuration. Verify actual object/archive formats and linker compatibility with RXDK/XDK before choosing extensions or archive aggregation. Do not force FFmpeg, DVD libraries, networking, XAudio2, Direct3D or XUI into a basic drive or CD extraction consumer.

## Source audit and extraction map

- XboxDvdStream.cpp: separate optical transport from libdvdread/libdvdcss adapters; keep third-party types out of public drive headers.
- CdRip.cpp and CdRip.h: separate drive identification, CDDA extraction, offset correction, WAV output, AccurateRip checksums, online verification, metadata lookup and edition selection. Move UI decisions to the app. Remove incidental FFmpeg dependencies from basic WAV and checksum operations where feasible.
- FfmpegFileIo.cpp: separate DVD navigation and FFmpeg integration.
- DvdFrameProbe.cpp: separate decoding, frame ownership, synchronization, rendering, subtitle/menu overlays, and application OSD. This is a delicate refactor; preserve existing optimized paths.
- FfmpegAudio.cpp: separate decoding from XAudio2 output; permit caller-supplied audio engine or custom PCM sink.
- FfmpegThreadPlatform.cpp and PlaybackAffinity.h: preserve platform implementation and expose per-session affinity configuration rather than altering global application state.
- main.cpp: extract playback orchestration and system integration while leaving application policy and UI in the reference app.
- PlaybackOsd.cpp, CdDiscScene.cpp, DvdLogoBounce.cpp, DvdEmbeddedResources.cpp: keep application-specific UI and resources outside the library.
- port/xbox360/: preserve existing dependency ports and toolchain work.

Confirm these names and responsibilities against the local code before executing the map.

## Proposed repository layout

Initially keep the SDK and reference app in a single repository:

```
include/lib360disc/     # Public, standalone headers
src/core/
src/drive/
src/cdda/
src/dvd/
src/decode/
src/player/
src/rip/
src/accuraterip/
src/metadata/
src/output/xaudio2/
src/output/d3d9/
src/platform/xbox360/
apps/360DVD/           # UI, main loop, assets
examples/              # Independent SDK consumers
port/
deps/
tests/
docs/
tools/
```

Avoid unnecessary directory moves until the interfaces and build targets are working. Extend the existing PowerShell build and RXDK/XDK setup instead of replacing it wholesale. Add Visual Studio property sheets and separate library/application/example targets as appropriate to the existing toolchain.

## Public API design

Use internal C++ with a C-compatible public interface and opaque handles (drive, DVD session, decoder, player, ripper). Keep FFmpeg, libdvdnav, XUI, and internal implementation types out of generic headers. Native adapter headers may expose their native device types. Specify calling convention, struct initialization/versioning, ABI assumptions, buffer ownership, thread safety, error conventions and handle lifetimes. Avoid exceptions crossing the public boundary.

Proposed prefix: disc360_. Example API groups:

- Drive: open/close, get_info, get_media, get_status, get_capabilities, read_sectors, read_toc, read_cdda, eject, optional set_speed. Unsupported capabilities return a defined unsupported error.
- CDDA: track enumeration, track boundaries, raw PCM extraction independent of output format.
- DVD: open/close, enumerate titles/chapters/audio/subtitles, navigation and menu commands, seek with DVD navigation restrictions, stream/block access and events.
- Decoder: submit input, receive decoded audio/video/subtitle data, flush/reset, expose timing and frame ownership rules.
- Player: create/destroy, open/close, play/pause/stop/seek, chapter and menu navigation, audio/subtitle selection, volume, position, state, statistics and frame access.
- Output adapters: attach caller-owned Direct3D device or XAudio2 engine; document ownership and synchronization. Custom renderers receive YUV planes, strides, timing, aspect ratio, subtitles and menu highlights without unnecessary copies. Custom audio sinks receive PCM.
- Ripper: create/start/cancel/poll/destroy, per-track progress/results, configurable destination, offsets/retries, WAV writer; optional PCM sink for external encoders.
- AccurateRip: disc IDs/checksums independent of networking, optional verification transport, confidence and result status. Distinguish network unavailable from checksum mismatch; do not claim verification succeeded if unavailable.
- Metadata: lookup, enumerate editions and tracks, retrieve artwork and metadata, free results. The application chooses editions and UI.
- XAM: query compatibility, explicitly enable/disable eject protection where safe; never patch on library initialization. Validate supported builds and original instructions, verify installation and restoration; fail safely on unknown versions. Keep platform-specific compatibility logic separate.

## Lifecycle and configuration

Configuration should be explicit and per-session where possible: CPU affinity, decoder thread count, frame/packet/PCM memory budgets, logging callback, output sinks, network transport or offline operation, rip destination and offset, DVD language/subtitle/display preferences, optional system patches. Do not silently initialize or modify global graphics/audio/network state, create files at hardcoded paths, or install patches. Clearly define worker cancellation, destruction order, and ownership of caller-provided devices and memory.

Prefer structured event queues over callbacks invoked on worker threads. Events include insertion/removal, playback state, chapters/menus, rip progress and completion, verification completion, errors. Document queue limits and event payload lifetimes. Serialize access to the physical drive and handle media changes, playback/rip contention, cancellation and repeated initialization safely.

## Performance requirements

Preserve existing Xenon/AltiVec optimizations, asynchronous disc reads, audio-mastered pacing, frame queues, slice decoding, deinterlacing, texture upload and GPU synchronization, and XAudio2 recovery where present. Avoid unnecessary RGB conversions and memory copies. Benchmark using identical discs, hardware and configuration; record throughput, dropped frames, A/V sync, memory footprint and ripping accuracy. Do not sacrifice existing playback behavior for abstract API purity.

## Build and packaging

Support minimal feature-selected static library builds plus a full SDK. Each target should declare its transitive dependencies; verify minimal examples link without excluded components. Preserve the existing RXDK pure-Clang dependency builds, llvm-ar workflow, XDK headers and WSL FFmpeg builds where applicable. Add Debug/Release packaging, public headers, dependency archives, integration property sheet, sample applications, docs and license notices. Do not include Microsoft UI assets or redistribute proprietary SDK components without permission.

Example targets (illustrative, adapt to current build script):

```
.\build.ps1 -Target Library
.\build.ps1 -Target Library -Modules Drive,CDDA,Rip,AccurateRip
.\build.ps1 -Target App
.\build.ps1 -Target Examples
.\build.ps1 -Target SDK
```

Static linking first; dynamically loaded XEX modules are a later investigation, not a prerequisite.

## Milestones

1. Baseline: audit source/build graph and document current behavior, build commands, performance and dependencies. Establish regression checklist and working revision. Do not fabricate hardware test results.
2. Drive: extract platform optical I/O, drive information, media detection, TOC and raw reads into a standalone library. Add a minimal disc-info example. Integrate it into the existing app and verify no regressions.
3. CDDA and ripping: extract PCM reading, track handling, offsets, retry policy, WAV writer, checksum logic, optional online verification and metadata. Add independent examples. Keep basic CD functionality free of DVD/video/UI dependencies.
4. DVD navigation: wrap existing DVD dependencies behind standalone handles and navigation events without FFmpeg rendering or UI.
5. Decoding and outputs: incrementally separate FfmpegAudio and DvdFrameProbe from XAudio2, D3D9 and OSD while preserving performance and device integration.
6. Unified player: introduce playback session/state machine, events, configuration, synchronization and lifecycle. Provide DVD/CD examples and custom sink example.
7. Reference app migration: ensure 360DVD uses only public SDK interfaces; keep UI, assets, controller behavior and presentation intact.
8. Packaging: generate selected and full library builds, samples, integration docs, versioned headers and license notices.
9. Validation/release: verify real console behavior and independent linking; test unsupported features and build versions safely.

First useful release: v0.1.0 optical-drive and CD SDK (drive info, media detection, sector reads, TOC, CDDA, WAV ripping, offsets, AccurateRip, metadata). Later release: DVD navigation, decoding and full playback. Do not attempt all milestones in one session or one commit.

## Acceptance checklist

- Minimal module examples link without unneeded dependencies; no XUI in library binaries.
- 360DVD still builds and preserves functionality after each extraction.
- Repeated create/open/close/destroy cycles; no leaked handles, memory or threads.
- Disc insertion/removal and eject during playback/ripping; cancellation and drive contention are safe.
- DVD menus, still frames, chapters, audio/subtitle selection, seeking and synchronization remain functional.
- Correct CD sector boundaries, PCM byte ordering, drive offsets, WAV output and checksum results; verify offline and online paths separately.
- Caller-owned devices remain usable after library shutdown.
- No material performance regression; actual console validation is required for hardware behavior.
- Optional compatibility module rejects unsupported versions and never patches implicitly.

## Licensing

Audit actual licenses, copyrights, build flags and transitive obligations. The previous review identified project GPL-2.0-or-later, GPL DVD dependencies and an LGPL FFmpeg configuration, but verify the current source and linked build. Consider permissive licensing for independently authored drive/CDDA/AccurateRip components only where all rights permit. Separating files or archives alone does not remove GPL obligations. Keep Microsoft assets out of the SDK. No relicensing without authorization.

## Instructions for implementation agents

Before editing, inspect current repository and build graph; report discrepancies with this proposal. Treat the names, APIs and paths as proposals, not existing facts. Work one milestone at a time, keeping changes reviewable and preserving behavior. For each milestone, document files changed, public interfaces, dependencies, build commands/results, tests, known limitations and what remains. Keep a concise progress document (e.g. docs/LIBRARY_PROGRESS.md) for session handoff. Do not invent test results, change licensing unilaterally, delete working optimized paths, or perform unrelated refactors. Start with the baseline audit and concrete plan for the drive module only.
