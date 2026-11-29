# Prism DVD OSD — YouTube TV reference design

## References and measurements

Use the [clean playback image][playback] for the main composition,
[`timeline.jpg`][timeline] for chapter
segments, and the two settings photos for the side panel. The focus photos
confirm that the active control can be a light filled circle against
translucent controls. The photos contain perspective and display color shifts.
The references are for measurement only; draw the UI in Prism.

Coordinates below are `(x, y, width, height)` from the top left. Values marked
**measured** are screenshot bounds rounded to the nearest few pixels;
percentages divide by 1920 horizontally and 1080 vertically. The clean playback
image is already 1280×720, so its measurements were multiplied by 1.5. For
Prism, multiply the 1920×1080 coordinates by ⅔; scale the existing XUI view to
the actual back buffer as it does today. Use the same logical coordinates for
XUI geometry and the Open Sans labels.

| Element | Measured playback bounds at 1920×1080 | Normalized |
| --- | --- | --- |
| Title glyphs, left anchor | `x≈93, y≈105`, 33 px visible height | `4.8%, 9.7%`; height `3.1%` |
| Secondary line, left anchor | `x≈93, y≈164`, 22 px visible height | `4.8%, 15.2%`; height `2.0%` |
| Elapsed/chapter and total time | `x≈93` and right edge `≈1824`, `y≈783` | `4.8%` and `95.0%`, `72.5%` |
| Timeline | `(93, 833, 1731, 6)` | `(4.8%, 77.1%, 90.2%, 0.6%)` |
| Left control group | `(93, 875, 451, 72)` | `(4.8%, 81.0%, 23.5%, 6.7%)` |
| Center transport group | `(828, 866, 260, 90)` | `(43.1%, 80.2%, 13.5%, 8.3%)` |
| Main play/pause circle | center `(959, 911)`, diameter `≈90` | center `(50.0%, 84.4%)`, diameter `4.7%` of width |
| Right control group | `(1379, 875, 445, 72)` | `(71.8%, 81.0%, 23.2%, 6.7%)` |

`timeline.jpg` independently shows a 1728×9 px track at `(96, 710)`,
typically 6 px gaps, and 72 px round secondary controls. Its transport is
higher on screen (`y≈789` center) with a taller recommendations strip.
Use the clean playback image's vertical anchors. For Prism, leave the lower
strip open for the focused control name or a short notice instead of adding
recommendations.

In [`settings.jpeg`][settings] and [`settings-alt.jpg`][settings-alt],
the following are **estimates** after mapping the in-photo screen edges to
1920×1080. The header begins around `(1245, 54)` (`65%, 5%`). The first row
spans `x≈1245–1858` (`65–97%`) and `y≈125–221` (`12–20%`), with a roughly
7–13 px gap to the next row. The preview spans `x≈60–1200` (`3–63%`) and
centers at roughly `y≈535` (`50%`); visible height varies with content.

**Sampled composite colors:** playback focus fills are `#F4EEEE` and
`#F1F1F1` in the two clean references. The timeline sample has played pixels
near `#F3F3F1` and unplayed pixels near `#858681`. Settings focus and idle
fills sample `#81C2F8` / `#0B1F40` in the blue photo and `#FFFFFF` /
`#373737` in the alternate photo. These are flattened colors. Font family,
source brush colors, gradient stops, and opacity cannot be recovered from
the screenshots alone.

## Prism layout and styling

These are **proposed design values**, not measurements:

- Keep the movie full-screen under the main OSD. Anchor the title at
  `(96, 96)` and use the DVD title name when available, otherwise `DVD Video`.
  Show `Title N · Chapter N` underneath, or `Disc menu` in the menu domain.
- Keep a centered control row at `y=912`: left `Root menu` and `Title menu`
  pills; center `Previous chapter · Back 10s · Play/Pause · Forward 10s · Next
  chapter`; right `Subtitles` and `Settings`. Use a 90 px primary circle,
  72 px secondary circles, 8 px spacing in the transport, and 36 px radii
  for the pills. Right-align the right group to `x=1824`. Give icon controls
  a text label on focus. Keep Play/Pause centered even as the groups change.
- Put the elapsed/chapter text and total at `x=96` and `x=1824`, `y≈782`,
  above a track from `x=96` to `1824` at `y≈833`. Use an 8 px track and
  up to 6 px for chapter gaps; shrink gaps for very short chapters.
  Mark elapsed progress in cyan. Give timeline focus a visible position
  marker and brighter rail. A disc menu has no seekable timeline.
- Keep Prism's Open Sans atlas. Starting em sizes at 1080p: title `42 px`,
  metadata and settings heading `30 px`, control and row labels `24–26 px`,
  clock and setting values `21–22 px`. Use off-white `#F4F6FF`, secondary
  `#ADB5D1`, cyan `#4FD8FF`, and a restrained violet `#7C6CFF` accent.
- Use a navy edge fade with transparent center. Start the upper fade at
  roughly 68% opacity at the top and fade to 0% by `y=300`. Begin the lower
  fade at 0% at `y=590`, reaching roughly 75% behind the controls and
  88% at the bottom. Start idle controls at about 70% `#252D4C`. Use opaque
  cyan focus with dark `#15192B` icons/text; the Play/Pause control's larger
  size makes it recognizable while idle. Recheck contrast on bright and
  dark movie frames.
- Settings opens onto a dark navy backdrop with the movie playing on the
  left. Center the preview in a 16:9 box near `(60, 218, 1140, 641)` and
  preserve the DVD aspect and selected picture mode within it. Place
  `Settings` near `(1248, 54)`, and 94 px high rows at `x=1248–1824`,
  beginning at `y=124` with 10 px gaps and 18 px corner radii. Rows are
  Audio track, Subtitles, Picture, Camera angle, and Playback information.
  Place the live value under each label when known. Focus uses the same
  cyan fill and dark text as the main OSD.

## Controller and playback behavior

```text
                          [Timeline]
                               ↑↓
[Root menu] ↔ [Title menu] ↔ [Previous] ↔ [Back 10s] ↔ [Play/Pause] ↔ [Forward 10s] ↔ [Next] ↔ [Subtitles] ↔ [Settings]
                                                                                                                │ A
                                                                                                                ▼
                                                                                          [Audio track]
                                                                                                ↕
                                                                                            [Subtitles]
                                                                                                ↕
                                                                                             [Picture]
                                                                                                ↕
                                                                                          [Camera angle]
                                                                                                ↕
                                                                                       [Playback information]
```

- **A** opens the OSD while no authored DVD menu buttons are active.
  **Back** also opens it, including from a disc menu. Initial focus is
  Play/Pause. Up from the controls
  goes to the timeline when seekable; Down restores the last row focus.
  Left/Right on the timeline sends a 10-second seek; **A** toggles playback.
  On the control row, Left/Right moves across groups without wrapping and
  **A** activates the focused control. Root/Title hand control back to the
  authored DVD menu when the command queues successfully. Nonseekable
  controls are skipped in focus movement.
- Settings uses Up/Down. **A** cycles Audio and Camera angle with the
  existing session commands; Subtitles and Picture open a choice list.
  Playback information shows available title, chapter, time and track
  data. The main Subtitles shortcut opens the same list directly.
  **B** backs out one level and restores focus to the originating row or
  shortcut. **Back** dismisses the entire OSD.
- On the main OSD, **B** dismisses the controls; the playback loop still
  handles double-tap **B** within 350 ms before passing input to the OSD.
  A held **B** remains one press. With the controls hidden, D-pad/**A**
  navigate and select authored DVD menu buttons; **Y**, **X**, **Start**
  and shoulder input retain their playback shortcuts.
- Start with 5 seconds of inactivity before auto-hide during active movie
  playback. Reset the timer on relevant button edges. Keep the OSD visible
  while paused, in an authored still, or on a secondary panel. Restore the
  last valid main-row focus when reopening; fall back to Play/Pause when
  that control is unavailable or the disc has changed.

## Implementation and verification

1. **Static scene.** Replace the tile layout in `../Prism/src/PrismDvdOsd.cpp`
   with the three groups, fades and timeline at the measured anchors.
   Verify the layout at 720p in a screenshot before connecting new behavior.
2. **Reusable controls.** The installed XDK `xuirender.h` declares
   `XuiCreateLinearGradientBrush`, `XuiBrushSetXForm`, `XuiRenderCreateShape`,
   `XuiDrawShape`, and `XuiStrokeShape`. Build and cache native XUI brushes,
   rounded geometry and icon shapes once per OSD lifetime. Reuse the
   console-verified Open Sans atlas for labels. Retain shared-device
   state capture/restore and one `Present` per frame.
3. **Focus navigation.** Implement the graph and visibility rules within
   the OSD. Retain Prism's playback loop as the owner of the controller,
   double-tap exit, decoder updates and presentation.
4. **Secondary panels.** Use the same XUI controls in settings and choice
   lists. In `../Prism/src/main.cpp`, test a scoped viewport with the
   existing native video and overlay draws, passing preview dimensions
   to both and restoring the full viewport before the OSD. Verify that
   picture modes and DVD subpictures stay aligned inside the preview.
5. **Playback integration.** Reuse the existing DVD session commands for
   chapter changes, menu calls, 10-second seeks, and angle cycling.
   The current session only exposes a segment-local clock.
   Add a separate title-timing snapshot sourced from the active DVD
   navigation worker, with authored chapter boundaries and a compatible
   playback position. Audit `dvdnav_describe_title_chapters()` against
   the current libdvdnav fork (including the final program's cell range),
   validate monotonic boundaries, and keep disc I/O off the render thread.
   Match the playback position to the same title/PGC time basis; do not
   mix read-ahead or segment-local time with title duration. Use a single
   segment-local bar when title mapping is unavailable, with no synthetic
   chapter divisions. The session can queue angle changes today but does
   not expose the current angle or count; read them from the navigation
   worker before showing them in the UI.
6. **Console comparison.** Capture normal playback, timeline focus, and
   settings at 720p. Compare anchors, scale, contrast and preview placement.
   Exercise chapter/seek behavior across DVD transitions, authored menus,
   audio, subtitles, angles, picture modes, focus restoration, auto-hide,
   held/double-tapped B, eject and repeat playback. Record what runs on
   hardware separately from build results.

[playback]: https://i0.wp.com/9to5google.com/wp-content/uploads/sites/4/2025/04/YouTube-app-TV-redesign.jpg?ssl=1
[timeline]: https://www.androidauthority.com/wp-content/uploads/2025/09/YouTube-TV-new-UI-1.jpg
[settings]: https://miro.medium.com/v2/resize%3Afit%3A1400/1%2A0pfl8KANPQ4-4w-WVcctgg.jpeg
[settings-alt]: https://pbs.twimg.com/media/GxcGPhxXwAAR0mO.jpg
