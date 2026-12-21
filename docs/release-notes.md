**New since 0.8.0**

- Updates itself: a window tells of a new version, shows what changed, and installs it if you like.
  0.8.0 cannot do this yet, so this version still has to be downloaded by hand
- Reworked sound for the Famicom, Amiga, Super Nintendo / GBA, Genesis, Game Boy, Commander X16 and
  Triangle sets: high notes are free of false tones, and envelopes, vibrato and overtones move smoothly
- Amiga and Super Nintendo play longer samples that change as they sound, 14 kinds instead of 12
- Genesis and X16 have 28 FM patches instead of 16, brighter when played harder
- Famicom and Game Boy notes begin on another pulse width, and their snares, kicks and toms combine
  the noise with the triangle or wave channel
- NSF, GBS and VGM rips play the NES and Game Boy pulses and waves without false tones

**Fixed**

- A drum hit again no longer clicks, and closing the hi-hat ends the open one
- FM and pulse sounds no longer thump from a constant offset
- The sound no longer depends on the audio buffer size
- "Reset all controllers" also lets go of the key pressure
- Damaged NSF and GBS files can no longer stall the program for seconds
- Loudness levelling measures again when the drum set changes

**Which download?**

- `setup-x64.exe`: installer for 64-bit Windows.
- `windows-x64.zip` or `windows-x86.zip`: unzip and run, 64-bit or 32-bit.
- `linux-x64.tar.gz`, and `macos-arm64.tar.gz` when attached: untested builds.
- `windows-winxp.zip`: for Windows XP. No MP3, AAC or video export, and no updates from within the
  program. Not yet tested on XP itself.

The programs are not code-signed, so Windows SmartScreen may warn on first run.
