# 152 — The sound-effect audio oracle goes whole-set: CT measured effect by effect, the effect player's own echo and the sustain MODE fixed, FF5/FF6 quantified

**Status: measured and fixed (2026-10-28, commits `845aeae` + `61762b4`, closed by `07bcce1`).** The user's overnight brief:
*"FF4's sound effects … have been fixed to a point where I think we can take what we learned with FF4 and
apply it to other SPC drivers (ie: likely pitch wrapping issues or clamping issues causing SFX to sound
bad)."* The round ran the FF4 play-book (Part A of `scratch/ff4_audit/HANDOFF-GLM.md`) against Chrono
Trigger first — it has the only complete effect-capture oracle — then quantified FF5/FF6.

The oracle: the 183 Chrono Compendium captures (`I:\music work\spc\CTSoundFX\NN.spc`, Dirtie/JLukas 2005)
rendered headlessly by spcplay (`C:\ai_tools\spcplay`, the same SNESAPU instrument docs/135 §7 installed),
against our decode rendered through the app's own effect path (`ui/shell.cpp`'s open options, `ui/playback
.cpp`'s S-DSP player options: `PitchRange::WrapSnes`, `snesPitchModulation`, `snesAdditivePitchSlide`).

---

## 1. The whole-set comparison, and what it said

New tooling (committed): `tests/ct_bank_render_probe.cpp` renders all 183 effects from the ROM through the
app's path into `scratch/ct_audit/all/`; `scratch/ct_audit/render_oracle.ps1` renders the 183 captures
through spcplay into `scratch/ct_audit/oracle_wav/`; `scratch/ct_audit/compare_all.py` compares both sides
(50 ms RMS envelopes, audible-length reduction, DFT-peak f0 ratio at 40 % of each side's content, the
pack's `[LOOPS]` markers and the prior round's scope notes joined in). The pre-fix score:

| verdict | pre-fix | post-fix |
|---|---|---|
| audible duration off by > 0.25 s (non-looping) | **63** | **2** (`E3`, `45`) |
| RMS-envelope correlation < 0.70 | **37** | **1** (`45`) |
| duration + shape + pitch all flagged | 9A C8 A8 70 E5 7B 45 0B … | 45 |

The dominant defect was NOT pitch this time. It was the **echo**: every CT effect rang a reverb-shaped
tail ~1.5 s after its last gate (the "slow attack" in the pre-fix envelopes was partly that tail building
up under the direct sound), where the hardware's captures show the effect dying on time.

## 2. The effect player's echo is a driver constant (measured, then fixed)

The captures carry the S-DSP register block of the game playing each effect. Across all 183 files the
effect player's echo is **byte-identical**: EDL `$05` (80 ms), EFB `$41` (65/128 = 0.508), EVOL
`$14/$14` (20/128 = 0.156), FIR `C0 $7F` with taps 1..7 zero, DIR `$5D` = `$1E` (verified against the
ARAM page `$1E00`, which holds exactly the resident sample directory `{4700,4700} {4724,473F} …`). EON
varies per effect (it is the effect's own `$D4` routing, which our per-track `0xC2`/`0xC3` cues already
carry).

The converter's fallback instead carried the **FF6 corpus echo** (EFB `$64` = 0.78, EVOL `$19`) —
per-tap feedback 0.78 against the hardware's 0.508 is ~10 dB hotter at the tenth 80 ms tap, which is the
whole tail. Fix (`ctDecodeRomSoundEffect`): the CT effect path now stamps the measured constants onto
`Sequence::snesEcho` (the player's `chip::SnesEcho` path takes it from there; the PSX preset reverb is
bypassed exactly as for CT songs). Register-map note for the next reader: in these captures the working
offsets are DIR `$5D`, EDL `$7D`, EFB `$0D`, EVOL `$2C/$3C`, FIR `$xF` — `$6D` holds an unrelated driver
constant (`$C9`), and reading it as EDL yields a nonsensical 3.2 s delay (the first version of this
census made exactly that mistake).

## 3. The sustain MODE travels with the rate (fixed, game-generic)

`03.spc` voice 7 carries the key-on pair `FA/F4` (AR 10, SL 7, **SR 20**): the hardware decays through
the note's gate, T½ = 166 ms measured from the spcplay render. Our render held flat: the converter emits
`0xB1` (sustain rate, mapped through docs/46 §5.4) but no `0xBB` (sustain mode), so the bank row's default
(hold) stayed in force. Fix: `$E0` (V4) and `$EE` (V3) now emit `0xBB` before `0xB1` — SR 0 is the one
HOLD, SR 1..31 all DECREASE (the S-DSP has no sustain increase; that is the GAIN register's job) — and
`emitSnesSlotEnvelope` picks the mode from the page's own SR field instead of the constant 6 its comment
already described. Music is untouched in law (the emitted bytes are the hardware's) and the full suite
passed 190/190 after the change.

The rate bytes themselves were **exonerated by measurement**: `tests/sustain_tau_probe.cpp` renders
synthetic one-note sequences per FF7 rate and prints the chip's envelope trajectory — byte 38 halves in
~20 ms, 43 in ~40 ms, 48 in ~110 ms, matching nocash's PSX law; effect 03 (SR 20 → byte 48) measures
T½ 164 ms against the oracle's 166.

## 4. The gate

`tests/ct_sfx_oracle.cpp` (ctest `ct_sfx_oracle`, SKIPs without the ROM): 12 checks pinning the echo
constant, the mode-travels-with-rate law (plus a ≥ 64 mode-6-pairs census across the set — all 183 rows
scanned: **no CT effect stream carries `$E0` with SR 0**, the hardware holds are the driver's key-on
default, which the resident bank rows already are), effect 03's T½ 164 ms / length 0.80 s against the
oracle's 166 ms / 0.80 s, and Cursor's hand-verified 0.10 s footprint. Each check names what a broken
build does.

## 5. FF5 and FF6: the pitch-wrap hypothesis quantified; the capture set is the missing instrument

`tests/ff56_sfx_census.cpp` (scratch target) decodes every resident effect of all three games and counts
the notes the game-generic `pitchFor` step-ceiling fix (docs/0.8.1, commit `939140c`) moved — notes that
used to bottom out at the old constant `0x3FFF`:

| game | effects decoded | effects with moved notes | notes moved / total |
|---|---|---|---|
| FF5 (V3) | 176 | 58 | **660 / 2571 (26 %)** |
| FF6 (V4) | 250 | 77 | **528 / 1385 (38 %)** |
| CT (V4-CT) | 183 | 39 | 154 / 887 (17 %) |

That is the user's "pitch wrapping/clamping causing SFX to sound bad" hypothesis, measured: it was a
whole-game defect class in FF6 especially, and the fix is already in for all three.

What FF5/FF6 still lack is the **capture set** — the one instrument that made the CT defects visible
(without it, exactly this round's echo and sustain-mode defects are invisible). Both routes in the
handoff were checked: the Mesen MCP fork *plays* captures (docs/132) and has no input-injection surface to
trigger effects in-game; 8Cetra's own MCP renders *our* decode, which cannot be an oracle for itself.
Creating the sets needs a game-driving harness (scripted input or savestate navigation near effect
triggers) — recorded as the prerequisite for any FF5/FF6 fidelity claim. Static extraction of the
effect players' DSP constants was started and stopped honestly: the DSP-write helper is identifiable in
the CT image (`ARAM $0648`: `MOV $F2,X; MOV $F3,A; RET`, callers pass register in X, value in A), but
the drivers' boot sequence waits on the S-CPU, so reading FF6/FF5's effect-player echo from the images
needs boot emulation that can wedge — not attempted blind. FF6's *music* echo is already measured
(docs/50 §9.2-9.3: EDL 5, EFB `$64`, EVOL `$19` — the corpus fallback is that measurement), and CT proves
an effect player may configure its own echo (`$41`, not the music's), so the corpus fallback stays as the
named estimate for FF6/FF5 effects.

## 6. Named residuals (each with the rig to chase it)

* **`0x7B` / `0xA8` — FIXED the same night (§3b)**: the suspect was the right one. A Mesen from-t0
  trace of `03.spc` caught both key-ons (`FA/E0` on voice 6, `FF/F3` on voice 7, both **SL 7**) while
  the streams carry `$DF 02` upstream — so `$DF` is not a sustain-level write in the effect player, and
  the converted SL 5/9 were the whole residual: after dropping `$DF` → `0xAF` for the CT effect path
  (`Ff6ConvertOptions::ctEffectPlayer`), the renders measure T½ 42 ms vs the oracle's 34 (`7B`), 40 vs
  40 (`A8`), 164 vs 166 (`03`). The whole-set table above is the post-fix score.
* **Second-stream semantics** (open, measured around): the trace also showed the "stale-looking" voice 6
  being RE-ARMED and keyed (`FA/E0`, SRCN 3) — the registers that look frozen across captures are the
  driver's own repeated writes, not leftovers; two streams mean two real voices. What is still open is
  the TIMING (the trace caught a re-trigger 0.7 s apart at id `$05`; our decode plays the two streams
  60 ms apart) — whether the second stream's note is delayed by driver bookkeeping or by the game's
  re-trigger cadence needs a trace that catches a first onset, which the full-console `.spc` resume
  does not reliably produce (see §5).
* **`0xE3`**: our render repeats its phrase 8.30 s against the oracle's 5.80 s (corr 0.840 — same
  phrases, more of them); a loop-count/unroll difference on a long multi-phrase effect.
* **`0x45`**: the pack's own "REQUIRES SONG 11/17" row — per-song sample slots, outside the resident
  bank (docs/130 §5). Excluded by design, not fixed.

## 3b. `$DF` is not a sustain level in the effect player (measured, then fixed)

The whole-set table still showed `7B`/`A8` shape fails after §3. `7B`'s track 1 (rate byte 43, no level
write) measured T½ 28 ms — correct; its track 0 (`0xAF` SL 5 + byte 50) measured 498 ms. The captures
hold the answer: every key-on pair in the census carries SL 7 (`$E0`-style bytes `$E0..$FF` all have
bits 7-5 = SL 7; `A8`'s `96` is SL 4), including voices whose streams run `$DF 02` before the note —
and the Mesen from-t0 trace of `03.spc` watched the driver key both voices with SL 7 pairs. So `$DF`
does not lower the sustain level in the effect player, and the docs/46 conversion of it (`(a&7)*2+1`)
invented SL 5/9 against the hardware's 7. The fix is scoped to the evidence: `Ff6ConvertOptions::
ctEffectPlayer` (set only by `ctDecodeRomSoundEffect`) drops the `$DF` → `0xAF` emission; every song
decode keeps it. Post-fix: `7B` 42 ms (oracle 34), `A8` 40 (40), `03` 164 (166); whole-set 2 duration /
1 shape fails (both named above). Full suite 191/191.

## 7. Verification

* `ctest --test-dir build-ui`: **191/191** at the 0.8.1 release commit (`c404398`), including `ct_sfx_oracle`
  12/12. The round's own message claimed 190/190, but its committed first form left five older export gates red
  (see §8); the release commit fixes that collateral and the suite is green at the tag.
* The whole-set before/after table is reproducible: run the probe, `render_oracle.ps1`, then
  `compare_all.py` (the oracle WAVs are measurement artifacts in `scratch/ct_audit/oracle_wav/`).
* Fixtures read-only throughout; no emulator launched; no other agent's files touched (one shared file,
  `tests/CMakeLists.txt`, carried another workstream's `playback_window` stack hunk in the working tree
  while two commits staged it — see the check-in note: that hunk is theirs, measured 2026-10-28 per its
  own comment, and rode along in `61762b4` with their claim named here).

## 8. The export-gate collateral, fixed before 0.8.1 shipped

The sustain-mode fix (§2) emitted `0xBB AdsrSustainMode` before the `0xB1` rate and reordered the importer's
per-slot envelope block. Two writers depend on that block's exact shape, so the first committed form broke
paths outside the effect oracle:

* `ff6_spc_encode.cpp`'s `isSlotEnvelopeBlock` recognises `0xAD/0xAE/0xAF/0xB1/0xB2/0xB7/0xBB/0xBF`; the
  reorder made it unrecognised, so imported FF6/CT songs were written back as song commands instead of using
  the snapshot's own envelope table — `ct_spc_export`'s `120 Fanfare 1` needed 977 bytes against a 926-byte
  region, and `ct_snes` failed the same way.
* the FF5 writer counted `0xBB` as a dropped event, turning every imported song's two-meter-marker loss tally
  into 64 (`ff5_spc_export`).
* the RD→FF7 PSF round-trip digests moved because the model really gained the events (`rd_convert`).

Fixed in the release commit: the block order is restored in `emitSnesSlotEnvelope` (the measured mode VALUE
kept), the FF5 writer treats `0xBB` as a no-op (the S-DSP derives the mode from SR, so nothing is lost), and
the two digests are re-pinned with the new events named. `ct_spc_export`, `ff5_spc_export`, `ct_snes`,
`rd_spc_export` and `rd_convert` are green, and `ct_sfx_oracle` stays 12/12.
