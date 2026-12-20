# 81 — The FF8/FF9 instrument standard, the driver capability table, and the bake

> **Update 2026-12-20 — effects-destinations capability audit (docs/247).** The output-writer round and the
> hub landed after this document was written. Its "only AKAO VERSION_1_0 is written", "no native FF8/FF9
> output driver" and "FF4-6 rows are declarations" statements are **superseded**: 22 output writers are
> registered today (19 writable, 3 read-only: gc/xgpsx/capcomv3), the destination table names each driver's
> own storage (N64 MML commands + soundfont bank, IT instrument, JAS/IBNK, WD, SBNK, N-SPC/Suzuki slots) and
> the application verdict comes from the **output-writer registry** (`native` / `encoded` / `playbackOnly` /
> `noEncoder`), never `canBakeFor()`. The bake described in §81.3 is unchanged and remains FF7-model-only.
> Section §81.6 has been annotated item by item; the full audit is docs/247.

**Status: implementation round.** This is the reference for three pieces that now exist together:

* the **instrument standard** — what an FF8 (`VERSION_3_1`) / FF9 (`VERSION_3_2`) instrument actually
  carries, modelled in `config::Instrument` (`core/include/akseq/config/instrument_model.h:80-133`,
  `core/include/akseq/config/instrument_standard.h`);
* the **selection tool** — `config::DriverInstrumentProfile`, a data table that answers, for every driver
  this build knows and for every per-instrument effect, whether the value lives in the driver's instrument
  data, in a sequence-resident instrument record, in baked stream events, or cannot exist at all;
* the **bake** — the function that writes FF8/FF9 defaults into an AKAO `VERSION_1_0` stream as that driver's
  own control events (`akao_instrument_bake.h`, `akao_instrument_bake.cpp`).

The user's two instructions are the reason all three exist. First: *"FF7 drums ARE treated like
instruments"* — so the standard is not an FF8/FF9 special case, and FF7's `0xEC` kit is in the family.
Second: *"In output drivers other than FF8/FF9 we should have a function for most of these per-sample-effects
to bake into the sequence stream as their output drivers don't support the settings since they're 1-sample
instrument based."* The bake is that function.

**Implementation state, stated plainly.** The code described here is in the working tree of this round — the
model layer, the driver table, the bake, the importers' source sets and their note-conversion calls, and the
tab's two sections. What the round has **not** done is §81.6. The round's verification commands and the
evidence line are in §81.5; no test result or measurement in this document was produced by writing the
document — every `[M]`/`[D]` claim is cited to the document that made it.

**Evidence tags.** `[D]` = read from a driver's disassembly or code (addresses as cited there). `[M]` =
measured — oracle trace or corpus census — by the cited document. `[R]` = read from bank/sequence data. `[C]`
= this repository's code as it stands in the tree (file:line). `[DEC]` = a decision made by this round, with
its rationale. `[U]` = not established; listed in §81.6.

---

## 81.0 Answer

1. **An FF8/FF9 melodic instrument is a key-split multisample**, not one sample: an instrument slot is a list
   of 8-byte **regions** `[art, keyLow, keyHigh, attack, sustainRate, sustainMode, releaseRate, volume]`, and
   the first region whose range contains the note wins. `[M]` (docs/62 §4.2 FF8, docs/72 §3 FF9)
2. **An FF8/FF9 drum kit is a key-indexed table of 8-byte records** `[art, relUnityKey, attack,
   sustainRate, sustainMode, releaseRate, attenuation, pan+reverbOn]`. The record is the whole instrument for
   that key: it names the sound, the played pitch, the envelope, and three per-record defaults — attenuation,
   pan and reverb-on. `[M]`/`[D]` (docs/62 §5.2, docs/72 §4, docs/79 §79.2-§79.3)
3. **Those defaults are per record, not per sample.** 15 corpus cases name one articulation from records with
   contradictory attenuation/pan/pitch, so they cannot live on the articulation. `[M]` (docs/79 §79.4)
4. **Only FF8/FF9 have an instrument-level home for them.** Every other driver must have the values **baked
   into its own stream**, as its own commands, at the notes they apply to — volume, pan, reverb-on **and the
   instrument's envelope** (attack rate/shape, sustain rate/mode, release rate). `[DEC]` — the table in §81.2,
   the bake in §81.3, and the importers' note-conversion bake in §81.4.2.
5. **FF7's drums are the middle case**: the `0xEC DrumOn` kit is twelve 5-byte records in the *sequence*
   carrying articulation, relative unity, attenuation (`u16`) and pan — instrument data, just sequence-resident
   — and it has **no reverb bit**. `[C]`/`[D]` (docs/12 §8, docs/79 §79.7.3)
6. **The bake writes AKAO `VERSION_1_0` only** (`0xA3`, `0xAA`, `0xC2`/`0xC3`, `0xAD`, `0xB7`, `0xB1`,
   `0xBB`, `0xB2`), and it refuses any other target with a reason rather than writing another format's
   command bytes under an FF7 opcode number. `[C]` (`akao_instrument_bake.cpp:423-436`)
7. **The instrument tab now shows the song's real instruments** for an FF8/FF9 import — slot regions, direct
   arts, the drum kit — and an **EFFECT DESTINATIONS** table for a selectable target driver, which is the
   selection tool made visible. `[C]` (§81.4.3)
8. **What does not exist** *(updated 2026-12-20: FF8/FF9 DO have native output writers now — see docs/247)*:
   FF7 kit extraction from a loaded song is not wired into the model or the tab; no in-app caller for the
   decoded-sequence bake; and FF9's exact drum pitch law is not re-derived (the record fields themselves are
   now driver-confirmed by docs/79 §79.14). §81.6 lists every one.

---

## 81.1 The problem

### 81.1.1 What the old model knew

The instrument model split two things the application had previously conflated: a **`Sample`** (the bank's
articulation — address, loop, envelope, pitch) and an **`Instrument`** (the thing a `ProgramChange` selects),
with `Instrument::samples` as a list because FF8/FF9 need many-to-one. That split is docs/12's design and it
was correct. `[C]` (docs/12 §1-§2, `instrument_model.h:61-114`)

What it did **not** know was anything about *how* an instrument assigns those samples, or any per-instrument
default beyond the sample id. For FF4/FF5/FF6/FF7 that is the whole story: one sample per articulation, and
pan, volume and echo are **sequence** state, never instrument data. `[D]` — "one sample per articulation, pan
and echo live in the SEQUENCE, never in the instrument data" (docs/79 §79.12; docs/77 §3).

That is why the instrument tab could not describe an FF8/FF9 instrument at all: the four things a region
carries beyond the sample id (key range, volume, four envelope bytes) and the three things a drum record adds
(attenuation, pan, reverb-on) had nowhere to go.

### 81.1.2 The melodic region (8 bytes)

An instrument slot's region list is `[art, keyLow, keyHigh, attack, sustainRate, sustainMode, releaseRate,
volume]`, terminated by an all-zero 8-byte record; a `0` slot pointer is valid and addresses
`instr_set + 0x20` (the "a naive `ptr == 0` means empty drops instrument 0" trap). `[R]`/`[M]` (docs/62 §4.1)

| + | Field | Range (measured, FF8) | Meaning | Evidence |
|---|---|---|---|---|
| 0 | `art` | 32..104 | articulation id in the global art table (FF9: **absolute** id, docs/72 §2) | [M] docs/62 §4.2; docs/72 §2 |
| 1 | `keyLow` | 0..127; 3 malformed `low > high` | inclusive lower bound of the region | [M] docs/62 §4.2 |
| 2 | `keyHigh` | 0..135 | inclusive upper bound; values >127 occur and are harmless (the driver compares the note) | [M] docs/62 §4.2 |
| 3 | `attack` | {0,24,43,44,48,51,52,53,58} | bits 0..6 are the attack rate; bit 7 is the exponential-attack flag (ADSR1 bit 15) | [M] docs/62 §9.3; `instrument_standard.h:86-93` |
| 4 | `sustainRate` | 54..127 | 7-bit sustain rate → ADSR2 | [M] docs/62 §9.3 |
| 5 | `sustainMode` | only 3 or 7 | selects ADSR2's two mode bits 15/14 via `sustainModeBits` | [M] docs/62 §4.2; `instrument_standard.h:92` |
| 6 | `releaseRate` | 7..15 | 5-bit release rate → ADSR2 | [M] docs/62 §9.3 |
| 7 | `volume` | 127 in 1,548/1,631; else 0,55,70,75,86,88,90,95,100,... | the driver's **region volume**, a scale (see §81.3.3) | [M] docs/62 §4.2 |

Measured over 1,631 FF8 regions; FF9's 7,720 regions have the same layout and the same value ranges (sustain
modes 0/3/5/7, rates 0..`0x7F`) `[M]` (docs/72 §3, §7). FF9's art-id space is absolute (a collection declares
`startArt`/`nArts`, so ids occupy `startArt .. startArt+nArts-1`); a parser that ignores `startArt` gets 87
out-of-range references in the two 32-art documents. `[M]` (docs/72 §2)

### 81.1.3 The drum record (8 bytes)

A drum kit is a key-indexed table of the same-size records; the written key indexes the table and the record
is the whole per-key instrument. FF8 bounds the table by the following collection (`records = (coll − drum −
4)/8`; 50..92 records, all 78 kits); FF9 bounds it by the sequence block (`seq + 4 + blockSize − 4`; 31..98
records) and indexes it by the note's **absolute** key `pitchClass + 12*octave`, with **no transpose**
(docs/72 §4 — every one of the corpus's 285 `FE 04` drum notes resolves inside that bound). `[M]` (docs/62
§5.1, docs/72 §4)

| + | Field | Range (measured, FF8's 423 used records) | Meaning | Evidence |
|---|---|---|---|---|
| 0 | `art` | 64..86 (song collection only, never a shared art) | articulation id | [M] docs/62 §5.2 |
| 1 | `relUnityKey` | 42..79, 28 distinct | the driver's **played pitch** for this record; the key played does not transpose it | [M] docs/62 §5.2; [D] docs/79 §79.2.1 |
| 2 | `attack` | always 0 | attack rate (ADSR1) | [M] docs/62 §5.2 |
| 3 | `sustainRate` | 32..127, 20 distinct | sustain rate (ADSR2) | [M] docs/62 §5.2 |
| 4 | `sustainMode` | only 3 or 7 | sustain mode (ADSR2 bits 15/14) | [M] docs/62 §5.2 |
| 5 | `releaseRate` | 7..20, 11 distinct | release rate (ADSR2) | [M] docs/62 §5.2 |
| 6 | `attenuation` | 40..127 (127 commonest) | a **volume scale** on both channels (§81.3.3) | [M]/[D] docs/79 §79.3.1 |
| 7 | `pan` bit 0..6 | 37 distinct values; `0x40` centre | pan in the `AA` units; the driver stores `((pan+0x40)&0xFF)<<8` | [M]/[D] docs/79 §79.3.2 |
| 7 | `reverb` bit 7 | on in 389/423 records; commonest byte `0xC0` | this voice's **EON** send for the life of the note | [M]/[D] docs/79 §79.3.3 |

FF9's record is **byte-compatible** — same eight bytes, same meaning (docs/72 §4, measured over the 73
documents with a kit), composed with the same ADSR rules (docs/72 §7) — and docs/79 §79.14 now measures that
FF9's driver consumes all three defaults at FF9's own addresses: attenuation into `track+0x12E`, pan into the
`AA`-encoded `track+0xBE`, reverb-on into the `player+0x40` track mask, with **1013/1013** drum key-ons
matching `[M]`/`[D]`. The same section also shows the **melodic region's `+7` volume is consumed** through the
same sink (1607 melodic notes, 118 of them non-127, 0 violations) — so FF8 and FF9 share one two-level
defaults layer, not two models. What remains open for FF9 is its **exact drum pitch law** (record `+1` reaches
the pitch calculator, but the cent-level result was not re-derived; docs/79 §79.14.10 item 1). `[U]`

### 81.1.4 Why the defaults are per record, not per sample

34 `(song, articulation)` cases in the FF8 corpus name one articulation from two or more records, and **15
of them give the same articulation different `relUnity`/pan/attenuation defaults on different keys**. `[M]`
(docs/79 §79.4; the table there names six documented cases, e.g. 408 Maybe I'm a Lion art 68: key 38 atten
100 and key 40 atten 120, same pitch, same pan).

A sample cannot have two pans at once, so the defaults belong to the thing that **selects** the sound — the
region for a melodic volume, the drum record for a kit piece. Putting them on `Sample`/`AkaoArticulation`
would also leak a drum default onto melodic notes that select the same art (legal in FF8: records name arts
64..86, the same ids a region can name). `[M]` (docs/79 §79.4, §79.5)

The model therefore carries them where they are measured: `Instrument::regions` and
`Instrument::drumRecords`, both vectors (`instrument_model.h:113-114`). An empty `regions` list is not an
error — it is the FF4-FF7 migration's "one sample over the whole keyboard" answer, so an old bank or manifest
needs no new fields. `[C]` (`instrument_model.h:95-114`)

### 81.1.5 FF7's kit is the same family

The user's note is why FF7 is not an exception. FF7's `0xEC DrumOn` operand points at **twelve 5-byte
records** in the sequence, read as `record[note % 12]` (keys 24..35): `[art, relUnity, attenuation u16, pan]`.
They are instrument data — per-key defaults the driver reads for itself — just sequence-resident, and with
**no reverb bit**. `[D]`/`[C]` (docs/12 §8; the four fields are read at `player.cpp:284-308`; docs/79
§79.7.3 names `u16` attenuation `0..127*128` and the pan byte).

That is why the model has one `InstrumentDrumRecord` type with a `key` field rather than two drum types: an
FF8/FF9 kit keys records by the written key, an FF7 kit keys them 24..35, and `config::drumRecordForKey`
applies the driver's own `24 + key % 12` read when the table is the twelve-record form. `[C]`
(`instrument_standard.h:143-154`, `instrument_standard.cpp:372-387`)

---

## 81.2 The selection tool: `DriverInstrumentProfile`

### 81.2.1 Every effect has two facts

`DriverInstrumentProfile` (`instrument_standard.h:236-253`) answers two different questions for each of the
eight effects, in each of the two contexts (melodic instrument, drum kit):

1. **Where the driver stores it** — `storage` / `carrier`. *(2026-12-20: these are the driver's own facts
   after the audit — FF8/FF9 regions, the N64 soundfont bank, the JAS/IT/FFX/DS instrument records and each
   driver's own sequence commands. They are no longer FF7 `0xA3`/`0xAA`/`0xC2`/`0xAD` opcodes copied into
   every non-FF7 row.)*
2. **The instrument-record alternative** — `nativeStorage` / `nativeCarrier`, where the format has a native
   instrument field the build bakes over (FF7's `0xEC` kit for drum attenuation and pan). It equals
   `storage` when they agree and is `Unsupported` for a purely sequence-baked row.

What THIS BUILD can do with the target (its encoder) is the separate APPLICATION verdict,
`config::instrumentEffectApplication()`: from the output-writer registry, not `canBakeFor()` and not
`streamWritable` (which is only the AKAO V1.0 bake gate — docs/247 §247.2).

The two contexts are arrays, not one flat list, because the same driver genuinely answers differently: FF7's
melodic bank has no volume or pan field, while its drum kit carries both. `[C]`
(`instrument_standard.h:236-239`)

### 81.2.2 The storage vocabulary

| `EffectStorage` | Meaning | Case |
|---|---|---|
| `NativeInstrumentData` | the driver's own instrument/sample data carries the value; no sequence bytes needed | FF8/FF9 region volume, drum record fields, FF8/FF9 envelopes |
| `SequenceInstrument` | a per-key instrument record in the **sequence** rather than the bank; still instrument data | FF7's `0xEC` kit (attenuation and pan) |
| `SequenceEvent` | no instrument-level field exists; the value must be written into the stream as control events at the notes | every other driver, and FF8/FF9 melodic pan/reverb |
| `Unsupported` | the driver cannot express the effect at all | pan and reverb on the 2A03, which has no pan register and no echo unit |

`[C]` (`instrument_standard.h:197-214`)

`streamWritable` is one level up and deliberately separate: **only AKAO `VERSION_1_0` can receive the
FF7-model instrument-bake command bytes**, so only the FF7 row sets it true. *(Updated 2026-12-20: this is
not "the build has no encoder for the others". FF8/FF9, the SNES families, N64, IT and FFX each have their
own registered output writer; the destination modal now asks the output-writer registry through
`instrumentEffectApplication()`. The old sentence "the FF8/FF9/SNES/NES rows are declarations" is
superseded — docs/247.)* `[C]` (`instrument_standard.cpp:240-246`, static assert at `:286-288`)

### 81.2.3 The matrix — melodic instruments

Rows are drivers (in registry order); cells are `storage` (`NATIVE`/`KIT`/`BAKED`/`UNSUPPORTED`) and the
**carrier** — the driver's own field or command, untranslated because it is a format fact. `[C]`
(`instrument_standard.cpp:58-159`)

| driver | Volume | Pan | Reverb | Attack | SustainRate | SustainMode | ReleaseRate | KeySplit |
|---|---|---|---|---|---|---|---|---|
| **ff7** (`VERSION_1_0`) | BAKED `0xA3 Volume` | BAKED `0xAA Pan` | BAKED `0xC2/C3 ReverbOn/Off` | BAKED `0xAD AttackRate` | BAKED `0xB1 SustainRate` | BAKED `0xBB SustainMode` | BAKED `0xB2 ReleaseRate` | BAKED `0xA1 ProgramChange per region` |
| **ff8** (`VERSION_3_1`) | NATIVE `region +7 volume` | BAKED `0xAA Pan` (no native field) | BAKED `0xC2/C3 ReverbOn/Off` (no native field) | NATIVE `region +3..+6 envelope` | NATIVE `region +3..+6 envelope` | NATIVE `region +3..+6 envelope` | NATIVE `region +3..+6 envelope` | NATIVE `instrument slot region list` |
| **ff9** (`VERSION_3_2`) | NATIVE `region +7 volume` | BAKED `0xAA Pan` (no native field) | BAKED `0xC2/C3 ReverbOn/Off` (no native field) | NATIVE `region +3..+6 envelope` | NATIVE `region +3..+6 envelope` | NATIVE `region +3..+6 envelope` | NATIVE `region +3..+6 envelope` | NATIVE `instrument slot region list` |
| **ff4** (SNES v1) | BAKED `$F2 VolumeFade (length 0 = set)` | BAKED `$F3 PanFade (length 0 = set)` | BAKED `$EA/$EB EchoOn/Off` | UNSUPPORTED — *carrier explains:* no ADSR: GAIN decay + `$DC` software volume programs | UNSUPPORTED — no ADSR: hardware GAIN decay (per-instrument) | UNSUPPORTED — no ADSR: GAIN decay is exponential | BAKED `$DD GainRelease (switches the voice to GAIN decay)` | BAKED `$DB ProgramChange per region` |
| **ff5** (SNES v3) | BAKED `$D2 Volume` | BAKED `$D4 Pan` | BAKED `$E2/$E3 EchoOn/Off` | BAKED `$EB AttackRate` | BAKED `$ED SustainRate` | UNSUPPORTED | BAKED `$EE ReleaseRate` | BAKED `$EA ProgramChange per region` |
| **ff6** (SNES v4) | BAKED `$C4 Volume` | BAKED `$C6 Pan` | BAKED `$D4/$D5 EchoOn/Off` | BAKED `$DD AdsrAR` | BAKED `$DF AdsrSR` | UNSUPPORTED | UNSUPPORTED | BAKED `$DC ProgramChange per region` |
| **ff1** (NES) | BAKED `$E0-$EF volume envelope pattern` | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED |
| **ff2** (NES) | BAKED `$E1-$EF fixed level` | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED |
| **ff3** (NES) | BAKED `$E1-$EE fixed level` | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED |

Notes that the table alone hides:

* **FF8/FF9 melodic regions carry volume and the four envelope bytes, and nothing else.** The melodic voice
  setup's complete store list is `+0x66`, `+0xFC`, `+0x100`, `+0x106`, `+0x108`, `+0x10A` — no store to the
  pan slot `track+0x8C` and no store to the reverb mask `player+0x40`. Pan and reverb come from the sequence
  only. `[D]` (docs/79 §79.5). This is the one row a careless edit is most likely to "improve" wrongly, so a
  static assert pins it: their `nativeStorage` must stay `Unsupported` and their `storage` `SequenceEvent`.
  `[C]` (`instrument_standard.cpp:252-261`, assert at `:289-292`)
* **FF4/FF5/FF6 rows are BAKED with their own opcodes, each cited from docs/77 §1/§5.4-§5.6**, not FF7's.
  That distinction is the point of the `carrier` column: a SNES output driver would write `$F2`/`$F3`/
  `$EA`/`$EB` (FF4), `$D2`/`$D4`/`$E2`/`$E3`/`$EB`-`$EE` (FF5) or `$C4`/`$C6`/`$D4`/`$D5`/`$DD`/`$DF`
  (FF6), and the table says so even though this build cannot encode those streams yet. A field a driver's
  command set does not carry in the model's units is `UNSUPPORTED` rather than approximated: FF5 has no
  sustain-mode command, and FF6 has no release-rate command (its `$DD`/`$DF` are AR/SR; decay and sustain
  level sit on the instrument row). `[C]`/`[D]` (`instrument_standard.cpp:101-133`; docs/77 §1)
* **FF4 IS NOT AN ADSR DRIVER, AND THE UNSUPPORTED ROWS SAY SO.** The user asked for the report to educate:
  *"ADSR isn't used except for the release on FF4 but it's good to educate that FF4 uses the GAIN envelope for
  it ... use the term 'software' with it so that it is explained."* docs/45 measured the mechanism: notes key
  on through an instantaneous attack to full scale, the driver disables ADSR and hands volume to the S-DSP's
  hardware **GAIN exponential decay**, and per-note shaping is done by the driver's **software volume programs**
  (`$DC`, one level step per tick folded into the DSP volume); the one envelope command is `$DD GainRelease`,
  which switches the releasing voice to GAIN decay rate 17. So FF4's Attack/SustainRate/SustainMode rows are
  `Unsupported` — there is no ADSR command to write — **and their carrier column carries that explanation**;
  an `Unsupported` row with a non-empty carrier is shown rather than a bare dash. `[D]` docs/45 §1;
  `[C]` (`instrument_standard.cpp` `unsupportedWith`, the FF4 profile; `instrument_destinations_dialog.cpp`
  the carrier fill)
* **The NES line has no pan and no echo at the hardware level** — two squares, a triangle, a noise channel
  and DPCM; no pan register and no echo unit. Its volume rows are channel-gain/envelope commands, encoded as
  baked `$E0-$EF` (FF1), `$E1-$EF` (FF2), `$E1-$EE` (FF3). `Unsupported` is the honest answer, not
  "approximate to centre". `[C]`/`[D]` (`instrument_standard.cpp:135-159`; docs/77 §1, §3 item 8, docs/35)
* **KeySplit is the multisample capability.** A driver without multisample support must bake it as
  program changes, which is exactly what the FF8/FF9 importers already do; a compile-time check ties the
  table's key-split storage to the registry's own `multisample` flag so the two descriptions of the same
  fact cannot disagree. `[C]` (`instrument_standard.cpp:263-275`, assert at `:293-295`)

### 81.2.4 The matrix — drum kits

| driver | Volume / attenuation | Pan | Reverb | Attack | SustainRate | SustainMode | ReleaseRate | KeySplit |
|---|---|---|---|---|---|---|---|---|
| **ff7** | BAKED `0xA3 Volume` — *native alternative:* SEQUENCE KIT `0xEC kit +2..+3 attenuation (u16)` | BAKED `0xAA Pan` — *native:* SEQUENCE KIT `0xEC kit +4 pan` | BAKED `0xC2/C3 ReverbOn/Off` (the kit has **no reverb bit**) | BAKED `0xAD AttackRate` | BAKED `0xB1 SustainRate` | BAKED `0xBB SustainMode` | BAKED `0xB2 ReleaseRate` | SEQUENCE KIT `0xEC DrumOn 12-record kit (keys 24..35)` |
| **ff8** | NATIVE `drum record +6 attenuation` | NATIVE `drum record +7 low 7 bits` | NATIVE `drum record +7 bit 7 reverb-on` | NATIVE `drum record +2..+5 envelope` | NATIVE `drum record +2..+5 envelope` | NATIVE `drum record +2..+5 envelope` | NATIVE `drum record +2..+5 envelope` | NATIVE `key-indexed drum table` |
| **ff9** | NATIVE `drum record +6 attenuation` | NATIVE `drum record +7 low 7 bits` | NATIVE `drum record +7 bit 7 reverb-on` | NATIVE `drum record +2..+5 envelope` | NATIVE `drum record +2..+5 envelope` | NATIVE `drum record +2..+5 envelope` | NATIVE `drum record +2..+5 envelope` | NATIVE `key-indexed drum table` |
| **ff4** | BAKED `$F2 VolumeFade (length 0 = set)` | BAKED `$F3 PanFade (length 0 = set)` | BAKED `$EA/$EB EchoOn/Off` | UNSUPPORTED — *carrier explains:* no ADSR: GAIN decay + `$DC` software volume programs | UNSUPPORTED — no ADSR: hardware GAIN decay (per-instrument) | UNSUPPORTED — no ADSR: GAIN decay is exponential | BAKED `$DD GainRelease (switches the voice to GAIN decay)` | BAKED `$DB ProgramChange per key record` |
| **ff5** | BAKED `$D2 Volume` | BAKED `$D4 Pan` | BAKED `$E2/$E3 EchoOn/Off` | BAKED `$EB AttackRate` | BAKED `$ED SustainRate` | UNSUPPORTED | BAKED `$EE ReleaseRate` | BAKED `$EA ProgramChange per key record` |
| **ff6** | BAKED `$C4 Volume` | BAKED `$C6 Pan` | BAKED `$D4/$D5 EchoOn/Off` | BAKED `$DD AdsrAR` | BAKED `$DF AdsrSR` | UNSUPPORTED | UNSUPPORTED | BAKED `$DC ProgramChange per key record` |
| **ff1/ff2/ff3** | BAKED `$E0-$EF` / `$E1-$EF` / `$E1-$EE` (channel envelope) | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED | UNSUPPORTED |

**Where native differs from what the build does**, the profile keeps both facts — this is the whole reason
`EffectMethod` has four fields instead of two (`instrument_standard.h:216-234`):

| driver | effect | context | `storage` (what this build does) | `nativeStorage` (what the format carries) |
|---|---|---|---|---|
| ff7 | Volume | drum | `SequenceEvent` `0xA3 Volume` | `SequenceInstrument` `0xEC kit +2..+3 attenuation (u16)` |
| ff7 | Pan | drum | `SequenceEvent` `0xAA Pan` | `SequenceInstrument` `0xEC kit +4 pan` |
| ff8/ff9 | Pan | melodic | `SequenceEvent` `0xAA Pan` | `Unsupported` (no field) |
| ff8/ff9 | Reverb | melodic | `SequenceEvent` `0xC2/C3 ReverbOn/Off` | `Unsupported` (no field) |

`[C]` (`instrument_standard.cpp:67-99`) — and the distinction is load-bearing for the instrument tab: a
`NATIVE` badge on an FF7 drum row would promise a field this build does not write; a `BAKED` badge on an
FF8/FF9 drum row would hide that the format stores it exactly.

The FF8 rows rest on docs/79 §79.2-§79.6's oracle; **the FF9 rows now rest on §79.14's** — the same record
fields consumed at FF9's own addresses, with 1013/1013 drum key-ons for the attenuation argument and for both
channel volumes, and the melodic region's `+7` volume measured as consumed (1607 notes, 118 non-127). `[D]`
`[M]` (docs/79 §79.14.2-§79.14.7)

### 81.2.5 The compile-time checks that keep the table honest

The profile is data, and a wrong row would make the tab promise a field the driver does not have, or make the
bake skip an effect the stream could carry. `instrument_standard.cpp` therefore asserts, at compile time
(`:277-295`):

| check | refuses |
|---|---|
| `profilesCoverTheRegistry()` | a registry driver with no profile, or a profile naming no driver — a new music system cannot be added without answering |
| `nativeDataClaimsAreHonest()` | *(2026-12-20)* a `NativeInstrumentData` claim with no carrier: every native row must name the driver record/field that holds the value (FF8/FF9, N64, IT, GC, FFX, DS, N-SPC, Suzuki all have native fields) |
| `sequenceInstrumentClaimsAreHonest()` | `SequenceInstrument` outside AKAO `VERSION_1_0` — the `0xEC` kit is FF7's mechanism only |
| `writableStreamsAreImplemented()` | a driver claiming a writable stream while the build has no encoder for it |
| `v3MelodicPanReverbAreBaked()` | an FF8/FF9 melodic pan/reverb row claiming a native field the voice setup never reads |
| `keySplitAgreesWithMultisampleCapability()` | the key-split row and `driverSupportsNativeMultisample` disagreeing — two sources of truth for one capability (FF8/FF9/FFX/N64/GC/IT/DS are native) |

The checks read the **registry's own `akaoVersion`** (`config::driver.h`) rather than driver ids, so a renamed
id cannot quietly pass them. `[C]` (`instrument_standard.cpp:172-198`)

### 81.2.6 Why a table and not a switch

`config/driver.h` is already a table for the same reason, and keeping the claim beside its justification is
what lets the tests iterate every driver and the tab render every driver's answer. The table has one
lookup (`instrumentProfileForDriver`, nullptr is a real answer for a removed/unknown id — never silently
turned into the default) and two conveniences: `instrumentProfileFor(driver)` (never null, checked at compile
time) and `defaultInstrumentProfile()` = the stream this build plays, currently FF7's. The bake and the pane
both go through these functions, so they cannot disagree about a driver. `[C]`
(`instrument_standard.h:255-266`, `instrument_standard.cpp:307-321`)

`planInstrumentEffects(profile, kind)` turns a profile into the eight rows the pane shows
(`InstrumentEffectPlan`: effect, kind, method), and the catalogue keys
(`instrumentEffectNameKey`, `effectStorageNameKey`) keep the words in the locale files while the profiles
carry only format facts. `[C]` (`instrument_standard.h:268-284`, `.cpp:323-355`)

---

## 81.3 The bake

### 81.3.1 What it is and where it lives

`akao_instrument_bake.h` is the contract, `akao_instrument_bake.cpp` the writer. It is built on the profile,
not on a switch: **the table says WHAT needs baking for the target driver, this file knows HOW to write an
effect as an AKAO `VERSION_1_0` command.** A future FF8 output driver changes one flag and one storage row,
not a chain of call sites. `[C]` (`akao_instrument_bake.h:1-42`, `akao_instrument_bake.cpp:1-59`)

There are three ways to use it (`akao_instrument_bake.h:26-42`):

1. a **converter** that owns its event vectors (the FF8/FF9 importers are the intended caller) calls
   `appendInstrumentEffectEvents` per note, keeping one `InstrumentBakeState` per track;
2. a decoded `Sequence` is baked in one call with `bakeInstrumentModel`, which is the decoded-sequence path;
3. "what would be written" is read by running (2) on a **copy** of the sequence and reading the stats — the
   file never invents a "dry run" flag, because a copy is the same evidence without a second code path.

### 81.3.2 The commands and their order

`appendInstrumentEffectEvents` appends one note's defaults in this fixed order (fixed so the stream is
deterministic and the tests can assert a whole emitted signature; the commands' placement relative to the
program change is §81.3.5): `[C]`
(`akao_instrument_bake.cpp:200-417`)

| # | Effect | Opcode | Operand | Written when |
|---|---|---|---|---|
| 1 | Volume | `0xA3 Volume` | `bakedVolumeOperand(trackVolume, values.volume)` — §81.3.3 | the computed operand differs from `state.volume`; `state.volume` is seeded from the sequence's own `0xA3`, so a value the song already has emits nothing |
| 2 | Pan | `0xAA Pan` | the model's 0..127 pan (64 = centre) | `values.pan >= 0` **and** it differs from `state.pan`; `-1` means inherit and writes nothing |
| 3 | Reverb | `0xC2 ReverbOn` / `0xC3 ReverbOff` | none | `values.reverb >= 0` and it differs from `state.reverb` |
| 4 | Attack rate | `0xAD AttackRate` | `attack & 0x7F` | envelope is authoritative and the remembered rate differs (or nothing is in force) |
| 5 | Attack mode | `0xB7 AttackMode` | `4` = exponential (attack bit 7 set), `0` = linear | the remembered mode differs; the driver composes ADSR1 bit 15 from `operand & 4` (`akao_bank.cpp:63`) |
| 6 | Sustain rate | `0xB1 SustainRate` | `sustainRate` 0..127 | envelope is authoritative and it differs |
| 7 | Sustain mode | `0xBB SustainMode` | `sustainMode` 0/3/5/7 **passed through unchanged** (the driver reads ADSR2 bits 15/14 from bits 2/1) | differs |
| 8 | Release rate | `0xB2 ReleaseRate` | `releaseRate` 0..31 | differs |

Every emitted `Event` is a `Category::Control` event with `operandBytes` set beside its opcode (1 for the
single-operand commands, 0 for `0xC2`/`0xC3`), `operand`/`signedOperand` filled the way the decoder fills
them, and a display mnemonic. `offset` is left 0 — byte positions belong to a layout pass, and a bake that
invented offsets would collide with the events it is inserted among. `[C]` (`akao_instrument_bake.cpp:40-45`,
`:135-166`)

**The envelope is only written when the instrument actually carries one** (`hasEnvelope`). A neutral record —
an FF4-FF7 instrument with no map — must not have the struct's zeroes baked over the articulation's own
envelope, which would silence the note's attack. `[C]` (`akao_instrument_bake.h:156-172`,
`akao_instrument_bake.cpp:304-407`)

**The FF8/FF9 converters set `hasEnvelope` on EVERY note path**, so the converted sequence is self-describing
and an arranged song keeps the source's envelope when it plays a HOST FF7 bank:
`[C]` (FF8 `akao_ff8_import.cpp` the note-conversion walk; FF9 `akao_ff9_import.cpp` the same)

| note path | envelope handed to the bake | why |
|---|---|---|
| melodic region | `envelopeFromComposedRegisters(composeMelodicAdsr(art, region))` — the REGION's four bytes composed over the articulation base | the four record bytes are the driver's *input*, not its final register: the voice setup ORs the art's ADSR1 bit 15 into the attack shape (docs/62 §9.3), so the COMPOSED pair is the source's real envelope |
| drum record | the same split of `composeDrumAdsr(art, record)` — record bytes `+2..+5` over the art base | the drum path is the melody path with the record indexed by the written key (docs/62 §9.3, docs/72 §7) |
| direct art (`A1`/`FE 0A`, no region) | the art's own ADSR1/ADSR2 split back into the four fields | the driver plays the art record unchanged on that path (docs/62 §9.6); FF9's `416 Final Battle` is the corpus case (296 direct-art notes) |
| malformed fallback (no usable instrument) | the fallback art's own pair, same split | the note is still played through the bank, so the arranged path must not give it the host program's ADSR |

`envelopeFromComposedRegisters` (`config/instrument_standard.h`) is the documented inverse of the composition:
it returns exactly the four digits the bake can write and says nothing about the three it cannot (below). Two
more facts make the cluster per instrument section rather than per note: **the bake's envelope memory is
invalidated at every `0xA1`** (a program change reloads the track's ADSR1/ADSR2 from the selected art —
docs/62 §9.3), and **a source `0xAD`/`0xB7`/`0xB1`/`0xBB`/`0xB2` command updates that memory field by field**,
because it edits the envelope in force exactly as the player's `Adsr` handler does. `[C]`
(`akao_ff8_import.cpp` the `0xA1` branch and the source-command switch; `player.cpp` `CueKind::Adsr`)

### 81.3.3 The volume operand

`bakedVolumeOperand(trackVolume, rawScale)` is the one place the record byte becomes a driver operand
(`akao_instrument_bake.cpp:179-194`):

```
base   = clamp(trackVolume < 0 ? 127 : trackVolume, 0, 127)   // -1 = unknown reads as the driver's initial 127
gain   = config::instrumentVolumeGain(rawScale)               // 0 => 1.0, otherwise raw/128 (docs/79 79.3.1)
operand= clamp(round(base * gain), 0, 127)
```

`instrumentVolumeGain` clamps out-of-range bytes rather than wrapping them: a malformed record must never
become a louder one. `[C]` (`instrument_standard.cpp:299-305`)

The `0`/`127` subtlety matters for accuracy. The driver's law is `SPU VOL = ((cachedVol * raw) >> 7) &
0x7FFF`, **with `raw == 0` meaning "no scaling" (x1)** — that is the branch it takes before a record has set
anything. So `0` is exactly unity and `127` is `127/128` (a hair quieter). FF8's regions and drums measure
127 as the common "full" value (1,548/1,631 regions; 127 the commonest attenuation), and **no record in the
oracle's four songs has attenuation 0**, so the `0` branch is `[D]` only. `[M]`/`[D]` (docs/79 §79.3.1,
§79.6.4; docs/62 §4.2, §5.2)

The model default for a fresh region/record is 127 (the measured common value); the neutral
`InstrumentEffectValues` default is `kInstrumentVolumeUnity` = 0 ("no defaults, no scaling"). Those are
different questions and the types say so. `[C]` (`instrument_standard.h:109-141`, `:156-166`)

### 81.3.4 Dedup: `InstrumentBakeState`

A constant value must not become one event per note. `InstrumentBakeState` is one track's
"what have I already written / observed" memory, field by field, with `-1` meaning "nothing in force yet" —
different from a real value, which is what makes the first note of a track emit its defaults even when they
happen to equal a default-looking number. `[C]` (`akao_instrument_bake.h:59-74`)

* The **envelope is remembered per field**, because the four commands are independent: a region that changes
  only its release rate writes only `0xB2`.
* A **converter** resets the state wherever it resets the channel state at a track handoff.
* The **decoded-sequence path** seeds the state from the track's own events while it walks (§81.3.6), so a
  value the sequence already wrote is not duplicated.

The attack field is the one place the model packs two driver operands in one byte: bits 0..6 are the rate
(`0xAD`), bit 7 is the exponential flag (`0xB7`). They are compared independently, so a record that changes
only the shape writes only `0xB7`. `[C]` (`akao_instrument_bake.cpp:308-336`, `:161-165`)

### 81.3.5 Why the program change comes before the envelope events

A program change reloads the track's envelope, so an envelope command written **before** the program change
that selects the instrument would be discarded by the driver. The bake therefore tracks the current program
in stream order (`0xA1`, and `0xF2` which changes the program without the attack) and only writes a note's
events after that program has been seen. On insertion into the decoded sequence, the events go at the
**note's own index**: the track is in non-decreasing tick order, so every event at the note's tick that
precedes the note — including the `0xA1` that selects it — is already before the insertion point, and the note
is after it. `[C]` (`akao_instrument_bake.cpp:506-516`, `:639-652`; `akao_instrument_bake.h:133-141`)

### 81.3.6 The decoded-sequence path: `bakeInstrumentModel`

`bakeInstrumentModel(sequence, model, profile)` walks each track once, in stream order, and inserts each
note's events before the note. `[C]` (`akao_instrument_bake.cpp:442-657`)

**Refusals, before a single byte is written** (each returns a stats row with a diagnostic and leaves the
sequence untouched): `[C]` (`:446-467`)

* `!canBakeFor(profile)` — "this build writes AKAO VERSION_1_0 and nothing else, so the bake's command bytes
  would be another format's opcodes wearing FF7's numbers";
* `sequence.driver != SourceDriver::Akao` — the events carry another engine's opcodes (e.g. an NES import's),
  so an `0xA3` would mean something else in that stream;
* an empty model — nothing to bake.

**What the walk tracks**, so a note is baked against the state the driver would actually have: program
(`0xA1`, `0xF2`), drum mode (`0xEC`/`0xED`), the track's own `0xA3` volume (kept as `sequenceVolume`, never
the value this bake itself wrote — using its own write as the next base would compound the attenuation
100 → 99 → 98 …), `0xAA` pan, `0xC2`/`0xC3` reverb, `0xB3 ResetAdsr` (clears the envelope memory, since the
reset reloads the articulation's own fields), and each envelope command `0xAD`/`0xB7`/`0xB1`/`0xBB`/`0xB2`
(known field by field — the memory becomes valid only once all four fields have been observed, or an
unobserved field would be "known" as a struct default and a region value equal to it would never be
written). `[C]` (`:489-589`)

**Per-note resolution** is the model's own rule, not a second implementation:
`config::effectValuesForNote(instrument, key)` returns the drum record's defaults for a `Drum` instrument
(with the FF7 `24 + key % 12` read), else the region's, else the neutral answer. Only an instrument that has
a map contributes notes; an FF4-FF7 instrument with nothing to carry would only pad the counts.
`[C]` (`:612-636`; `instrument_model.cpp:282-301`)

**FF7 drum-mode tracks are skipped**: on a track that has executed `0xEC`, the kit is sequence-resident
instrument data the driver reads for itself, so its attenuation and pan are native and baking them would be
duplication. The track is counted once in `drumTracksSkipped`, and the one field the FF7 kit cannot carry —
reverb — is reported as a known scope loss rather than approximated per note. `[C]` (`:595-610`)

**Insertion** happens after the walk, from the last pending run to the first, into each track's own events
vector; the runs' recorded indexes stay valid because inserting at one index only moves events after it.
`[C]` (`:639-652`)

**Stats** (`InstrumentBakeStats`, `akao_instrument_bake.h:91-105`) separate notes considered / baked / native,
per-family event counts, inherited effects (`pan`/`reverb` `-1`), unsupported effects, skipped drum tracks,
and a diagnostics list. A caller can therefore say *why* nothing was written instead of returning a zero
silently.

### 81.3.7 The exact limitations

These are the losses the bake accepts, and they are all consequences of writing FF7's stream from FF8/FF9
data: `[C]`/`[D]` (`akao_instrument_bake.h:129-155`; docs/79 §79.7.2)

| limitation | what it means | evidence |
|---|---|---|
| **FF7's pan law is linear, FF8's is the equal-power table** | direction and centre are exact; the balance curve between them is not. FF8's 256-entry `0x80051854` law is equal-power (centre 17418/17418, hard left 24576/0), while the player uses two linear ramps (`player.cpp:1772-1773`, `:2333-2334`). Off-centre level differs (docs/79 §79.7.2(b) sizes it at up to ~2.5 dB at strong pans); a hard-panned note, and a centre one, are right. | [D] docs/79 §79.3.2; [C] `player.cpp:1772-1773` |
| **Reverb-on is a per-track EON bit in FF7** | `C2`/`C3` set the track's send; a kit that mixes wet and dry records loses per-record precision — the last record per tick wins for the whole track. FF7's `0xEC` kit has no reverb bit to store it natively. | [D] docs/79 §79.3.3, §79.7.3 |
| **Attenuation is baked as a track-volume scale** | `A3` is track state: it affects the notes after it, not one voice; two records with the same key but different attenuation cannot overlap. The bake scales from the track's *source* `A3`, so repeated notes of one record do not compound. | [C] `akao_instrument_bake.cpp:218-249`, `:631` |
| **No key-split/region-map bake** | making a note play a different sample means creating a bank program and an `0xA1` change — the converter's job, and the FF8/FF9 importers already do it (docs/68 §68.4). The bake counts it zero; the profile row exists only so the tab can say so. | [C] `akao_instrument_bake.cpp:35-38`; docs/68 §68.4 |
| **The envelope's other three digits stay the articulation's** | the bake writes attack rate + attack shape, sustain rate, sustain mode and release rate. The **decay rate, sustain level and release mode** have no `InstrumentEnvelope` field and are left to whatever articulation is in force. **Convert-original is exact**: the synthesized bank's register was composed from the same art and the sequence overrides it with identical digits. **Arranged to a host FF7 bank, those three digits are the HOST program's** — the user's envelope survives for attack/sustain/release, while the decay/sustain-level/release shape is the host articulation's. Named rather than approximated. `[D]` (the bake's own `0xAD`/`0xB7`/`0xB1`/`0xBB`/`0xB2` set, §81.3.2) |
| **The attack SHAPE is composed, not raw** | a region/record byte whose bit 7 is clear still plays an exponential attack when the articulation's ADSR1 bit 15 is set (the voice setup ORs it in — docs/62 §9.3). The bake therefore splits the COMPOSED ADSR1/ADSR2 pair (`envelopeFromComposedRegisters`) and carries the composed shape: that is what makes the convert-original trace equal the source register exactly, and it is not an approximation of the record byte. The corpus never sets a region's bit 7 (values 0,24,43,44,48,51,52,53,58), so on the measured songs the split's attack equals the record's own byte. `[M]` docs/62 §9.3; `[C]` `instrument_standard.h` `envelopeFromComposedRegisters` |
| **Only AKAO `VERSION_1_0` can receive this bake** *(2026-12-20: this is the bake's limit, not a statement that no other writer exists — docs/247)* | `canBakeFor` requires `streamWritable` **and** the registry's version being `VERSION_1_0`; a baked FF5 command written as an FF7 byte would sound plausible in this player and be wrong the moment the file left it. Each other writer has its own encoder and its own effect rows. | [C] `akao_instrument_bake.cpp:423-436` |
| **No per-voice anything** | FF7's stream has no per-voice pan or EON command in this model; values are track state by construction. The model can express a per-record intent, not its per-voice reproduction. | [C]/[D] |
| **A missing map is not an error** | a key outside every region gets the neutral answer (unity volume, inherit pan/reverb, no envelope). An FF4-FF7 instrument is one sample over the whole keyboard and carries no defaults, so the bake leaves the track alone. | [C] `instrument_model.cpp:297-301` |

### 81.3.8 What the bake deliberately does not do

* **It never writes a `ProgramChange`.** The importers already bake the region/kit program selection; a
  second writer would fight them. `[C]`
* **It never touches a track's music events.** It inserts control events before notes and reads existing
  events without modifying them. `[C]`
* **It does not guess a driver.** A profile is passed in; `canBakeFor` is the only gate, and it reads the
  registry rather than the id string. `[C]`
* **It does not claim native rows.** A `NativeInstrumentData`/`SequenceInstrument` method emits nothing and
  the note is counted `notesNative` (or neither, if nothing needed writing), because duplicating a value the
  driver's own data already carries would create a second source of truth. `[C]`
  (`akao_instrument_bake.cpp:218-249`)
* **It does not model the envelope's decay rate, sustain level and release mode.** Those three digits are the
  articulation's (§81.3.7), and the bake has no field for them, so an arranged song cannot take them from the
  source. The FF7 driver *does* have commands for them (`0xAE`/`0xAF`/`0xBF`) — a future model field could
  bake them; this round states the gap instead of writing three more commands behind a four-field model. `[C]`
  (`player.cpp` `CueKind::Adsr` cases `0xAE`/`0xAF`/`0xBF`; `InstrumentEnvelope`)

---

## 81.4 Where it runs

### 81.4.1 The model layer

`config::Instrument` now carries the map: `regions` (melodic key split) and `drumRecords` (per-key kit),
plus the two driver's-own lookup helpers `regionForKey`/`drumRecordForKey` that delegate to `firstRegionForKey`
and `drumRecordForKey` — one implementation shared with the bake, so the pane and the stream cannot pick
different regions for the same note. `[C]` (`instrument_model.h:92-127`)

`effectValuesForNote(instrument, key)` resolves one note's defaults to `InstrumentEffectValues` — the same
struct the bake consumes and the pane previews. `pan`/`reverb` of `-1` mean "inherit", which is a real answer
and never zero; `hasEnvelope` says whether the four bytes are this instrument's own. `[C]`
(`instrument_model.h:156-172`, `instrument_model.cpp:282-301`)

The value-level rules are the driver's own:

| rule | function | behaviour |
|---|---|---|
| first matching region wins | `firstRegionForKey` | inclusive bounds; a reversed low/high pair is read as the range it names rather than silently swapped; overlapping later regions never steal a note |
| FF7's 12-record kit read | `drumRecordForKey` | exact key first, then `record[24 + key % 12]` when the table has twelve records (the driver ignores the octave: key 95 reads record 35) |

`[C]` (`instrument_standard.h:290-302`, `.cpp:357-387`; tests at `tests/instrument_standard.cpp:243-321`)

**Persistence.** The user's edits to a map live in the manifest that already took the user's other fields
(`writeManifest`/`parseManifest`). A record's fields are written **field by field with the record index in
the key** — the five-part form `instrument.<program>.region.<i>.<field>` and
`instrument.<program>.drum.<i>.<field>` — and every field of every record is written rather than only
non-defaults, because a record's fields are a set: a half-written region whose volume happened to be 127
would be indistinguishable from one the user never created. `[C]` (`instrument_model.cpp:1013-1030`,
`:1087-1123`)

The key form is deliberately one older builds do not know: `parseManifest`'s contract is that an unknown key
is **ignored rather than fatal**, so a manifest written by this build still opens in an earlier one — it just
loses the instrument-standard fields instead of refusing the file. A record key is parsed **before** a
three-part key, or `instrument.42.region.0.volume` would read as a valid instrument field with a dotted
unknown name and the map would silently never load. Values are clamped to the format's ranges (a key range
0..999 cannot reach the UI), and a malformed line is reported rather than dropped. `[C]`
(`instrument_model.cpp:969-998`, `:1159-1239`)

### 81.4.2 The importers: the source set, and the note-conversion bake

The FF8/FF9 converters bake key-split regions and drum notes into FF7-shaped programs — right for playback,
and useless as an **instrument list**, because the converted bank holds one program per (articulation,
composed envelope). So the importers now also expose the song's own tables, byte for byte:
`SourceInstrumentRegion`, `SourceDrumRecord`, `SourceInstrument` (rows 0..15 = slots, `100 + art` = direct
arts, `300` = the drum kit) and `SourceInstrumentSet` (`instruments`, `drums`, `hasInstrumentSet`,
`hasDrumKit`). `[C]` (`akao_source_instruments.h`; `Ff8Import::sourceInstruments`,
`Ff9Import::sourceInstruments`)

Two deliberate differences the tab and a future output driver must respect: FF9's art ids are **absolute**
(the collection's `startArt` window), and FF9's kit table runs to the sequence block's bound, so unused keys
between used ones are zero records that must be kept (the index is the driver's key). `[C]`
(`akao_source_instruments.h:42-55`; `tests/ff9_import.cpp:226-313` asserts both against the independent
census)

**And both importers apply the bake at note conversion** — docs/79 §79.7.2's Option A on the converter path.
Per source track the walk keeps the converted stream's own effect state *and* the bake's memory, so a value
is compared against what the stream really has:

```
int currentVolume = 127;        // the A3 operand in force in the converted stream (the driver's initial 127)
InstrumentBakeState bakeState;  // what the bake has already written, so a constant is not one event per note
```

`[C]` (FF8 `core/src/codec/akao/akao_ff8_import.cpp:1006-1011`; FF9's copy at
`core/src/codec/akao/akao_ff9_import.cpp:1031-1032`)

At each emitted note the converter resolves the **source** values and hands them to the shared writer, so the
conversion never names a command itself. **Every note path now hands over the instrument's ENVELOPE as well**
(§81.3.2 says how it is composed and why the memory is reset at each `0xA1`):

| note kind | `InstrumentEffectValues` handed to the bake | why |
|---|---|---|
| drum record (drum mode, `FE 04`) | `volume` = record `+6` attenuation; `pan` = `panReverb & 0x7F`; `reverb` = bit 7; `envelope` = `composeDrumAdsr` split back into the four fields; `hasEnvelope = true` | the three per-record defaults docs/79 §79.2-§79.3 measured, and the record's four envelope bytes as its own. The converted bank's articulation carries the same composed register, so convert-original overrides it with identical values; an ARRANGED song plays a host FF7 bank and needs the bytes in the stream |
| melodic region (slot mode) | `volume` = region `+7`; `pan` = `reverb` = `-1` (inherit); `envelope` = `composeMelodicAdsr` split back into the four fields; `hasEnvelope = true` | a region has volume + envelope and no pan/reverb (docs/79 §79.5). The split is over the COMPOSED pair so the articulation's attack shape is carried too (§81.3.7) |
| direct art | `envelope` = the art's own ADSR1/ADSR2 split back; `hasEnvelope = true`; volume stays unity, pan/reverb inherit | an `A1`/`FE 0A` selects an articulation directly and the driver plays its ADSR unchanged (docs/62 §9.6); no region and no record defaults exist. FF9's `416 Final Battle` is the corpus case |
| malformed fallback (no usable instrument) | the fallback art's pair, same split | the note still sounds through the fallback program, so arranged mode must not give it the host program's ADSR |

`[C]` (FF8 `akao_ff8_import.cpp` the `Kind::Note` case's four program paths; FF9 `akao_ff9_import.cpp` the same)

The call sits **after** the `0xA1` program change (which reloads the track's envelope) and **before** the note
event, which is the placement the header specifies; the appended events then take their real index as
`offset`, because in the importer the event index *is* the model's `offset` (the encoder re-lays bytes later;
the bake leaves 0). `[C]` (FF8 `akao_ff8_import.cpp:1167-1186`; FF9 `akao_ff9_import.cpp:1166-1185`)

The importers also keep the state in step with **their own** emitted commands: when the converted stream
carries a source `0xA3`/`0xAA`/`0xC2`/`0xC3`, the walk updates `currentVolume` and `bakeState`, so the bake
dedupes against the stream's current volume/pan/reverb rather than against what it last wrote — a source
volume change between two drum hits must not be skipped or repeated. A source ADSR command
(`0xAD`/`0xB7`/`0xB1`/`0xBB`/`0xB2`) is tracked the same way, **field by field**, and an `0xA1` clears the
envelope memory entirely. `[C]` (`akao_ff8_import.cpp` the emitted-command switch; `akao_ff9_import.cpp` the
same)

The result is counted per effect in the import report as `bakedVolumeEvents` / `bakedPanEvents` /
`bakedReverbEvents` / `bakedEnvelopeEvents` (`Ff8ImportStats`, `Ff9ImportStats`), and the importer's diagnostics
say one sentence when any of them is non-zero (`baked instrument defaults into the stream: N volume, N pan, N
reverb, N envelope event(s)`). `bakedEnvelopeEvents` counts the five commands per writable field group, so one
complete instrument section contributes five and an unchanged envelope contributes none. `[C]`
(`akao_ff8_import.h`, `akao_ff9_import.h` `Ff8ImportStats`/`Ff9ImportStats`; the summary line is built in each
importer's diagnostics)

Consequence: **a converted FF8/FF9 song now carries the record defaults in its own FF7-shaped stream**, which
discharges docs/68 §68.7.4 item 4 for the conversion path — the native-storage path of a future FF8/FF9
output driver is a different question (§81.6 item 2).

**The arranged path inherits all of it, and needs it.** `arrangeFf8SequenceOnFf7`/`arrangeFf9SequenceOnFf7`
rewrite only the `0xA1` operands to the user's host FF7 programs and play/export the **host bank untouched**
(`arrangedOnHostBank_`, no `psfBankRewrite`), so the only place an arranged instrument's ADSR can come from is
the sequence's baked envelope — the host program's articulation is whatever the user mapped, not the source
instrument's. The rewrite gives **every baked program of one instrument row the same host program** (one
instrument = one sample, the user's rule) and falls an unmapped row back to its representative program
(§81.6 item 12). `[C]`

### 81.4.3 The instrument tab

**The 2026-10-18 rework changed this section's SHAPE, at the user's request**, and the current pane is:

* **the field block** (name / source / GM / TYPE) unchanged, with the **EFFECT DESTINATIONS...** button now
  beside the key map's heading rather than a section of its own;
* **THE KEYBOARD, ABOVE THE KEY MAP** — the user: *"The keyboard should be on top above the Keymap. The
  sample numbers on the keyboard should be aligned to the bottom of the key ... separate the samples by
  colour ... utilize the same sample colours."* The key bed draws each key's sample number **bottom-aligned**
  just above a 3px **sample colour band**, both in the sequencer's per-sample colour (the same 16-colour
  `Theme::instrumentColour` / core `trackColour` table the piano roll paints notes with); a sample chooser's
  current text is tinted the same colour. `[C]` (`keyboard_pane.h` SampleColourProvider, `sampleColouredKeyCount()`,
  `numberBottomGap()`; `instrument_panel.cpp` `sampleColourForId`)
* **THE KEY MAP AS HORIZONTAL CHANNEL STRIPS** — the user: *"horizontal channel strips. Volume, Pan, ADSR
  settings should all be knobs ... Reverb should be an on off switch ... Sample column should be first ...
  add an envelope preview on the right side of the table."* Each region/drum record is one strip:
  **SAMPLE first** (a combo whose rows carry their sample colour), then LOW KEY / HIGH KEY (or KEY / REL
  UNITY) as text fields with **stacked** up/down arrows, then VOLUME / PAN / ATTACK / SUSTAIN RATE / SUSTAIN
  MODE / RELEASE as the shared **`Knob`** (the envelope pane's and the arrangement pan pot's control, 40px
  here with its value readable), then **REVERB** as the mapping modal's on/off switch design (a
  `QCheckBox` with its label left and its indicator right): checked = on, unchecked = off, and for a melodic
  region a **partially-checked "INHERIT"** state for the model's `-1` (keep the track's send). A strip is
  selected by clicking it; the selected strip is outlined and drives the preview. `[C]`
  (`instrument_panel.cpp` `buildStrip`, `buildStripHeader`, `ChannelStrip`)
* **THE ADSR ENVELOPE PREVIEW at the right of the strips** — the highlighted row's envelope composed over
  its sample's articulation (`config::composeInstrumentEnvelope`), drawn by `EnvelopePreview` from the REAL
  level generator (`chip::spu::Envelope::configure(adsrFromFields(...))`, `keyOn()`, `tick()`) as the old
  envelope pane did; with no row highlighted it shows the resolved articulation's own envelope, and with
  neither it draws only its frame and baseline. `[C]` (`ui/envelope_preview.h`; `instrument_panel.cpp`
  `previewFields`, `updateEnvelopePreview`; `composeInstrumentEnvelope` in `config/instrument_standard.h`)
* **THE ENVELOPE PANE IS GONE** — its eight read-only knobs are now the strips' editable knobs and its graph
  is the preview; the user: *"There is an envelope pane down below, that should probably be removed."*
* **EFFECT DESTINATIONS MOVED TO A MODAL** — the user: *"it's making the instrument pane messy."* One button
  opens `InstrumentDestinationsDialog`, which owns the **OUTPUT DRIVER** line (the shell's fact), a
  **TARGET DRIVER** picker over every registered driver, the 8-row `EFFECT / STORAGE / CARRIER` table built
  from `config::planInstrumentEffects(profile, kind)` and the APPLICATION sentence (native / import-bake / no
  encoder in this build). It is read-only. `[C]` (`ui/instrument_destinations_dialog.h`;
  `instrument_panel.cpp` `openDestinationsDialog`; locale keys `instrument.dest.*`, `instrument.storage.*`,
  `instrument.application.*`)
* **THE SAMPLE VIEW** remains at the bottom of the stack.

The map still edits the in-memory model only (the same manifest boundary every other field uses), and the
pane still does **not** bake anything itself: the bake belongs to the FF8/FF9 importers, which own the
note-to-record knowledge and the stream. `[C]` (`instrument_panel.cpp` `onMapValueEdited`)

**The second pass on this pane (same day, the user's next message) changed four more things:**

* **The field block is a two-line header** — `NAME` + `MIDI PRG#` on the first line, `SOURCE` + `NOTE` on the
  second, with a 1px rule under it; the old four-row form is gone. The two labels are the catalog's existing
  `instrument.gmpatch`/`instrument.gmdrumnote` keys, re-worded to "MIDI PRG#" / "NOTE" in both locales.
  `[C]` (`instrument_panel.cpp` the constructor's header block; `locales/en.txt`, `locales/ja.txt`)
* **The step buttons are painted by the field itself.** After the stylesheet attempt (`subcontrol-position`
  in `QSpinBox#stripSpin`) the user said "The up and down buttons don't look right either", so both the
  strips' key fields and the header's two fields are `ValueSpin` — a `QLineEdit` that paints two stacked
  triangles in the Theme's control face / strong border / text colour, with typing, wheel, Up/Down and range
  checks; "no value" displays the catalog's em dash. `[C]` (`ui/value_spin.h`, `value_spin.cpp`)
* **The strips stop after REVERB and the envelope takes the space.** The column is sized from its own
  constants (`kStripsColumnWidth`), the preview column stretches, and the preview's height is capped at 300px
  with the space below its caption deliberately empty for the further information the user wants there.
  `[C]` (`instrument_panel.cpp` `kStripsColumnWidth`, `kPreviewMinHeight`/`kPreviewMaxHeight`)
* **Knobs on strips have no body fill** (the row's own colour shows through; the envelope pane and the
  arrangement keep the raised disc), **control borders use `Theme::borderStrong`** ("give the buttons and text
  borders more contrast"), and **TYPE is one exclusive two-state switch** (`QButtonGroup`), answering the
  user's question about independent switches: an instrument has one `kind`, so the control switches between
  MELODIC and DRUM rather than toggling two independent flags. `[C]` (`ui/knob.h` `setBodyVisible`;
  `instrument_panel.cpp` the stylesheet and `kindGroup`)

For an FF8/FF9 import the tab lists the **song's real instruments**, not the conversion's programs: the shell
builds an `InstrumentModel` from the import's `SourceInstrumentSet` and hands it to the pane with
`setSourceModel`. `[C]` (`instrument_panel.h`, `shell.cpp` `instrumentModelFromSourceInstruments`)

### 81.4.4 The shell wiring

`instrumentModelFromSourceInstruments` (a file-local function in `ui/shell.cpp`) is the translation from the
source game's record shapes to the model: a `Sample` per synthesized-bank program (named from its source art
id), one `Instrument` per source instrument row, each region's `art` resolved to the synthesized-bank
program that auditions it (`sourceBankProgramForArt`), the region's volume/envelope copied straight, pan and
reverb left at `-1` because a melodic region has no such field, and the drum kit's records mapped one for one
(`attenuation` → `volume`, `panReverb & 0x7F` → `pan`, bit 7 → `reverb`). A source art that no program
carries maps to `-1` ("unassigned") rather than to an invented sample. `[C]` (`shell.cpp`)

`applyInstrumentPanelContext` runs at the end of `refreshFromModel` (the one place every load path ends): it
tells the pane the running output driver, and, only when a song came from an FF8/FF9 import, replaces the
pane's model with the source model. `refreshFromModel` clears the source set for any other driver, so opening
an FF7 song after an FF8 import cannot leave the tab describing the previous document. A driver change
re-tells the pane (`onDriverChange`). `[C]` (`shell.cpp`)

`--selftest-ui` prints the pane's own readbacks — `instruments standard:` (the map rows and the running
driver's destination rows) and `instruments envelope:` (the preview) — and `summary()` carries the LAYOUT
facts the rework is judged by: the strip count and height, the preview's x/points, `destinationsButton=`, and
`removedSections: assignedSamples / sampleDetails / envelopePane / destSection`, each counted by searching the
pane's labels for the section headings. A section that was supposed to disappear but is still on screen, or a
strip list that stopped filling, therefore shows up in the report rather than only in a screenshot. `[C]`
(`instrument_panel.cpp` `summary`, `instrumentMapSummary`; `shell.cpp` `--selftest-ui`) The modal has its own
headless path: `--shot-dialog instdest` builds the real dialog, and `summary()` prints its target/output/table
rows for a check.

---

## 81.5 Verification

### 81.5.1 What the tests prove

**`tests/instrument_standard.cpp`** — fixture-free, 13 sections. Guarding the table and the value rules both
the pane and the bake read. `[C]` (the file states each check's purpose; line references are to it)

| section | proves |
|---|---|
| `testEveryDriverAnswers` | every registry driver has a profile, ids match, an unknown id answers nullptr |
| `testFf7IsTheOnlyWritableStream` | `defaultInstrumentProfile()` is the registry's default driver; only it sets `streamWritable` |
| `testFf8AndFf9CarryTheStandardNatively` | FF8/FF9 drums are native on all eight effects with named carriers; melodic volume/envelope/key-split native; melodic pan/reverb `Unsupported` natively and baked |
| `testFf7DrumsAreInstruments` | FF7 kit volume/pan are `SequenceInstrument` natively, reverb is `Unsupported` natively and baked, melodic FF7 has no native home for any of the three |
| `testSnesAndNesCommands` | FF5 pan carrier is `$D4 Pan`, FF6 volume `$C4 Volume`, 2A03 pan/reverb `Unsupported`, a described-but-unwritable stream |
| `testFf4GainExplanation` | FF4's attack/sustain-rate/sustain-mode are `Unsupported` but carry a GAIN-envelope explanation naming the `$DC` software volume programs, its release row names GainRelease, and no other driver's Unsupported row carries one |
| `testKeySplitAgreesWithTheRegistryFlag` | the table's key-split storage equals the registry's `multisample` for every driver |
| `testPlanAndKeys` | `planInstrumentEffects` keeps the effect order and the kind; every name/storage word is a catalogue key |
| `testVolumeGainLaw` | 0 ⇒ 1.0, 64 ⇒ 0.5, 127 ⇒ 127/128; negative and out-of-range bytes clamp rather than wrap |
| `testRegionLookup` | inclusive bounds, reversed pair still covers, a gap has no region, first match wins on overlap |
| `testDrumRecordLookup` | written-key lookup with gaps; FF7's `24 + key % 12` (36→24, 38→26, 95→35) |
| `testEffectValuesForNote` | region values resolve; a key outside the map gets the neutral answer; a drum note resolves through the kit |
| `testComposeEnvelope` | the region-over-articulation ADSR composition the preview draws: attack rate + shape flag from the region, decay/sustain level/release mode from the articulation, sustain mode 7 ⇒ both ADSR2 bits, mode 3 ⇒ the decreasing bit |
| `testManifestCarriesTheStandard` | region and drum fields round-trip through `writeManifest`/`parseManifest`; an instrument with no map writes no map lines |
| `testManifestKeepsOldFilesWorking` | a pre-existing manifest still loads; a bad record value is reported and the rest applies |

**`tests/instrument_bake.cpp`** — fixture-free, 12 sections over a synthetic `Sequence` + `InstrumentModel`.
It asserts the **exact emitted command sequence** (opcode/operand signature and ticks), not merely that an
event appeared, because a wrong operand width would desynchronise every reader of the stream while still
encoding and still playing. `[C]`

| section | proves |
|---|---|
| `testVolumeLaw` | 0 ⇒ unity, `raw/128` rounding (100×127/128 → 99, 127 → 126, 64 → 32), an unknown base `-1` reads as 127 and is still scaled, negative/oversized bytes clamp; agrees with `instrumentVolumeGain` on every 0..127 pair and always returns a legal operand |
| `testVolumeWriterDedupsAndRestores` | a region attenuates once (127→99) and an unchanged one writes nothing; a unity region **restores** the sequence's own volume (100) rather than compounding from the bake's last write; an absorbed and an unknown base both behave |
| `testTickArgumentAndOptionalStats` | the explicit `tick` argument owns the events' tick (not `InstrumentBakeNote::tick`); a null stats pointer still writes events and updates the state |
| `testPanReverbInheritAndOverride` | pan then reverb in that order; `-1` inherits and writes nothing (counted); repeats dedupe; reverb-off/on are `0xC3`/`0xC2` with no operand |
| `testEnvelopeFieldByField` | the first envelope writes `0xAD`/`0xB7`/`0xB1`/`0xBB`/`0xB2`; a release-only change writes only `0xB2`, an attack-shape change only `0xB7` (4), a rate change only `0xAD` (low 7 bits); `hasEnvelope == false` writes nothing |
| `testNativeUnsupportedAndDrumRows` | on FF8 the native volume/envelope write nothing while melodic pan still bakes; an all-native note is counted native; the 2A03's six unsupported effects are counted and write nothing; the FF7 drum column bakes the whole record (`A3 AA C3 AD B7 B1 BB B2`) |
| `testCanBakeFor` | the build's own stream is bakeable; every other driver is refused; `canBakeFor(ff8) == false`; a writable profile naming no registry driver is refused |
| `testRefusalsWriteNothing` | FF8 profile, a non-AKAO `Sequence::driver`, and an empty model each return a diagnostic, count nothing, and leave the sequence unchanged (compared by the test's canonical sequence shape) |
| `testBakeSyntheticTwoTrackSequence` | the whole stream on a two-track sequence: commands land **before their note and after the `0xA1`**, carry the note's tick, dedupe repeats, restore a unity region, skip an instrument with no map, leave the note's own fields untouched, claim no byte offset, and leave the `0xEC` drum track untouched (counted once) |
| `testDrumModeIsStateNotTrackWide` | `0xEC`/`0xED` is a state: only the notes inside the span are the driver's kit, melodic notes outside still bake |
| `testProgramChangeNoAttackSelectsTheProgram` | a note after `0xF2` resolves through the program `0xF2` selects |
| `testResetAdsrInvalidatesTheEnvelopeMemory` | `0xB3 ResetAdsr` makes the next note rewrite the envelope (volume/pan/reverb stay deduped, since the reset does not touch them) |

**`tests/ff8_import.cpp` / `tests/ff9_import.cpp` additions** — the source instrument set, against both a
synthetic image and the real fixtures. `[C]`

* **synthetic images pin the exposure's shape exactly**: FF8 `[1b]` (`tests/ff8_import.cpp:370-459`) and
  FF9 `[6]` (`tests/ff9_import.cpp:651-746`) build the smallest image that parses and assert slot row 0's
  two regions byte for byte, direct-art row `100+art`, kit row 300 (`drumKit`, no regions), and every drum
  record's eight bytes; FF8 additionally cross-checks the new `sourceInstruments.drums` against the older
  `Ff8Import::drums` table;
* **every document's source set is shape-checked**: the kit row exists exactly when the kit table does, the
  drum table is index-keyed, every instrument row appears with the same program, and FF9 also compares
  aggregated regions and real (non-zero) records against the **independent census** (`Ff9SampleCensus`, a
  second parser of the same image);
* **measured values are pinned on real fixtures**: FF8 `[12]` (`tests/ff8_import.cpp:1153-1280`): 102 Balamb
  Garden exposes its 7 used slots / 31 key-split regions, 2 direct-art rows (including the directly-played
  art 80, docs/62 A11) and **no** drum set (docs/62 §11.3); 908/912 Choir Chant exposes a 63-record kit with
  the 16 used records naming arts 64..79 and used keys inside the docs/79-measured 36..62 range. FF9: 105
  Vivi's Theme and 106 Feel My Blade are checked against the census, 106's kit is the measured 82 records
  with the keys 36/38/54/59/80/81 present (docs/72 §4), and the two 32-art documents (`119 Fanfare`,
  `209 Ukulele de Chocobo`) prove the absolute-id rule survives exposure.

**The envelope-bake sections (`[15]`/`[15b]` FF8, `[16]` FF9)** are fixture-gated and self-contained (no
external oracle). `[C]`

* a **cluster** is the five commands the bake writes between the `0xA1` and the note; the sections assert one
  cluster per baked program change, five commands per cluster, and that composing each cluster over the
  articulation's three non-sequence digits reproduces the program's ADSR1/ADSR2 exactly. A revert of
  `hasEnvelope` writes no commands and fails every field comparison;
* each cluster is then **attributed to the source record that selected it** — a slot's region through
  `sourceInstruments`, a drum record through `sourceInstruments.drums`, a direct art through the exposed
  art base — and compared against that record composed over the art base with the composition written out
  independently in the test. FF8: 102 (region **and** direct-art paths) and 908 (drum-only). FF9: 105 and 131
  (region + drum) and 416 (region + direct-art, the 296-note direct-art case);
* the **arranged one-sample rule** (`[10]` FF8, `[14]`/`[17]` FF9): for 102, 105 and 412, a mapping and the
  empty-mapping headless demo path each rewrite every program of one `programRow` to the **same** host
  program, every operand is `<= 127` and inside the host bank, only A1 operands change, and
  `arrangeFf8BankOnFf7`/`arrangeFf9BankOnFf7` returns the host bank with byte-identical samples and
  articulations (only the program map differs).

### 81.5.2 The commands

The workspace's own battery is `tools/verify_checks.ps1`; the song argument is load-bearing for
`--selftest-ui` because the instrument-standard readback is printed only while a song is loaded (the pane's
checks sit inside the `hasSong()` block, `shell.cpp:6377-6403`). `[C]`

```
cmake --build build-ui --parallel
ctest --test-dir build-ui --output-on-failure -j 4
pwsh -File tools\verify_checks.ps1 -Song "FF8PSF\FF8 104 Don't Be Afraid.minipsf"
build-ui\ui\akseq-qt.exe "FF8PSF\FF8 104 Don't Be Afraid.minipsf" --selftest-ui
build-ui\ui\akseq-qt.exe "FF8PSF\FF8 104 Don't Be Afraid.minipsf" --ui-strings --locale en
build-ui\ui\akseq-qt.exe "FF8PSF\FF8 104 Don't Be Afraid.minipsf" --ui-strings --locale ja
build-ui\ui\akseq-qt.exe "FF8PSF\FF8 104 Don't Be Afraid.minipsf" --screenshot scratch\81-ff8.png --exit-after 7000
build-ui\ui\akseq-qt.exe "FF9PSF\106 Feel My Blade.psf" --screenshot scratch\81-ff9.png --exit-after 7000
```

`ctest` must run the **whole** list `ctest -N --test-dir build-ui` prints — `instrument_standard` and
`instrument_bake` are the two this document adds; a count is a snapshot, not the contract (AGENTS.md §7).

The two screenshots must be **looked at**, per the workspace rule: the KEY MAP and EFFECT DESTINATIONS
sections are layout claims, and the `instruments standard:` line in `--selftest-ui` reports the tables'
**content** (the map mode and row count, the destination rows and storage words, and the application verdict)
but not that they are legible or unclipped. `[C]` (docs/19; AGENTS.md §6)

### 81.5.3 Evidence

**Round of 2026-10-18, `build-ui` (Release/Ninja), the tree this document describes.** All commands were run
from the repository root.

* `cmake --build build-ui --parallel` — clean; the UI target is `/W4 /permissive- /WX` and emitted no warning,
  and `core` emitted none under `/W4 /we4062`.
* `ctest --test-dir build-ui --output-on-failure -j 4` — **97/97 passed, 0 failed** (the whole `ctest -N`
  list, run again after the 2026-10-18 key-map rework and its second pass). The two tests this round adds:
  `instrument_standard` — **230 checks, 0 failures** (including the new `testComposeEnvelope` section that
  pins the region-over-articulation ADSR composition the preview draws, and `testFf4GainExplanation`, which
  pins FF4's GAIN/`$DC` explanation in the destination table); `instrument_bake` —
  **353 checks, 0 failures** (the bake suite was additionally mutation-checked by its author against six
  deliberately broken implementations, each caught).
* `ff8_import` — **246 checks, 0 failures**, fixtures present; the new `[13]`, `[14]`, `[14b]` sections assert
  on real documents that the baked defaults reach the converted model: 104a's `0xBC` record reaches the
  stream as `AA 0x3C` **on the hit's own tick, before the note**; 110's dry record writes a `C3` before its
  hit; 908's all-centre kit writes level but **no** off-centre pan (the negative control).
* `ff9_import` — **1839 checks, 0 failures**; its new `[7]` section derives the expected pans/attenuation
  from the source kit and asserts the converted stream carries them before the hit (106 Feel My Blade:
  **58 volume, 5 pan, 5 reverb events**, 3 off-centre pan values expected and found).
* `tools\selftests_all.ps1 -BuildDir build-ui` — **10 run, 0 failed, 0 skipped**, including
  `--ui-strings --locale en` and `--locale ja` both resolved.
* `tools\verify_checks.ps1 -Song "FF8PSF\FF8 104 Don't Be Afraid.minipsf"` — **OVERALL: PASS** (after the
  rework: `selftest-ui exit=0 FAIL=0`, `ui-strings` 65/65 in both locales). The loaded FF8 document's report
  reads `instruments=12 samples=25 … mapKind=regions strips=12 … dest driver="ff7" application=importBake`,
  and the key map line carries the keyboard's rework evidence: `sampleColours=88 numbersBottomGap=6
  numberedKeys=88` — every key painted its sample colour and the numbers sit 6px above the key's bottom edge
  (2px inset + 3px band + 1 clear row), which is the bottom-alignment claim measured rather than asserted.
* **Screenshots, looked at** (`--rail 3` is the Instruments tab), from `akseq-qt.exe`:
  * `scratch/shots/instrument-strips.png` and `-ja.png` — an FF8 song's real instruments as **horizontal strips**:
    SAMPLE first (`016` in the sample's own colour), LOW KEY / HIGH KEY text fields, the six knobs with
    readable values, the REVERB switch showing `INHERIT` for a melodic region, the ENVELOPE preview beside
    them (a real curve with 28,977 generator points), the keyboard above with bottom-aligned coloured
    numbers, and the destination modal's button in the map heading. The Japanese run shows every new word
    translated (`サンプル`, `最低鍵`, `エンベロープ`, `継承`, `エフェクトの格納先...`), so the retranslate
    path is real.
  * `scratch/shots/instrument-ff7.png` — an FF7 instrument with no map: the hint sentence
    "no key map: the assigned samples cover the whole keyboard. ADD REGION starts one." and the
    whole-keyboard sample colour (`#0`) on every key.
  * `scratch/shots/instdest.png` — the **EFFECT DESTINATIONS modal** (`--shot-dialog instdest`), the real dialog: the
    OUTPUT DRIVER line, the TARGET DRIVER picker and all eight EFFECT/STORAGE/CARRIER rows plus the
    APPLICATION sentence, with the Close button.
  **The strips' first render was defective and is recorded here rather than quietly fixed**: the knob values
  were crossed by the pointer (the pointer reached too far into the knob), the sample/REMOVE controls were
  clipped at the pane's right edge, and the key bed stretched into a tall empty box because it was the only
  expanding widget in the column. The fixes (a shorter pointer + centred value on the 40px strip knob,
  narrower strip columns with a scrolling fallback, a fixed vertical policy plus a bottom stretch) are what
  the final screenshots show; each was caught by opening the image, not by any check — which is why
  §81.5.2's screenshot step is not optional. The `summary()` readback also had a wiring error — it compared
  the hidden sample view's stale y and called the correct layout "FAIL: panes out of order" — now fixed to
  check only the visible panes, and the preview's x is compared against the strips' x.
* **Second pass, same day** (the user's follow-up: MIDI PRG#/NOTE on the header lines, no knob background
  fill, more border contrast, the step buttons, wider strips / larger envelope, centred header captions, and
  the FF4 GAIN explanation). Evidence: `scratch/shots/instrument-strips4.png` and `-ja.png` (FF8) — the two-line
  header (NAME + MIDI PRG#, SOURCE + NOTE), knobs without the raised disc so the row colour shows through,
  the strip column ending after REVERB, the 300px envelope preview with its curve and the blank space below,
  the step triangles painted by `ValueSpin` with the digits visible beside them, and the Japanese run showing
  `MIDI プログラム#` / `ノート` translated; `scratch/shots/instrument-ff73.png` (FF7, no map); `scratch/shots/instdest-ff4.png`
  — the FF4 destination table with ATTACK/SUSTAIN RATE/SUSTAIN MODE explaining the GAIN envelope and `$DC`
  software volume programs, RELEASE saying `$DD GainRelease (switches the voice to GAIN decay)`. `verify_checks`
  still reports OVERALL PASS, `selftest-ui` FAIL=0, `ui-strings` 65/65 both locales, and the pane's readback
  now shows `stripsX=0 previewX=720 … preview points=28977`.
  **A defect this pass caught by looking**: the first attempt at the custom step buttons subclassed
  `QSpinBox` and turned its native buttons off; the fields then rendered their boxes and arrows but **no
  digits** (the value text was not painted at all), which the screenshot showed and no test would have. It
  was replaced with `ValueSpin` (a line edit that paints the buttons and keeps the text), which is what the
  final screenshots show.
* **Not claimed:** the FF9 driver measurement cited in §81.6.1 is docs/79 §79.14, measured by a separate
  round on its own traces; this round verified only that the FF8/FF9 *importers* bake the values the record
  data carries, not that in-app playback reproduces the driver's exact mix (it does not claim to: §81.3.5).
* `tools\package_dist.ps1 -BuildDir build-ui` — **PACKAGED**; the rebuilt `dist\8Cetra\8Cetra.exe` is the
  binary the screenshots above were taken from (same build tree, same timestamp family).

**Round of 2026-10-18 (the envelope bake).** Everything below was measured on this tree; the export/trace
work used the `build-ui` binaries from the round's shared build (the app binary belongs to the PSF-export
track and was not rebuilt by this change; only `ff8_import`/`ff9_import` were rebuilt to verify it).

* **The import reports now carry the envelope count.** `psfinfo --ff8-import` / `--ff9-import` print
  `baked instrument defaults into the stream: N volume, N pan, N reverb, N envelope event(s)`:
  `[M]`

  | document | program changes | volume | pan | reverb | **envelope** |
  |---|---|---|---|---|---|
  | FF8 102 Balamb Garden | 153 | 10 | 0 | 0 | **765** = 5 x 153 |
  | FF8 104a Don't Be Afraid | 455 | 8 | 2 | 1 | **2275** = 5 x 455 |
  | FF8 908 Choir Chant (drum-only) | 16 | 1 | 1 | 0 | **80** = 5 x 16 |
  | FF9 105 Vivi's Theme | 452 | 189 | 7 | 7 | **2267** = 5 x 452 + 7 |
  | FF9 131 Zidane's Theme | 1592 | 60 | 5 | 5 | **7960** = 5 x 1592 |
  | FF9 205 Hunter's Chance | 1745 | 260 | 195 | 7 | **8725** = 5 x 1745 |
  | FF9 409 You're Not Alone! | 681 | 450 | 6 | 165 | **3406** = 5 x 681 + 1 |
  | FF9 412 Assault of the White Dragons | 1468 | 89 | 5 | 5 | **7340** = 5 x 1468 |
  | FF9 416 Final Battle (296 direct-art notes) | 380 | 36 | 0 | 0 | **1911** = 5 x 380 + 11 |

  The five commands per writable field group are `0xAD`/`0xB7`/`0xB1`/`0xBB`/`0xB2`; the `+7`/`+1`/`+11` are
  the extra single-field rewrites a SOURCE `0xAD`/`0xB1`/... command forces in 105/409/416 (the bake tracks
  those commands so its dedupe sees the stream's real value, §81.4.2). The counts span every source track
  the import walked, including the ones consolidation later dropped.
* **Fixture tests.** `tests/ff8_import.cpp` — **274 checks, 0 failures**; `tests/ff9_import.cpp` — **2413
  checks, 0 failures** (the full `ctest` is the round's final gate; these two are the suites this change
  extends). The new sections, on the real fixtures: `[15]` FF8 102's **150 region clusters + 2 direct-art
  clusters** (the 42 direct-art notes share two programs) plus `[15b]` 908's **16 drum clusters**, and FF9
  `[16]` 105 (345 region / 107 drum), 131 (1341 region / 244 drum) and 416 (165 region / 215 direct) — **every
  cluster equals the source record composed over its art base, 0 mismatched, 0 unattributed**; a revert of
  `hasEnvelope` writes no commands and fails the per-field comparison. `[10]`/`[14]`/`[17]` check the arranged
  one-sample rule (see below). `[C]`
* **The ADSR reached the exported files, traced through the real FF7 driver.** 16 distinct exports
  (converted and arranged) of the nine documents were written with `--export-psf` and traced with
  `tools\psf_trace.ps1 -Seconds 15 -RequireAkao` — every file reported **`akaoDetected=1
  driverType=1`** (the real FF7 MIPS driver). For the first 30 key-ons per file (16 for the 3.2 s 908),
  comparing the traced `ADSR1`/`ADSR2` with the exported sequence plus its bank (`scratch\bake\
  verify_adsr_trace.py`, which re-implements the Player's field edits and `adsrFromFields` independently):
  `[M]`

  | export | mode | compared | **five baked digits match** | full pair | host preset (negative control) |
  |---|---|---|---|---|---|
  | FF8 102 | converted | 30 | **30/30** | 30/30 | 30/30 (bank == source) |
  | FF8 102 | arranged | 30 | **30/30** | 30/30 | **0/30** |
  | FF8 104a | converted | 30 | **30/30** | 23/30 (7 = release-mode bit only) | 23/30 |
  | FF8 104a | arranged | 30 | **30/30** | 30/30 | **0/30** |
  | FF8 908 | converted | 16 | **16/16** | 16/16 | 16/16 |
  | FF8 908 | arranged | 16 | **16/16** | 16/16 | **0/16** |
  | FF9 105 | converted | 30 | **30/30** | 30/30 | 30/30 |
  | FF9 105 | arranged | 30 | **30/30** | 30/30 | **0/30** |
  | FF9 131 | converted | 30 | **30/30** | 30/30 | 30/30 |
  | FF9 205 | arranged | 30 | **30/30** | 30/30 | **0/30** |
  | FF9 409 | converted | 30 | **30/30** | 30/30 | 30/30 |
  | FF9 409 | arranged | 30 | **30/30** | 30/30 | **0/30** |
  | FF9 412 | converted | 30 | **30/30** | 30/30 | 30/30 |
  | FF9 412 | arranged | 30 | **30/30** | 30/30 | **0/30** |
  | FF9 416 | converted | 30 | **30/30** | 30/30 | 30/30 |
  | FF9 416 | arranged | 30 | **30/30** | 30/30 | **0/30** |

  The "five baked digits" are `ADSR1` bits 8..15 (attack rate + shape) and `ADSR2` bits 0..4/6..12/14..15
  (release rate, sustain rate, sustain mode) — exactly what the bake writes. The **host preset** column is
  the articulation's own register before the sequence's envelope commands: on every arranged export it is
  **0/30**, i.e. the traced register is the SOURCE's five digits, not the host program's — the bake, not the
  mapping, is what an arranged instrument's envelope comes from. The one full-pair difference (104a, 7
  notes, all `ADSR2` bit 5) is NOT a baked digit: the real FF7 driver never programs bit 5 in these traces
  (0 of 9,214 musical key-ons across the 16 traced exports) while our reader sees the record's release-mode
  byte — a bank/real-driver property that predates this round, reported rather than folded in. A 15 s trace
  also carries 24 power-on/reset key-ons with `(0,0)` registers in every file; they are counted and skipped.
* **One instrument = one sample, at the export level.** With the headless arrange mapping (empty, the
  `AKSEQ_*_ARRANGE_DEMO` path), the written sequence's distinct `0xA1` operands collapse from one per baked
  program to one per INSTRUMENT: `[M]`

  | export | converted distinct programs | arranged distinct host programs | instruments used | max operand |
  |---|---|---|---|---|
  | FF8 102 | 26 | **9** | 7 slots + 2 direct-art rows | 25 |
  | FF9 105 | 32 | **9** | 9 slots (drum kit row included) | 31 |
  | FF9 412 | 44 | **12** | 12 rows | 32 |

  The 152/452/1468 `0xA1` events are unchanged in count — only their operands change — which is the check
  `[10]`/`[14]`/`[17]` pins: every program of one `programRow` takes the SAME host program, every operand is
  `<= 127` and inside the host bank, and only `A1` operands differ from the converted sequence (no note, no
  effect, therefore no sample-selecting data). The arranged bank is the host bank byte for byte (samples,
  articulations and SPU destination identical; only the program map differs).
* **Not claimed / not measured this round:** the arranged trace for FF9 131 and the converted trace for FF9
  205 were not produced before the app binary was handed to the export track (the app is not rebuilt here,
  by agreement, so that only one builder touches `build-ui`); their import counts and their unit tests are
  in the tables above, and the 105/412 arranged + 131/205 converted traces cover both modes of both drivers.
  The release-mode observation above is a real-driver/bank-writer property, not a bake field; closing it
  belongs to the bank writer, not to §81.3.
* **Where the scratch evidence lives:** `scratch\bake\export\` (the PSFs), `scratch\bake\traces\` (the JSONL
  traces), `scratch\bake\reports\` (the per-file JSON), and the read-only probes
  `scratch\bake\verify_adsr_trace.py`, `one_sample_evidence.py`. Scratch is untracked/ignored and never
  committed, as the workspace rules require.

---

## 81.6 Open items and known limits

1. **FF9 is confirmed at its own driver, with one residual `[U]`.** docs/79 §79.14 measures that FF9's
   driver consumes the record's `+6`/`+7` exactly as FF8's does (1013/1013 drum key-ons, both channel
   volumes reproduced, EON = bit 7; 1607 melodic notes through the region-volume sink), and that FF9's pan
   law is FF8's table (190/190 union entries equal). So the profile's FF9 rows are measured, not inferred
   from the layout. What remains `[U]` is the **exact drum pitch law**: record `+1` reaches the pitch
   calculator, but the cent-level result was not re-derived (docs/79 §79.14.10 item 1), and the exact
   `player+0x5E` pan-bias behaviour (item 2 there) is unmeasured. `[U]`
2. **~~No native FF8/FF9 output driver.~~ (SUPERSEDED 2026-12-20 — docs/247.)** FF8 (VERSION_3_1 MiniPSF
   overlay) and FF9 (self-contained VERSION_3_2 PSF) each have a registered writable output writer since the
   output-driver round. The instrument tab now says "this build has its own … output encoder" for them. What
   remains true is narrower: `canBakeFor` still only inserts AKAO VERSION_1_0 bytes, so the FF7-model bake
   refuses FF8/FF9 rather than writing FF7 bytes under their names; the destination modal's verdict no
   longer uses that test.
3. **FF7 kit extraction from a loaded song is not wired into the model or the tab.** The `0xEC` kit records
   can be read (`player.cpp:284-308`) and the model type can hold them, but nothing populates
   `Instrument::drumRecords` from a decoded FF7 sequence, so the tab cannot yet edit an FF7 kit. When that
   lands, the attenuation scale needs reconciling: FF7 stores `u16 0..127*128` while the model field is the
   FF8/FF9 `0..127` byte; docs/79 §79.7.3 records the exact map (`atten16 = atten8 × 127` reproduces
   `atten8/128` under the Player's `/(127*128)` formula).
4. **The bake has no in-app caller yet.** `bakeInstrumentModel` exists and is documented as the
   decoded-sequence path, but at the time of writing no UI action calls it; the pane deliberately reports
   rather than bakes. The importers call `appendInstrumentEffectEvents` directly. When a UI caller is added,
   it must snapshot for undo (the bake mutates the `Sequence`).
5. **Attenuation is a state approximation.** The `A3` operand is track volume, not a per-voice gain: it is
   applied from the note onward, not to one voice, and two records of the same key cannot overlap with
   different attenuations. The FF8 driver's per-voice multiply (`SPU VOL = (cachedVol * raw) >> 7`) cannot
   be reproduced through FF7's stream.
6. **Pan and reverb precision.** The FF7 pan law is linear against FF8's equal-power table (balance
   direction and centre exact, curve off-centre not; ~2.5 dB at strong pans per docs/79 §79.7.2), and
   reverb-on becomes a per-track `C2`/`C3` send, so a kit mixing wet and dry records loses per-record
   precision — for a dedicated drum track the last record at a tick sets the track's send.
7. **`InstrumentEnvelope::attack`'s stated range is narrower than the writer accepts.** The header comment
   says "0..127; bit 7 is the exponential-attack flag" (which cannot both hold: 0..127 excludes bit 7), while
   the writer clamps the field to 0..255 and splits bit 7 into the `0xB7` operand. The measured FF8 corpus
   never sets bit 7 (region attack values are 0,24,43,44,48,51,52,53,58), so the flag path is implemented
   but unmeasured; the header wording and the writer should be reconciled in one place.
8. **The manifest's five-part keys are additive, not back-ported.** An older build opening a manifest with
   them ignores them (the parser's tolerance contract), so an edit is not lost on disk, but it is invisible
   to a build that predates the map. A future manifest version should say so explicitly.
9. **The FF8/FF9 source exposure is duplicated by design.** `instrumentRows` (the projection onto the
   synthesized bank, used by the mapping modal) and `sourceInstruments` (the undigested source shape) are
   built from the same parse and can be cross-checked; the tests do exactly that (every instrument row must
   appear in the source set with the same program). Keeping both is deliberate (docs/68 §68.5 needs the
   projection; a future output driver needs the source), but a change to one must be checked against the
   other.
10. **~~FF4/FF5/FF6 command rows are declarations, not writers.~~ (SUPERSEDED 2026-12-20 — docs/247.)**
    FF4, FF5, FF6, CT, RD, the SD2/Suzuki/Lufia/N-SPC families and N64/IT/FFX all have registered output
    writers now. The carriers are their own commands/fields; the modal's APPLICATION word is "encoded".
    `streamWritable=false` only says the FF7-model instrument-bake opcodes cannot be written into them.
11. **The converter bake is complete for every field the model carries, and exact in convert-original.** A
    converted FF8/FF9 song inherits every limitation in items 5-6 (the record defaults become track state in
    the FF7 stream). The instrument **envelope is now baked on every note path** (§81.4.2): convert-original is
    exact — the synthesized articulation already carries the composed register, and the sequence overrides it
    with the identical five values, so the traced ADSR1/ADSR2 is unchanged — while **arranged** to a host FF7
    bank the source survives for attack rate/shape, sustain rate/mode and release rate, and the three digits
    the model has no field for (decay rate, sustain level, release mode) are the HOST articulation's (§81.3.7).
    An edit made in the tab's record editor reaches the converted stream for the four modelled bytes (it did
    not before when `hasEnvelope` was false), and the arranged path now carries its own ADSR instead of
    inheriting whichever host program the note was mapped to.
12. **Arranged mode: one instrument = one host program, and the host bank is untouched.** The user's rule —
    *"multi-sample changes for instruments like the strings for example should be treated as one sample and
    samples shouldn't be changed"* — is implemented by `arrangeFf8SequenceOnFf7`/`arrangeFf9SequenceOnFf7`:
    only `0xA1` operands are rewritten, **every baked program of one instrument row** (a slot's key-split
    regions, a direct art, the drum kit) lands on the **same host program**, and a row the user left unmapped
    falls back to that row's **representative** program (the first program baked for the row — the one the
    modal auditions) rather than to each program's own number. The bank an arranged song plays and exports is
    the **host FF7 bank unchanged** (`arrangedOnHostBank_`, empty `psfBankRewrite`): the arrangement
    synthesizes no sample, no articulation and no program table. The drum kit is one row (300), so a kit's
    records are one host program too — the kit is one instrument in the model. Tested by
    `tests/ff8_import.cpp` [10] and `tests/ff9_import.cpp` [14]/[17] on 102 Balamb Garden, 105 Vivi's Theme and
    412 Assault of the White Dragons: same-row collapse, legal operands, host-bank identity and "only A1
    operands change". `[C]`

### 81.6.1 Documentation that now lags the code

Named exactly, so the next round can reconcile rather than re-derive:

| document | claim | what the code now says |
|---|---|---|
| docs/12 §2 | `DrumKit` is "a Special case of Instrument with kind == drum", `program 127`, with a `keyMap note -> Sample id` | the implemented model has no separate `DrumKit` type and no "program 127": a drum **`Instrument`** carries `drumRecords` (`key`, `sample`, `relUnityKey`, `volume`, `pan`, `reverb`, envelope), and the record's key is the kit index |
| docs/12 §7.2 | the three-way split `kind` / `observedDrumUse` / track runtime `0xEC` | still exactly the implemented model (`instrument_model.h:129-133`); unchanged |
| docs/19 item 4 | "keep the data path able to express a per-key-range assignment later, but **do not build that UI yet**" | the KEY MAP section now builds it (§81.4.3); docs/19's instrument-tab requirement list predates the round and should record the addition |
| docs/77 §2 appendix | `0xB7` is "ADSR attack mode 1/5" | the shipped player composes ADSR1 bit 15 from `operand & 4` (`akao_bank.cpp:63`) and the bake writes 4/0, so the meaningful operands are 0 (linear) and 4 (exponential); the "1/5" naming is a reference-implementation label that does not describe this player |
| docs/79 §79.12 (final table row) | FF9 was "not measured this round — the user said hold off on FF9 work"; `[U] likely a similar drum-record shape (docs/72); do not assume` | **updated in the same round**: §79.12's FF9 row now carries docs/79 §79.14's measurements (record fields consumed at FF9's own driver addresses, the region volume consumed, FF9's pan law = FF8's). The only remaining `[U]` is the exact drum pitch law (§79.14.10 item 1) |
| docs/72 §11 item 1 | region volume, drum attenuation and pan/reverb "parsed but not yet mapped onto the FF7 model — same gap as FF8" | **the semantics are measured** (docs/79 §79.14, and the item now points there) and **the mapping exists**: the model carries the fields (`InstrumentRegion`/`InstrumentDrumRecord`) and both importers bake them into the converted stream (§81.4.2); the item's first sentence should be updated accordingly |
| docs/68 §68.7.4 item 4 | drum attenuation and pan/reverb byte unmapped | **no longer true of the conversion**: both importers bake the record's attenuation/pan/reverb, the region's volume and every note path's envelope into the converted FF7 stream (§81.4.2), counted as `bakedVolumeEvents`/`bakedPanEvents`/`bakedReverbEvents`/`bakedEnvelopeEvents`; that item should be updated to say so |
| docs/68 §68.5 / docs/76 §12 (arranged rule) | a row left at "no suggestion" "keeps the host's own mapping of the same number" | the code now falls back to the **row's representative program** — one host program per instrument, the user's one-sample rule (§81.6 item 12) — so that sentence should say so. The rest of both sections' arranged rule (host bank untouched, no splice) still holds |
| docs/68 §68.9 / docs/76 §12 ("what the converted stream carries") | the converted sequence is described without its baked envelope | both importers now write `0xAD/0xB7/0xB1/0xBB/0xB2` after every program change (`bakedEnvelopeEvents`, §81.4.2); those lists should add the five envelope commands and their counts |
| docs/79 §79.7.2 | options A and B are analysis, "no code" | both are now implemented in part: the model record layer (B's structure, without the Player-side per-voice path) and the bake (A); see §79.13, appended |

---

## 81.7 Sources

| source | what it establishes here |
|---|---|
| docs/62 §4.2, §5.2, §9.3 | FF8 region and drum-record layouts and measured field ranges; ADSR composition |
| docs/72 §2-§4, §7 | FF9's absolute art ids, region layout, drum-kit bounds and key rule, carried-over composition |
| docs/79 §79.2-§79.5 | the FF8 driver's consumption of `+6`/`+7`, the exact volume/pan/reverb arithmetic, the melodic path's absence of pan/reverb, per-record vs per-sample |
| docs/79 §79.14 | the FF9 driver's consumption of the same record fields at FF9's own addresses; the region volume consumed; FF9's pan law = FF8's table; the exact pitch law still open |
| docs/79 §79.7, §79.12 | the export options and their limits, and the cross-driver table of where instrument defaults live |
| docs/77 §1, §2, §3, §5 | every driver's command vocabulary and carrier bytes; the PS1 opcode appendix; the cross-driver traps |
| docs/12 §2, §7, §8 | the instrument/sample model, the melodic/drum flag, and FF7's `0xEC` 12-record kit |
| docs/68 §68.4, §68.7.4 | what the FF8 conversion already bakes and what it still drops |
| docs/19 | the instrument tab's requirement list (superseded in one item by §81.6.1) |
| `core/include/akseq/config/instrument_standard.h` / `.cpp` | the value structs, the effect/storage vocabulary, the profile table and its compile-time checks, the volume law, the driver's lookup rules |
| `core/include/akseq/config/instrument_model.h` / `.cpp` | `Instrument::regions`/`drumRecords`, `effectValuesForNote`, the five-part manifest keys |
| `core/include/akseq/codec/akao/akao_instrument_bake.h` / `.cpp` | the bake's contract, command set, dedup, the decoded-sequence walk, refusals and limits |
| `core/include/akseq/codec/akao/akao_source_instruments.h` | the importers' source instrument set |
| `tests/instrument_standard.cpp` | the driver table, volume law, lookup rules and manifest round-trip, as checks |
| `tests/ff8_import.cpp`, `tests/ff9_import.cpp` | the source exposure: synthetic-image shape, every document, and the measured fixture values (FF9 against the independent census) |
| `ui/instrument_panel.h` / `.cpp`, `ui/shell.cpp` | the KEY MAP and EFFECT DESTINATIONS sections and the FF8/FF9 source-model path |

---

## 81.8 Bottom line

FF8/FF9 instruments carry real per-instrument data — a key-split region list with volume and envelope, and a
drum table whose every key carries attenuation, pan and reverb-on. The application now models both, answers
where each effect lives for every driver it knows (and for both a melodic and a drum context), shows an
FF8/FF9 import's **actual** instruments in the instrument tab with the destination table beside them, and
bakes the values into the one stream this build writes when the target driver has no instrument-level home
for them — the FF7 `VERSION_1_0` commands, in the driver's own units, at the notes they apply to, with the
losses named. What it cannot yet do is write an FF8/FF9 stream, read an FF7 kit back into the model, or pin
FF9's exact drum pitch law; those are §81.6's items 1-3, stated rather than smoothed over.
