# IFSynth stability

Which parts of IFSynth can run away (output growing without limit, or turning into NaN), under what
conditions, and what is planned about it. Reviewed 2026-12-27 at `979049a`. The open work is in
[MILESTONES.md](MILESTONES.md), section "Stability".

## Summary

- **Fixed: the low-pass could run away.** A fast, deep LFO on the cutoff drove it to NaN, and closing the cutoff quickly made a loud burst. Both were in 0.9.5 and are gone with the filter that replaced it on 2026-12-27.
- No other runaway was found.
- A NaN, if one ever arose, would stay until the host reactivates the plugin.

"Unstable" here means a pole outside the unit circle, a feedback loop with gain above 1, or state that
grows although every fixed setting is stable. "Measured" means the project's own source was compiled and run;
"by reading" means it was not.

## The low-pass while its cutoff moves (fixed)

Until 2026-12-27 `src/Module/ButterLow4.hpp` was two direct-form biquads. At any fixed cutoff a control can reach they
were stable; the trouble was what their state meant. It held past outputs, so a new cutoff read it as something else:

- **Closing the cutoff quickly** turned it into a large, slow ramp, and the DC blocker turned that into a long offset.
- **Moving the cutoff fast and deep**, over and over, pumped energy in until the output was NaN. Every fixed setting was
  stable, so checking the poles couldn't show it.

Through the real modulation route (LFO 1 on the cutoff at full depth, ±4 octaves), the released 0.9.5 reached NaN at 7
of 270 combinations of rate, depth, cutoff and resonance, the fastest in 0.66 s. It took an LFO of 64 Hz or more and full
depth, at resonance as low as 2.

A 20 Hz lower limit on the cutoff shortened the burst and ended the long offsets, but didn't stop the runaway.

### The replacement

`ButterLow4` is now two state-variable stages, whose state is each stage's own band-pass and low-pass value. At a fixed
cutoff it sounds the same: its response matches the biquads' to within `float` rounding. While the cutoff moves fast at high
resonance it sounds different, usually quieter. It costs about 1 ns more per sample per channel. The 20 Hz limit stays, a
NaN cutoff becomes 20 Hz, and the knob's range is unchanged, so its bottom 1.5 octaves sound the same.

Measured through the whole voice at 48 and 192 kHz, moving the engine's cutoff parameter. "Fast sweeps" are 16 to 128 Hz, 4
and 8 octaves deep, at Q 2, 5 and 20:

| Closing, worst case at Q 20, as a multiple of the note | 0.9.5's filter | With a 20 Hz floor | Now |
|---|---|---|---|
| Knob, one step | 10.7 | 6.7 | 0.73 |
| Knob, over 100 ms | 4.8 | 4.3 | 1.03 |
| Cutoff to -14 in 10 ms | 7.0 | 4.5 | 0.73 |
| Knob, one step: left after 1 s | 3.3 | 0.35 | 0.02 |
| Fast sweeps that reached NaN, of 144 | 13 | 13 | 0 |

`test/pm_lpf_test.cpp` checks all of this, and fails on both older versions. `ifs-clap` runs the real LFO route through the built plugin: 0 of 36 settings run away, against 6 in 0.9.5.

The low-pass's state still survives a voice reset.

## NaN stays in the output stage

`src/Module/FinalModule.cpp` has a DC blocker (stable, pole about 10 Hz) and a limiter. The limiter bounds
large values, but NaN passes through it. The DC blocker comes first and keeps what it is given: an infinity turns
into NaN there one sample later, and a NaN never leaves. The module has
no reset procedure. One bad voice therefore silences or corrupts the whole instrument until the host
deactivates and reactivates the plugin, which rebuilds the voices. By reading; with the new
low-pass, no setting was found that produces a NaN here.

## Every recursive part

| Part | Verdict | Why |
|---|---|---|
| Low-pass (`LPFilterModule`) | Stable since 2026-12-27 | See above |
| IFS oscillators and LFO | Bounded | Squash is clamped to ±0.99 and the recursion depth is at most 8, so there is no open-ended loop (by reading) |
| Final DC blocker and limiter | Stable, but keeps NaN | See above |
| Slew limiters | Stable | Bounded steps toward the target. They recover after a NaN input |

## Fixes proposed

1. `LPFilterModule`: add a reset procedure that clears the state, as ModicumFM has.
2. `FinalModule`: treat a non-finite input as 0 and clear the DC blocker's state; add a reset procedure that clears it too.

## Unit tests proposed

1. Reset: after a voice reset the low-pass gives silence for silence.
2. IFS core: Squash at both ends, full depth, output within a fixed bound.
3. Non-finite input: feed `FinalModule` NaN and infinity, then a sine; the output is finite throughout and the sine comes back.

## Limits of this review

- Sweeps sample the settings; they don't prove every combination safe.
- The builds were Apple clang on arm64. Rounding, and so the exact notes that fail, can differ with another
  compiler, with fused multiply-add, or on x86.
