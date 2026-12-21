# ChipWrite

<img src="assets/chipwrite.png" width="96" alt="ChipWrite icon">

An SCC-style MIDI player written from scratch. The code, waveforms, instruments,
drums and interface are original; nothing is taken from GXSCC.

## Build

Windows (Visual Studio with C++ tools, CMake, Ninja, git):

    .\build.cmd

macOS or Linux (GitHub Actions builds both; Linux also needs SDL3's usual X11 or
Wayland and audio development packages):

    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build
    ctest --test-dir build -j 4

The first configure downloads SDL3, Dear ImGui and the Xiph codec libraries (ogg,
vorbis, FLAC). `-DCHIPWRITE_GUI=OFF` builds only the engine, tests and
command-line renderer; add `-DCHIPWRITE_CODECS=OFF` to build with no downloads
(no OGG or FLAC).

For 32-bit Windows, run the same CMake commands from an x86 developer prompt with
a separate build folder (`-B build-x86`).

### Windows XP

    .\build-xp.cmd C:\path\to\mingw32

This needs a 32-bit MinGW-w64 that uses msvcrt (built with GCC 13.2,
`i686-posix-dwarf`). The XP build has no MP3, AAC or video export, and its update
check is expected to fail for lack of TLS 1.2. It has not been run on Windows XP
itself.

## Releasing

Set the version in `CMakeLists.txt`, edit `docs/release-notes.md`, then push a tag
with the same number (`git tag v0.9.0 && git push origin v0.9.0`). GitHub Actions
builds the zips and the installer and publishes the release. `scripts/package.ps1`
makes the same zips locally.

## Programs

- `build/chipwrite` - the player. Drop a MIDI file on the window.
- `build/chipwrite-render song.mid out.mp3 [options]` - render without a window; the
  extension picks the format. Options can be combined: an engine (`--fm`, `--analog`,
  `--phase`, `--pluck`, `--organ`), an instrument set (`--nes`, `--amiga`, `--snes`,
  `--genesis`, `--gameboy`, `--x16`, `--c64`, `--pcengine`, `--sms`, `--triangle`, `--sf2 font.sf2`, `--pack`), a saved
  `--preset`, `--limits`, `--tempo`, `--transpose`, `--mute`, `--only`, `--normalize`, `--rate`,
  `--track` and `--length` for console rips, and `--stems` for one file per channel.
  Run it without arguments for the list. An `.xm` output writes a tracker module, and
  `.vgm` or `.nsf` a file for the console's sound chips.

## Layout

- `src/core` - MIDI loading, synth, effects, sequencer, playlist, audio and video export.
- `src/gui` - SDL3 and Dear ImGui front end.
- `tests` - behaviour checks on rendered samples.

## Features

- Format 0/1/2 MIDI, RMI and MacBinary-wrapped files
- 2 x 16 channels, 64 voices; CC0/1/7/10/11/64/120/121/123, channel aftertouch,
  pitch bend, RPN bend range and tuning; GM, GM2, GS, SC-88 and XG resets
- Seeking that restores held notes; speed, loop, mute, solo, Mute All
- Level meters, key display, per-channel waveforms, scope, tempo and time base
- Lyrics and titles in UTF-8 or Shift-JIS
- Instrument and drum sets, including Famicom/NES, Commodore Amiga, Super Nintendo / GBA,
  Sega Genesis / Mega Drive, Game Boy, Commander X16, Commodore 64, PC Engine and
  Master System styles, a
  triangle-wave set, and your own
  SoundFont (.sf2, .sf3) files, with modulators, filters and effect sends; detune, envelopes, mono, low-pass, sample rate,
  audio buffer and redraw rate; saved as you go
- Playlist with folders, shuffle, repeat, drag to reorder, M3U loading and saving; recent files; convert the whole list
- Reverb and chorus following CC91 and CC93; a different engine per channel;
  sliders for filter, string, phase and organ drawbars
- Piano roll, 32-step waveform editor, live MIDI keyboard input (Windows)
- Falling-notes MP4 video export at 720p or 1080p (Windows)
- Eight colour themes and a custom one
- Song editor in the piano roll: start a new song or change one; copy and paste, velocity,
  instruments, tempo, loop sections, undo and redo, saving as MIDI (the first save over an
  existing file keeps the original beside it as `.bak`)
- Volume, expression, pan, modulation and pitch bend drawn as curves under the notes
- Effects on single notes: slides, arpeggios, echo and pulse width. MIDI files keep them;
  other players leave them out
- Recording from a MIDI keyboard, with a metronome and snapping to the beat
- Export to a tracker module (.xm), with the instruments as samples
- Export for the real sound chips: VGM for the Famicom, Game Boy, Master System and
  Genesis sets, and NSF for the Famicom one
- Skins that change the whole look, including your own with a background picture
  (Settings, Look, Open skins folder)
- Plays tracker modules (MOD, XM, S3M, IT) and console rips (NSF, GBS, SPC, VGM and VGZ),
  including the Famicom expansion chips VRC6, FDS, MMC5, N163 and Sunsoft 5B; every track of a
  rip in turn, with a length you can set where the file has none
- Interface in English or Japanese
- Music library with search, favourites and play counts; gapless playback or crossfade
- Visualizer: falling notes, a scope per channel or a spectrum, full screen (F11), and video
  export at 30 or 60 fps with a title, lyrics that light up as they are sung (Windows),
  a background picture and phone-shaped sizes
- Instrument designer: draw the waveform, set envelope, vibrato and arpeggio, share packs
  as `.cwpack` files
- Stem export, one file per channel
- Equalizer, loudness levelling, transpose, tempo slider and saved sound presets
- Compare two sounds, A and B, while a song plays
- Optional hardware note limits for the console sets: only as many notes as the machine
  had channels, with chords that do not fit played as fast arpeggios
- Mini player, media keys, "Open with" for MIDI files and a single window
- Updates: tells of a new release at startup and installs it on request, both for the
  installed program and an unzipped one; on Linux and macOS it needs `curl` (the check
  can be turned off in Help)
- Keyboard: Space, arrows, N/P, S, L, Ctrl+O, Ctrl+E, Ctrl+S, Ctrl+Z, Ctrl+Y, B, F1
- FM mode: two operators, 16 parts, 36 melodic and 5 rhythm voices
- Analog (subtractive), phase distortion, plucked string and additive organ engines
- SCC mode 1 with custom waveforms by SysEx
- Export to WAV, OGG Vorbis and FLAC; on Windows also MP3 and AAC (.m4a or .aac).
  Lossy formats are about 192 kbit/s; MP3 and AAC use 48 kHz unless set to 44.1

## SCC mode 1 SysEx

    F0 7D 77 57 33 <function> <data...> <checksum> F7

The low seven bits of function + data + checksum must be zero. The message
format follows GXSCC's published description, so songs written for it should work.

| Function | Data | Meaning |
| --- | --- | --- |
| 00 | 1 byte | 01 turns SCC mode 1 on, 00 turns it off |
| 01 | 65 bytes | wave number, then 32 samples as high, low nibble pairs |
| 11 | 33 bytes | wave number, then 32 high nibbles |

Program Change selects the waveform. It is silent until defined.

## Not included

- RCP files (GXSCC used a separate third-party converter)
- Opening Windows shortcuts to MIDI files
- Noise in SCC mode 1 (GXSCC did not have it either)
- AdLib instruments in S3M files, and VGM files for chips other than the
  YM2612, SN76489, AY-3-8910, Game Boy and NES, or with two of the same chip
- Bank select variations (GXSCC ignored them too)

## Untested

- Instrument, drum and FM sounds have not been tuned by ear
- macOS and Linux builds have not been tried by hand (the Linux one runs the checks in CI)
- S3M, IT, SPC and VGM playback and the Famicom expansion chips are checked with files made for
  the tests, and the SPC700 processor against public test data, but not with many real songs

## License

MIT, see `LICENSE`. The build downloads SDL (zlib license), Dear ImGui (MIT), and
libogg, libvorbis and libFLAC (BSD-style); each keeps its own license.
