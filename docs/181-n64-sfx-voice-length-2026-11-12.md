# 181 — N64 SFX/voice length: the gate divided by the storage base, not the playback rate (2026-11-12)

**Status: executed 2026-11-12 (evening round).** The user's report, verbatim:

> "small bug fix request for Zelda 64 and Zelda MM -- voice playback length is being truncated again, I'm
> not sure what caused it to be shortened but it needs to have voices play in their entirety again."

Evidence tags as in docs/README.md. Scratch evidence (not committed): `scratch/n64/work/voicegate/`.

---

## 181.1 The regression — docs/178's tuning dedupe re-broke both gate laws

**The measured cause [C,M].** The N64 SFX tab's one-shot document and the engine rows' delay-0 notes get their
length from the row sample's PCM length in seconds:

* `decodeFontSfxRow` (font-SFX one-shot) — the docs/171 full-length fix:
  `gate = max(48, ceil(seconds * ticksPerSecond) + 2)`;
* `fillBakeSampleSeconds` (the delay-0 note law, docs/166 §4.6) — the docs/174 fix, shared by the Zelda64
  engine SFX rows and the music import: `needed = ceil(seconds * ticksPerSecond) + 2`.

Both computed `seconds = N64TranscodedSample::pcmSamples / N64TranscodedSample::sourceRateHz`. That was correct
only while the Zelda64 bank builder stored the tuning in the source rate. **docs/178 (commit `be8c53f5`)
removed the TunedSample tuning from the slot key** — the fix for the 13-encodings-of-one-sample / ARAM-downshift
quality regression — and with it changed that field's meaning:

* `slot.sourceRateHz = kOotSampleBaseRate` (the constant 32000 Hz storage base), and
* the tuning moved into the articulation: `art.unityKey -= 12*log2(tuning)`, the residue in
  `art.fineTuneCents`, `art.storedRateHz = encodedRate * tuning` = **the rate the Player consumes the row at
  key 39** (`n64_bank.cpp` buildZelda64Bank, docs/167 §167.5.4).

`N64TranscodedSample::pcmSamples` stayed an encoded frame count. Nothing changed in either gate consumer, so
from `be8c53f5` on, every tuned row's gate was short by exactly its tuning. That is the user's "truncated
again" — the same class of defect docs/171 and docs/174 fixed, re-introduced by a different field's meaning.

**Measured on the user's own fixtures [M]** (`psfinfo --n64-sfx`, `scratch/n64/work/voicegate/`):

| row | TunedSample tuning | PCM frames | key-39 playback rate | true length | before (storage-base divisor) | after |
|---|---|---|---|---|---|---|
| OoT `FONT_SFX_1_023` (font 1 SFX 23) | 0.39685 | 69,584 | 12,699 Hz | **5.4794 s** | **211 ticks = 2.17 s** | **529 ticks** |
| MM `FONT_SFX_1_023` | 0.5 | 20,736 | 16,000 Hz | **1.296 s** | **65 ticks = 0.648 s** | **127 ticks** |
| OoT `SFX_ENGINE_voice_000` | 0.625 | 8,352 | 20,000 Hz | **0.4176 s** | note gate 28 ticks (doc ends 25) | note gate 43, doc ends 41 |

The OoT value is the confirmation the fix is the right law: **529 ticks is exactly what docs/171 measured for
this row** before docs/176/178 existed, and `5.4794 s` is docs/171's own recorded sample length.

**Why the test suite did not catch it.** The two gate checks in `tests/n64_sfx.cpp` recomputed the same
`pcmSamples / sourceRateHz` law themselves and compared the gate against it, so a wrong divisor stayed green;
the "5.48 s" figure survived only as a label string. That is the docs/178 "a check that cannot fail has
verified nothing" trap, now removed: the test computes the expected gate from the articulation's playback rate
independently and pins the 529 / 127 values with the storage-base read (211 / 65) as the falsifier.

**A second, smaller defect found in the same code [C]:** `fillBakeSampleSeconds` keyed `sampleSeconds` by the
articulation index (`N64TranscodedSample::modelProgram` = the art index), while the mapper looks it up by the
**model program** (the 0xA1 operand, `bake.modelProgram[site->useIndex]`). Percussion programs are
`128 + drumIndex`, so a drum row's fact could never be found. The map is now keyed by
`build.modelProgram[i]` (per use) with the articulation index only as a fallback. Measured effect on the
current corpus: the sampled-engine-row gate count is unchanged (2 of 14 rows carry delay-0 notes), so this is
a correctness fix for drum-bearing banks rather than the user's audible defect.

## 181.2 The fix

* **`core/src/codec/n64/n64_sfx.cpp`** — new `fontSfxPlaybackRateHz()` reads the row's articulation
  `storedRateHz`; the font-SFX gate divides by it. The `sfx: one-shot document:` report line now states the
  key-39 playback rate, the encoded storage base and the resulting seconds, so the law is visible in every
  decode report.
* **`core/src/codec/n64/n64_import.cpp`** — `fillBakeSampleSeconds` divides by the articulation's
  `storedRateHz` and keys the map by the model program (above). This is the path the Zelda64 engine SFX rows
  (the voice bank) and any music delay-0 note take.
* **`core/include/akseq/codec/n64/n64_import.h`** — the `sampleSeconds` / `fillBakeSampleSeconds` contracts
  now name the playback-rate law instead of "the sample's natural rate".
* **`ui/shell.cpp`** — `--selftest-n64` gained an `OoT voice length:` line: it decodes `FONT_SFX_1_023`
  through the same `decodeN64SoundEffect` the Sound Effects tab's click runs against the extracted retail set
  and reports PASS only when the gate covers the sample at its playback rate and is longer than the
  storage-base reading. The shipped binary therefore checks this itself.
* **`tests/n64_sfx.cpp`** — the real-OoT section's gate checks now use the independent playback-rate law and
  pin `FONT_SFX_1_023`'s gate at **529** (falsifier: 211 from the storage base); the engine-section gained a
  voice-row pin (`SFX_ENGINE_voice_000`: document must reach the 41-tick sample length, the storage-base
  reading ends at 26); and a new fixture-gated **real-MM-ROM section** locates the user's MM cartridge through
  `locateOotSet`, enumerates its 541 font-SFX rows + 1 class row, and pins `FONT_SFX_1_023` at **127** ticks
  (falsifier: 65).

## 181.3 Verification

**Which binary [M].** Developed against `build-ui\ui\akseq-qt.exe`; the shipped claims were re-checked on the
repackaged `dist\8Cetra\8Cetra.exe` (see below). Evidence: `scratch/n64/work/voicegate/` (renders, the
redirected library, the Song Info screenshot, build/test logs).

**Build.** `tools/devbuild.ps1 -All`: exit 0; no warnings in `core/` or `ui/` (the only warnings in the log are
in `tests/ff4_bank_render_probe.cpp`, `tests/snes_spc_route_audit.cpp`, `tests/nes_sfx.cpp` — pre-existing,
not this round's files).

**The measured defect and the fix, on the user's fixtures [M]:** `psfinfo --n64-sfx` before/after:

| row | before (storage-base divisor) | after (playback rate) |
|---|---|---|
| OoT `FONT_SFX_1_023` | 211 ticks, 2.1745 s | **529 ticks, 5.4795 s** (docs/171's own pre-regression value) |
| MM `FONT_SFX_1_023` | 65 ticks, 0.648 s | **127 ticks, 1.296 s** |
| OoT `SFX_ENGINE_voice_000` | document end 25 (gate 26-28) | **document end 41** (gate 43) |

A render of the fixed OoT font row sounds to **5.46 s** (10 ms RMS profile; the sample is 5.4794 s) — the whole
sample, where the pre-fix document's `musicLastTick` was 2.17 s.

**Tests [M].** N64 group 16/16; `n64_sfx` with `AKSEQ_N64_DIR` (real OoT set + real MM ROM) PASS, pinning the
529/127 gates with the 211/65 storage-base reads as falsifiers; `gate_song_info` PASS 20 checks including the
new fixture-free N64 badge law; full `ctest`: **246/248 pass**, the two exceptions not this round's —
`ff8_library` was _Not Run_ only because the concurrent shared-tree build had not linked that target yet (built
it and ran it: PASS), and `driver_fit` is the pre-existing SNES FF4 drum-export red docs/178 records. The N64
group and `gate_song_info` are green inside that run.

**The two follow-ups, on the shipped path [M].**

* Song Info: `--n64-rom <extracted OoT set> --rail 2 --screenshot` prints the Info pane with the hero badges
  **N64 MML (AUDIOSEQ) / N64 RSP**, the driver card badge **Nintendo 64**, Current Driver System **NINTENDO 64
  (AUDIOSEQ)**, Driver Architecture **N64 MML (AUDIOSEQ)** and the reverb card **N64 AL aux-bus reverb** — no
  PlayStation word anywhere on the pane (`scratch/n64/work/voicegate/songinfo_n64.png`). The pane's rendered
  readback (`gate_song_info`) carries `chip="N64 RSP" arch="Nintendo 64"` and no PS1 badge.
* Library cache: `--selftest-n64` with `AKSEQ_LIBRARY_DIR` pointed at an empty scratch library prints
  `SM64 library cache: asked (silent store in this check run): saved [PASS]` and the store lands in
  `.../library/banks/n64/Super Mario 64 (USA).z64` (2,431,630 B) — the question site IS reached with the set
  bytes. The second source in the same run reports `not asked: already cached`, the documented first-cache-wins
  behaviour. The user's real library was never written: the redirected library is the only one that changed,
  and their `library/banks` has no `n64` entry, so their next interactive N64 open will ask. `--ui-strings`
  passes 344/344 in en and ja; the regenerated catalogue (`locgen`) reports **2072 keys, en and ja complete**
  (2070 + this round's two).

**Falsifiers (what each check does on the pre-fix code).** The `n64_sfx` gate checks compute the expected ticks
from the articulation's playback rate themselves, so the storage-base divisor fails them at 211 / 65 / 26; the
`gate_song_info` N64 check reads the rendered badges, so the old `else` branch fails it with
`chip="PS1 SPU" arch="PlayStation 1"`; the `--selftest-n64` cache line reads `n64CacheReport_`, which on the
old code was a default "not asked: the set image carried no bytes" because the guard tested the moved-from
vector — the `[FAIL]` is visible in the selftest output.

**Packaged build (the binary the user runs) [M].** The shared checkout was mid-edit by other sessions while this
round finished (two parallel agents writing `ui/shell.cpp` mapping code and the Lufia drivers; the tree did not
compile at package time), so the package was built from the committed source of this round in a clean export
(`git archive 2571812d`) — nothing uncommitted from any session is in it. `tools/package_dist.ps1` there
verified the package in isolation (import audit, launch+screenshot, `--selftest-ui`, `--ui-strings` en+ja
344/344) and produced `dist\8Cetra` + `dist\8Cetra-2571812d-win64.zip` (sha256
`0030A6CCF5668F901644E6783D98A6C386B071C972CFC337EF7815EC7662103F`), deployed to this checkout's `dist\8Cetra`
(`8Cetra.exe` sha256 `11C05A6F3FCD8CC088F61D2A8B52F89C09D052BAE677706BDF526A36A6764D94`).

Verified ON the deployed `dist\8Cetra\8Cetra.exe` (the file the user launches) [M]:

* `--selftest-n64` exit 0, `n64 import self-test: PASS`, with
  `SM64 library cache: asked (silent store in this check run): saved [PASS]` and
  `OoT voice length: FONT_SFX_1_023 gate 529 tick(s) covers 5.4795 s at its 12699 Hz key-39 playback rate
  (storage base 32000 Hz would read 211 tick(s) = the 2026-11-12 truncation) [PASS]`;
* `--ui-strings en` 344/344 PASS; the Song Info screenshot of an OoT session shows the N64 badges and no
  PlayStation word (`scratch/n64/work/voicegate/songinfo_n64_pkg.png`).

**Cache hygiene [M].** Verification runs in a check run silently STORE the library cache; two runs during this
round (a check-run app launched with an OoT `.miniusf` by a parallel session, and this round's own packaged-exe
screenshot run) had written `library/banks/n64/82a End Credits A.miniusf` (5,038,761 B) into the repo library
and the deployed package's library. Both copies were moved out to
`scratch/n64/work/voicegate/n64-cache-quarantine-{repo,dist}/` before this is reported, so the user's next N64
open still asks (an existing cache is left alone by design). No other library file was touched.

## 181.4 The user's two follow-up reports (same evening)

The user, after hearing the voice fix: *"1. please fix the fact that the Song Info tab is saying that the N64
drivers are Playstation 1 drivers (they're not). 2. The N64 drivers are NOT asking to cache the sound libraries
and drivers like they should!"* (their third item — offering a driver mapping when a song is loaded in another
driver — was explicitly deferred to another LLM and is NOT touched here).

### 181.4.1 Song Info badged an N64 session "PS1 SPU / PlayStation 1" [C,M]

`ui/song_panel.cpp`'s badge block read the registry's one chip law (`driverChipLabel`) and branched on
`"SNES/SFC"` and `"PS2"` — the registry already answered `"N64"` for the `N64Mml` generation (commit
`e7ba8395`'s driver row), so an N64 session fell through to the PlayStation `else` branch: the hero card badge
said **PS1 SPU** and the Driver Architecture badge said **PlayStation 1**. This is the same defect class the
S-DSP and SPU2 branches were added for (their comments record the earlier reports). Fixed by an explicit
`"N64"` branch and two new catalog keys: `song.badge.n64 = N64 RSP` / `song.arch.n64 = Nintendo 64`
(`ニンテンドウ64` in ja). The N64's sound is synthesised by the RSP running the audio microcode, so the chip
badge names the RSP, and the architecture row names the console.

Pinned by `tests/gate_song_info.cpp`'s fixture-free [A] section: the session switches its output driver to
`n64` through the same `setOutputDriverForCheck` the Change modal uses and asserts the RENDERED readback
(`songInfoForCheck`) carries `chip="N64 RSP" arch="Nintendo 64"` **and no PlayStation badge**. On the old
branch that readback says `chip="PS1 SPU" arch="PlayStation 1"`, so the check is falsifying.

### 181.4.2 The N64 open never asked the local-library cache question — a use-after-move [C]

`adoptN64Source` had the question site (added by docs/177's "every load cache ASKS" round), but it read
`loaded.set.bytes` AFTER `n64Set_ = std::move(loaded.set)` had emptied that vector:

```cpp
n64Set_ = std::move(loaded.set);          // loaded.set.bytes is now empty
...
if (!loaded.set.bytes.empty()) {          // therefore always false
  (void)maybeStoreLibraryCache(this, "n64", loaded.set.bytes, ...);
}
```

So **no N64 open ever reached the question** — every driver the user compared it against did — and no test
could see it because a check run's cache path is silent by design. Fixed by asking with the bytes the session
now owns (`n64Set_.bytes`, so no copy) and by passing the open's own file name to the dialog instead of the
literal `"set.bin"`. `adoptN64Source` also records what the question did in `n64CacheReport_`
(`asked: saved` / `asked: declined` / `not asked: already cached` / `not asked: the set image carried no
bytes`), and `--selftest-n64` prints a `library cache:` line per opened source and FAILs when the answer is
the bug's signature. A check run keeps the documented silent store.

**A check-run library redirect [C].** Verifying the question would write into the user's real local library
(and a stored cache makes the NEXT interactive load silently skip the question — "an existing cache is left
alone"). `core/src/driver/driver_repository.cpp`'s `libraryRootPath` now honours `AKSEQ_LIBRARY_DIR` first,
the same scripted-override shape as `AKSEQ_INSTRUMENT_DIR`: a verification points it at a scratch directory,
proves the store happened there, and deletes its own scratch tree. The user's cache is untouched and still
asks on their next N64 load.

## 181.5 Open (`[?]`)

1. **Loop-extended rows**: `fillBakeSampleSeconds` still uses `pcmSamples`, which for a looped row with body
   copies is the EXTENDED encoded length, not the sample's loop end. The delay-0 gate for a looped engine
   row is therefore an over-estimate. Pre-existing (docs/174), not the reported defect, named here so the next
   round measures loop-end semantics instead of guessing.
2. **MM engine-script SFX rows** remain OoT-only (`decodeZeldaEngineScriptRow` refuses other ABIs) until MM's
   seven per-bank seq-0 dyntables are catalogued; MM's 541 font-SFX rows (this round's user-visible set) work.
