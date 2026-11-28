# 199 — The N64 release plays at half the lane's seconds (2026-11-14)

> **Superseded (2026-11-27):** Remeasurement against live `Zelda64N64/NUS-CZLE-USA.usflib` RDRAM (`0x1A7940`) and SM64 (`24 * releaseRate @ 240 Hz`) established that N64 key-off release is a **linear** constant-slope ramp to zero, not S-DSP GAIN exponential decay. The `0.5x` GAIN-tail workaround (`N64RendererConfig::releaseScale = 0.5`) and inverted `251..255` tail lookup in `n64_bank.cpp` have been replaced with `HubAdsrLane::linearRelease = true`, exact native N64 envelopes on `N64NativeSample`, and `N64RendererConfig::releaseScale = 1.0`. See [docs/214-cross-system-adsr-matrix.md](214-cross-system-adsr-matrix.md).

**Status: landed and measured on the N64 target's own engine.** One deliberate product deviation from the hub
lane's stated release time, set from the user's ear and pinned by a fixture-free check that measures the release
through the shipped engine.

## 199.1 What the user reported

While listening to N64 music in-app:

> "Just listening to N64 music right now and it sounds like the release speed might be a bit too long, maybe 2x
> slower than it should be? can you half the speed? (it's not problematic or sounds bad, it's just not accurate)"

Two facts decide the shape of the fix:

1. The N64 target plays through its own engine (`play::N64Renderer` -> `play::SdspEngine`), and that engine's
   release comes from the hub ADSR lane, i.e. from the bank conversion's measured release field.
2. The lane's seconds are the SOURCE's release time. They are also what an exported N64 bank/PSF carries, and what
   a PSX playback of the same song uses. So the deviation belongs to the TARGET's playback law, not to the
   conversion: halving the lane would make the export stop matching the source and would silently change every
   other consumer of the same bank.

## 199.2 The change

| where | what |
|---|---|
| `core/include/akseq/play/sdsp_engine.h` | `SdspEngineConfig::releaseScale` (default **1.0**): the hub lane's `releaseSeconds` is applied as `releaseSeconds * releaseScale` when a note is scheduled. 1.0 is identity, so every existing caller is unchanged. |
| `core/src/play/sdsp_engine.cpp` | the product is applied at scheduling, so the voice's measured GAIN `releaseFactor` (chosen in `startNote` from the same number) follows it. |
| `core/include/akseq/play/n64_renderer.h` | `N64RendererConfig::releaseScale` (default **0.5**) — the N64 target's own law. |
| `core/src/play/n64_renderer.cpp` | passes it to the engine and states it in the engine report: `envelope: release played at 50% of the hub lane's stated seconds (the N64 release-speed law, docs/199; ...)`. |

Nothing else changes: the bank conversion, the exported bank's ADSR fields, the PSX playback path, and the SPU2 /
software-mixer / GC engines (all at 1.0) keep the lane's own seconds.

## 199.3 The measurement [M]

The engine maps a wanted release onto the measured S-DSP GAIN exponential-decrease ladder (`releaseFactorFor`,
whose rates are -60 dB times). A release ends when the voice's envelope reaches the engine's own 0.001 floor.

`tests/n64_playback.cpp` section [8] (fixture-free) builds a one-note plan whose lane release is 1.000 s, renders
the SAME plan twice through `play::N64Renderer` (scale 1.0 and 0.5), and times each release from the note-off frame
(the renderer's own `frameAtTick`) to the frame the published voice envelope goes inactive:

| scale | measured release | the ladder rate it lands on |
|---|---|---|
| 1.0 (pre-change) | **1.1054 s** | rate 21 = 1.105 s |
| 0.5 (shipping) | **0.5529 s** | rate 24 = 0.553 s |

Ratio **1.999** — the ladder's 1.25x steps put the two halves at 1.105/0.553, not exactly 1.000/0.500, and that
residual is the ladder's, not an error in the scale.

**Falsification, run against the pre-change engine.** With `sdsp_engine.cpp` restored to
`on.releaseSeconds = max(0, lane.releaseSeconds)` and rebuilt, the same check measured **1.1054 s for BOTH
scales** and failed exactly the two checks that carry the claim:

```
release: lane 1.000 s -> scale 1.0 measures 1.1054 s, scale 0.5 measures 1.1054 s (ratio 1.000)
FAIL: release: the N64 target's 0.5x law HALVES the audible release (got ratio 1.000000, want 2.0 +/- 0.1)
FAIL: release: the pre-change release (1.0x) is measurably longer than the shipping one, so the check can fail
```

Restored and rebuilt: PASS — `n64_playback: PASS - 138 check(s), 0 failure(s)` with the real SM64 and OoT fixture
sections in the same run (`AKSEQ_N64_DIR` = the repository root, `build-ui\tests\n64_playback.exe`).

## 199.4 The honest conflict this creates, and why it is accepted

docs/176 §176.6 fitted the OoT release fields to the USF oracle and recorded a match: 82a End Credits A measured
**0.6502 s** in our chosen field against the oracle's **0.682-0.700 s** (0.93-0.95x). At the N64 target's new
0.5x law that same playback releases in ~0.325 s, i.e. **~0.48x of the oracle**, and docs/176's matching claim no
longer describes what this target plays.

That is the change the user asked for, from the sound, and it is recorded here rather than dressed as an accuracy
fix: the release LADDER and the conversion stay as documented; the target's playback time is a named product
choice. If a later round re-measures this against the oracle and decides the 2x was the ladder's shape rather than
its length, the single knob is `N64RendererConfig::releaseScale` (and section [8] measures whatever it is set to).

## 199.5 Verification bar for this round

- `build-ui\tests\n64_playback.exe` — PASS, 138 checks, section [8] green (the real-fixture sections included).
- The pre-change build of the same check — FAIL on the two ratio checks (numbers above), so the check is
  demonstrably sensitive to the change it claims.
- `pwsh -File tools/verify_area.ps1` — see the commit message body for the run and its result.
