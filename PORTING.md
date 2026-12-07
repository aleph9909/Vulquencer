# Porting and reproducible releases

## Status

The original implementation must be imported, not re-created from its feature description. This document describes the release gates; it is not a tested build recipe. Exact compiler, sysroot, SDK, framework, packaging script and dependency versions must be recovered from the original source.

## Required source and release artifacts

- Complete original source tree, preferably with Git history and the v1.2.0 revision.
- Original build scripts, build configuration, pinned dependencies and applicable license notices.
- VST2 interface implementation, host integration, UI skins, control bindings and state serialization.
- MIDI output/routing implementation, sequencer logic and existing automated tests/host simulator.
- Original `Vulquencer-1.2.0-MPC-Live-ARMv7.zip`, including all files under `VST2 Plugins`.
- A documented toolchain and exact clean-build commands, SHA-256 of the distributed archive, and build/test results.
- The previous Step 32/Vulquencer releases where available, for rollback and state compatibility.

Retain the established plugin identity, parameter IDs, state format, directory layout and MIDI port name unless a deliberate compatibility migration is documented. Do not publish proprietary SDK headers, vendor firmware, credentials, private keys, machine-specific configuration or assets without redistribution rights.

## Build target and portability

The existing release targets 32-bit ARMv7 Linux on the original MPC Live. Treat the original build scripts and tested binary as the reference. Do not substitute an ARM64, x86 or desktop VST build for the ARMv7 standalone package.

Before building for another model:

1. Record the model, exact firmware build, external plugin support, CPU architecture and userspace ABI.
2. Compare the original plugin's ELF header, floating-point ABI, loader requirements and shared-library dependencies with the target.
3. Use a matching cross-compiler and compatible sysroot. Preserve the external plugin directory layout, host-facing entry points, skin format and MIDI routing behavior.
4. Build and stage the entire plugin folder, not just its shared library.
5. Verify the staged output against the original package structure and test on the exact target. Do not declare a new architecture supported from compilation alone.

Example inspection commands on a Linux development computer, after the source and package are available:

```sh
unzip -t Vulquencer-1.2.0-MPC-Live-ARMv7.zip
sha256sum Vulquencer-1.2.0-MPC-Live-ARMv7.zip
unzip -l Vulquencer-1.2.0-MPC-Live-ARMv7.zip
# Run these against the actual shared library extracted from the archive:
file /path/to/plugin.so
readelf -h -A -d /path/to/plugin.so
readelf -Ws /path/to/plugin.so
```

Use the original project's documented build commands after import; a generic cross-compiler invocation cannot reconstruct the host integration.

## Release acceptance checklist

- [ ] Source imported; original revision and provenance recorded.
- [ ] Clean ARMv7 build completes with the documented toolchain.
- [ ] Plugin archive extracts successfully; complete UI/assets included.
- [ ] ELF architecture, ABI, dependencies and exported entry points checked.
- [ ] Plugin loads in standalone External Plugins without crashing.
- [ ] Transport start, stop, restart, tempo changes and loop boundaries behave correctly.
- [ ] Step length 1–64, page changes, pitch edits, on/off, velocity and gate work.
- [ ] Trigger and octave probabilities respect their ranges; octave-up/down selection is mutually exclusive.
- [ ] Copy page copies all 16 steps and their settings; page 4 offers no next-page copy.
- [ ] Internal and external MIDI playback continues when the plugin track is selected.
- [ ] Recording the destination track works; stopping playback produces no stuck notes.
- [ ] Save/reopen retains state, routing and parameter values.
- [ ] Previous project compatibility checked; rollback package retained.
- [ ] License and redistribution review complete.
- [ ] Release ZIP and checksum published with exact supported hardware/firmware and test status.

## Release conventions

Use versioned archives and Git tags that match the source revision. Publish the original binary package as a GitHub Release asset after verification, rather than mixing untracked build intermediates into source control. Keep earlier release assets available for rollback. Do not label an incomplete import as a functional release.
