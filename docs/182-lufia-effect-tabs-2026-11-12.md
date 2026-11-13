# Lufia (Neverland SNES) effect tabs: the FF7-vocabulary misfire and its dialect fix

**Date:** 2026-11-12
**Trigger (user report):** *"There are FF7 tabs in this driver too, crossfade? Sample Offset? as far as I know the noise isn't used in these songs (or maybe it is) so there are some misfiring opcodes."*
**Driver:** the NEVERLAND SPC700 engine in Lufia & the Fortress of Doom (`SFC`) and Lufia II: Rise of the
Sinistrals (`S2C`). It is **not** an Akao driver (the Akao SNES family is FF4/FF5/FF6, CT and Radical
Dreamers; FF7/8/9 are PlayStation). The driver's spec is docs/179; this document is the effect-tab half.

---

## 1. The defect, stated precisely

A Lufia `.spc` decodes into `akao::Sequence` with `driver = SourceDriver::LufiaSnes` (`core/src/codec/snes/
lufia_spc.cpp`). In that model **`Event::opcode` is the raw Neverland stream byte**, exactly as the
`SourceDriver` contract says for the N-SPC/Suzuki/NEVERLAND family — and `Event::mnemonic` is the decoder's
own name for the command (`vol`, `pan`, `detune`, `prog`, `eon_on`, `tempo`, ...).

`core/src/edit/effect_lanes.cpp` read `Event::opcode` in the AKAO/FF7 vocabulary for every driver, with one
exception added by the 2026-10-25 audit for N-SPC. For a Lufia document the FF7 walk therefore **invented
tabs**:

| Neverland stream byte / command | What FF7 calls the same byte | The tab the old walk drew |
|---|---|---|
| `0x80 \| note` short note (e.g. note $44 → `0xC4`, $42 → `0xC2`) | `0xC4` NoiseOn / `0xC2` ReverbOn | Noise, Echo |
| `0xC8`/`0xC9` short notes | FF7 loop markers | (markers, plus rack rows) |
| `$F2 pan` (dur, pan) | `0xF2` ProgramChangeNoAttack | **Sample Offset** |
| `$F4` NOP (L1) / tempo (L2) | `0xF4` OverlayVoiceOn | **Crossfade** |
| `$F5` NOP | `0xF5` OverlayVoiceOff | Crossfade |
| `$F6 detune` (dur, detune) | `0xF6` OverlayVolumeBalance | **Crossfade** |
| `$F7 prog` (dur, program) | `0xF7` OverlayVolumeBalanceFade | **Crossfade** |
| `0xAA`/`0xAB`/`0xB4`/`0xB5` short notes | Pan / PanFade / Vibrato / VibratoDepth | Pan, Vibrato |
| `0xA3`,`0xA8`,`0xA9` short notes (volume-page walk) | Volume / Expression / ExpressionFade | fictional level nodes |
| `0xF8`/`0xF9` short notes | AlternateVoiceOn/Off | Sustaining |
| `0xAC` short note | NoiseClock | Noise |

The same misreading existed in the other consumers that key on `Event::opcode` without checking
`Sequence::driver`:

* `core/src/edit/effect_nodes.cpp` — the AKAO typed-node extractors (pan `0xAA`, vibrato `0xB4`, pitch
  `0xA4`, crossfade `0xF4`, ADSR...) would put FF7 typed nodes on a Neverland page;
* `core/src/edit/volume_lane.cpp` / `core/src/edit/level_nodes.cpp` — the Volume page's 0xA3/0xA8/0xA9 walk
  read short notes as a fictional level envelope (the Volume tab itself survives the fix because the driver
  really has a volume command, see §3);
* `core/src/edit/effect_lanes.cpp`'s `effectEventOffsets` (the tab-delete path) would have mapped FF7
  opcode numbers onto Neverland bytes;
* `core/src/edit/slur_spans.cpp` (`0xCC`/`0xCD` short notes → slur arcs on the piano roll) and
  `core/src/edit/loop_regions.cpp` (`0xC8`/`0xC9` short notes → fabricated loop regions).

The fix is the same shape as the N-SPC one: **a driver-aware derivation from the Neverland driver's own
commands, carrying the values the playback bridge (`core/src/codec/snes/lufia_to_akao.cpp`) actually hands
the Player.** No AKAO opcode number is matched against a Lufia byte.

---

## 2. Measured reading of real Lufia SPCs

`build-ui/tests/lufia_lanes_audit.exe report` decodes the fixtures and prints, per track, the tabs the old
FF7 walk would draw (driver forced to `SourceDriver::Akao` = the pre-fix code path) and the tabs the
Neverland dialect derives. Both games, 2026-11-12:

### Lufia 1 — `01 Departure.spc` (8 tracks, `SFC` @ `$2800`, EON mask `$3F`)

| track | BEFORE (FF7 walk) | AFTER (Neverland dialect) |
|---|---|---|
| 1 | Pan Vibrato Echo ADSR **Sample Offset** Pitch Wheel **Crossfade** Sustain | Volume Pan Echo Pitch Wheel |
| 2 | Pan Vibrato Echo ADSR **Sample Offset** Pitch Wheel **Crossfade** Sustain | Volume Pan Echo |
| 3 | **Sample Offset Crossfade** Sustain | Volume Pan Echo Pitch Wheel |
| 4 | Volume Pan ADSR **Sample Offset Crossfade** Sustain | Volume Pan Echo |
| 5 | Vibrato ADSR **Sample Offset Crossfade** Sustain | Volume Pan Echo |
| 6 | Pan Vibrato Tremolo ADSR **Sample Offset Crossfade** Sustain | Volume Pan Echo |
| 7 | Volume Vibrato ADSR Pitch Wheel Sustain | Volume |
| 8 | ADSR **Crossfade** Sustain | (no tabs) |

Track 1's own stream (the reading that produces the AFTER row):

```
t0     op=F2 pan            raw=00 30   -> Pan $30 = 48
t0     op=F1 vol            raw=00 40   -> Volume $40 = 64
t0     op=F7 prog           raw=0C 14
t12    op=FB loop_start
t12    op=F6 detune         raw=00 80   -> 0x80 = unity = 0 semitones (bridge 0xC0 0)
t3780  op=F6 detune         raw=00 81   -> +0.136 st (rounded to lane integer 0)
t3780  op=F7 prog           raw=00 0B
t6924  op=F7 prog           raw=00 14
t6924  op=FC loop_inf
```

Lanes drawn: `Volume t0=64`, `Pan t0=48`, `Echo t0=1` (captured EON bit `$3F` → track 1 routed at tick 0),
`Pitch Wheel t0=0 t12=0 t3780=0`. The echo tab is real: the bridge emits its tick-0 `0xC2` from the SPC's
captured EON=R `$3F`.

### Lufia II — `102 Rumbling.spc` (8 tracks, `S2C` @ `$4400`)

Track 1 BEFORE: `Pan Vibrato Tremolo Echo ADSR Sample Offset Pitch Wheel Crossfade Sustain`.
Track 1 AFTER: `Volume Pan Vibrato Echo` — the Lufia II rack adds the two LFO depth tabs the L1 rack does
not have:

```
t0     op=FF eon_on     raw=03 00   -> Echo send on (bridge 0xC2)
t0     op=FF vib_depth  raw=16 18   -> Vibrato depth 24 ($FF 16)
t0     op=FF vib_rate   raw=18 30   -> (rate: not drawn)
t0     op=F0 lfo_depth  raw=00 0C   -> Vibrato depth 12 (master LFO depth, bridge 0xB4)
t0     op=F2 pan        raw=00 40   -> Pan 64 (centre)
t0     op=F1 vol        raw=00 50   -> Volume 80
t6336  op=F0 lfo_depth  raw=00 0C
t12336 op=F0 lfo_depth  raw=00 14   -> Vibrato depth 20
t18624 op=F0 lfo_depth  raw=00 00   -> Vibrato off (depth 0)
```

Lanes: `Volume 4 pts (80 ...)`, `Pan t0=64`, `Vibrato 6 pts (24,12 at t0, 12, 20, 0, 12)`, `Echo t0=1`.
(`108 Battle #1.spc` track 2 is the EON on/off pair: `Echo t0=1 t192=0` from `$FF 03` then `$FF 04`.)

**Noise census.** The corpus-wide gate found no noise tab because there is no noise command to misread: the
corpus census (Lead's count over both games) shows the Neverland noise subops (`L1 $FF 11/14/15`, `L2
$FF 10..14`) occur zero times in these songs, and the bridge drops them anyway, so a Noise tab would be
double fiction (see §6).

---

## 3. The dialect law table (command → bridge → lane)

The lane must draw a value the audio uses, so each row is the law `lufia_to_akao.cpp` implements, not an
independent guess. `Sequence::driver` is the only switch; the version (L1 vs L2) is read off the document.

| Effect tab (`EffectKind`) | Neverland command | Bridge emits | Lane value (unit) | Notes |
|---|---|---|---|---|
| Volume | `$F1` (dur, vol) | model `0xA8` Expression, operand as written | 0..127 | Lufia 1's driver overflows its own `DIV $7F` on `$7F`; the bridge clamps **L1** `$7F`→`$7E` and the lane applies the same law. No `0xA3` is emitted, so the model track volume stays 127 and the lane level IS the expression. |
| Pan | `$F2` (dur, pan) | model `0xAA` Pan | 0..127, 0x40 centre | The Player masks the operand to 7 bits; `rawValue` keeps the written byte. A percussion track also receives per-note `0xAA` pan from the bridge's percussion-table mapping, but that table is not on `Sequence`; the lane carries the stream's own `$F2` commands. |
| Echo (ReverbDepth, SNES name "Echo") | per-track EON: `$FF 03` (on) / `$FF 04` (off) + captured routing | model `0xC2`/`0xC3` | step 1/0 | The bridge opens each track whose captured EON bit is set with a tick-0 `0xC2`, then follows the stream. Song-level EDL/EFB/FIR (`$FF 00/01/02`) are **not per-track** and stay off this lane. |
| Pitch Wheel | `$F6` (dur, detune) | model `0xC0` Transpose: whole semitones + 1/16-semitone fraction | semitones (rounded) on the AKAO Pitch page's ±12 st scale; `rawValue` = exact 1/16-semitone value | Law: `1200*log2(det/128)` cents (0x80 = 1.0x = 0 st, 0x00 = 2.0x = +12 st; measured docs/179 §3). Percussion tracks get **no** lane: the bridge drops `$F6` for them. |
| Vibrato | Lufia II `$F0` (master LFO depth) and `$FF 16` (vib depth) | `$F0`→model `0xB4`/`0xB6`; `$FF 16` currently dropped | 0..127 depth | A depth of 0 is the driver's own off (`0xB6`), never an invented shape. **Bridge gap reported** (see §7): `$F0`'s depth is emitted in `0xB4`'s SHAPE operand and `$FF 15/16/17/18` are dropped. |
| Tremolo | Lufia II `$FF 15` (trem depth) | currently dropped by the bridge | 0..127 depth | Same bridge gap as above; the lane is the driver's command, marked as reported. `$FF 17/18` rates are **not** drawn (the model has no rate lane). |
| ADSR | L1 `$FF 0B..0E` (0D/0E are the driver's own ADSR2 bug that writes ADSR1 — docs/179 §3.3); L2 `$FF 08..0B` | **nothing** — `lufiaToAkao` emits no ADSR command at all | — | **DECISION: NO ADSR TAB.** A tab whose value the audio never uses is a fiction; the commands are decoded and visible in the Hex view but cannot honestly be modelled as an editable effect yet. This is the one family the driver has and the app deliberately does not offer. |

Never offered for a Neverland document, whatever the raw byte says: **Crossfade, Sample Offset, Slur,
Legato, Sustaining, Sustain, Noise, Velocity, Adsr.** The Noise decision is separate from the misread: the
driver does have `non_on`/`non_off`/`noise_clk`, but the bridge converts none of them (its `$FF` switch
handles only `0x00..0x04` and `0x0D..0x0F`), and the corpus does not use them.

### Version detection (L1 vs L2)

The two games share a driver family but not its command table: `$F0` is a delay in L1 and an LFO depth in
L2, `$F4` is a NOP in L1 and the tempo in L2, and the `$FF` subop numbers move (docs/179 §5). The decoder
has already named each command per version, so — exactly like `ninSpcDialectOf` — the version is read off
the document: the first mnemonic only one version defines settles it (`tempo`, `lfo_depth`, `trem_depth`,
`vib_depth`, `adsr_sl`, `adsr_sr`, `write_07d3` are L2-only; `delay`, `adsr_sl_buggy`, `adsr_sr_buggy`
are L1-only), with the decode's own header base as the fallback for a stream carrying none of them
(`Sequence::offset` is `$2800` for L1 and `$4400` for L2 — `decodeLufiaSpc` sets it from the header). No
model field was added. The version decides two things: the L1 volume clamp and the rack row set (L1's
driver has no LFO commands, so its rack has four rows; L2's has six).

---

## 4. What changed

| File | Change |
|---|---|
| `core/src/edit/effect_lanes.cpp` | New `deriveLufiaLanes()` (inside the file's anonymous namespace) and `isLufia2Document()` / `lufiaDetuneSixteenths()` helpers; `effectLanes()` and `effectRack()` branch on `SourceDriver::LufiaSnes` **before** the AKAO walk; `effectEventOffsets()` returns empty (refuses) for a Lufia document. 261 lines added, no AKAO/N-SPC line changed. |
| `core/include/akseq/edit/effect_lanes.h` | The dialect law table, the never-offered list, and the driver-aware contract added to the existing docs (comments only; no API change). |
| `core/src/edit/effect_nodes.cpp` | The AKAO typed-node early return now covers `LufiaSnes` as well as `NinSnes` (an AKAO extractor on Neverland bytes would read short notes as pan/vibrato/pitch nodes). |
| `core/src/edit/volume_lane.cpp` | `volumeLane()` for `LufiaSnes` reports only the model's default level: its AKAO-opcode walk cannot read a Neverland stream honestly. The Volume *lane* comes from `$F1` in effect_lanes.cpp. |
| `core/src/edit/level_nodes.cpp` | `levelNodes()` returns empty for `LufiaSnes` (no AKAO level nodes on a Neverland page). |
| `core/src/edit/slur_spans.cpp` | `slurSpans()` returns no spans for `LufiaSnes`: its `0xCC`/`0xCD` are short notes, and the Neverland driver has no slur command. |
| `core/src/edit/loop_regions.cpp` | `loopRegions()`/`setLoopCount()` refuse `LufiaSnes`: its `0xC8`/`0xC9` are short notes. The real loops are the driver's `$FB`/`$FC` commands (Category::Loop); deriving regions from them is a separate piece of work, reported in §7. |
| `tests/lufia_lanes_audit.cpp` (new) | The audit gate: every track of every decoded `.spc` in `Lufia1SNES/` and `Lufia2SNES/`, plus the synthetic pins below. |
| `tests/CMakeLists.txt` | `lufia_lanes_audit` target + CTest entry, `SKIP_RETURN_CODE 3` on the fixture dirs (the `lufia_spc` pattern). |

Every other driver is unchanged: the AKAO/FF7 path (all 16 rows) and the N-SPC/Suzuki path are byte-for-byte
what they were, and the gate asserts it (an `Akao` document with `0xC4`/`0xF4`/`0xF2` still gets Noise /
Crossfade / Sample Offset lanes and the 16-row rack).

### The delete path

`shell.cpp`'s tab delete for any non-AKAO document already routes through
`edit::deleteSourceEffect()`, which refuses a driver it has no command table for with a visible status
message ("this document's driver (id 4) has no wired effect-command table yet; the N-SPC and Suzuki
dialects are the ones that are"). So a Lufia tab delete is a **visible refusal**, not a silent wrong delete.
The `effectEventOffsets()` guard is the belt-and-braces half: a direct caller can no longer map FF7 opcode
numbers onto Neverland bytes.

---

## 5. Tests and evidence

**Command:**

```
cmake --build build-ui --target lufia_lanes_audit
build-ui/tests/lufia_lanes_audit.exe
build-ui/tests/lufia_lanes_audit.exe report   # evidence mode, no assertions
```

**After the fix:** `PASS` (exit 0) — 35 Lufia 1 documents (251 tracks) + 63 Lufia 2 documents (446 tracks),
697 tracks total; no Crossfade/SampleOffset/Slur/Legato/Sustaining/Sustain/Noise/Velocity/Adsr row or lane
on any track; the real tabs are still reported: `volume=691 pan=608 echo=579 pitch=105` tracks. (The echo
count moves with the decoder work another round is landing on `lufia_spc.cpp`; this figure is the tree of
2026-11-12 22:00.)

**Before the fix (measured, not inferred):** the same gate was built against the pre-fix derivation — the
working copies of `effect_lanes.cpp`, `slur_spans.cpp` and `loop_regions.cpp` were temporarily restored from
`HEAD` (files this round owns), the target rebuilt, the gate run, and the files restored + rebuilt
(commands in §5.1). Result: **exit 1, 15 061 failing checks**:

```
FAIL 01 Departure.spc track 1: in-use tabs are exactly the commands the stream carries,
     got [Pan Vibrato Reverb ADSR Sample Offset Pitch Wheel Crossfade Sustain]
     expected [Volume Pan Reverb Pitch Wheel]
FAIL 01 Departure.spc track 1: no FF7-only lane, got ADSR
FAIL 01 Departure.spc track 1: no FF7-only lane, got Sample Offset
FAIL 01 Departure.spc track 1: no FF7-only lane, got Crossfade
FAIL synthetic 0xC4 short note: NO Noise lane (0xC4 is a Neverland short note, not FF7 NoiseOn)
FAIL synthetic Lufia II $F4 tempo: NO Crossfade lane
FAIL synthetic Lufia II tempo: rack rows are the six Lufia II kinds, got [Volume Pan Vibrato Tremolo
     Reverb ADSR Velocity Sample Offset Slur Legato Pitch Wheel Sustaining Crossfade PMOD Noise Sustain]
FAIL volume law: a Lufia 1 document clamps the driver's 0x7F overflow to 0x7E (got -1)
FAIL synthetic short notes: slurSpans never reads 0xCC/0xCD short notes as slur windows
FAIL synthetic short notes: loopRegions never reads 0xC8/0xC9 short notes as loops
```

Failure counts by the reported symptom in that output: **Crossfade 3 845, Sample Offset 3 827, Noise 1 927**
before the slur/loop consumer pins were added (each symptom count is occurrences of the word in the FAIL
lines, not unique checks). The corpus-wide pin therefore fails on every document with a stream command, and
each synthetic pin fails with exactly the tab the user named.

**Pins the gate holds:**

| # | Pin | Assertion |
|---|---|---|
| 1 | Real corpus, both games | For every track: rack rows are exactly the Neverland family's (4 on L1, 6 on L2); no FF7-only row/lane; the in-use set and the lane set equal the commands the stream carries; lane points/values equal the bridge's law re-stated independently from the document's mnemonics/operands. |
| 2 | Synthetic Lufia short note at `0xC4` | NO Noise row and NO Noise lane; also `effectNodes`, `effectEventOffsets`, `volumeLane`, `levelNodes`, `slurSpans` and `loopRegions` refuse their AKAO walks on the colliding opcodes (0xA3/0xA8/0xA9/0xAA/0xAB/0xC4/0xC8/0xC9/0xCC/0xCD). |
| 3 | Synthetic Lufia II `$F4` tempo | NO Crossfade row and NO Crossfade lane; the rack is the six-row Lufia II set. |
| 4 | Real documents still report their tabs | Aggregate counts above (`volume=691 …`), so the fix is not "hide every tab". |
| 5 | Volume law | L1 `$F1 0x7F` → lane 0x7E; L2 `$F1 0x7F` → lane 0x7F; the undiscriminated-stream fallback follows `Sequence::offset` ($2800 vs $4400). |
| 6 | AKAO non-regression | The same bytes in a `SourceDriver::Akao` document still yield Noise / Crossfade / Sample Offset lanes and the 16-row rack. |

Before/after per pin (pre-fix run above, post-fix run PASS):

| Pin | Before | After |
|---|---|---|
| 1 (corpus tabs) | FAIL: Crossfade + Sample Offset + Noise tabs on the listed tracks | PASS: `Volume Pan Echo Pitch Wheel` etc. |
| 2 (0xC4 short note) | FAIL: Noise lane + Noise row | PASS: no Noise anything |
| 3 (`$F4` tempo) | FAIL: Crossfade lane + row | PASS: no Crossfade anything |
| 4 (real tabs still there) | (cross-check: pre-fix also reported Volume/Pan, but from the wrong walk) | PASS: volume=691 pan=608 echo=579 pitch=105 |
| 5 (volume law) | FAIL: no Lufia volume lane existed (`got -1`) | PASS: L1 clamps 0x7F→0x7E, L2 keeps 0x7F |
| 6 (AKAO untouched) | PASS (this is the control — it passed before and after) | PASS |
| 7 (consumer guards) | FAIL: `slurSpans`/`loopRegions` read the colliding bytes | PASS: both empty on short-note bytes |

The pre-fix run reverted `effect_lanes.cpp`, `slur_spans.cpp` and `loop_regions.cpp` (this round's files);
`effect_nodes.cpp` was concurrently being edited by the mapping workstream (the Lead's coordination note),
so its guard is pinned by the synthetic short-note document rather than by that run. The report's BEFORE
column (§2) is the same pre-fix behavior on the fixtures, produced without touching the working tree.

### 5.2 Related regression tests (all green after the change)

Every AKAO/N-SPC consumer of the functions this round touched was rebuilt against the fixed `akseq_core`
and run; the N-SPC and Lufia gates were also run through CTest:

| Test | Result |
|---|---|
| `effect_edit` | 159 checks passed, 0 failed |
| `effect_nodes` | 221 checks passed, 0 failed |
| `volume_lane` | 174 checks passed, 0 failed |
| `level_nodes` | 131 checks passed, 0 failed |
| `ffx_effects` | 60 passed, 0 failed |
| `pitch_slide_semantics` | 26 checks, 0 failures |
| `source_effects` | 20 checks, 0 failures |
| `loop_regions` | 50 checks passed, 0 failed |
| `ninspc_lanes_audit` | PASS (N-SPC gate) |
| `lufia_spc` | PASS (35 L1 + 63 L2 + 4 ROMs + bank + bridge + audio) |
| `ctest -R "lufia_lanes_audit|lufia_spc"` | 2/2 Passed (18.6 s; the audit target is 0.05 s) |

Build: `cmake --build build-ui --target lufia_lanes_audit` and the affected targets — zero MSVC `/W4`
warnings in every file this round touched.

### 5.1 Reproduction commands

```
# after the fix
cmake --build build-ui --target lufia_lanes_audit
build-ui/tests/lufia_lanes_audit.exe            # PASS
build-ui/tests/lufia_lanes_audit.exe report     # BEFORE/AFTER tables quoted in section 2

# before the fix (same gate, pre-fix derivation)
git restore --source=HEAD --worktree -- core/src/edit/effect_lanes.cpp \
    core/src/edit/slur_spans.cpp core/src/edit/loop_regions.cpp
cmake --build build-ui --target lufia_lanes_audit
build-ui/tests/lufia_lanes_audit.exe            # exit 1, 15061 FAIL lines
<restore this round's three files, touch them, rebuild>   # PASS
```

---

## 6. Deliberate non-tabs and their reasons

* **ADSR** — commands exist (`$FF 0B..0E` / `$FF 08..0B`) but the bridge emits none, so no tab (§3).
  Revisit when `lufia_to_akao.cpp` grows ADSR conversion; the lane would then mirror the bridge's law.
* **Noise** — the driver has noise commands, the bridge drops them and the songs do not use them.
* **Crossfade / Sample Offset / Slur / Legato / Sustaining / Sustain / Velocity** — FF7 model features the
  Neverland driver has no command for. Any raw-byte match is a short note or an unrelated command.
* The Lufia Volume page's typed glyph layer is empty (lanes only), like the N-SPC pages: an honest state
  until a Neverland node editor exists.

---

## 7. What is left for other owners (reported, not silently fixed)

1. **`core/src/codec/snes/lufia_to_akao.cpp` (bridge, another owner's file):**
   * `$F0` (L2 master LFO depth) is emitted as `0xB4` with the depth in `raw[2]`, but `player.cpp` reads
     `0xB4` `raw[2]` as the vibrato **SHAPE**; the depth belongs in a `0xB5` (`VibratoDepth`). So the
     Lufia II vibrato depth the Vibrato tab shows is currently not the depth the audio uses.
   * `$FF 15` (trem depth), `$FF 16` (vib depth), `$FF 17/18` (rates) are dropped, so the Tremolo tab's
     value has no audio path yet. The lane is the driver's own command and will be audio-backed once the
     bridge carries them.
   * `$FF 0B..0E` / `$FF 08..0B` (ADSR) and the noise subops are dropped — which is why §5 offers no ADSR
     and no Noise tab. If ADSR conversion lands, `deriveLufiaLanes` should gain the ADSR rail.
2. **`ui/effect_rack_view.cpp`:**
   * the Tempo page / band reads AKAO `0xE8` and N-SPC Tempo vcmds only — a Lufia II `$F4` tempo
     (mnemonic `tempo`, operand = timer-0 reload, `lufiaTempoPeriodFor`) is not read, so a Lufia song's
     tempo row is empty. `findTempo()` in `core/src/edit/song_edit.cpp` has the same gap (L1's tempo is
     the header timer, which is not on `Sequence`; L2's is the `$F4` command).
   * the Volume page hides its node editor for a Lufia document (level nodes empty, §6) — expected.
3. **`ui/shell.cpp` `applyRackNodeEdit`:** has no driver guard. For a Lufia (or N-SPC/Suzuki) document a
   drag on a lane point would call the AKAO `setControlEventOperand`/`insertControlEventBytes` on source
   bytes. The lane points carry their event offsets so the handles exist, but the commit must be refused
   or translated for source drivers. This is the ui half that was not edited by this round.
4. **`core/src/view/score_effects.cpp`:** `sourceUsesEcho()` does not include `LufiaSnes`, so the score's
   song-level Echo annotation is missing on Lufia documents (the per-track effect annotations now come
   from the fixed `effectLanes`). Out of this task's `core/src/edit/*` scope.
5. **`core/src/edit/source_notes.cpp`:** `isSourceByteDocument()` lists NinSnes/Suzuki/Nes but not
   `LufiaSnes`, so note-editing routes a Lufia document through the AKAO path. Lufia-visible, but outside
   this round's effect-tab scope; reported for a ticket.
6. **`core/src/edit/source_effects.cpp`:** a Lufia effect tab cannot yet be added or deleted in the
   Neverland vocabulary (`deleteSourceEffect`'s refusal is visible, §4). Wiring the Lufia command
   families there (delete `$F1`/`$F2`/`$F6`/`$F0`/`$FF ...` by mnemonic, insert with the driver's own
   operands) is a natural next increment; the lane/rack side is now ready for it.
7. **Lufia loop regions are intentionally empty after this round.** `loopRegions()` now refuses the AKAO
   `0xC8/0xC9` walk for Neverland documents (those bytes are short notes). The driver's real loops are the
   `$FB`/`$FC` commands (landed as `Category::Loop` events with mnemonics `loop_start`/`loop_end`/
   `loop_inf`) plus the playlist-loop law in `LufiaSong::loopStartTick/loopEndTick`; deriving regions from
   those is a small next increment for whoever owns the loop/marker views. Until then the piano roll and
   marker surfaces show no loop region on a Lufia song, which is honest but incomplete.
8. **`core/src/edit/song_edit.cpp` `findTempo()`** still scans `0xE8` for non-N-SPC documents; a Lufia II
   document's tempo is its `$F4` command (`lufiaTempoPeriodFor`) and Lufia 1's is the header timer (not on
   `Sequence`). The fix belongs with the ui tempo work in item 2.

---

## 8. Files

* `core/src/edit/effect_lanes.cpp`
* `core/include/akseq/edit/effect_lanes.h`
* `core/src/edit/effect_nodes.cpp`
* `core/src/edit/volume_lane.cpp`
* `core/src/edit/level_nodes.cpp`
* `core/src/edit/slur_spans.cpp`
* `core/src/edit/loop_regions.cpp`
* `tests/lufia_lanes_audit.cpp` (new)
* `tests/CMakeLists.txt`
* `docs/182-lufia-effect-tabs-2026-11-12.md` (this document)
