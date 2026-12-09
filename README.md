# Vulquencer 2.0.0

An ARMv7 sequencer and optional one-way Volca FM2 editor for the original
standalone MPC Live. Version 2.0.0 brings the FMQuencer 1.7.2 feature set
into Vulquencer, including per-step note length, operator routing diagrams,
DX7 voice loading, and separate pattern and patch registries.

[Download the MPC Live install ZIP](../../raw/main/releases/Vulquencer-2.0.0-MPC-Live-ARMv7.zip)
and see [installation and migration](docs/INSTALL.txt).

The four sequencer pages retain the 64-step engine, chance, octave variation,
and page copy. Note B mirrors the pattern on its own notes-only output.
The Volca track carries sequencer notes. Both sound-control CC and voice
SysEx go directly to the physical MPC MIDI OUT selected under FM Out, following
the ALSA approach used by [Sysex Bandit](https://github.com/dreamstaticsounds/sysex-bandit).
The editor uses a single outbound MIDI cable. Send Voice sends the six-operator
voice and recalls the two effects and algorithm on activation.

The Volca tab controls the sound currently loaded on the Volca using CC.
The six operator sub-tabs have fixed, independent parameter indices and
Q-Link mappings. Each has sixteen numeric controls. The four rate rows show the level
transition, and the level rows identify the attack, intermediate, held and release targets. They edit a
local voice starting from a basic additive patch. Enable Send Voice to load
that voice into the Volca's temporary edit buffer and send operator edits after a short pause in movement.
Zero OP Envelope clears the displayed operator’s four rates and four levels. The supported Korg messages and packed voice layout
are in the [FM2 MIDI implementation](https://cdn.korg.com/us/support/download/files/b0ec4b721695a217d1ecaa248a93ab78.txt).

The audio callback uses fixed-size note queues and lock-free parameters.
The MIDI worker packs and sends CC and voice messages. Projects store the
sequence, routing and local voice. Restoring a project disarms the voice
sender and leaves the hardware sound untouched until you enable Send Voice.

On any sequencer page, **Default pitch** changes steps that follow the
default. **Use Default** returns the selected step to that pitch. The
**Patterns** tab has separate Pattern and Patch slot selectors with 32 slots
each. Use FM Editor Off to hide the patch registry and DX7 voice browser.
With Send Voice on, a patch recall goes to the Volca while the pattern
keeps playing. Copy **Vulquencer Patterns** from the plugin drive to a PC
for backups. The two registries can each read their part of an old
combined save if that slot has no separate file.

The Patterns page also loads individual Industrial & Metal DX7 voices. See
INSTALL.txt for the bank download and placement. Imported voices retain the
original DX7 parameters, including those without editor controls. To run the
real-bank integration test, set VULQUENCER_TEST_BANK to the downloaded file.

## Rebuild and test

Linux, Git, Python 3 with Pillow, DejaVu Sans Bold, GCC and Zig 0.15.2.

```sh
git clone https://github.com/inmusic-software/mpc-plugin-builder-sdk ../sdk
git -C ../sdk checkout c2a720c87dd68cec2d95fe0382099f9b279c3707
tools/test.sh
tools/test.sh --sanitize
python3 tools/release.py ../sdk --zig /path/to/zig
```

The SDK ABI license is in vendor/inmusic-sdk-LICENSE. Tests use a simulated
ALSA endpoint and exercise transport, channel isolation, one-way CC and
SysEx, and legacy project restore. Physical Q-Link and MPC MIDI routing are
covered by the hardware checks in INSTALL.txt.
