# 132 — Chrono Trigger's sound effects compared across two MCPs: the emulator's S-DSP against 8Cetra

**Status: measured and reported (2026-10-22).** The user's instruction for the round was explicit: *"remember
to use Mesen 2 MCP and 8Cetra's MCP to compare and get them right please"*, with the oracle being
`I:\Music Work\SPC\CTSoundFX` (183 `.spc` captures of the game's own effects, Chrono Compendium, 2005). This
document records the comparison method, the measured result, the exclusions, and what the comparison cannot
prove. The work it verifies is docs/130 (CT's effect bank) and docs/131 (the resident-SFX sample-loop rule).
Tools committed in the same change: `tools/mesen_sfx_loop_probe.py` and `tools/sfx_loop_compare.py`.

The two MCPs answer different halves of the question, which is why both are used:

| MCP | question it answers | what it cannot answer |
|---|---|---|
| Mesen 2 MCP (`127.0.0.1:12345`, headless fork) | What did the game's own S-DSP do with the bytes in each oracle capture — which DIR slot each sounding voice reads, its loop word and END-block flags, and whether the voice keeps sounding past one pass (i.e. the hardware repeated the sample), with the loop period in ms | Nothing about *our* decode. It plays the 2005 capture's driver state, not the cartridge from boot |
| 8Cetra MCP (`POST /mcp` on `--mcp-port`) | What the application decoded and opened: the sequence's tracks, events, loop flag/ticks, the resident bank line, a rendered WAV | Nothing about the cartridge. `akseq_bank` needs a file that embeds a bank, so a resident *effect* bank is read from the status bank line, not `akseq_bank` |

## 1. Mesen 2 MCP: method, and the traps that shaped it

Launch: `pwsh -File tools\mesen_launch.ps1 -Rom "<capture>.spc" -TimeoutSeconds <s> -NoAudio` — headless
(`--testRunner`), refuses a binary carrying a Zone.Identifier, never downloads or copies, and its detached
watcher stops only the pid it started. Never call `load_rom` (it wedges the fork); never launch windowed;
never kill a Mesen another process started. One socket per session (a second connection returns
WinError 10048), newline-delimited JSON, `get_state` + `read_memory` with `memory_type` 21 = ARAM and 23 =
the 128-byte S-DSP register file.

What the probe reads, per capture:

1. **Load identity, at connect.** Live ARAM `$2F00` (effect table) vs ROM `0x07430B`; `$3300-$46FF`
   (streams) vs `0x07470B`; `$4700-$48FF` (resident samples) vs `0x740B6`; the live DIR page vs the file's
   DIR page; direct-page `$8E` (the effect id) and `$1E/$20` (the two stream cursors) vs the table entry.
2. **A per-voice time series** from the DSP register file: every poll records KON/KOFF/ENDX/DIR and per
   voice SRCN/PITCH/ADSR1/ADSR2/GAIN/ENVX, for several seconds after the snapshot resumes.
3. **Loop classification.** A voice that keeps sounding past several one-pass durations, with no key-on in
   between, *cannot* be one-shot: the S-DSP forces the envelope to zero when a non-looping sample reaches
   its END block. Its loop period is reported in DSP samples, ms and frames from the live DIR/PITCH.

**Two measured lessons the tool and this document keep:**

* **ENDX is not a one-shot discriminator.** ENDX sets on every END-block pass, *including* a looping
  sample: `41.spc` read ENDX `$FF` for the whole 4.5 s window while slots 3/4 looped. What identifies a
  one-shot voice is the envelope dying after about one pass; what identifies a re-key confound is ENDX
  never setting while KON fires.
* **A `.spc` is a snapshot, not a recording.** The APU is restored while the SPC700/CPU continue running,
  so the first ~1 s may show frozen/stale voices (docs/48). The probe discards that settle window and only
  classifies polls whose `dp $8E` equals the capture's own id.

**Probe validity was hardened after the first batch lied.** A probe is accepted only with at least 50 polls,
no MCP socket reset, at least one sounding poll, and only while the driver id matches the filename; the
tools carry three launch attempts per file and a one-second settle after the launcher reports ready. Failed
launches and id drift are written as `PROBE-FAILED`/`EXCLUDED-ID-DRIFT`, never as game facts. Out of 57
captures probed, two failed this bar (`00`, `04`: socket reset) and are excluded rather than averaged in.

## 2. Load identity: the emulator's view is our table

Over the 57 captured configurations probed (the 51 `[LOOPS]` ids plus controls):

* ARAM `$2F00/$3300/$4700` equal ROM `0x07430B/0x07470B/0x740B6`: **0 mismatches**;
* the live DIR page equals the file's DIR page: **0 mismatches**;
* `dp $8E` equals the capture's effect id, and `dp $1E/$20` equal the table entry's pointers plus a cursor
  offset, in every attributable capture (e.g. `41.spc`: `33D4/33F8` = table `33C3/33EB` + `0x11/0x0D`);
* the live DIR's nine resident rows, cross-checked against `ct_sfx_samples_generated.h`: **0 slot
  mismatches, slots 0-8 verified**.

That is the identity half of the comparison: the bytes our generator and bank describe are the bytes the
game's driver has in ARAM, and the id → table entry → capture mapping is the game's own.

## 3. Hardware loop census: every one of CT's nine resident SFX samples loops

The measured per-DIR-slot result (all nine resident rows END=1 LOOP=1 in the DIR/BRR data; the emulator
confirms the audible consequence):

| DIR slot | DIR start / loop | loop offset | loop samples | hardware evidence (effect, held, period) |
|---|---|---|---|---|
| 0 | `$4700` / `$4700` | **0 (whole sample)** | 64 | `50` 2.13 s / 1.3234 ms; `5E` 6.02 s / 15.3408 ms |
| 1 | `$4724` / `$473F` | 27 | 112 | `42` 6.0 s / 28.9616 ms; `50`/`5D`/… 0.91-28.96 ms |
| 2 | `$477E` / `$4799` | 27 | 32 | ~20 effects, 0.25-7.66 ms |
| 3 | `$47AB` / `$47C6` | 27 | 64 | `41` 4.5 s / 1.2824 ms; `5E` 6.02 s / 3.8298 ms |
| 4 | `$47EA` / `$4805` | 27 | 32 | `41` 4.5 s / 5.3403 ms; `BE` 6.02 s / 0.1403 ms; `47`/`A2`/`C0`/… |
| 5 | `$4817` / `$4817` | **0 (whole sample)** | 32 | `6C` 6.01 s / 0.2688 ms; `88` 6.01 s / 0.3781+0.3802 ms; `BB` 6.0 s; `C0`/`C3`/`E0` |
| 6 | `$4829` / `$4844` | 27 | 32 | `4B` 6.01 s / 0.4060 ms; `58` fast repeated hits |
| 7 | `$4856` / `$4871` | 27 | 112 | `44` both voices 4.51 s / 5.9659+5.9858 ms; `85`/`D0`/`E9` |
| 8 | `$48B0` / `$48CB` | 27 | 96 | `42` 6.0 s / 13.3131 ms |

Beyond the nine: **slot 16** (the driver's PWM pulse, ARAM `$1DC2`, loop `$1DCB`, END hdr `0xC3`) was
measured looping in effects `86`/`E0`/`E1`/`E2` — the measured reason the resident bank gained a
synthesised PWM row for program 16 (docs/131 §6). **Slot 33** was measured looping in effect `B4`, and it
is a per-song sample outside the resident set: docs/131's stated limitation, recorded as a scope note, not
a defect.

Totals over the valid traces: **94 looping voices**, with five voices that *did not* repeat because the
driver re-keyed/released them before the sample reached its END again (e.g. `00` on slots 3/4, `A0` on
7/8, `B4` on 2) — that is "a looped sample played as a short hit", not a one-shot sample. Two captures
(`0x83` at first, `0xA0`/`0xA7` on retry) show driver re-keying confounds; they are recorded as
not-measured rather than guessed.

## 4. 8Cetra MCP: the app side

The comparison drove the **verification shell** `C:\AI_Work\akseq-verify-tree\build-verify\ui\akseq-qt.exe`
(a git worktree at the round's base commit + this round's core, built while `build-ui`'s own shell could not be
relinked because two build/test processes of another workstream held it). It carries the same shipped effect
path as `build-ui\ui\akseq-qt.exe`: `--rom "CTSNES/Chrono Trigger (USA).sfc" --snes-sfx <row> --mcp-port
<port>`. **Reproduce only after rebuilding/packaging `build-ui` from this tree** (AGENTS §5: the user runs the
packaged binary, not a stale tree). The catalogue row is the index among the 183 listed ids — **not**
`12 + (id - 0x40)`, which is only true up to `0xDD`; the tool now carries the explicit 183-row map. For each
`[LOOPS]` id the comparison records:

* `akseq_status`: format `SNES AKAO V4`, driver `ct`, track count, `has_loop`, loop start/end ticks, total
  seconds, and the bank line;
* `akseq_track`: per-track `LoopStart`/`LoopAgain` events and ticks;
* `akseq_render` (2 s) + `akseq_analyze`: RMS windows, audible/sustained verdict, autocorrelation periods;
* the live bank line: for CT, **"25 resident sound-effect row(s) = 9 base row(s) (0 one-shot, 9 looped, 2 of
  them whole-sample loops at DIR loop == start) + 15 octave copy(ies) + 1 PWM row(s) (DIR slot 16, program
  16); 9 row(s) tuned by the driver's ARAM `$1F00` words (unity 62..74); 18 program(s) mapped (highest
  0..17); 1440 bytes of SPU-ADPCM"**;
* the nine rows of `ct_sfx_samples_generated.h` against the Mesen live DIR page (start, loop, walked length,
  END header; 9/9 slots verified, 0 mismatches), plus per effect, the hardware's looped DIR slots vs the
  generated rows. The content hashes live in the generated table; they are not compared against a live DSP.


The app half proves the shipped path: the effect is listed, opens as a sequence, carries a loop when the
cartridge's stream has one, plays through the CT resident bank (not the music auto bank — the bug the
comparison found first, because the shell's provenance id `"ct"` was not accepted by the bank builder), and
renders sustained rather than stopping after the sample's first pass.

## 5. The verdict

Per `[LOOPS]` id, MATCH requires: hardware shows the effect's voice(s) repeating; our sequence has a loop
(the loop tick/end recorded); the render is sustained over 2 s; and every non-PWM bank row the effect
selects matches the DIR facts the emulator reported. Periodicity from the rendered mix is a best-effort
extra: with two simultaneous voices at different pitches, autocorrelation recovers only some rows (12 of 51;
e.g. `0x50` 1.0073x, `0x5E` 0.9995x, `0xCB` 0.9829x at 1x, several at 2×/0.5× harmonics) — the rest are
reported "not measurable from a two-voice mix", never as mismatches.

**Final counts (post-PWM bank): MATCH 40, MATCH-WITH-SCOPE-NOTE 5, NOT MEASURED 2, EXCLUDED (capture
attribution) 4, MISMATCH 0** — the machine summary
(`scratch/ctsfx/mcp/compare/_summary.json`, rebuilt shell 20:41:57, 51 ids, exit 0). Four of the five scope
notes are the slot-16 PWM rows (`0x86`, `0xE0`, `0xE1`, `0xE2`): their hardware voice is served by the
synthesised PWM row, so they are covered by design and carry a scope note rather than a plain MATCH; counting
them as plain matches would give MATCH 44 / SCOPE 1. The table:

| verdict | ids | meaning |
|---|---|---|
| MATCH | 40 | hardware loop, our loop, bank rows and sustained render all agree |
| MATCH-WITH-SCOPE-NOTE | `0x86`, `0xE0`, `0xE1`, `0xE2`, `0xB4` | first four: hardware voices on DIR slot 16 are served by the bank's synthesised PWM row (program 16); `0xB4`: hardware loops slot 33, a per-song sample outside the resident bank's documented scope (docs/131 §9), app loop tick recorded, render sustained |
| NO-HW-LOOP-OBSERVED (not measured) | `0xA0`, `0xA7` | valid traces but only short re-keyed hits; no sustained hardware window. Not evidence either way |
| EXCLUDED — capture attribution not verifiable | `0x75`, `0xBF`, `0xD8`, `0xAF` | the capture's own live `dp $8E` is another effect id (`0x40`/`0x4C`/`0xAC`; `0xAF` drifts to `0x48`), so those four files' traces describe another effect. This is a property of the 2005 pack, not of our decode |
| MISMATCH | none | the first pass had four (`0x86`, `0xE0`, `0xE1`, `0xE2`: hardware loops slot 16, the driver's PWM pulse); they cleared when the resident bank gained the synthesised PWM row (`appendCtPwmPulseRow`, program 16, docs/131 §6) — the re-run is the table above. A comparison-tool row-mapping bug (`0xFE` asked for row 202 instead of 182) was also fixed; with the correct row `0xFE` opens normally and matched, so there is no shell error in the final run |

The one shell error seen before the row-map fix was the comparison tool's own wrong catalogue row
(`0xFE` → row 202, out of range), which trips a pre-existing fail-fast on the shell's invalid-CLI error path.
With the correct row 182, `0xFE` opens normally and matched — the out-of-range fail-fast itself is recorded in
§6 as an observed, unfixed robustness defect.

## 6. What this comparison does not claim

* **The oracle is a 2005 rip, not the cartridge from boot.** Each `.spc` is the game's driver state at the
  moment the effect played; Mesen resumes it. That is exactly the right oracle for "what did the game's
  driver do with these bytes", and it cannot say what a different revision of the cartridge would do.
* **"Loops on hardware" is a per-voice, per-window measurement.** The report names the effect, voice, DIR
  slot, loop word, END header and measured period; it does not claim a specific musical intent.
* **No audio-identity claim for FF4/FF5/FF6.** Their per-effect SPC oracle does not exist; their evidence is
  the cartridge DIR/BRR data plus the effect census (docs/131), with the shared samples cross-checked through
  CT's hardware traces. `0xB4`'s slot 33 and CT's per-song slots 32/33/34/38 remain named limitations.
* **`akseq_bank` could not be used for the resident effect bank** (its path goes through a file that embeds a
  bank); the bank line in `akseq_status` and `ct_sfx_samples_generated.h` are the app-side record, and both
  are cross-checked against the Mesen DIR.
* **One pre-existing robustness defect was observed, not fixed:** an out-of-range `--snes-sfx` row exits via
  `0xC0000409` fail-fast after printing the correct error, in both the canonical and the verification build.
  It is on the invalid-input error path only, unrelated to detection/decoding, and recorded here rather than
  silently absorbed.

## 7. Files and commands

* `tools/mesen_sfx_loop_probe.py` — per-capture load identity + DSP time series + loop classification
  (`--batch <dir> --ids <list> --seconds 4.5 --transient 0.8 --out <dir>`), hardened as §1 describes.
* `tools/sfx_loop_compare.py` — drives the app over `--mcp-port`, records status/track/render/bank, compares
  against the Mesen evidence and the generated table, emits per-id JSON + a summary
  (`--evidence <dir> --exe <akseq-qt> --rom <CT rom> --out <dir> --ids <list>`).
* Evidence: `scratch/ctsfx/mcp/evidence/*.json` (57 captures), `scratch/ctsfx/mcp/evidence/_all_summary.json`,
  `scratch/ctsfx/mcp/compare/_summary.json` (per-id), `scratch/ctsfx/mcp/REPORT.md` (human report). These are
  gitignored measurement artifacts; the two tools are committed.
* Regenerate the user-facing side with the canonical binary:
  `build-ui\ui\akseq-qt.exe --rom "CTSNES\Chrono Trigger (USA).sfc" --snes-sfx <row> --mcp-port <port>`.
