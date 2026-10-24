# 136 — The SNES echo's host-rate conversion: band-limited in Normal AND High

**The round.** The user, 2026-10-24: *"In 'High quality' mode the reverb sounds really nice. but when we
implemented echo I think we kinda missed the 'nice' sounding implementation for it, any way we can make the
SNES echo not alias in normal and high quality modes? (this shouldn't be an emulation, it's just high
quality versions of what we have)"*

The answer is yes, and it was two separate conversion defects, both in `core/chip/snes_echo.*`. The S-DSP
echo itself was — and still is — the hardware arithmetic (8-tap FIR, EDL/EFB/EVOL/FLG, per-voice EON); what
was missing was the same treatment `spu_reverb.h` had already received for the PS1 side: a band-limited
way in and out of the chip's 32 kHz rate.

## 1. What the first implementation did, and what each half costs

The unit runs at 32 kHz. The render runs at the host rate (44.1 or 48 kHz; the Preferences quality setting
does not change the rate). The first implementation converted with:

* **Input:** the host samples that arrived between two DSP steps were **box-averaged** into one 32 kHz
  value. A box average is not a low-pass. At 44.1 kHz the step spans 1.378 host samples, so some steps
  average two samples and some average one — and a one-sample step passes everything above 16 kHz straight
  into the echo send, where it folds to `|32000 − f|`. A 19 kHz send became a 13 kHz whistle at very nearly
  the send's own level.
* **Output:** the wet return was **zero-order held** between steps. That is what the console does, and it
  puts an image of every tail component `f` at `32000 − f`. For the 10–16 kHz part of a tail the image
  lands at 16–22 kHz, i.e. inside the audible band: a bright, metallic edge. (The PS1 reverb's comment in
  `spu_reverb.h` describes the same mechanism at 22.05 kHz, which is why its High path already had a
  windowed-sinc reconstruction.)

Because the old code is no longer in the tree, the "before" figures below are reconstructed from the old
algorithm with the same probes (`scratch/lead/echo_old_metrics.py`), and the "after" figures are printed
by `build-ui/tests/snes_echo.exe` sections [11]/[12]:

| probe | old conversion | new conversion |
|---|---|---|
| 19 kHz send, 44.1 kHz host — fold to 13 kHz | 0.9 dB **below** an 8 kHz passband control | **59.3 dB below** |
| 19 kHz send, 48 kHz host — fold to 13 kHz | 2.1 dB below | **51.2 dB below** |
| 12 kHz tail — 20 kHz image | **4.8 dB below** the 12 kHz tail | **57.2 dB below** (44.1k), **82.1 dB** (48k) |

Read the first row literally: the old echo reproduced a 19 kHz component as a 13 kHz component at almost
full level. That is the aliasing the user heard; the 20 kHz image was the "less nice" part of the tail.

## 2. What changed

Both directions are now converted with the Blackman-windowed sinc that `spu_sinc.h` already builds for the
voices and the PS1 reverb, held as Q20 polyphase tables (256 rows, linear interpolation between adjacent
rows, all rows unity-DC):

* **Input (65 taps at the host rate, cutoff 16 kHz = the S-DSP's Nyquist).** The step's input is evaluated
  at its exact fractional host position from a 65-sample host history. Above 16 kHz the kernel is in its
  stopband, so nothing folds into the echo. At a host rate above 32 kHz the kernel is stretched by
  `hostRate / 32000` so the cutoff stays at 16 kHz; below 32 kHz the plain reconstruction kernel is already
  the widest band the host samples carry.
* **Output (49 taps at the 32 kHz step rate).** The wet return is reconstructed at the exact fractional
  step position instead of held. The kernel is centred on the newest step minus 24, so the 49-step wet
  ring is exactly its window; that is where the fixed reconstruction delay comes from.

**Both quality modes use this path.** The user asked for no aliasing in Normal *and* High, and this is
deliberately not an emulation: the console's own conversion is not being reproduced, the effect is being
rendered properly. `RenderQuality` still selects the voice interpolation and the PS1 reverb's own
reconstruction; the one exception is documented at the `RenderQuality` enum in `play/player.h`. The echo's
S-DSP arithmetic is untouched at 32 kHz.

**At a 32 kHz host rate the unit bypasses both conversions** and runs one step per frame with the current
host sample — byte-for-byte the old exact path. That is why every sample-exact test (`snes_echo` [2]–[7],
the Player-level [9], and every pinned 32 kHz render) still passes unchanged, and why
`hostRateConverted()`/`wetDelayHostSamples()` exist for the checks.

**Cost and latency.** The conversion is a fixed delay on the wet return only: `H_in + H_out * (hostRate /
32000)` host samples = 65 samples at 44.1 kHz (**1.47 ms**) and 68 at 48 kHz (1.42 ms), 0 at 32 kHz. That is
under 2% of the shortest EDL the S-DSP offers (16 ms), and it is a constant, so the reported delay is a
fixed number rather than a per-song approximation. It is about 4.3 million multiply-adds per second at
44.1 kHz, negligible beside the 24-voice render.

## 3. What did not change

* The 32 kHz S-DSP arithmetic: the 8-tap FIR and its SAR-6/tap-order/wrap/clamp rules, EDL's
  `512 × EDL` delay, EFB feedback and its deliberate clamp, EVOL, the FLG write-enable, EON routing,
  and the `Result = S & 0xFFFE` mask. `snes_echo` checks [2]–[7] are unchanged and still green.
* The echo's level. Both kernels have exactly unity DC gain (every phase row sums to the Q20 scale), so a
  sustained note reaches the echo at the same level as before; only the out-of-band content differs.
* The PS1 path. A PlayStation source carries no `SnesEchoState`, so the unit is inert and no kernel is
  built; the PS1 reverb tests are untouched.
* The 32 kHz host rate. `configure(..., 32000.0)` is still sample-for-sample the hardware path.

## 4. Verification

`tests/snes_echo.cpp` grew from 67 to **102 checks**; the new sections are the falsifiable ones:

* **[8]** at 44.1 and 48 kHz: the impulse's leading edge is at the nominal EDL delay + `kSnesEchoInputHalf`,
  and the peak at EDL + `wetDelayHostSamples()`; the 32 kHz control has no conversion delay and its first
  wet sample is still exactly `EDL × 512`.
* **[11]** a 19 kHz send must not fold to 13 kHz at either host rate, with an 8 kHz passband control that
  must pass at the unit's own level. A regression to the box average fails this by ~50 dB.
* **[12]** a 12 kHz tail must not carry a 20 kHz image, and the tail itself must stay at unity. A
  regression to the zero-order hold fails this by ~35 dB.
* **[13]** the Player at 44.1 kHz: the converted echo is audible, raises the peak, and its tail decays.
  This is the integration check — a conversion that returned zeros would pass [11]/[12] and fail here.
* **[14]** a REAL FF5 snapshot (`101 Ahead on our Way.spc`, fixture-gated) decoded through the shipping FF5
  importer and rendered at 32, 44.1 and 48 kHz with the Player's echo bypassed (dry), soloed (wet) and
  normal. Measured: dry 0.2520/0.2522/0.2520, **echo-only 0.1163 / 0.1162 / 0.1162** — the converted echo's
  level is the hardware path's at every rate, to the printed digits — and the full mix is 0.322/0.325/0.325.
  This is the check that a host-rate conversion wired at the wrong level would fail.

Also run in the same round: **full `ctest` 158/158** in `build-ui` (twice: once on the code, once after the
[14] addition); **all 16 selftests pass** against `build-ui/ui/akseq-verify.exe` linked from the same
objects (the user's running shell held the canonical link); zero compiler warnings in the build log. The
measurements in section 1 are the program's own printed figures, not a summary.

## 5. The packaged binary

`tools/package_dist.ps1 -BuildDir build-pkg` was run from a CLEAN worktree at commit `2ab0239` (the shared
`build-ui` shell could not relink while the user's own `akseq-qt.exe` was running; no process was killed).
It produced `dist/8Cetra-2ab0239-win64.zip` (SHA256 `1D94B812AFF197D3E062FD41358DB5411810885A49C3A076E5DE477CB507C4CD`,
36 files, 16.6 MB), whose README-FIRST records commit `2ab0239`, and whose isolation checks passed: import
audit, launch + screenshot, `--selftest-ui`, and both `--ui-strings` locales. Its two FF7-fixture checks
SKIPPED for the reason the earlier full-package rounds recorded (a clean worktree has no `FF7PSF/`; the
package deliberately ships no fixtures). Running all 16 selftests against the PACKAGED exe from the
repository's fixture workdir gives 15 passes and `--selftest-hex` exit 3, which is that check's own
documented SKIPPED verdict (its compiled fixture path points into the fixture-less worktree; the package
ships none), not a failure.

**A/B against the parent commit (`d5adf60`), built cleanly in its own worktree.** A PS1 song renders
byte-for-byte identically through both builds, so the change is confined to the S-DSP path. On the FF5
fixture the full-mix RMS agrees within **±0.3 dB** in every measured window (10–13 s, 20–23 s, 30–33 s,
40–43 s; 1.000–1.039× old), except the 1–4 s window where the old and new renders beat by 3.2 dB — the
signature of the wet return's new 1.4 ms offset changing its interference with the dry, not a level change
(the stereo echo level itself is measured in [14]). This also means the two builds are NOT a clean
"listen to the echo difference" pair in that one window; the unit and real-song checks are the quantitative
evidence, and the packaged-path claim is the provenance plus the identical engine tests.

## 6. Honest limits

* **The "before" numbers are reconstructed, not run from a binary.** The old implementation was replaced in
  place; the script re-derives its box-average/ZOH arithmetic with the identical probes. The probe geometry
  is in the same `tests/snes_echo.cpp` that prints the "after" numbers, so the comparison is
  like-for-like, but it is a reconstruction and is labelled as one.
* **The stopband floor is the window's, not the ideal's.** Blackman sidelobes sit at about −58 dB, so
  "band-limited" here means ≥ ~51 dB below the passband at 48 kHz (where 19 kHz is nearer the transition),
  not −∞. That is far beyond audibility for an echo send and is the same kernel the voice and reverb paths
  use.
* **The conversion is not attempted below the host's Nyquist.** At 32 kHz there is nothing to convert, and
  no filter can recover content a 22.05 kHz host never carried; the unit does the correct thing in both
  cases rather than a special one.
* **The wet return is delayed by a constant 1.4–1.5 ms** relative to the dry signal. This is under 2% of an
  80 ms echo, and it is reported (`wetDelayHostSamples()`) so a future check cannot mistake it for an EDL
  error. It is not compensated in the delay line because that would make EDL's delay differ from the
  hardware's at fractional rates, which is a worse trade for a sample-exact unit. One audible consequence is
  recorded honestly: because the wet now arrives 1.4 ms later, a passage where dry and echo beat can measure
  ±3 dB differently from the old build in one window (measured 3.2 dB in 1–4 s of the FF5 fixture, with every
  other window at ±0.3 dB). That is interference between the two signals, not a change to the echo's level —
  [14] measures the echo at 0.461 × dry at all three rates, old and new alike at 32 kHz.
* **`--selftest-hex` against the packaged exe is SKIPPED, not failed.** The packaged build was made from a
  clean worktree without the user's fixtures, so the fixture path compiled into the exe points at a folder
  that does not exist there; the check reports SKIPPED and exits 3 by its own contract (docs/89). The
  build-tree binary, whose fixture path exists, passes it.
