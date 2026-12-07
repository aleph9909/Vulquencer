# Vulquencer

A minimal, hardware-oriented MIDI step sequencer for the Akai MPC Live, originally developed as Step 32. Designed for standalone operation with the MPC touchscreen and data wheel.

**Repository status:** Documentation bootstrap. The original v1.2.0 plugin package and source have not yet been imported. There is no downloadable release in this repository yet.

## Features (v1.2.0)

- 1–64 steps, arranged in four pages of 16.
- Per-step enable/disable, pitch (note and octave), velocity, trigger probability, octave-up and octave-down probability.
- Global gate and velocity controls.
- Data-wheel pitch editing, selected-step and playback-position indicators.
- Copy the current 16-step page to the next page (pages 1–3).
- Black and magenta interface.
- MIDI routing to internal or external instruments, including while editing the plugin.
- Project state save and recall.

## Compatibility

The original target is the first-generation MPC Live, standalone, with MPC OS 3.10.1 or later as the development target, using an environment that supports external Linux VST2 plugins. The delivered build was ARMv7. This is not a claim of compatibility with every MPC OS version, stock firmware configuration, MPC model or desktop DAW. Other hardware and OS combinations require testing.

## Installation (once the original release is imported)

1. Obtain `Vulquencer-1.2.0-MPC-Live-ARMv7.zip`.
2. Extract the archive. Preserve its `VST2 Plugins` directory structure and all plugin assets.
3. Back up the previous `John Quintero - VST - Step 32` folder if upgrading. Retain the old version separately for project rollback.
4. Copy `John Quintero - VST - Vulquencer` into the `VST2 Plugins` directory on the SD card or USB drive used by the MPC.
5. On a compatible MPC environment, enable External Plugin Support under Menu → Preferences → Enhancements, if needed.
6. Add Vulquencer to a plugin track through External Plugins. Test it in a new project before opening important existing projects.

No firmware installation, system partition modification or root access is part of this plugin-copy procedure. If External Plugin Support is unavailable, stop and consult the documentation for your exact environment rather than modifying firmware based on this README.

## MIDI routing

The MIDI output port retains its original name, **Step 32 MIDI Out**, despite the plugin rename.

1. Open Menu → Preferences → MIDI/Sync → Input Ports.
2. For Step 32 MIDI Out, turn Global OFF and Track ON.
3. On a separate destination track, set MIDI input to Step 32 MIDI Out, input channel to All, and monitoring to In.
4. Select an internal instrument or configure an external MIDI output port/channel on the destination track.
5. Start the MPC transport. Return to Vulquencer and confirm that notes continue while editing the plugin. Arm the destination track if you want to record the generated notes.

Avoid routing the destination back into Vulquencer or duplicating the input through global routing.

## Development and porting

See [PORTING.md](PORTING.md) for the import requirements, build verification and hardware validation checklist.

The earlier Step 32 versions were tested by the developer on the original MPC Live. The v1.2.0 page-copy implementation was reported to pass host simulation, state round-trip and ARMv7 checks; physical touchscreen validation of that specific release is not established here.

## License

No license has been selected for this repository yet. Third-party code and assets must retain their original licenses. Do not assume that public visibility grants redistribution rights.
