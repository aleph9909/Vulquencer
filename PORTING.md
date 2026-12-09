# Build and port Vulquencer

The source targets a standalone Linux VST2 host on the original ARMv7 MPC
Live. It descends from Step 32 and retains VST ID `Jq32`, the original
`Step 32 MIDI Out` ALSA port name and the original core step parameter indices. Vulquencer 2 brings in the optional
FM editor and two MIDI note outputs from FMQuencer 1.7.2.

## Clean build

Use Linux with Git, GCC, Python 3 with Pillow, DejaVu Sans Bold and Zig
0.15.2. From the checkout:

```sh
git clone https://github.com/inmusic-software/mpc-plugin-builder-sdk ../sdk
git -C ../sdk checkout c2a720c87dd68cec2d95fe0382099f9b279c3707
tools/test.sh
ASAN_OPTIONS=detect_leaks=0 tools/test.sh --sanitize
python3 tools/release.py ../sdk --zig /path/to/zig
```

The script generates the skin assets, links the Cortex-A17 ARMv7 hard-float
plugin, validates the manifest and bindings, and runs the plugin regression suite. The SDK host simulator probes the plugin ABI and parameter bindings.
It writes the full install ZIP to `dist/`. The install folder contains the
manifest, version metadata, binary and complete plugin skins. The supplied
ZIP is a build of this source, with its checksum in
[releases/SHA256SUMS](releases/SHA256SUMS).

## Port boundaries

- `src/sequencer.hpp` converts host PPQ and tempo into step and gate events.
- `src/midi.hpp` queues audio-thread events and writes ALSA MIDI on a worker.
  The monitor route inside the MPC carries those events to the destination.
- `src/plugin.cpp` binds the host ABI and parameters, schedules display
  updates, and serializes state. It accepts Step 32, Vulquencer 1.x and
  FMQuencer project chunks. The old 342-byte Vulquencer chunk stores default
  pitch and pattern slot information, independent of the FM routing layout.
- `src/pattern_files.hpp` writes the portable chunk to numbered slot files.
  The display worker locates the mounted drive via the loaded shared
  object's path under `VST2 Plugins`. Pattern saves write a temporary file
  and replace the slot atomically after the file is synced. Disk work and
  host refreshes run outside the audio and MIDI callbacks.
- `tools/skin.py` emits the MPC's sequencer, FM and registry pages from the fixed parameter indices.

For a different target, confirm the MPC model, firmware, external plugin
support, ELF class, ARM float ABI, glibc and available ALSA interface. Build
and stage the complete plugin folder. Inspect the extracted binary with
`readelf -h -A -d` and confirm it exports `VSTPluginMain`. A desktop VST build and
an ARM64 build require separate host testing.

## Verification

Local tests cover transport, gate, chance, step editing, copy, legacy
project recall, default and fixed pitches, MIDI note-offs and numbered file
save/load including a backed-up file restored under a different number.
Use an ARM host simulator under QEMU to verify that the packaged ARMv7 binary loads and exposes its parameters.

On the target MPC, check touchscreen and wheel response, MIDI playback and
recording while editing, saving to a real USB or SD volume, and loading a
pattern returned from a PC. Use an older binary with a backup project for
rollback. Confirm platform-specific behavior before claiming support.
