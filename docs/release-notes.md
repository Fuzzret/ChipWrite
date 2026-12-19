**Which download?**

- `setup-x64.exe`: installer for 64-bit Windows.
- `windows-x64.zip` or `windows-x86.zip`: unzip and run, 64-bit or 32-bit.
- `linux-x64.tar.gz`, and `macos-arm64.tar.gz` when attached: untested builds.
- `windows-winxp.zip`: for Windows XP. No MP3, AAC or video export. Not yet tested on XP itself.

**New since 0.7.0**

- Plays S3M and IT modules, and SPC, VGM and VGZ rips; NSF files with the VRC6, FDS, MMC5, N163
  and Sunsoft 5B chips. Not yet tried on many real files
- Every track of a console rip plays in turn, and you can set how long each one lasts
- Editor: redo, Ctrl+S saves straight to the file, snapping notes to the grid, and drawing volume,
  expression, pan, modulation and pitch bend
- Metronome, and recorded takes that snap to the beat
- Export to a tracker module (.xm)
- Videos at 60 fps, with lyrics that light up as they are sung
- Playlists can be reordered by dragging, and loaded and saved as M3U
- Settings are saved as you go, not only on exit
- The command-line renderer combines options and adds tempo, presets and stems

**Fixed**

- Broken MIDI files play up to where they are cut off, and broken files in a playlist are passed over
- Edits next to each other no longer lose notes, and files are replaced safely when saving
- Cancelling works while loudness is being measured
- Restore defaults also resets the tempo and language, and keeps presets tied to songs

The programs are not code-signed, so Windows SmartScreen may warn on first run.
