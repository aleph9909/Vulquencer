# Vulquencer

A 64-step MIDI sequencer for the original Akai MPC Live in standalone mode.
Built for the touchscreen and main data wheel. The current package targets
ARMv7 and requires MPC OS 3.10.1 or later with External Plugin Support.

**Download [Vulquencer 1.3.0 for the original MPC Live](releases/Vulquencer-1.3.0-MPC-Live-ARMv7.zip).**
For rollback, keep a copy of [Vulquencer 1.2.0](releases/Vulquencer-1.2.0-MPC-Live-ARMv7.zip).
See the [release checksums](releases/SHA256SUMS).

## Install and route

1. Unzip the download. Copy `John Quintero - VST - Vulquencer` into
   `VST2 Plugins` at the root of a writable SD card or USB drive. When upgrading,
   keep the older plugin folder outside `VST2 Plugins`.
2. Enable **External Plugin Support** under **Preferences → Enhancements**,
   then add Vulquencer to a plugin track.
3. In **Preferences → MIDI / Sync**, enable **Track** and disable **Global**
   on **Step 32 MIDI Out**. Set the destination track's input to that port,
   channel 1 or All. Set its monitor to **In**. The destination can be
   an internal instrument or a MIDI track routed to an external synth.

For editing, recording and rollback instructions, see [INSTALL.txt](docs/INSTALL.txt).

## Edit and back up patterns

- Four pages of 16 steps, with pitch, velocity, probability and octave
  chance per step. Tap a pitch and turn the data wheel in semitones.
- **Default pitch** updates every step still using it. Turn a step's
  own pitch to set it independently. Tap **Use Default** to put the
  selected step back on the global pitch. Copies preserve that behavior.
- Tap **Patterns**, select **Slot** 01–32, then tap **Save Pattern** or
  **Load Pattern**. Saving replaces that slot. Files are stored in
  `Vulquencer Patterns` at the root of the plugin's drive.
- Back up the folder on your PC, or copy it to another MPC plugin drive.
  On restore, keep the filename format `Pattern-01.vqp` through
  `Pattern-32.vqp`. Use an unused number to import a pattern as a new slot.

The sequencer state also saves with the MPC project. Older projects open
with **C3** as the default pitch. Older C3 steps follow it and other pitches
keep their programmed value. Save a copy of an older project before
resaving in this version if you intend to reopen it with an older binary.

## Development

See [PORTING.md](PORTING.md) for the pinned SDK, build commands, ABI and
test coverage. Earlier versions were exercised on the original MPC Live.
This release passed local tests and ARMv7 emulation. Its new touchscreen
controls and writes to a physical MPC drive still need a hardware pass.

The bundled SDK ABI header is MIT-licensed. See
[vendor/inmusic-sdk-LICENSE](vendor/inmusic-sdk-LICENSE). A license for the
Vulquencer-specific source has not been selected.
