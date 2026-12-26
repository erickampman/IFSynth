# Changelog

All notable changes to IFSynth. Versions follow the git tags; the format is
[Keep a Changelog](https://keepachangelog.com/).

## [Unreleased]

### Changed

- The editor's knobs are flat: a solid cap with a pointer, and a ring in the panel's colour that
  shows the value. On the pitch, fine-tuning and Depth knobs the ring fills from 0, which has a
  small mark at the top.
- The CC # knobs turn in whole steps, and a click of the wheel is one step.

## [0.9.5] - 2026-12-24

### Fixed

- Linux: the VST3 could crash its host when its editor was opened a second time (in REAPER,
  clicking the plugin's name in the FX window does this). The CLAP and the macOS builds were not
  affected.

## [0.9.4] - 2026-12-24

### Added

- The editor's header shows the version; a build off a release's tag adds its commit.

## [0.9.3] - 2026-12-19

### Fixed

- macOS: after the editor was dragged to a display with a different scale (a Retina and a
  non-Retina screen), it kept its old look until clicked. It now redraws once the move settles.

## [0.9.2] - 2026-12-08

### Added

- Ten factory presets: FractalPad, PressurePad and FractalDrift (pads), SyncLead, FractalBass
  and WobbleBass (mono), GlassBell, FractalPluck, FractalOrgan and LoopPulse.
- The help page lists the factory presets, with their voices and a line on each.

## [0.9.1] - 2026-11-26

### Added

- VST® 3 and, on the Mac, AUv2 in the download, beside the CLAP.

### Changed

- Help opens the help page in a window of the plugin's own, not in the web browser. Nothing is
  written to the temp folder, and on Linux no web server runs in the host any more.

## [0.9.0] - 2026-11-14

First public preview.

### Added

- Fractal synth: oscillator, envelopes and LFOs shaped by IFS fractals drawn and edited in the
  editor.
- Two LFOs and two CV mixers for modulation.
- MIDI 2.0 notes taken directly, so a Pitch 7.9 note plays its exact pitch; MPE and CLAP note
  expressions too.
- CLAP plugin for Linux (x86-64) and macOS 26 or later (Apple Silicon).

VST is a registered trademark of Steinberg Media Technologies GmbH.
