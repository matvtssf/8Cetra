# Chrono Trigger playback fidelity + AKAO V4-CT output — handoff prompt
> **HISTORICAL (verified 2026-10-25): this was the 2026-10-20 hand-off prompt for the CT playback / V4-CT output round; that work shipped (v0.8.0, docs/94/130/131/135). Kept as a record, not a live brief.**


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

**Post-draft clarifications (2026-10-20, after the first draft — they override any wording below that
predates them):**
- **"Echo track" = a SEQUENCED DELAY TRACK**, i.e. a track that literally carries the same notation as another
  track, offset in time — **not** the S-DSP echo/reverb. §6 is rewritten for this; the S-DSP echo facts stay as a
  separate, lower-priority limitation.
- **The trumpet SAMPLE is mistuned** and the fault follows the sample across every song that uses it (not a
  per-song tuning command). The row is `CTSNES/sample_library.json` index 36 (`name: "trumpet"`, sha256
  `370473e2af84…`). §7 now leads with this.
- **For B, build a NATIVE Chrono Trigger output driver, not an FF6-writer export.** The user first said the
  FF6 writer would be acceptable, then settled it the other way for two stated reasons: (a) an exported `.spc`
  is played by an **unmodified game driver**, so the output must respect that driver's limitations — FF6 cannot
  express CT's effects natively (the user's example: *"using pan slides instead of pan LFO like CT uses"*);
  (b) *"it's better to have the native driver handle effects than bake them into the sequence due to memory
  limits"* — a native LFO/slide command costs a few bytes, while the same effect baked as per-tick pan/volume
  events costs hundreds, inside a fixed-size SNES song region. §9 is rewritten around a native V4-CT output
  driver: same-game CT→CT first, then cross-game → CT; effects are emitted as CT driver commands, never baked.

**B. Build a native Chrono Trigger (AKAO V4-CT) output driver.** Today CT is import-only. The user wants CT
available as an output target whose written `.spc` runs on the **unmodified CT driver**, so PWM (instrument 16),
the 12-entry drum kit, CT's pan LFO/slides and the other CT-native effects are handled by the driver rather
than approximated. Scope, capability rationale, memory rule and acceptance are in §9. (This replaces the
earlier FF6-writer fallback idea; FF6 remains right for FF6 and other sources.)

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
- **`$CD`/`$CE` pan effect**: handler at ARAM `$13F4` stores `(speed+1)/2` and a target, and **mirrors the
  pan about centre** (`eor a,#$7F` at `$1413`) so it swings symmetrically. docs/50 §4 records an **unresolved
  `[?]`**: the per-tick slide ALU (`$F880`/`$F881`, stepped by `$F7A0`/`$F7A1`, length counter
  `$F700`/`$F701`) is reported to **reverse the step on expiry — a triangle sweep rather than target-seeking**.
  VGMTrans calls the pair "Pan LFO On/Off". **The user states it plainly: CT uses a pan LFO, while FF6's
  equivalent is only a pan slide** — and that difference is one of their reasons for wanting a native CT output
  driver (§9). So the measurement in §4 must settle CT's actual pan-LFO command/handler (is it `$CD` with the
  reversal, or a separate path in the shared LFO routine at `$1302`?) and the playback fix must reproduce the
  oscillation, not an approximated slide. **This is the most promising measured lead in this round (see §4).**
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
- **Memories of Green**: the user's "echo track" is a **sequenced delay track**, not the S-DSP echo (§6);
  the DSP-echo diagnostics below are real but are a separate limitation — `echo: 5 track(s) ask for echo and 2
  do not … FF7's reverb send is GLOBAL … the global switch is on because more tracks ask for it`;
  `1 x echo routing DISAGREES between tracks`;
  `1 x $F7 echo feedback fade dropped`; `1 x $F8 echo FIR fade dropped`; `2 x $C9`; `1 x $DD`; `3 x $E0`.
- **Corridors of Time**: `2 x $CD pan slide dropped`; `7 x $C9`; `3 x $DD`; `6 x $E0`; echo 7 ask/1 not +
  routing disagreement; `2 x $FB PercussionOn`.
- **Fanfare 1**: **no `$CD`, no `$C9`, no `$DB`** at all; `1 x $DD`; `2 x $FB`; echo 6 ask/2 not. Its
  trumpet is `sample_library.json` row 36, the row the user says is mistuned for every song that uses it (§7).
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

**The user's own reading of the driver:** *"using pan slides instead of pan LFO like CT uses"* — i.e. they
believe CT has a **pan LFO** and FF6's equivalent is only a pan slide. That supports the oscillation reading and
is one stated reason for the native CT output driver (§9). So the measurement must also answer: **which CT
command/handler is the pan LFO** — is it `$CD`'s reversal, or a pan target in the shared LFO routine at `$1302`
(docs/50 §1 describes that call as "vibrato / pan LFO")? The answer becomes the **native command the CT output
writer must emit** — never a per-tick pan-event bake (the user's memory rule, §9).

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
3. Apply it in both places: playback, and the native CT output driver's effect map (emit CT's own pan
   command; do NOT bake per-tick pan events — the user's memory rule). For the FF6 target this effect would
   need baking, which is exactly why CT is not exported through the FF6 driver (§9). Record the rule in the
   converter diagnostics and in `docs/77`'s matrix.
4. Tests: a fixture-free synthetic sequence with a `$CD` (and `$CE`) that fails before the fix (currently it
   is dropped); a fixture test on Ruined World/Corridors comparing the decoded pan events to the measured
   trajectory within a stated tolerance. No regression on songs without `$CD`.

**Acceptance:** the app's pan trajectory for Ruined World and Corridors matches the Mesen oracle within a
stated tolerance at the pan sites; the effect is audible and named in the report; the native CT output driver
emits the driver's own pan command (verified in the written file and in Mesen). If the hardware turns out NOT
to oscillate, say so honestly and implement the true effect — the user's "panbrello" then has another cause and
the corpus audit must find it.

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

## 6. Defect 4 — Memories of Green: the sequenced delay track is too loud

**The user's clarification:** by "echo track" they mean **a track that literally carries the same notation as
another track, delayed in time** — a sequenced/doubled delay track in the song data — **not** the S-DSP
echo/reverb. In Memories of Green the piano has such a duplicate at a lower level on hardware; in our playback
that track is too loud. Treat it as a **per-track gain / duplication** problem.

**Why this is plausible in our pipeline [D].** Every CT track is imported as its own model track with its own
events and bank instrument; its level is driver per-track state (`$C4 Volume`, `$C5 VolumeFade`, the driver's
per-track volume cell, possibly `$F4 MasterVolume`) plus per-note velocity/expression, and the Player mixes by
those values. If the delay track's volume automation (or its initial volume) is not converted — or converts at
full scale while the cartridge's track cell is lower — our duplicate is loud. Candidate mechanisms, in order:
1. the source's `$C4`/`$C5` volume events on that track are dropped or mis-scaled;
2. the driver's per-track *initial* volume/expression state (set by the song loader / header, not by a command)
   is not imported, so our track starts at 100%;
3. the duplicate's lower level is note-level velocity/expression rather than track volume, and that is lost;
4. our import creates or mixes an extra track (check the track count against the source's track pointers and
   against VGMTrans' per-track output — the user says the *notation* is duplicated, which is expected, so make
   sure we do not also double-mix the same events);
5. only after the gain is measured: pan/echo-send differences (per-voice EON, pan) making it perceptually loud.

**Do NOT spend this item on the S-DSP echo.** The converter's current echo behaviour — `$D4`/`$D5` → FF7's
global `0xC2/0xC3`, the "routing disagrees" diagnostic, `$F7`/`$F8` dropped, and `Sequence::snesEcho` never
filled for CT even though `chip::snesEchoStateFromDsp` exists and FF4 uses it — is a **separate, real
limitation** (keep it documented in docs/94 and, if it turns out audible, give it its own measurement). It is
not the reported symptom.

**Measure.** For Memories of Green: in Mesen read per-voice `VOLL`/`VOLR`/`ENVX` and map voices to tracks to get
each track's actual gain envelope; in the app read `akseq_snapshot` per-track volume/gain/expression/pan and
the `akseq_spu_log` VolumeL/VolumeR writes and `akseq_cue_log` Volume/Expression records. Solo the two piano
tracks (`akseq_mute`/`akseq_solo`), render and measure their RMS ratio (`akseq_render`/`akseq_analyze`), and
compare to the hardware ratio at the same musical moments. Then fix at the right layer — converter state/event
conversion, bank/Player initial state, or a track-mapping bug — and add a fixture test on Memories of Green
(track gain ratio within a stated tolerance) plus a fixture-free test that a track's volume/expression events
survive import.

**Acceptance:** the delay track's level relative to the source piano matches the hardware within a stated
tolerance; the app's per-track volume/expression state matches the measured cartridge state at the same ticks;
tests fail before the fix; docs record the measurement.

---

## 7. Defect 5 — the TRUMPET SAMPLE is mistuned (and the Peaceful Days key/loop reports)

**The user's clarification (this corrects any earlier "per-song tuning" framing):** *"The Trumpet sample is at
fault. The trumpet is badly tuned and affects all songs with the trumpet."*

Concrete row: `CTSNES/sample_library.json` index **36**, `name: "trumpet"`, sha256 prefix `370473e2af84…` — one
of the 62 cartridge records; used by many captures (`120 Fanfare 1.spc`, `107 Gato's Song.spc`, `118 Boss
Battle 1.spc`, `119 Frog's Theme.spc`, `207 Robo Gang Johnny.spc`, …). So this is ONE bank row / one
sample-rate-unity-key problem, not a per-song tuning command — consistent with Fanfare 1's diagnostics
(`1 x $DD`, `2 x $FB`, **no `$DB`, no `$CD`**).

**Diagnose the row end-to-end:**
1. Hardware reference: on `120 Fanfare 1.spc` in Mesen, at a known trumpet key-on read the voice's pitch
   register (`P_L`/`P_H`) and compute the expected Hz from the register; compare with the app's pitch write for
   the same note (`akseq_spu_log`) / register pitch (`akseq_snapshot`) / measured Hz (`akseq_analyze`).
2. Dump everything that contributes to the row's pitch: source sha/ROM address/payload length/loop, the
   per-slot tuning word(s) the songs give it (the `$1F00` word is per song/slot — check whether it changes
   across songs), `snesTuningKeyForWord`'s unity key/cents, and the stored rate/cycle length the transcoder
   chose. The difference from the hardware register's implication is the bug.
3. Likely classes: (a) the row's **stored rate/cycle length** is wrong (e.g. a resident/unusual-loop sample
   given the default rate) → a constant cents error on every note of every song; (b) the **unity key** is
   computed from the wrong sentinel/tuning word → per-song variation; (c) the cartridge-record → DIR/plan row
   mapping picks the wrong record for this row (check the payload sha against the snapshot slot that plays it).
   If the error is constant across songs/notes it is (a)/(c); if per song, (b). Measure before fixing.
4. Fix at the source (generator/bank tables, regenerate committed headers as needed — not a Player patch).
   Verify cents error for at least three songs using the trumpet (Fanfare 1, a Gato/Boss Battle capture, Robo
   Gang Johnny) on both routes where applicable; add a permanent fixture test with a stated cents tolerance.
   Also check the neighbouring named instruments (e.g. `horn` row 38) for the same class and report whether
   they are correct.

**Peaceful Days' "wrong key"** has the same property (no `$DB`): check the octave/transpose start state, any
`$D6`-`$DA` in the song, and the note-opcode octave derivation; run the pitch audit (VGMTrans note numbers vs
decoded keys vs register pitches vs Mesen) to localise decode vs sample row, and apply the lesson from the
trumpet row if it is the same instrument class.

**The flute's click** is a loop issue, not a tuning command: measure the loop wrap step against the loop body
(the project's seam metric, |wrap| / median |step|, >= 4x is a click), compare the row's loop byte with the
snapshot's DIR `loop-start`, and verify `keepLoopStart` was honoured in the bank/transcode. The target rule is
already implemented (SNES targets keep the original BRR + loop; PSX uses the resampled/exact-loop form) — find
why this particular row clicks, then pin it with a permanent seam test.

**Acceptance:** the trumpet row's pitch error is within a stated cents tolerance on at least three songs (both
routes); Peaceful Days' key is explained and fixed by measurement; the flute's seam meets the click threshold;
all three have tests with negative controls.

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

## 9. Workstream B — a NATIVE Chrono Trigger (V4-CT) output driver

**The decision (user, 2026-10-20): build the CT output driver.** The user first offered the FF6 writer as an
acceptable shortcut, then ruled it out for two reasons that both matter:
1. **The written `.spc` runs an UNMODIFIED game driver**, so the output must stick to that driver's command
   set. FF6 cannot express CT's effects natively — the user's own example: *"using pan slides instead of pan
   LFO like CT uses"*.
2. **Native driver effects are cheaper than baked ones:** *"it's better to have the native driver handle
   effects than bake them into the sequence due to memory limits."* An LFO/pan/volume effect emitted as a
   driver command is a few bytes; the same effect baked into per-tick pan/volume/pitch events can be hundreds
   of bytes inside a fixed-size SNES song region.

So: write CT songs for the CT driver, and emit CT's **native commands** and **driver tables**, never a
per-tick expansion of an effect the driver can do itself.

**What the CT driver does natively (the reason this target is worth building).** Percussion `$FB`/`$FC` plus
the 12-entry `[SRCN,key,pan]` kit at ARAM `$F120` (the driver applies the kit's sample, key bias and per-drum
pan); **instrument 16 = the driver-resident PWM pulse whose duty the driver animates while the song plays**
(measured last round: ARAM `$1DC2`, rewritten every emulated frame as a 33..63/64 triangle at ~3.05 Hz);
`$C9`-`$CC` vibrato/tremolo; CT's **pan LFO/slide** commands (the user's statement; the exact command/handler
is settled by §4's measurement); `$CF`/`$D0`/`$D1` noise; `$D2`/`$D3` pitch modulation; `$D4`/`$D5` echo plus
the S-DSP echo state; `$DD`-`$E1` ADSR; per-slot tuning/ADSR tables at ARAM `$1F00`/`$1F80`; volume, pan,
expression; loops; CT's tempo law (timer `$2A`, `+20/256`). Everything the user asked to preserve — PWM, drum
kits, pan LFO, envelopes — is a native CT driver feature, not something to bake.

**Where it stands [D].** Output drivers registered: `ff7`, `ff8`, `ff9`, `ff4`, `ff5`, `ff6`
(`core/src/driver/builtin_outputs.cpp`; ids are stable/persisted). `outputTargetForSource`
(`core/src/driver/registry.cpp`, rule in `docs/86` §2) picks a game's own writer when one is registered under
the same id, else the lowest (ff7). CT imports currently ride the **`ff6` input-driver entry**, so their output
target is FF6 and the Song List's driver row says FINAL FANTASY VI (docs/94 §7). `suppliedSnesExportBase`
returns bases only for ff4/ff5/ff6 (`core/src/codec/snes/snes_export_base.cpp`, generated by
`tools/make_snes_export_base.py` from the user's own snapshots, with source sha256 and largest-usable-song-
region selection documented in each generated header). **But the encoder already understands the V4-CT
variant**: `core/src/codec/snes/ff6_spc_encode.cpp` locates and validates CT's driver image, finds CT's
song-start reload+sequence-init pair (92/92 snapshots, 91 at ARAM `$0C08`), forces CT's start flags (dp `$B9`,
`$BB/$BC`), uses CT's note-ladder/command-length/pitch-table addresses, reads CT's `$1F00`/`$1F80` loader tables,
and writes the start state — that is what made CT `.spc` → SNES-target export possible last round (`docs/94`
§6E). What is missing: the registered `ct` **output** id, a supplied CT base, the CT data tables (tuning/ADSR/
kit/echo) written for the exported song, the CT-native effect encoding/`mapEffects` column, the UI, tests and
docs.

### Phase 1 — register the `ct` driver and write CT with CT's own driver (same-game is the MVP)

- **Contract**: implement `"ct"` as an `OutputDriver` per `docs/84` §3 (id/version/allocation/`wantsDriverBase`/
  `canEncode`/`encode`; `OutputResult` form; `report` counts every event class and names every drop).
  `outputTargetForSource`/UI: a source decoded as the V4-CT variant suggests `ct`; the Song List driver row and
  the export report say Chrono Trigger (V4-CT), not FINAL FANTASY VI.
- **Supplied base**: `kCtExportBase` generated by `tools/make_snes_export_base.py` from a user CT `.spc`
  (largest usable song region; record source sha256 and region; add `suppliedSnesExportBase("ct")`). The base
  supplies the unmodified CT driver image, driver tables, resident PWM pulse and DSP state; the writer replaces
  only the song's own bytes, its track pointers/start state, the per-slot tables for the written slots, the
  `$F120` kit for the song, and the DSP echo registers.
- **Write the song in V4-CT**: the shared V4 encoders parameterised by variant (CT's `$F9`-`$FD` meanings,
  CT's command-length table), with **native commands** for every effect — vibrato/tremolo, CT's pan effect,
  noise, pitch modulation, echo on/off, volume/pan/expression fades, ADSR writes, loops, tempo. Never expand an
  LFO/slide into per-tick events.
- **Percussion**: write `$FB`/`$FC` sections plus the song's `$F120` 12 × `[SRCN,key,pan]` kit (a few dozen
  bytes). The model currently re-keys CT drum hits to program `64+index` / key `60+index` for the bank rows;
  invert that back to the driver's kit indices/keys (and verify the driver's key law by measurement), so the
  driver itself applies the kit's sample/pitch/pan. No per-hit program baking.
- **CT data tables**: DIR/sample slots for the used programs (transcoded/transplanted BRR), the per-slot
  `$1F00` tuning words and `$1F80` ADSR pairs for the written slots (inverted from the model bank rows' unity
  key/cents and ADSR fields — or carried through when the source is CT), the kit, and the S-DSP echo state
  from `Sequence::snesEcho`. Write start state PC = `$0C08` + CT's start flags and verify the live track
  pointers stay inside their spans; write the loop state.
- **Memory budget (the user's constraint)**: measure the chosen base's usable song-region capacity and report
  `used/available` bytes in the export report. `canEncode`/`encode` must refuse by name when a song does not
  fit; never truncate or split silently. Native commands are the first defence; the byte count is the second.
- **Verification**: re-decode the written file 1:1 to the model (tracks/notes/events/loops; `decodeFf6SpcToFf7`
  accepts CT) and diff it against the base (only the song region, track pointers, start state, written tables/
  kit/echo may differ). Headless Mesen load: directory/payload starts/sounding voices on the expected slots
  (discard the first second, docs/48); **the PWM proof** — an exported song using instrument 16 must show the
  driver rewriting the resident pulse duty over time (poll ARAM/DSP exactly as docs/94 §6 did); **the drum
  proof** — kit drums audible with the driver's own key/pan; **the pan proof** — CT's pan effect traced; and
  VGMTrans notes/ticks.
- **Tests**: `driver_fit` case for `ct` (forbidden-opcode table for V4-CT), writer tests (same-game round-trip
  decode equality, byte-diff bounds, a memory-refusal test), `--selftest-convert` row, and a fixture/Mesen
  evidence path where available.

### Phase 2 — cross-game conversion to CT (FF7 / FF4 / FF5 / FF6 → ct)

- Samples: bake/transcode into CT's DIR slots with the existing transplant machinery; write each written slot's
  tuning word (unity for transcoded samples unless measured) and ADSR pair (FF4/5/6 bank envelopes are already
  SNES ADSR1/2; PSX envelopes go through docs/46's inversion).
- Drums: a model drum-mode span (`0xEC/0xED`) becomes a CT `$FB`/`$FC` percussion section plus a `$F120` kit
  built from the source kit rows (12 entries; the source row's sample/key/pan preserved). Unmapped drums are
  counted and named.
- Effects: extend `mapEffects` with a measured V4-CT column — vibrato/tremolo (FF6 laws, already measured),
  CT's pan effect (settled in §4), pitchmod (settled in §8), noise, echo (native `$D4`/`$D5` + state), ADSR
  (native `$DD`-`$E1`), volume/pan/expression, loops, tempo (CT timer law). Each class is emitted as the CT
  command where one exists; where CT has no equivalent, the loss is named and counted. Never bake an effect
  that has a native command; never invent a command the driver lacks.
- Output selection: V4-CT-decoded sources suggest `ct`; keep `outputTargetForSource` intact for other games;
  add the UI/localization strings (en+ja) and docs (83/84/85/86/87 + a docs/94 output section + STATE).

### Not the plan

Exporting CT songs through the FF6 writer with baked effects — it fails exactly where the user is worried:
FF6 has no drum table (per-hit program changes would bloat the sequence and lose the driver's kit pan law), no
PWM instrument (static pulse only), and CT's pan LFO would become per-tick pan events (the memory-heavy,
non-native path the user rejected). FF6 remains the correct target for FF6 and other sources.

### Design rules and limits to state in the report

- **Unmodified driver only.** The base is the user's own CT `.spc` snapshot (as for ff4/ff5/ff6 in
  `tools/make_snes_export_base.py`); the writer never patches the driver's code, never invents a command, and
  refuses by name when the driver cannot express an effect. Record the base's provenance/sha256 like the
  existing generated headers do (docs/84 §3's "never embed/redistribute" rule is handled exactly the way the
  existing three bases handle it — follow that precedent, do not invent a new policy).
- **Native effects, not baked ones.** Emit the driver command for every effect it has. If a cross-game source
  effect has no CT equivalent, name the loss and count it; do not approximate it with per-tick volume/pan/pitch
  events (the user's memory rule) and do not substitute a different effect.
- **Memory.** Report sequence bytes used vs the base region's capacity; `canEncode`/`encode` refuse by name when
  it does not fit. This is the concrete form of the memory limit the user raised.
- **Names for things that may remain limits:** instrument 16's PWM animation is the CT driver's own code — if
  the measurement shows it needs per-song loader state that the written file cannot provide, the export says so
  and falls back to the captured/template pulse **with that sentence in the report**; cross-game sources without
  a CT pulse map their pulse sample to slot 16 only when it is measurably right; the S-DSP echo animation
  (docs/50 §9.2-9.3) and streamed SFX remain the documented limits from previous rounds.

**Acceptance for B:** `dist\8Cetra\8Cetra.exe` offers Chrono Trigger as an output target; a CT `.spc` written
with the CT driver decodes 1:1 and plays in headless Mesen with the expected directory/payload/voices, audible
drums through the kit, and **the PWM duty animating on an instrument-16 song**; a cross-game export (FF7→ct
and, if time, FF4/FF5/FF6→ct) decodes 1:1 and matches notes; the export report shows sequence bytes
used/available and names every loss; docs/tests committed.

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
3. **Delay-track gain** (§6): measure the duplicated track's per-track level and fix the duplication.
4. **Trumpet sample** (§7): a single row mistuned across all songs — measure cents error, fix the row at its
   source, and audit the neighbouring instrument rows.
5. **Pan effect** (§4): settle CT's native pan LFO by measurement, then convert it for playback (this also
   identifies the command the CT output driver will use).
6. **Wrong key / flute seam** (§7): the audit localises decode vs sample row; the seam test settles the click.
7. **Pitchmod** (§8): the flagship; do it after the audit tooling exists (it needs dense DSP traces).
8. **CT output driver** (§9): native V4-CT driver, same-game MVP first, then cross-game; emit native commands
   only (memory), with the PWM/drum/pan/Mesen proofs.
9. After each verified increment: tests (with negative controls), commit + push, `docs/94`/`docs/STATE` notes.
10. At the end: full bar (§2.4), rebuild the package from a clean worktree at the final commit, promote
    `dist\8Cetra`, re-run the promoted exe on the six named songs (play + export), and report evidence.

Do not re-do the fixed items in §1 and do not "improve" the PWM/drum/noise laws without a new measurement.

---

## 13. Definition of done

- Each of the six named songs' specific symptom is fixed and **verified with evidence** (before/after Mesen vs
  app measurement — pan trajectory, ENVX envelope, delay-track gain ratio, trumpet cents error and flute seam,
  pitch-modulation trajectory — recorded in docs/94 and the commit message).
- The corpus audit report exists (all 82 ROM songs / 92 snapshots considered) and shows no regression in any
  song class that already worked; new tests fail without the fixes.
- **Native CT output driver shipped**: at least CT→ct (same-game) and one cross-game path produce files that
  re-decode 1:1, load in headless Mesen with the expected directory/payload/voices, **audible kit drums through
  `$FB/$FC` + `$F120`, the PWM duty animating on an instrument-16 song, and CT's pan effect traced**; the export
  report shows sequence bytes used/available and names every loss; the UI offers the target; docs and tests
  committed. Effects are emitted as native driver commands — the report must prove they are NOT baked as
  per-tick sequences.
- Full verification bar green (§2.4); package rebuilt from a clean worktree at the final commit and promoted,
  with the promoted binary re-run on the named songs and an export.
- Anything that could not be done is named precisely with the measurement that shows why (no invented
  behaviour, no silent drops: the export/import reports must count every loss).

---

## 14. One-paragraph summary to keep in mind

The CT conversion is close — sequences, samples, titles, drums, PWM and noise are measured and working — but
several effect families were never imported for CT: the **per-slot ADSR pair at ARAM `$1F80`** (disabled by
`songOrdinal = -1` for the CT variant while the converter's only envelope path is FF6's slot table; the neutral
`$FF/$E0` is visible in every report, and `$E1 AdsrDefault` is dropped with an FF6-only excuse CT falsifies),
CT's **pan LFO** (the converter drops `$CD`/`$CE` on an FF6 pan-slide reading — and the user's own statement
that CT uses a pan LFO while FF6 only has a slide is one reason a native CT output driver is wanted), and the
S-DSP echo state (a separate limitation; **the user's "echo track" is a sequenced delay track, not this**).
The tuning report is a **single mistuned sample row (trumpet, library index 36)** that follows every song using
it; Peaceful Days' key and flute click still need localising by the pitch/loop audit. Voice of Lavos is the
PMON measurement the project never made. **Output: build the native V4-CT driver** (the user's decision) —
unmodified drivers must stay within their own limitations, and native effect commands are both exact and
memory-cheap, unlike baking pan/volume/pitch effects into the sequence (the user's memory concern). That gives
PWM (instrument 16 + the resident pulse), the 12-entry kit (`$FB/$FC` + `$F120`), CT's pan LFO, envelopes,
tuning and echo natively; FF6's driver is not the target for CT. Measure first, one effect at a time; every fix
gets a test with a negative control, a docs/94 entry and a pushed commit; the package is rebuilt and the
promoted exe re-checked at the end.
