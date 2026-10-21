# Chrono Trigger playback fidelity + AKAO V4-CT output — handoff prompt

**How to use this.** Paste this entire file into a NEW agent chat as the first message. It is written to be
self-contained: the research, the fixes that already landed, the exact diagnostics for the new symptoms, the
oracle recipes, and the code map are all here or named by path. Everything marked **[M]** was measured in this
repository; **[D]** is read from code/docs; **[?]** is a hypothesis the new round must settle by measurement.

---

## 0. The job

Two workstreams, one goal, one session. Do not stop between items.

**A. Fix six reported playback defects, then audit the whole CT corpus for the same classes of defect.**

The user's report, verbatim:

> *"There are still issues with the playback, some songs are out of tune, some songs are missing panbrello
> effects, some songs are missing adsr.*
> 1. *Ruined World's missing panbrello (assuming LFO integration would be the same as FF6's)*
> 2. *Memories of Green are missing ADSR and the echo'd piano track is too loud*
> 3. *Corridors has panbrello issues AND ADSR.. maybe ADSR is working but miscalculated (it's FF6 SNES
>    default output so it should be following the SNES ADSR rules)*
> 4. *Fanfare 1 sounds out of tune, I think there's something wrong with the trumpet*
> 5. *Peaceful Days is playing in the wrong key? interesting.. flute is click-looping too*
> 6. *you really wanna get accuracy? if you can get Voice of Lavos playing properly you'll have mad props.
>    This is the most important one since it handles pitchmod*
>
> *Anyway so all of this needs to be looked at, and audited and fixed. Mesen 2 MCP and the 8Cetra MCP, along
> with VGMTrans midi export are going to be the best ways to diagnose these (though the sequences are
> actually pretty close there's only minor issues with them now)"*

The user says "audited" deliberately: the six named songs are examples, not the whole defect set. Build a
corpus-wide comparison harness (Mesen oracle vs our render) and use it to find the rest.

**B. Start supporting Chrono Trigger's OUTPUT (the AKAO V4-CT variant).** Today CT is import-only. Add CT as a
real output target (same-game CT→ct first, then cross-game FF7/FF4/FF5/FF6→ct), so the user can write a CT
`.spc`/PSF the way ff4/ff5/ff6 writers already do. Scope, architecture and acceptance criteria are in §9.

Read these first, in this order: `AGENTS.md` (repo rules, mandatory), `docs/94-chrono-trigger-v4ct-driver.md`
(this game), `docs/49-ff6-snes-akao-reference.md` + `docs/50-ff6-effects-specification.md` (the V4 driver CT
is a modified copy of), `docs/46-snes-psx-adsr-conversion.md` (envelope tables), `docs/82-lfo-oracle.md` (LFO
laws), `docs/83`→`docs/84`→`docs/85`→`docs/86`→`docs/87` (output-driver architecture and the FF4/5/6 writers),
`docs/47-mcp-and-debugging.md` (the MCP tooling and the diagnosis recipes), `docs/90` §4.4 (Mesen verification
of a written `.spc`), `docs/STATE.md` (round record + the fixture-loss operational note), and the last round's
report `scratch/ct/DRIVER_ITEMS_REPORT.md`.

---

## 1. Current state — authoritative as of 2026-10-20 evening

- Repository `C:\AI_Work\Akao_Sequencer`, branch `main`, HEAD **`baf5875`** (a parallel PSX workstream's commit;
  our last CT commits are `4a8f170`, `38adc37`, `02918af`, `5e5b26a`, `bea3a38`). Check `git log --oneline -5`
  and `git status` before starting — the tree is shared and can move under you.
- The tree is **clean apart from untracked evidence** (`FF8PSF/`, some scratch tools, one image). A parallel
  agent session works on the PSX input side in this same checkout and may resume at any moment. See §2.6.
- The canonical application the user runs is the promoted package: **`dist\8Cetra\8Cetra.exe`** (currently the
  `5e5b26a` build; `dist\8Cetra-5e5b26a-win64.zip`, sha256
  `1288890A2C68A439FC7EC45C9558E179454C1B66668EDF067E8D36DA252B5BDD`). Build trees: `build-ui` (canonical),
  `build-ctdrv`, `build-crash`, `build-loops`, plus PSX ones. Do not kill a running `akseq-qt` (it holds the
  link); report `LNK1104` instead.
- Build/test:
  ```powershell
  . .\tools\devshell.ps1
  cmake --build build-ui --parallel
  ctest --test-dir build-ui --output-on-failure -j 4
  pwsh -NoProfile -File tools\selftests_all.ps1 -BuildDir build-ui
  pwsh -NoProfile -File tools\verify_both.ps1
  pwsh -NoProfile -File tools\package_dist.ps1 -BuildDir build-ui   # from a CLEAN worktree at the end
  ```
  Last measured bar at `5e5b26a`: build clean, zero warnings in `ui/` (only two pre-existing outside it:
  `akao_track_consolidate.cpp` C4804, `tests/nes_ff3_diag.cpp` C4456); **ctest 136/136** with two skips
  (`nes_volume`, `nes_notes`); `ct_snes` **352 checks**; `snes_sample_transplant` **475 checks**; selftests
  **13 run / 0 failed / 1 skipped** (of 14 flags); `--locale en|ja --ui-strings` **77/77**. Do not trust the
  numbers: run them (`ctest -N` is the list).
- Fixtures (gitignored, never committed): `CTSNES/` has the CT ROM (`Chrono Trigger (USA).sfc`,
  4,194,304 bytes, sha256 `06d1c2b0…829a9` — recorded in `CTSNES/sample_library.json`) and the 92 verified
  CT `.spc` captures; `FF4SNES`/`FF5SNES`/`FF6SNES`/`FF7PSF`/`FF8PSF`/`FF9PSF`/`FF12PSF`/`FFAPSX`/`CTPSX`
  present. **`FF123NES/` is empty** (the three NES ROMs are the one set still missing after the fixture
  incident), so `nes_volume`/`nes_notes` and `selftest-nes-import` skip. Read the fixture incident note in
  `docs/STATE.md` before touching worktrees/junctions (§2.6).
- `CTSNES/sample_library.json` holds the user's **87/87 names** (62 they typed + 25 measured `sfx` rows from
  `tools/name_ct_sfx.py`). Do not wipe or regenerate names.
- Already fixed in the previous round — **do not redo or regress**: drum kits (12-entry kit at ARAM `$F120`,
  cartridge records at ROM `0x71871` stride 36, 82/82 parity after one measured music-ID swap, kit rows on
  both bank routes, converter re-keying, per-drum pan); the 12 mis-shaped V4 headers crash (validity rule →
  named refusal); PWM LFO (per-frame triangle, duty 33..63/64, 3.048/3.059 Hz, 31 frames — NOT a 1.15 Hz
  sine); noise mapping (`$CF/$D0/$D1` → `0xAC/0xC4/0xC5`, measured S-DSP→PSX clock law); export loop policy by
  target (SNES targets transplant original BRR + recorded DIR loops; PSX targets use the FF4/5/6
  resample/exact-loop form; CT `.spc`→SNES target now works via the V4-CT reload finder); titles and the CT
  ROM slot map. The streamed-SFX noise is measured but deliberately NOT supported
  (`scratch/ct/noise_stream_report.txt`). CTPSX loading was fixed by the parallel workstream (`baf5875`).

---

## 2. Hard rules (all from `AGENTS.md`; violating them has cost this project days)

1. **A list of requests is ONE job.** Goal with `max_goal_rounds: 256`; never stop between items to report; a
   diagnosis is not progress. Never claim you are out of context — you cannot know that.
2. **"Fixed" means the thing the user sees is fixed.** Verify against the binary the user runs
   (`dist\8Cetra\8Cetra.exe` after packaging), not just a build tree. Every check needs a negative control:
   ask what it would do if the fix were absent.
3. **Commit and push each verified increment** (explicit paths; never `git add -A`; fixtures are gitignored).
   Put the evidence (binary, check, negative control) in the message body.
4. **Verification bar before reporting done:** zero warnings in `ui/`; every ctest test passes and every
   `gate_` is green; every `--selftest-*` exits 0; `--ui-strings` en+ja; one `build-ui` and one `akseq-qt.exe`;
   package rebuilt from a clean worktree at the final commit and promoted into `dist\8Cetra`, with the
   promoted exe re-run on the CT songs.
5. **No `.cmd` launchers; never launch a Mark-of-the-Web binary or a windowed emulator.** Mesen runs headless
   only, from the trusted path, never `load_rom` (§10). `--report`/`--rail` hang without `--exit-after`.
6. **Shared tree.** Another agent session edits PSX files in this checkout (it committed `baf5875` during the
   last round). Stage only your files, never run destructive git (`git clean`, `git checkout -- .`,
   `git worktree remove` over junctions), never "clean up" another agent's files. **Never junction fixture
   directories into a worktree and then delete the worktree**: that is exactly how this round lost every
   gitignored fixture (git follows NTFS junctions and deleted the real files; the note is in `docs/STATE.md`).
   Use copies for fixtures, or unlink every junction with `cmd /c rmdir` before removing a worktree, and keep a
   backup zip of the fixture dirs outside the repo.
7. **The user's rules for CT specifically:** stick with the captured pulse sample on SNES exportation (the
   Player may synthesise PWM); PSX gets a sample; do not rename/renumber/auto-name the sample library (they
   named it themselves); do not invent effects the cartridge does not contain — name the loss instead.

---

## 3. Measured facts to trust (do not re-derive; this is the established baseline)

### 3.1 The V4-CT driver (see `docs/94` §2)
- CT's driver is FF6's AKAO SNES V4 with **five changed opcodes** `$F9`-`$FD` (docs/94 §2.2's table — its
  heading says "the four changed commands" but the table lists five; trust the table): `$F9`
  CpuControlledSetValue (1 operand), `$FA` CpuControlledJumpV2 (selector + u16), `$FB` PercussionOn, `$FC`
  PercussionOff, `$FD` VolumeAlt (1 operand, masked to `$7F`). Every other opcode keeps FF6's meaning and
  length (the length table is at ARAM `$15CC`; CT's timer 0 `$2A` with the `+20/256` tempo scale). Decoder
  already knows all of this (`core/src/codec/snes/akao_snes_v4.cpp`, command-name array around line 100;
  variant tables in `akao_snes_v4.h`).
- CT's `$C9`/`$CB` LFO rate and depth routines are **FF6's code byte-for-byte** modulo scratch cells
  (CT `$18DE`/`$1908` vs FF6 `$133C`/`$1366`), so the FF6-measured vibrato law (`f = 102.63 / raw[1]` Hz,
  depth `0.7276 × (raw[2] & $3F)` units at C4) applies to CT; the converter already uses it.
- CT's loader copies a **two-byte per-slot tuning word from ARAM `$1F00`** and a **two-byte per-slot ADSR pair
  from ARAM `$1F80`** (FF6's are `$1A00`/`$1A80`; the loader is at ARAM `$1AD2` in 91 rips, `$1ABA` in the
  `$18`-shifted 314 rip — `ff6_spc_encode.cpp` around lines 331-370 documents the shape and reads both).
- Percussion kit: **twelve 3-byte `[SRCN,key,pan]` entries at ARAM `$F120`**, holes are "no drum" (not
  terminators); the cartridge holds the same tables as 36-byte records at ROM `0x71871`, stride 36, songs
  0..82, 82/82 agree after one measured music-ID swap (record 14 = Robo's Theme = song 15). Banks append one
  row per drum (program `64+index`, unityKey law, per-drum pan, silent hole row); converter re-keys `$FB/$FC`
  notes and clears/restores track transpose. Done — extend it, don't rewrite it.
- PWM instrument 16: driver-resident 45-byte pulse at ARAM `$1DC2` (`$1DAA` in the 314 rip), DIR slot 16,
  duty rewritten every emulated frame as a triangle, 33..63/64, 31 `k/64` values, 3.048/3.059 Hz measured on
  two songs. Bank has the law (`AkaoBank::PwmPulse`) and 31 frames; Player synthesises per frame; exports keep
  the captured pulse. The cartridge holds only the unmodulated template → the 5 ROM songs that SOUND
  instrument 16 refuse SNES-target export with a named reason (`docs/94` §6E).
- CT ROM mapping: 95 headers, 82 real songs (indices 1..82; 0 and 83..94 are mis-shaped placeholders);
  ROM song ↔ canonical snapshot map in `scratch/ct/ct_rom_plan.json` /
  `core/include/akseq/codec/snes/ct_rom_slot_map_generated.h` + `ct_rom_song_titles_generated.h`.
- CT `.spc` import: 92 captures, 91 decode + `999 Ozzie Laugh` refused as an empty song region; `--spc` and
  the Song List folder mode both work; the sequence model is the FF7-shaped `Sequence`.

### 3.2 The FF6 effect laws the CT conversion currently uses
- Vibrato: rate `f = 102.63 / raw[1]` Hz, depth `0.7276 × (raw[2] & $3F)` units at C4 (docs/82 §3.1).
- Tremolo: same rate law; the depth/output unit is **unmeasured** — converter reuses the vibrato amplitude law
  and counts it (docs/50 §2.2/§3). Do not silently call this exact.
- **`$CD`/`$CE` "pan slide"**: handler at ARAM `$13F4` stores `(speed+1)/2` and a target, and **mirrors the
  pan about centre** (`eor a,#$7F` at `$1413`) so the slide swings symmetrically. docs/50 §4 records an
  **unresolved `[?]`**: the per-tick slide ALU (`$F880`/`$F881`, stepped by `$F7A0`/`$F7A1`, length counter
  `$F700`/`$F701`) is reported to **reverse the step on expiry — a triangle sweep rather than
  target-seeking**. VGMTrans calls `$CD`/`$CE` "Pan LFO On/Off". The bytes say the handler mirrors; whether the
  effect oscillates is exactly what the user's "panbrello" report is about. **This is the most promising
  measured lead in this round (see §4).**
- **Pitch modulation `$D2`/`$D3`** sets/clears this voice's bit in the PMON shadow (`dp $89`, written to the
  DSP's PMON register); `$D0 NoiseOn` is the same idiom one shadow over, and PMON/NON are kept mutually
  exclusive by construction. **The modulator/modulatee pairing is NOT established** and PMON was never
  observed set in the FF6 traces (`docs/50` §8). The DSP requires a modulator/modulatee pair (PSX PMON
  modulates voice N with voice N-1; the chip already models it: `core/src/chip/spu_voice.cpp:60`,
  `spu_voice.h`).
- **Echo**: `$D4`/`$D5` are a **per-voice EON bitmap that moves mid-song**; the echo *parameters*
  (EVOL/EFB/EDL/ESA/FIR) are per-song and also time-varying in FF6 (`docs/50` §9.2/9.3). `$F2` is echo
  volume, `$F7` echo feedback fade, `$F8` echo FIR fade. The model carries `Sequence::snesEcho`
  (`SnesEchoState`: delay/feedback/volume/fir/routingMask/enabled/source) and the Player only enables the
  S-DSP echo when it is present (`player.cpp` around 545-558); `chip::snesEchoStateFromDsp()` already turns a
  snapshot's DSP registers into that state (`core/src/chip/snes_echo.cpp:197`; FF4 imports use it).
- **ADSR**: the S-DSP runs ADSR exclusively (GAIN `$A0` is written once and inert); every `$DD`-`$E1` handler
  ORs `#$80` into ADSR1 to force ADSR mode. The AKAO envelope field encoding used by the bank
  (`adsrFromFields`) is the SNES ADSR1/ADSR2 bit layout. docs/46 is the SNES↔PSX rate/level table set.
  `$E1 AdsrDefault` reloads the current slot's ADSR pair from the runtime table.

### 3.3 The six named songs, with the diagnostics measured for THIS report [M]
Fixture names and ROM indices (canonical snapshot per `scratch/ct/ct_rom_plan.json`):

| user name | snapshot | ROM song | tracks | span | bank |
|---|---|---|---|---|---|
| Ruined World | `201 Ruined World.spc` | 5 | 7 | 280 | 13 rows, 12 tuned |
| Memories of Green | `105 Memories of Green.spc` | 1 | 7 | 1179 | 13 rows, 12 tuned |
| Corridors of Time | `304 Corridors of Time.spc` | 3 | 8 | 1605 | 25 rows, 18 tuned |
| Fanfare 1 | `120 Fanfare 1.spc` | 27 | 8 | 924 | 23 rows, 17 tuned |
| Peaceful Days | `104 Peaceful Days.spc` | 30 | 8 | 1436 | 14 rows, 13 tuned |
| Voice of Lavos | `999 Voice of Lavos.spc` | 58 | 6 | 225 | 12 rows, 11 tuned |

`build-ctdrv\ui\akseq-qt.exe --spc "CTSNES\<file>" --report --exit-after 9000` prints the converter's
`spc-diag:` tallies and the `spc-bank:` line. Captured for this report (logs in `scratch/ct/diag_*.log`):

- **Ruined World**: `6 x $CD pan slide dropped` (FF7's nearest commands are an LFO and a fade; neither is a
  one-way slide), `2 x $CB tremolo`, `2 x $DB tuning`, `5 x $DD attack`, `3 x $E0 sustain rate`.
- **Memories of Green**: `echo: 5 track(s) ask for echo and 2 do not … FF7's reverb send is GLOBAL … the
  global switch is on because more tracks ask for it`; `1 x echo routing DISAGREES between tracks`;
  `1 x $F7 echo feedback fade dropped`; `1 x $F8 echo FIR fade dropped`; `2 x $C9`; `1 x $DD`; `3 x $E0`.
- **Corridors of Time**: `2 x $CD pan slide dropped`; `7 x $C9`; `3 x $DD`; `6 x $E0`; echo 7 ask/1 not +
  routing disagreement; `2 x $FB PercussionOn`.
- **Fanfare 1**: **no `$CD`, no `$C9`, no `$DB`** at all; `1 x $DD`; `2 x $FB`; echo 6 ask/2 not.
- **Peaceful Days**: `1 x $C9`; `4 x $DD`; `13 x $E0`; **`4 x $E1 ADSR default reload` dropped** with the
  message "the table it reads is runtime-built and not in the image, and the corpus issues this command 0
  times" — the count is true for FF6's corpus and **false for CT** (four sites in this one song); no `$DB`.
- **Voice of Lavos**: `1 x $C9` triangle, **`2 x $C9 emitted as a square: its rate is above every smooth FF7
  form`**, `5 x $CB tremolo`, `3 x $DD`; no `$D2` tally (the converter emits `0xC6` with no diagnostic — add
  one and census it); 6 tracks, 6.5 s, `loop=0/0`.
- **Every one of the six** prints at the end of the slot-bank line:
  `the ADSR envelope is still the AKAO family default $FF/$E0 (per-program envelopes are runtime state)`.

---

## 4. Defect 1 — Ruined World's missing panbrello (`$CD`/`$CE`)

**Why it is missing [D]:** the converter drops `$CD`/`$CE` on purpose (`akao_snes_v4_convert.cpp`, the
`case 0xCD`/`case 0xCE` block around line 1304) with the comment "a slide travels once to a value, an LFO
oscillates, and a fade arrives over a length. Substituting one of those would invent a gesture the cartridge
did not ask for". That decision was made on the FF6 reading that `$CD` is a one-way slide. docs/50 §4 itself
records the counter-reading as an unresolved `[?]`: **the per-tick ALU may reverse the step on expiry — a
triangle sweep about centre**. VGMTrans labels the pair "Pan LFO On/Off". The user hears a panbrello in
Ruined World and reports it missing; Ruined World issues **six** `$CD` sites.

**What to do:**
1. Measure the real pan trajectory. Headless Mesen on `CTSNES/201 Ruined World.spc`, polling the 128-byte
   S-DSP register block every emulated frame (§10), decoding per-voice `VOLL`/`VOLR` (voice regs 0 and 1) and
   the voice's track/pan state. Plot pan vs frame around each `$CD`/`$CE` site. Settle: target-seeking ramp,
   triangle sweep, or one-shot mirrored jump. Do the same on `304 Corridors of Time.spc` (two sites) and one
   song with no `$CD`.
2. Decide the target representation from the measurement, not from the name:
   - If it oscillates about centre: the FF7 model has a real pan LFO — `0xBC PanLfo (rate, form)`, `0xBD
     PanLfoDepth`, `0xBE PanLfoOff`. The Player already decodes and applies these
     (`player.cpp` around lines 917-928; `CueKind::PanLfo/PanLfoDepth/PanLfoOff`; state in `player.h` around
     1215-1225). Convert `$CD`'s `(speed, targetPan)` into the measured rate/depth/form, including the onset
     behaviour, and `$CE` into `0xBE`. Verify the phase/rate against the Mesen trajectory.
   - If it is a one-way or mirrored ramp that completes: emit a chain of `0xAB PanFade` events that reproduces
     the measured per-tick positions (the driver steps every tick; the model can hold a ramp), rather than a
     single fade with the wrong shape.
3. Apply the same conversion for the SNES-target bake path (`target_bake_*`) so playback and exported files
   agree; record the rule in the converter diagnostics and `docs/77`'s matrix.
4. Tests: a fixture-free synthetic sequence with a `$CD` (and `$CE`) that fails before the fix (currently it
   is dropped); a fixture test on Ruined World/Corridors comparing the decoded pan events to the measured
   trajectory within a stated tolerance. No regression on songs without `$CD`.

**Acceptance:** the app's pan trajectory for Ruined World and Corridors matches the Mesen oracle within a
stated tolerance at the `$CD` windows; the effect is audible and named in the report; exported SNES files carry
it. If the hardware turns out NOT to oscillate, say so honestly and implement the true slide — the user's
"panbrello" then has another cause and the audit in §8 must find it.

---

## 5. Defects 2+3 — ADSR is missing / miscalculated (Memories of Green, Corridors; all CT songs)

**The root cause is already located [D].** CT imports never receive a per-slot envelope at all:

- For the **ROM route**, `core/src/codec/snes/akao_snes_v4_rom.cpp:351` does
  `effective.songOrdinal = probe.variant == Ff6Variant::ChronoTrigger ? -1 : static_cast<int>(songIndex);`
  and the converter's only per-slot envelope path is guarded by `if (options.songOrdinal >= 0)` (the `$DC`
  case in `akao_snes_v4_convert.cpp` around lines 1503-1560), which reads **FF6's** generated per-slot ADSR
  table (`ff6SlotAdsrFor(songOrdinal, program)` from `ff6_slot_map_generated.h`). So for CT that block is
  skipped entirely — deliberately, because CT's song ordinal would index the wrong game's table.
- For the **`.spc` route** the caller leaves `songOrdinal = -1` (see `ff6_spc_encode.h` around lines 121-122:
  an ARAM snapshot cannot name a ROM song), so the same block is skipped.
- CT's own per-slot ADSR pair lives at **ARAM `$1F80`** (docs/94 §2.5; the loader read offsets are documented
  at `ff6_spc_encode.cpp` lines 331-370), and **nothing in the tree reads it**. The bank therefore ships the
  neutral `$FF/$E0` for every CT row — the exact sentence the `--report` prints.
- The explicit sequence commands `$DD/$DE/$DF/$E0` **are** converted (through docs/46 tables) and appear in
  the diagnostics, but: `$DE` and `$DF` are rare, the **release rate/mode are only emitted on the slot path**
  (`0xB2` release rate and the `0xB7/0xBB/0xBF` mode fields), so CT notes never receive the cartridge's
  release/shape; and `$E1 AdsrDefault` is dropped with an FF6-only justification that is false for CT
  (four sites in Peaceful Days alone).
- The user's phrase "it's FF6 SNES default output so it should be following the SNES ADSR rules" is right: the
  bank's ADSR fields **are** the SNES ADSR1/ADSR2 bit layout (`play::adsrFromFields`), so feeding CT's own
  `$1F80` pairs in gives the SNES envelope. docs/46 has the conversion tables for the explicit commands.

**What to do:**
1. Build the CT per-slot ADSR oracle: for each of the 92 snapshots, read the per-slot pairs the driver would
   use (ARAM `$1F80`; fall back to/cross-check the live voices' `ADSR1`/`ADSR2` DSP registers at note-on for
   the slots actually sounded). Generate a committed table with provenance, exactly like
   `ff6_slot_map_generated.h` and its generator `tools/make_ff6_slot_map.py` — say per song which slots are
   real, which are sentinel/unused, and hard-fail on drift. Extend
   `tools/make_ct_rom_slot_map.py` so the ROM route's plan carries the per-song envelope per slot (regenerate
   `ct_rom_slot_map_generated.h`; keep its existing hard checks).
2. Wire it: for a CT import, emit the same full envelope set the FF6 slot path emits — `0xAD` attack rate,
   `0xAE` decay rate, `0xAF` sustain level, `0xB1` sustain rate, `0xB2` release rate, `0xB7` attack mode,
   `0xBB` sustain mode (6), `0xBF` release mode (4) — through docs/46's tables, at each `$DC` (the cartridge
   writes the slot envelope at note start, and a later `$DD`/`$E0` overrides individual fields at its tick).
   Handle `$E1` as "reload the current program's slot pair" (emit the pair's fields at that tick), and fix its
   diagnostic text.
3. Audit the explicit `$DD/$DE/$DF/$E0` field extraction against the handlers, not against the mnemonic table.
   The converter's own measured reading (`akao_snes_v4_convert.cpp`, the long comment above `case 0xE0`) is:
   **`$DD` = ADSR1 attack bits 3-0 (4-bit), `$DE` = ADSR1 decay bits 6-4 (3-bit), `$E0` = ADSR2 sustain rate
   bits 4-0 (5-bit), `$DF` = ADSR2 sustain level bits 7-5 (3-bit)**. The decoder's mnemonic table labels `$DF`
   "AdsrSR" and `$E0` "AdsrSL" (VGMTrans' names) — the converter comment records the measurement that settled
   the swap (the user's register reading; SNES SL is three bits, SR is five). Verify the same masks on CT's
   bytes. docs/94 says the CT driver image is identical to FF6's except for the changed commands ($F9-$FD,
   §2.2), so the FF6 masks should hold — confirm, do not assume.
4. Verify with Mesen `ENVX` traces (attack/decay/sustain/release levels per voice) against the app's
   `akseq_snapshot` ADSR fields and rendered envelope, for the six named songs plus a corpus sample.
5. Tests: fixture-free envelope-set assertions; fixture test that CT `$DC` now emits the full set and the bank
   row carries the cartridge's pair; `$E1` test; a render test whose envelope differs before the fix.

**Acceptance:** Memories of Green's and Corridors' envelopes match the hardware's ENVX shape (attack/decay/
sustain/release), the `--report` no longer says "default $FF/$E0" for rows whose slot has an envelope, and a
before/after render/ENVX comparison is recorded. Do not invent a GAIN envelope: the S-DSP is in ADSR mode.

---

## 6. Defect 4 — Memories of Green: echo'd piano track too loud

**Current behaviour [D]:** the converter turns `$D4`/`$D5` into FF7's **global** `0xC2 ReverbOn`/`0xC3
ReverbOff` and reports that per-voice echo cannot be represented ("the global switch is on because more tracks
ask for it than not"). `$F7`/`$F8` (feedback/FIR fades) are dropped. **No CT import fills
`Sequence::snesEcho`**: the only `seq.snesEcho = …` in `akao_snes_v4_convert.cpp` is the FF6 **ROM** path's
fallback block (around lines 2095-2140: EDL from the import options, EFB `$64` corpus default, EVOL `$19`,
identity FIR, routing from the tracks). The Player enables the S-DSP echo **only when `sequence.snesEcho`
is present** (`player.cpp` around 545-558), so CT's current echo behaviour is whatever the PS1 reverb path
does with the global events — not the snapshot's measured echo. That is how a piano can be too loud/wet.

**What to do:**
1. `.spc` route: fill `Sequence::snesEcho` from the **snapshot's own DSP registers** with
   `chip::snesEchoStateFromDsp(snapshot.dsp(), provenance)` (already used by FF4:
   `akao_snes_v1.cpp` around 2589) plus the routing mask from the sequence's per-track `$D4`/`$D5` events. Map
   the registers correctly (EDL, EFB, EVOL L/R, ESA, FIR `$0F-$16`, EON) and record the source string.
2. ROM route: no `.spc` register block is present; bake a per-song echo state from the **canonical matched
   snapshot** into a generated table (extend the CT slot-map generator), and use it with the routing from the
   sequence's `$D4`/`$D5`. Keep the FF6 ROM path's honest fallback behaviour for anything the table cannot
   name; name the fallback in the report.
3. Decide the relationship between the FF7-model global reverb events (`0xC2/0xC3`, `0xEA` depth) and the
   S-DSP echo state for **SNES-target playback and export**, and make playback/export agree. The player has one
   model field selecting the S-DSP unit; do not add a second switch.
4. `$F7`/`$F8`: measure whether CT's driver animates feedback/FIR in the named songs (dense Mesen trace of EFB
   and FIR registers). If it does and the animation matters, model it as a sequenced echo-parameter change
   (the model can carry only one state at a time for playback — name what is lost); if it does not, say so and
   stop dropping it silently.
5. Verify by measuring what the user hears: the piano track's send/wet level vs the other tracks, and the
   overall wet/dry ratio, against Mesen's `EVOL`/`EON`/`EFB` and the actual mixed output; test a song with no
   echo (silence) and one with per-track disagreement.

**Acceptance:** Memories of Green's echo'd piano is at the hardware's level (measured wet/dry and per-track
send comparison recorded), routing honors the per-voice EON bitmap, and the report names what remains
unrepresentable.

---

## 7. Defect 5 — out of tune (Fanfare 1 trumpet) and wrong key + loop click (Peaceful Days)

**Important measured fact [M]:** both songs' converter diagnostics contain **no `$DB Tuning` and no `$CD`**
(Fanfare 1: only `1 x $DD`, `2 x $FB`; Peaceful Days: `1 x $C9`, `4 x $DD`, `13 x $E0`, `4 x $E1`). So these
are not tuning-command bugs; the pitch/key error is in the decode, the per-slot tuning data, or the sample
rate/cycle length of the rows those tracks use. The slot banks report 17/23 tuned rows on Fanfare 1 and 13/14
on Peaceful Days, "0 rows left at the bank's default because the table has no entry".

Build a **pitch audit** and let it localise the fault instead of guessing:
1. Decode-only comparison: VGMTrans v1.3 MIDI of the `.spc` (its note numbers, per track) vs our decoded
   `Sequence` note keys (the user noted "the sequences are actually pretty close"). `tools/vgmtrans_check.py
   convert/midi/compare` wraps this. If the note numbers differ on the affected track, the bug is in decode
   (key/octave/transpose state), not the samples.
2. Pitch-register comparison: `akseq_snapshot` reports per track the current key, tuning, sounding voice pitch
   and the bank articulation's unity key/cycle length; `akseq_spu_log` reports the raw pitch-register writes.
   Compare against the Mesen DSP pitch registers (`P_H`/`P_L`) at the same key-ons. If the register agrees but
   the audio does not, the sample payload/rate/loop is the fault; if the register differs, the model's pitch
   computation (key + tuning + transpose/octave) is.
3. Per-slot tuning audit: dump for the affected slots (a) the ARAM `$1F00` word, (b) `snesTuningKeyForWord`'s
   unity key/cents, (c) the row's stored rate/cycle length and the transcoded BRR rate, (d) the live Mesen
   pitch register at a known key. Verify both routes (.spc and ROM plan) produce the same row for the same
   song; the ROM plan bakes words from the canonical snapshot, the `.spc` route reads the file's own `$1F00`.
4. For Peaceful Days' "wrong key", check the octave/transpose start state and any `$D6`-`$DA` in the song, and
   the note-opcode octave derivation. For the "flute clicks", treat it as a loop seam: measure the loop wrap
   step against the loop body (the project's seam metric, |wrap| / median |step|, >= 4x is a click), compare
   the row's loop byte with the snapshot's DIR `loop-start`, and verify `keepLoopStart` was honored in the
   bank/transcode. The user's target rule is already implemented (SNES targets keep the original BRR + loop;
   PSX uses the resampled/exact-loop form) — find why this particular row clicks.
5. Whatever the cause, add a permanent pitch/seam check to `tests/ct_snes.cpp` (fixture-gated) with a stated
   cents/seam tolerance, plus a negative control.

**Acceptance:** for Fanfare 1 and Peaceful Days, the app's sounding pitch (from the register and from
`akseq_analyze`) matches the Mesen oracle within a stated tolerance for the affected tracks; the flute's loop
seam meets the click threshold; the change is explained by the measurement (which of decode/slot/rate), not by
ear.

---

## 8. Defect 6 — Voice of Lavos: pitch modulation (the flagship)

**Current state [D]:** the converter turns `$D2`/`$D3` into `0xC6 PitchModOn`/`0xC7 PitchModOff` (no diagnostic
count is emitted for them today — add one). The Player has the cue and the chip has the PSX PMON model
(`CueKind::PitchModOn/Off` handled around `player.cpp:3050`, `pitchModMask_`, `setPitchModulationMask`; the
chip modulates voice N from voice N-1: `core/src/chip/spu_voice.cpp:60`). **What is missing is the law**: the
modulator/modulatee pairing is unestablished (docs/50 §8), PMON was never observed live in the FF6 traces,
and our dynamic voice allocation can put the two voices in the wrong order (or reuse one) — so on CT the
effect can be inaudible or wrong. Voice of Lavos is the song the user chose for this; its current diagnostics
show `5 x $CB tremolo`, `1 x $C9` triangle, **`2 x $C9` forced to a square because the rate was above every
smooth FF7 form**, and three `$DD` sites; census the `$D2` sites too.

**What to do (measurement first, this is the highest-value item):**
1. Dense Mesen trace of `CTSNES/999 Voice of Lavos.spc` (and its ROM song 58): per-frame PMON register
   (the `dp $89` shadow reaches the DSP's PMON register), `KON`, every voice's `SRCN`, pitch register, `ENVX`,
   `VOL L/R`, `ADSR1/2`. Identify exactly which voices are keyed, in what order, and which voice's pitch is
   following which other voice's output. Determine whether CT implements one-voice PMON with the *previous*
   voice as modulator (the S-DSP rule) and whether the driver pairs specific voices (the `$89` bitmap is
   per voice/group; docs/50 §8's "bank split" note).
2. Compare with VGMTrans' MIDI: VGMTrans does not model the pairing either (docs/50 §8), so use it only to
   confirm the notes/keys around the PMON sites; the pitch trajectory comes from Mesen.
3. Then implement whichever is true, honestly:
   - If the hardware is PMON (modulatee = previous sounding voice): make the conversion emit `0xC6` on the
     right track at the right tick *and* make the voice allocation preserve modulator-below-carrier for those
     notes (a fixed adjacent pair for PMON tracks, or a Player rule that reserves the pair; document the
     allocation consequence and test it), so the chip's own PMON law produces the measured trajectory.
   - If the driver instead emulates a vibrato-like pitch modulation in software (e.g. its LFO writes the
     pitch register of the modulatee), model it as the measured pitch trajectory/LFO on that voice rather than
     forcing PMON.
   - If neither can represent it exactly, say precisely what the closest true behaviour is and keep it — do
     not invent an effect.
4. Tests: a fixture-free synthetic PMON/voice-order test that fails without the fix (the chip PMON law and the
   allocator both), plus a Voice of Lavos render/pitch-trajectory check against the measured trajectory.

**Acceptance:** the modulatee's pitch trajectory in our render matches the measured hardware trajectory within
a stated tolerance and is audible in the song; the report names the pairing law; docs/94 has the measurement;
tests fail before the fix.

---

## 9. Workstream B — CT output support (AKAO V4-CT target)

**Where it stands [D].** Output drivers registered: `ff7`, `ff8`, `ff9`, `ff4`, `ff5`, `ff6`
(`core/src/driver/builtin_outputs.cpp`; ids are stable/persisted). `outputTargetForSource`
(`core/src/driver/registry.cpp`, rule in `docs/86` §2) picks a game's own writer when one is registered under
the same id, else the lowest (ff7). CT imports currently ride the **`ff6` input driver entry**, so their output
target is FF6 and the Song List's driver row says FINAL FANTASY VI (docs/94 §7). `suppliedSnesExportBase`
returns bases only for ff4/ff5/ff6 (`core/src/codec/snes/snes_export_base.cpp`, generated by
`tools/make_snes_export_base.py` from the user's own snapshots, with source sha256 and largest-usable-song-
region selection documented in each generated header). **But the writer already understands the V4-CT variant**:
`core/src/codec/snes/ff6_spc_encode.cpp` locates and validates CT's driver image, finds CT's song-start
reload+sequence-init pair (92/92 snapshots, 91 at ARAM `$0C08`), forces CT's start flags (dp `$B9`, `$BB/$BC`),
uses CT's note-ladder/command-length/pitch-table addresses, reads CT's `$1F00`/`$1F80` loader tables, and writes
the start state — that is what made CT `.spc` → SNES-target export possible last round (`docs/94` §6E). What is
missing: a registered CT **output** id, a supplied CT base, CT's own tables (tuning/ADSR/kit/echo) in the
written snapshot, a cross-game sample bake, and the UI/docs/tests.

**Phase 1 — same-game CT→ct (MVP, do this first).**
- Register a `"ct"` output driver (`docs/84` §3: id/version/allocation/`wantsDriverBase`/`canEncode`/`encode`,
  `OutputResult` form). Add `kCtExportBase` generated from a chosen CT `.spc` fixture (prefer the largest usable
  song region, as `make_snes_export_base.py` does; document source sha256 and region; add
  `suppliedSnesExportBase("ct")`). Base choice matters: a `.spc` restores the APU while the CPU runs, so write
  the start state explicitly (PC = `$0C08` and the documented start flags, as the FF6 writer does) and verify the
  live track pointers stay inside their new spans.
- Encode the FF7-model sequence into V4-CT: the shared V4 encoders parameterised by variant, including CT's
  `$F9`-`$FD` meanings, `$FB/$FC` percussion with the kit table (`$F120`, 12×3), `$DC` program = SRCN slot, and
  CT's command-length table.
- Write the CT side state the driver will read: DIR/sample slots for the used programs, the per-slot `$1F00`
  tuning words and `$1F80` ADSR pairs for those slots, the `$F120` kit for the song, the echo DSP registers
  from `Sequence::snesEcho`, start state and loop state. (`ff4_spc_encode.cpp` has a `writeSnesEcho` precedent;
  `docs/90` §4.4 shows how to verify a written `.spc` with headless Mesen.)
- Verification: re-decode the written file and compare 1:1 to the model (tracks/notes/events/loops; the writer's
  own `decodeFf6SpcToFf7` accepts CT), load it in headless Mesen (directory + payload starts + sounding voices
  on the expected slots; discard the first second), and run VGMTrans on it (notes/ticks). Prove the exported
  file's driver/bank/tables are byte-identical to the base except the song region, track pointers, start state
  and echo — the same evidence style as the FF4/5/6 writers.
- Tests: a new `ct` case in `tests/driver_fit.cpp` (with the forbidden-opcode table for V4-CT), writer tests
  (same-game round-trip decode equality), `--selftest-convert` inclusion, and a synthetic-base test if the
  supplied base is unavailable on a machine without fixtures.

**Phase 2 — cross-game conversion to CT.**
- FF7/FF4/FF5/FF6 → ct: bake samples into CT's SRCN-slot numbering (the existing
  `transcodePs1SamplesToBrr`/transplant machinery; CT's slots are 0..0x3F with a 64-slot DIR window, but the
  driver's kit and resident-PWM rows share the space — define the policy), generate the `$1F00`/`$1F80` pairs for
  the written slots (unity tuning for transcoded samples unless measured), and map drums through the kit (FF7
  `0xEC/0xED` drum mode → CT `$FB/$FC` + kit rows with the measured unity-key/pan law; clear/restore transpose
  like the import path).
- Effect map: extend `mapEffects`/the bake tables with a V4-CT column based on the real driver (vibrato/tremolo
  rates; noise mapping already exists; pitchmod once §8 is settled; pan slide/panbrello once §4 is settled;
  echo via `SnesEchoState`; ADSR via docs/46 inversion). Every event class counted and every drop named in the
  export report (`docs/84` §3).
- Output target selection: make a V4-CT-decoded source suggest `ct` (the model carries the V4 variant;
  `docs/94` §7 notes the current FF6 label), add the target to the export UI/localization (en+ja strings), and
  keep `outputTargetForSource`'s rule (game's own writer wins; lowest otherwise) intact for every other game.
- Tests + docs: `driver_fit` case, cross-game export decode-equality tests, a VGMTrans note-match test, a
  Mesen load test, docs 83/84/85/86/87 updated, a docs/94 section for the output side, `docs/STATE` round
  record.

**Phase 3 — named limits (do not overclaim).** The five CT ROM songs that SOUND instrument 16 cannot source a
played PWM duty from the cartridge (the ROM has the unmodulated template); a CT-target export of those can
either write the driver's template (honest but static) or refuse by name — decide with the user's rule and
document. Streamed/CPU-generated SFX remain unsupported (measured before). Echo animation that the model cannot
carry is named, not silently dropped.

**Acceptance for B:** `dist\8Cetra\8Cetra.exe` offers Chrono Trigger as an output target; a CT `.spc` re-export
decodes 1:1 and plays in headless Mesen with the expected directory/payload/voices; an FF7 (and, if time, an
FF4/FF5/FF6) → ct export decodes 1:1 and matches the source in VGMTrans notes; tests and docs are committed.

---

## 10. Oracles — exact recipes (all local, all headless)

**Mesen 2 MCP (the S-DSP oracle).** Trusted path:
`F:\InfinityTester\SNES Version\mesen-mcp\bin\win-x64\Release\Mesen.exe` (fork 2.1.1, MCP on
`127.0.0.1:12345`, newline-delimited JSON, one request per connection; `DOTNET_ROOT =
F:\InfinityTester\SNES Version\.dotnet`). Start through `tools\mesen_launch.ps1` only:
```powershell
pwsh -File tools\mesen_launch.ps1 -Rom "CTSNES\201 Ruined World.spc" -TimeoutSeconds 120 -NoAudio
```
It runs headless (`--testRunner`, no window), refuses a Mark-of-the-Web binary, bounds its waits, and stops only
the process it started. **Never call the MCP `load_rom`** (it wedges the fork); the file goes on the command
line. **Quote the path** (Start-Process does not). Do **not** pass `--novideo`. Discard roughly the first
second of a `.spc` trace: the snapshot restores the APU while the SNES CPU keeps running (docs/48 §2b). One
instance per file; do not kill another agent's emulator.

MCP reads to use: `read_memory` with memory_type **21** (`SpcRam`, 64 KiB) and **23** (`SpcDspRegisters`, 128
bytes). `tools/spc_playback_probe.py` already implements the socket client and DSP decoding (registers at
`dsp[0x5D]` page for DIR, per-voice `ENVX` at `voice*0x10+8`, `SRCN` at `+4`); `tools/mesen_ct_probe.py` is
the CT-specific reader (DIR per slot, `voice:`/`kon:` SRCN+pitch timeline, payload integrity). Dense per-frame
polling precedent: `scratch\ct\pwm_fine_probe.py` (15,116 polls over 3,753 frames). For this round write a
proper `tools/ct_dsp_trace.py` (promote it — scratch scripts are not product tools, AGENTS §6b) that dumps a
JSONL of per-frame DSP state: per voice `VOLL/VOLR/P_L/P_H/SRCN/ADSR1/ADSR2/ENVX`; global
`KON/KOFF/EFB/PMON/NON/EON/ESA/EDL/FIR/MVOL/EVOL/FLG/ENDX`. That one trace answers pan, envelope, tuning,
echo and PMON questions. **Sample every emulated frame** — a 2-frame stride once aliased a ~2-frame modulation
into a constant and produced a wrong "no slide" answer (docs/50 §10.2).

**8Cetra MCP (our side).** `akseq-qt.exe --mcp-port 8791 [song]`, then
`python tools\akseq_mcp_client.py --port 8791 --list` / `--call <tool> --args '<json>'` (docs/47 §0.1). The
tools that matter here (docs/47 §3, §5.3-5.6): `akseq_status`, `akseq_snapshot` (per track: key, tuning,
sounding voice pitch, ADSR fields, pan, vibrato/tremolo depth/rate), `akseq_cue_log` (what the sequencer
intended), `akseq_spu_log` (raw register writes), `akseq_bank` (unity keys, cycle lengths, ADSR fields),
`akseq_render` / `akseq_analyze` (pitch trajectory, RMS), `akseq_ab_render` (one byte patch at a time),
`akseq_why_silent`, `akseq_track`, `akseq_decode`, `akseq_load_song`/`akseq_play`/`akseq_seek`,
`akseq_ui_*` if the UI changes. `akseq_oracle_trace` is **PSF-only** — it cannot trace SNES imports, so the
SNES oracle is Mesen.

**VGMTrans v1.3 (the decode oracle).** Built CLI:
`scratch\vgmtrans-build\src\ui\cli\Release\vgmtrans-cli.exe`. `vgmtrans-cli "<file>.spc" -o <dir>` writes
`.mid/.sf2/.dls`; `tools\vgmtrans_check.py convert|midi|compare` measures tracks/notes/channels/first-two-event
ticks/tempo/duration and compares two MIDIs. Use it for **note/key/tick** cross-checks, not effect names: its
CT/FF6 map mislabels `$CD/$CE` as pan LFO and `$F3` as echo volume (docs/50 §4, §9.1), and it does not model
PMON. Also useful: `scratch/vgmtrans-verification.md`.

**The app's own report is an audit tool.** `akseq-qt.exe --spc "CTSNES\<file>" --report --exit-after 9000`
prints the converter's `spc-diag:` tallies per command class, the `spc-bank:` line (rows, tuned rows, kit rows,
PWM row, ADSR default sentence). Batch it over the 92 captures to build the CT effect census the corpus lacks
(today only per-song diagnostics exist; the FF6 corpus census is in docs/50 §10 — CT's is not done). The named
song evidence in §3.3 came from exactly this.

---

## 11. Code map (line numbers are HEAD `baf5875` and may drift; grep the symbol)

Decode / import:
- `core/src/codec/snes/akao_snes_v4.cpp` — V4 + V4-CT decoder; command-name array ~line 100 (CT's four names
  after it); command lengths by variant; state walk (`$D2/$D3` state ~883, `$FB/$FC` percussion ~1820+).
- `core/include/akseq/codec/snes/akao_snes_v4.h` — `Ff6Variant`, variant tables, `Sequence` carries the V4
  variant (~line 487), `$FB/$FC` state fields.
- `core/src/codec/snes/akao_snes_v4_rom.cpp` — ROM song table/list; **line 351** sets `songOrdinal = -1` for
  CT (the ADSR gate); `core/src/codec/snes/akao_snes_v4_convert.cpp` — the converter: LFO block ~1240-1360
  (`$C9/$CB`, `$CD/$CE` drop at ~1304), transpose/octave/tuning ~1360-1500, `$DC` slot ADSR injection ~1503-1560
  (`ff6SlotAdsrFor`), explicit ADSR ~1600-1650 (`$E1` drop reason ~1610), `$D2/$D3` ~1350-1355, `$D4/$D5` ~1356,
  percussion ~1820+, echo state ~2095-2140, note emission ~250-270, tallies.
- `core/include/akseq/codec/snes/akao_snes_v4_convert.h` — conversion options (`songOrdinal` ~359), LFO laws.
- `core/src/codec/snes/akao_snes_import_driver.cpp` + `.h` — the SNES import-driver contract; CT is served by
  the FF6 entry (the Song List label consequence is documented in docs/94 §7).
- `core/src/play/snes_auto_bank.cpp` — `.spc` slot bank construction: tuning `snesTuningKeyForWord`, neutral
  ADSR rows (`adsrFields = neutral`, around lines 746/986/1441/1699), `appendCtPwmPulseRow`, kit rows.
- `core/src/codec/snes/ff6_spc_encode.cpp` — the V4/CT writer + ARAM probe: CT start/init patterns ~177-330,
  instrument-table loader read ~331-370, driver-image validation ~400-500, CT variant handling ~480-520,
  ~1938 (`ctDriver`). `core/include/akseq/codec/snes/ff6_spc_encode.h` — probe/decode API (`songOrdinal`
  caveat ~121).
- Generated data/tools: `core/include/akseq/codec/snes/ct_rom_slot_map_generated.h`,
  `ct_rom_song_titles_generated.h`, `ff6_slot_map_generated.h`; `tools/make_ct_rom_slot_map.py`,
  `tools/make_ff6_slot_map.py` (the per-slot ADSR generator precedent), `tools/make_snes_export_base.py`
  (export bases), `tools/name_ct_sfx.py`, `tools/name_ct_samples.py`.

Playback / chip / echo / allocation:
- `core/src/play/player.cpp` — cue decode: pan LFO ~917-928, pitchmod ~967-971, ADSR cue handler ~2571/3073,
  S-DSP echo enable ~545-558, pitchmod mask application ~3050, voice allocation and policy.
- `core/include/akseq/play/player.h` — `CueKind` (PanLfo etc. ~863-865), LFO state ~1215-1225, `panLfo` flags,
  `pitchModMask_`/`pitchModOfTrack_` ~1253/1312, cue ordering doc ~499-575.
- `core/src/chip/snes_echo.cpp` / `.h` — `SnesEchoState`, `snesEchoStateFromDsp` (~197), FIR/wet processing;
  `core/src/chip/spu_voice.cpp` (PMON ~60), `spu_adsr.*`, `spu_noise.*`.
- `core/src/codec/snes/akao_snes_v1.cpp` — FF4's echo import (`snesEchoStateFromDsp`, ~2589) and echo
  defaults — the precedent for CT.
- `core/src/play/target_bake*.cpp`, `core/src/codec/akao/akao_effect_map.cpp`, `akao_instrument_bake.cpp` —
  SNES-target bake, ADSR/instrument baking.

Output drivers:
- `core/src/driver/builtin_outputs.cpp` (ids: ff7/ff8/ff9/ff4/ff5/ff6; SNES writer wiring ss ~287-700),
  `core/src/driver/registry.cpp` (`outputDriverById` ~93, `outputTargetForSource`), `core/include/akseq/driver/
  driver.h`/`registry.h`; `core/src/codec/snes/snes_export_base.cpp` + `tools/make_snes_export_base.py`
  (add the CT base here); `docs/84` (write-a-driver guide), `docs/85`/`86`/`87` (precedent).

Tests to extend: `tests/ct_snes.cpp` (sections A-M; 352 checks; **no pan/ADSR/echo/pitchmod sections yet** —
add them), `tests/snes_sample_transplant.cpp` (475), `tests/ff6_spc_export.cpp`, `tests/driver_fit.cpp`,
`tests/target_bake_*.cpp`, `tests/ps1_sample_transcode.cpp`, `tests/ff4_spc_export.cpp`, and the CLI
`--selftest-convert`. Docs to update: `docs/94` (new sections + measurements), `docs/STATE.md`, and
`docs/README.md` if you add a document (e.g. `docs/109-...`). Keep the screenshots current if the UI changes
(`akseq-qt.exe --screenshot <path> --exit-after <ms>`; look at them).

---

## 12. Suggested order of work

1. **Build the audit harness first** (one trace format + one comparison report). It turns "six reports" into a
   measured corpus table and will find defects the user did not name.
2. **ADSR** (§5): it is the most clearly localised (no CT slot envelope is imported at all) and it changes the
   sound of every song.
3. **Echo** (§6): import the snapshot echo state; verify wet levels.
4. **Pan** (§4): settle the `$CD` law by measurement, then convert.
5. **Tuning/key/seam** (§7): the audit isolates decode vs bank; fix exactly what it proves.
6. **Pitchmod** (§8): the flagship; do it after the audit tooling exists (it needs dense DSP traces).
7. **CT output** (§9): playback laws first, output second; same-game MVP before cross-game.
8. After each verified increment: tests (with negative controls), commit + push, `docs/94`/`docs/STATE` notes.
9. At the end: full bar (§2.4), rebuild the package from a clean worktree at the final commit, promote
   `dist\8Cetra`, re-run the promoted exe on the six named songs (play + export), and report evidence.

Do not re-do the fixed items in §1 and do not "improve" the PWM/drum/noise laws without a new measurement.

---

## 13. Definition of done

- Each of the six named songs' specific symptom is fixed and **verified with evidence** (before/after Mesen vs
  app measurement — pan trajectory, ENVX envelope, wet level, pitch cents/seam, pitch-modulation trajectory —
  recorded in docs/94 and the commit message).
- The corpus audit report exists (all 82 ROM songs / 92 snapshots considered) and shows no regression in any
  song class that already worked; new tests fail without the fixes.
- CT output target shipped: at least CT→ct (same-game) and one cross-game path produce files that re-decode 1:1,
  load in headless Mesen with the expected directory/payload/voices, and match in VGMTrans; the UI offers the
  target; docs and tests committed.
- Full verification bar green (§2.4); package rebuilt from a clean worktree at the final commit and promoted,
  with the promoted binary re-run on the named songs and an export.
- Anything that could not be done is named precisely with the measurement that shows why (no invented
  behaviour, no silent drops: the export/import reports must count every loss).

---

## 14. One-paragraph summary to keep in mind

The CT conversion is close — sequences, samples, titles, drums, PWM and noise are measured and working — but
three whole effect families were never imported for CT: the **per-slot ADSR pair at ARAM `$1F80`** (disabled by
`songOrdinal = -1` for the CT variant while the converter's only envelope path is FF6's slot table; the neutral
`$FF/$E0` is visible in every report, and `$E1 AdsrDefault` is dropped with an FF6-only excuse CT falsifies),
the **per-voice/per-song echo state** (`Sequence::snesEcho` is never filled for CT even though
`snesEchoStateFromDsp` exists and the DSP echo model is wired), and the **`$CD/$CE` pan effect** (dropped on an
FF6 reading whose oscillating-reverse behaviour docs/50 leaves as an open `[?]` — the user's "panbrello"). The
out-of-tune/key/click reports are most likely in the tuning/rate/loop data or decode state, not in a tuning
command (those songs carry no `$DB`). Voice of Lavos is the PMON measurement the project never made, and CT
output is mostly a matter of registering the target and feeding the already-variant-aware V4-CT writer the
right base, tables and cross-game bake. Measure first, one effect at a time; every fix gets a test with a
negative control, a docs/94 entry and a pushed commit; the package is rebuilt and the promoted exe re-checked
at the end.
