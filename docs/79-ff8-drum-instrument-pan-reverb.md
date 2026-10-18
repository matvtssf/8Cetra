# 79 — FF8 drum records carry per-key attenuation, pan and reverb-on (and the driver consumes all three)

**Status: research only. No product code was changed by this round.** The user's request was *"don't
fix this, only research the driver and use the PSF MCP to confirm if possible"*, so this document is
the whole deliverable: the driver arithmetic, the oracle measurement, the corpus census, the model
options and the corrections to the existing FF8 docs.

**Evidence tags.** `[D]` = read from the driver disassembly (addresses are VMAs in the flattened
FF8 base image `FF8PSF/ff8.psflib`, text VMA `0x80010000`, file offset = VMA − `0x80010000` + `0x800`;
this is the same convention as docs/64). `[M]` = measured from the PSF-SPU-Player oracle (register
tracer + `ff8_pc_trace` driver-argument trace), with the trace files and scripts named in §10 so the
result is re-derivable. `[C]` = corpus census over all 86 FF8 `.psf` documents. `[R]` = read from the
bank data. `[B]` = from a reference implementation. `[U]` = not established, listed in §9.

---

## 79.0 Answer

The user's suspicion is correct on every point that matters:

1. **The drum kit is the drum analogue of a multisample instrument.** It is a key-indexed table
   (`drum_set_ptr + note*8`) of 8-byte records, and the driver's drum voice-setup `0x8001B820` is the
   melodic voice-setup `0x8001B42C` with one extra 8-byte record as the region source. `[D]`
2. **Pan is a per-record default.** The record byte `+7`'s low 7 bits are stored into the track's pan
   state exactly as the sequence `AA Pan` opcode stores its operand, and take effect at note-on. `[D]`
   `[M]` 12/12, 48/48, 310/310 and 14/14 drum key-ons across four songs reproduce the pan law from the
   record byte.
3. **Reverb-on is a per-record default and it does become the voice's EON bit.** Bit 7 of `+7` ORs (or
   ANDs out) the track's bit in the player's reverb-on track mask; every tick that voice-syncs, the driver
   turns that track mask into a per-voice mask and writes it to the hardware `EON_LO/EON_HI`. `[D]`
   `[M]` 11/12 + 48/48 + 309/310 + 14/14 key-ons match (the misses are the last note of a trace, where
   the next tick's EON write is past the end of the file).
4. **Attenuation is a volume scale (`+6`), consumed through the same slot the melodic path uses for
   region volume (`track+0x10A`), and applied to *both* channels at every SPU volume write.** `[D]`
   `[M]` the driver-argument trace shows the third argument of the voice-programming call
   `0x80014FFC` is the record's `+6` byte on 12/12, 48/48, 310/310 and 14/14 drum notes — the record
   value reaches the exact site where the code multiplies the two side volumes by it.
5. **The defaults belong to the record, not the sample.** 34 (song, articulation) cases in the corpus
   name one articulation from two or more records, and 15 of those cases give the same articulation
   different pan/attenuation/pitch defaults on different keys — so they cannot live on the
   articulation/sample. `[C]`
6. **The melodic/multisample path has no per-sample pan or reverb defaults at all.** Its voice-setup
   writes only art id, SSA/LSAX, ADSR1/ADSR2 and region volume; pan comes from the sequence
   (`AA`/`AB`/`BC`-`BE`) and reverb from the sequence (`C2`/`C3`). `[D]` So the new defaults are
   **drum-only**, and a sample shared between a drum record and a melodic region must not get the
   drum default on melodic notes.

What it would take to play this back (analysis only, §79.7): the importer already parses both fields
(`Ff8Voice::attenuation`, `Ff8Voice::panReverb`) but nothing downstream consumes them, and the Player's
per-record drum model (`Player::DrumRecord`) exists only for FF7's 12-record `0xEC` kits, which neither
the FF8 image nor its conversion uses. Two honest options are given: bake the defaults as per-note
sequence events (no model change, approximate pan law), or extend the bank/Player model with a proper
FF8 drum-record layer (exact, and the prerequisite for a native FF8 output driver).

---

## 79.1 Method and fixtures

**Driver side.** Static MIPS disassembly of the flattened base image with the round's existing
tool (`scratch/ff8/driver/dis_range2.py`, capstone); store census over each voice-setup function to
prove *which* track fields a path writes (the method is the one that produced docs/64 §3.5 and §9.3).

**Oracle side.** Two tracers from the external PSF-SPU-Player checkout (read-only):

* `psf_spu_trace.exe` — every SPU register write (`w`), 60 Hz voice snapshots (`v`), control snapshots
  (`c`), open/close summary (`s`); wrapped by `tools/psf_trace.ps1`. This gives the *effect*: VOLL,
  VOLR, EON_LO/HI, KON, SSA, PITCH per voice and tick.
* `ff8_pc_trace.exe` — PC/instruction trace with a **watch list of function entry addresses**; at each
  watched call it logs the four argument registers and the return address, bracketed by `MARK` lines
  per 60 Hz frame. This gives the *cause*: the driver's own `(track, note)` for every drum hit and the
  `track+0x10A` value plus voice index passed to the SPU voice programmer.

The two traces are joined by **order**, not by frame: their frame counters drift (the PC tracer's
`MARK` index runs ~4 % ahead of the SPU tracer's `pos/735` in the same song), so each trace's key-ons /
calls are matched in chronological order and then verified by sample identity, kit record and pitch.
Script: `scratch/ff8/drums/measure.py`; it writes `measure-report.json` (per-key-on rows) and
`measure-output.txt` (the summary printed below).

**Fixtures traced (30 s each, `-RequireAkao`):**

| trace tag | document | file | what it is |
|---|---|---|---|
| `912` | **908 Choir Chant** (docs/62 document 84) | `FF8PSF/FF8 912 Choir Chant.minipsf` | drum-kit-only; 16 used records, arts 64..79, all one-shot; **the drum analogue of a drum-only instrument song** |
| `908bass` | 904 Bass Chant | `FF8PSF/FF8 908 Bass Chant.minipsf` | drum-kit-only; 8 used records; two tracks, one of them silent (volume 0) |
| `104` | 104a Don't Be Afraid (minipsf name without the letter) | `FF8PSF/FF8 104 Don't Be Afraid.minipsf` | drum + melodic mixed; the kit has exactly two records with different attenuation *and* pan (the worked example of docs/62 §5.2) |
| `110` | 110 Force Your Way | `FF8PSF/FF8 110 Force Your Way.minipsf` | drum + melodic mixed, 24 voices busy; 11 used records including **the one corpus record in these songs whose reverb bit is off** |
| `308` | 308 Odeka ke Chocobo | `FF8PSF/FF8 308 Odeka ke Chocobo.minipsf` | **has no drum kit at all** (docs/62 §5.1 lists 308 among the eight documents without a drum set); its 227 key-ons in 30 s are all melodic/direct-art. It cannot serve as a drum fixture — a useful negative result, recorded here because the brief assumed it was drum-heavy |

**Naming note.** docs/62 and the `.psf` files number the chant songs 904..908; the **`.minipsf`** copies
of the same documents are numbered 908..912. So "908 Choir Chant" in docs/62 is
`FF8 912 Choir Chant.minipsf` on disk. The two were cross-checked: the minipsf's import report is
"1 track, 16 drum notes, 16 programs, arts 64..79" and its records are the 16 all-`0xC0` records
docs/62 §11.4 describes, so the identity is not in doubt.

---

## 79.2 Q1 — the drum kit is the per-key instrument record

### 79.2.1 What the driver reads

`[D]` Drum voice-setup **`0x8001B820(track, trackMask, note)`**; the record pointer is built as
`player->drum_set_ptr + (note << 3)` (instructions `0x8001B834`-`0x8001B85C`), then the setup composes
the voice exactly like the melodic path. The **complete store list** of the function (a census of every
`sb/sh/sw` in `0x8001B820..0x8001BAA8`) is:

| store | value written | meaning |
|---|---|---|
| `0x8001B868/0x8001B878` | player masks `+0x10`, `+0x18` ORed | the classic "track is active / note sounding" bookkeeping |
| `0x8001B894` | art id → `track+0x66` | current articulation (resolved through `0x8001B400`, dormant for FF8) |
| `0x8001B8B0` | art+0 → `track+0xFC` | SPU sample start |
| `0x8001B8BC` | art+4 → `track+0x100` | SPU loop address |
| `0x8001B8E8/0x8001B908` | → `track+0x106` | ADSR1 composed from art ADSR1 + **record +2** attack |
| `0x8001B918..0x8001B9F0` | → `track+0x108` | ADSR2 composed from art ADSR2 + **record +3/+4/+5** sustain rate, sustain mode, release rate |
| `0x8001BA08` | **record +6** → `track+0x10A` | **attenuation** (the region-volume slot) |
| `0x8001BA20` | `((record +7 & 0x7F) + 0x40) << 8` → `track+0x8C` | **pan** (the track-pan slot, same encoding as `AA`) |
| `0x8001BA50` / `0x8001BA6C` | `player+0x40 \|= trackMask` / `&= ~trackMask` | **reverb-on track bit** from record +7 bit 7 |
| `0x8001BA84` | `*(u32*)(0x80077288+8) \|= 0x100` | "reverb state dirty" flag, so the EON mask is rewritten |
| (no store) | record +1 relative unity key → `a1` argument of the pitch calculator `0x8001B690` | drum played pitch (already established in docs/68 §68.7.4; re-confirmed here: 12/12, 48/48, 310/310, 14/14 matched within 1.1 cent) |

The melodic voice-setup **`0x8001B42C`** has exactly the same store list **minus the last four rows**:
it writes `+0x66`, `+0xFC`, `+0x100`, `+0x106`, `+0x108` and `+0x10A`, and nothing else. This single
comparison answers Q1 and Q4 together: the drum path *is* the melodic path with the record substituted
for the key-split region, plus three record-supplied defaults.

### 79.2.2 What that means structurally

`[D]` The kit is a **key-indexed program of 8-byte records** — i.e. the drum analogue of the
multisample instrument: a multisample instrument maps a *key range* to a region; the drum kit maps one
*exact key* (the written note) to the record, and the record plays the same role for the voice: it
names the articulation, and it supplies the voice parameters the region supplies for melodic notes
(pitch via relative unity key instead of a region tuning, and envelope rates instead of region rates),
plus three defaults the region does not have (attenuation, pan, reverb-on). The record never names a
"sample": it names the shared 128-entry articulation table `0x80073E68`, exactly like a region does.
`[D]`

The driver argument trace proves the record indexing at runtime: `0x8001B820` was called 12 times for
912, 48 for 104, 310 for 110 and 14 for 908bass, and in every one its `note` argument indexes a used
record of that song's kit; the art selected by that record's `+0` is the articulation the keyed voice
plays (`SSA` resolves to it). Zero drum setups fell outside the used-record set in these four songs.
`[M]`

---

## 79.3 Q2 — the exact driver arithmetic for attenuation, pan and reverb

### 79.3.1 Attenuation (+6) → `track+0x10A` → SPU volume scale

`[D]` The record's `+6` is stored **unsigned** into `track+0x10A` (`lbu`, `0x8001BA00`-`0x8001BA08`) —
the identical slot the melodic path fills with the region's `+7` volume byte (`0x8001B66C`-`0x8001B674`).
The SPU programmer and the per-tick flush then apply it to **both** side volumes:

* **`0x80014FFC(voice, &track+0xF4, track+0x10A)`** (called by the allocator, docs/78 §78.2.3 step 4):
  * `a2 == 0` → the cached `VOL_L/VOL_R` (`cache+0x18`, `cache+0x1A`) are written `& 0x7FFF`
    unchanged (0 means *no scaling*, i.e. ×1);
  * otherwise `SPU VOL_L = ((s16)cache[+0x18] * a2) >> 7 & 0x7FFF` and the same for `VOL_R`
    (`0x80015024`-`0x8001505C`).
* **`0x80014E50(voice, volL, volR, track+0x10A)`** (the per-tick flush used by the LFO/fade path,
  docs/64 §8.4.1): identical scaling, `(vol * a2) >> 7` for both sides (`0x80014E50`-`0x80014E94`).

So the earlier doc statement "attenuation is a volume scale, raw/128" is right (`raw/128` for raw =
0..127), but the *exact* composition is: **`SPU VOL_x = ((cachedVol_x * attenuation) >> 7) & 0x7FFF`,
with attenuation 0 meaning ×1**, and it is applied to both channels by the same multiply, once at
programming and again on every flush that rewrites a volume.

The complete amplitude chain (docs/64 §8.4.1 plus this round's corrections) is:

```
E  = track+0x46 (expression, s16; A8/A9 store operand<<7, so 127 → 16256)
V  = track+0x80 >> 8 (volume byte; A3 stores operand<<8, so 127 → 127)
M  = *(u16*)(player+0x52) & 0x7F      ; a 7-bit master scale read once per volume computation
T  = (s16)track+0xF0                  ; tremolo offset (0 unless B9/..)
G  = (((((E<<7)*V) >> 7) + T) * M) >> 7   ; E is the byte value, so (E<<7)*V>>7 = E*V
panIdx = ((track+0x8C >> 8) + (s16)track+0xF2) & 0xFF   ; pan state + pan-LFO offset
VOL_L  = (G * panLaw[panIdx])        >> 15
VOL_R  = (G * panLaw[panIdx ^ 0xFF]) >> 15
SPU VOL_x = ((VOL_x * attenuation) >> 7) & 0x7FFF      ; attenuation = track+0x10A
```

`panLaw` is the 512-byte signed-16 table at **`0x80051854`** (docs/64 §8.4.1), 256 entries; the
value at entry 128 is 17418 and the mono path uses exactly that entry. `[D]`

*Note on the region-volume slot*: for a drum track `track+0x10A` is the **record's +6**; for a melodic
track it is the **region's +7** volume. The two paths share one sink, so the melodic path's existing
"region volume" description in docs/62/64/78 is correct but for drum tracks the same field carries the
attenuation. That is the correction added to docs/78 §78.2.2/R7/R10 in §79.8.

### 79.3.2 Pan (+7 low bits) → `track+0x8C` → the 256-entry pan law

`[D]` `0x8001BA0C`-`0x8001BA20`:

```
pan7   = record[+7] & 0x7F                    ; lbu + andi 0x7F
track+0x8C = ((pan7 + 0x40) & 0xFF) << 8      ; addiu 0x40, sll 8, sh
```

That is **byte-for-byte the same encoding the sequence `AA Pan` opcode writes**:

```
0x8001C968 AA handler: track+0x8C = ((operand + 0x40) & 0xFF) << 8
```

so the record's 7-bit pan and `AA`'s 7-bit operand live in the same units: **0x00 = hard left,
0x40 = centre, 0x7F = hard right**, and the sequence's own pan is replaced by the record's pan on every
drum note (which is why a drum track's `AA` state is irrelevant — and why a song's mixer pan on a drum
track is overridden at each hit, exactly like the real game).

The pan law then maps that state to the two channel gains. The key values (table `0x80051854`,
`[R]`):

| pan position (index) | left gain `panLaw[i]` | right gain `panLaw[i ^ 0xFF]` | meaning |
|---|---|---|---|
| 0 | 0 | 0 | silence (below the usable range) |
| 64 (`pan7` 0x00) | 24576 | 0 | hard left |
| 128 (`pan7` 0x40) | 17418 | 17418 | centre; **24576²/2 ≈ 17418²** — the law is equal-power |
| 191 (`pan7` 0x7F) | 0 | 24576 | hard right |
| 192-255 | 0 | 24576 down to 0 | silent left / fading right; not reachable from a 7-bit pan byte |

The law is only defined over the 128 positions **64..191**, which is exactly the range a 7-bit pan
byte plus 0x40 spans; the outer regions degrade to silence rather than wrapping, so the index is masked
`& 0xFF` and clamped to the table, never wrapped into the opposite channel.

`[M]` The measurement: for every drum key-on the joined trace gives the pan byte, the record
attenuation and the voltage written to VOLL/VOLR. Solving the model for a single integer pregain `G`
per key-on reproduces **both** channel values exactly on 12/12 (912), 48/48 (104), 310/310 (110),
14/14 (908bass) — i.e. 384/384 drum key-ons. Examples from the traces:

* 912 key 36, record pan `0xC0` (centre, index 128): VOLL = VOLR = **6644**; `G = 12600` is the only
  pregain that produces that pair, and 12600 = `(127*100*127) >> 7` — expression 127, volume byte 100,
  master 0x7F. `[M]`
* 104 key 55, record pan `0xBC` (pan7 = 0x3C, index 124, law 17758/16588): VOLL/VOLR = **895/836**,
  ratio 1.0706 = 17758/16588 = 1.0705. The same record at a later, louder track state gives
  **3072/2870** — ratio unchanged, so pan and amplitude are independent factors. `[M]`
* 110 key 42, record pan `0xD0` (index 144, law 12994/19235): VOLL/VOLR = **1216/1801**, ratio 0.6752 =
  12994/19235 = 0.6755. `[M]`

### 79.3.3 Reverb-on (+7 bit 7) → `player+0x40` → EON

`[D]` `0x8001BA24`-`0x8001BA84`:

```
if (record[+7] & 0x80)  player+0x40 |=  trackMask    ; lb(record+7); bgez -> off path
else                    player+0x40 &= ~trackMask
*(u32*)(0x80077288 + 8) |= 0x100                     ; reverb-state-dirty flag
```

`player+0x40` is the **reverb-on track mask** (docs/64 §6.9, `C2`/`C3`). The mask is then expanded to
the hardware per-voice EON mask once per voice-sync tick:

* **`0x80016C28(outMask, altMask, bgmMask, seMask)`** (called at `0x80016978` from the voice-sync
  epilogue `0x800168F4`-`0x800169BC`): for each player, takes the player's reverb track mask and calls
  the helper **`0x80016A1C(trackArray, &outMask, trackMask, validMask)`**, which walks the track bits,
  reads `track+0xF4` (the voice index the track currently owns) and ORs `1 << voice` into the output,
  masking with the "voice is valid/owned" set. `[D]`
* The three expanded masks are written in this order: `masks[0]` (noise) via `0x80014E18` →
  `NON_LO/NON_HI` (`0x1F801D94/D96`); `masks[1]` (reverb) via **`0x80014DFC`** → **`EON_LO/EON_HI`**
  (`0x1F801D98/D9A`); `masks[2]` (pitch mod) via `0x80014E34` → `PMON_LO/PMON_HI` (`0x1F801D90/D92`).
  `[D]`
* The KON mask is written by the same epilogue through `0x80014DC4` → `KEYON_LO/HI`
  (`0x1F801D88/D8A`), after the per-voice programming — so a newly keyed drum voice's EON bit appears
  in the EON write at the *end of the same tick*. `[D]`

Result: **a drum record's reverb-on bit sets the reverb-enable (EON) bit of the voice that plays it,
for as long as that track owns that voice**, and the bit is recomputed from the current track→voice map
every tick (see §79.6.3 for the latching measurement).

`[M]` The driver-argument trace makes this a direct measurement rather than an inference: the watched
`0x80014DFC` call's 32-bit mask, compared in order with the `EON_LO/EON_HI` writes in the SPU trace,
matches on 12/12 (912), 221/221 (104), 406/406 (110), 8/8 (908bass) EON writes. And the per-record
effect is measured directly on 110: its kit has exactly one record with bit 7 clear — key 36,
`panRev 0x40` — and all 40 of key 36's key-ons have **EON = 0**, while all the other drum records'
voices have EON = 1. `[M]`

### 79.3.4 The driver-argument evidence for attenuation

`[M]` `0x80014FFC`'s third argument is `track+0x10A`, i.e. for a drum track the record's `+6` byte. The
argument trace logs it for every voice-programming call. Matching each drum setup to its track's
programming call within ±3 frames gives:

| song | drum notes | `attenArg == record+6` |
|---|---|---|
| 908 Choir Chant (`912` trace) | 12 | **12/12** (`127`) |
| 908 Bass Chant (`908bass`) | 14 | **14/14** (`127`) |
| 104a Don't Be Afraid (`104`) | 48 | **48/48** (`80` for key 55, `120` for key 72) |
| 110 Force Your Way (`110`) | 310 | **310/310** (`55`, `80`, `95`, `126`, `127` all seen) |

No drum programming call in the four songs carried a value that was not its record's `+6`.

The *numeric effect* of the multiply is measured by asking which pregain reproduces the observed
`VOL_L/VOL_R` under two hypotheses — with the attenuation factor (H1) or without it (H0, i.e. treat
attenuation as 0 = no scaling for every record):

| song | cross-record test | H1 (attenuation applied) | H0 (ignored) |
|---|---|---|---|
| 104 | record key 55 (atten 80, pan 0xBC) vs key 72 (atten 120, pan 0xC0): number of (hit, hit) pairs explainable by **one** pregain | **140 pairs**, e.g. `G = 9072/9073` = `(127*72*127)>>7` | **0 pairs** |
| 110 | key 36 (atten 95, pan 0x40) vs key 38 (atten 126, pan 0xC6) | **600 pairs**, all at `G = 15120` = `(127*120*127)>>7` | **0** |
| 110 | key 42 (atten 55, pan 0xD0) vs key 49 (atten 95, pan 0xAD) | **651 pairs** at `G = 7142/7143` | **0** |
| 110 | key 46 (atten 55) vs key 49 (atten 95) | **93 pairs** at `G = 7142/7143` | **0** |
| 912 | all 16 records are atten 127, so no cross-record test; the per-record pregain set is `12599/12600` under H1 and reproduces 12/12 hits exactly | `12600 = (127*100*127)>>7` (expression at its default 127, volume byte 100); `12599` has no such decomposition | set is `12500/12501`; neither is a `(127*V*127)>>7` product for integer V, and `12500` has no `(expr*vol*127)>>7` decomposition at all |

The specific integer coincidence is the point: `(127·72·127)>>7 = 9072` is the *only* value in the
candidate set for 104's key 72, and the key 55 hits at the same 9072 reconstruct exactly under H1; a
no-attenuation model has to move them apart. Note the limitation in §79.6.4: the absolute pregain is a
track state (volume × expression × master) that the SPU trace cannot see, so H1 can only be confirmed
to the extent that the shared-gain coincidences are not deliberate; the exact multiply is `[D]` and the
argument handed to it is `[M]`.

---

## 79.4 Q3 — per-record, not per-sample (corpus census)

Source: `scratch/ff8/drums/census.py` over `psfinfo --ff8-sample-map` for all **86** `.psf` documents
(not the 82 `.minipsf` ones — the set differs), output saved at
`scratch/ff8/drums/census-86docs.txt`. The census reproduces docs/62 §5.2 exactly (78 kits, 423 used
records, keys 36..91, reverb 389/423 = 92.0 %), which validates the parser before using it for new
claims.

**The corpus:**

| quantity | value |
|---|---|
| documents with a drum kit | 78 / 86 |
| used records (art ≠ 0) | 423; keys 36..91; 1..16 used keys per kit |
| reverb bit set | 389 / 423 (92.0 %) |
| pan byte: centre (0x40) | 252 / 423; **171 off-centre**, 37 distinct pan values |
| attenuation: value 127 | 191 / 423; the rest 40..126, 28 distinct values |
| kits with ≥1 off-centre record | **49 / 78** |
| kits with a reverb on/off mix | **29 / 78** |
| kits with any attenuation < 100 | **44 / 78** |

So the defaults are not an edge case: **63 % of the corpus's kits would pan differently, 37 % would
change their reverb behaviour, and 56 % would change level** if the records were honoured.

**Per-record, not per-sample:** 34 cases exist where one kit names the same articulation from two or
more records, and **15 of them give that articulation different relUnity/pan/attenuation settings**. A
sample cannot have two pans at once, so the defaults can only be record-level. Examples (key, art,
defaults):

| song | articulation | records |
|---|---|---|
| 406 The Castle | art 71 | key 66 relU 63 atten 127 pan 0xA8; key 68 relU 70 atten 127 pan 0xCB; key 70 relU 76 atten 127 pan 0xEE |
| 408 Maybe I'm a Lion | art 68 | key 38 relU 58 atten **100** pan 0xC0; key 40 relU 58 atten **120** pan 0xC0 (same pitch, same pan, different attenuation) |
| 408 Maybe I'm a Lion | art 66 | keys 42/46 relU 65 atten 115 pan 0xD5; key 59 relU 65 atten **100** pan 0xC0 |
| 110 Force Your Way | art 69 | key 37 relU 72 atten 127 pan 0xC0; key 38 relU **61** atten **126** pan 0xC6 |
| 203 Martial Law | art 78 | keys 38/39/40 relU 72 atten 95 pan 0xC0; key 55 relU **48** atten **127** pan **0x2D** |
| 104b Don't Be Afraid (extended intro) | art 70 | key 55 relU 72 atten 80 pan 0xBC; key 79 relU 72 atten **45** pan 0xC0 |

**Implication for our model (analysis, no code):** `defaultPan` / `reverbEnable` / `attenuation` must
be fields of a **drum record/key entry**, not of `AkaoArticulation`/`Sample`. Putting them on the
articulation would give the same art two contradictory defaults, and would leak the drum default onto
melodic notes that select the same art through an instrument region (legal in FF8: art ids 64..127 are
a shared 128-entry table, and drum records name arts 64..86 — the same ids an instrument region can
name). This is also why the census's "34 shared articulations" and docs/62 §9.6's union rule matter:
identity is the art id, but *defaults* are not part of that identity.

---

## 79.5 Q4 — the melodic/multisample path has no per-sample pan or reverb default

`[D]` The melodic voice-setup `0x8001B42C`..`0x8001B688` contains **no store** to `track+0x8C`, to
`player+0x40`, or to any reverb mask; its complete store list is `+0x66`, `+0xFC`, `+0x100`, `+0x106`,
`+0x108`, `+0x10A`. The only record-like value it takes from the region is that `+0x10A` volume byte
(region `+7`), plus the four envelope bytes (`+3`..`+6`) and the art id (`+0`). There is therefore
**no per-sample/per-region pan or reverb default anywhere in the melodic path.**

For melodic notes, pan and reverb come from the *sequence* only:

* pan: `AA Pan` / `AB PanFade` write `track+0x8C`; `BC`/`BD`/`BE`/`DF` drive the pan LFO whose offset
  `track+0xF2` is added to the pan index; `FE 17`/`FE 18` add `track+0x6A` (unused in retail). `[D]`
* reverb: `C2 ReverbOn`/`C3 ReverbOff` set/clear the track's bit in `player+0x40`, which is what the
  EON builder reads (§79.3.3). `[D]`

`[M]` The traces agree: melodic voices' EON bits vary with the *track*, not the sample. In 104's 30 s,
972 melodic key-ons end their tick with EON set 941 times and clear 30 times (34 tracks' worth of
different `C2` states over the song); in 110, 1,053 melodic key-ons split 871 set / 182 clear; in 308,
whose tracks all enable reverb, 227 / 227 set. Within one voice the bit is rewritten as ownership
changes, which is the subject of §79.6.3.

**Consequence:** the defaults this round found are **drum-only**. A conversion or player that applies
them must apply them at drum hits only; a melodic note that selects the same articulation must keep the
sequence's pan/reverb state. Our current importer's limitation ("region volume, drum attenuation and
pan/reverb byte not mapped", docs/68 §68.7.4 item 4) is therefore correctly scoped: region volume is a
melodic-path feature and drum defaults are a drum-path feature; they are different fields with
different semantics even though they share one sink in the driver.

---

## 79.6 Q5 — oracle confirmation (measured tables)

### 79.6.1 Join and classification

`[M]` For each song the two traces are joined as described in §79.1:

1. Every `0x8001B820` call is a drum note event: `(track pointer, trackMask, note)`.
2. `note` selects the kit record; the record's art id selects the articulation.
3. The next SPU key-on whose `SSA` resolves to that articulation is that note's voice; its `VOLL`,
   `VOLR`, `PITCH` and `EON` bit are the measurement.
4. The drum note's pitch must match `pitch_expected(relUnity, artUnity, artPitchRaw)`; measured
   agreement is within 1.1 cent in all four songs (12/12 + 48/48 + 310/310 + 14/14), which is also an
   independent confirmation of the docs/68 §68.7.4 drum-pitch rule.

308 was run through the same classifier and produced **zero** drum records and zero drum setups, all
227 key-ons melodic — the negative control.

### 79.6.2 Match table (all four measured songs)

`[M]` "Atten arg" = the driver's `track+0x10A` argument equals the record's `+6`; "VOL formula" = the
observed `VOL_L` *and* `VOL_R` are both reproduced exactly by §79.3.1's chain for one integer pregain;
"Pan law" is implied by the VOL formula (the L/R ratio is the pan-law pair); "EON" = the voice's EON
bit at the end of the key-on tick equals record bit 7; "EON chain" = the driver's `0x80014DFC` mask
equals the SPU `EON_LO/HI` write, matched in order; "Snapshot" = the first 60 Hz voice snapshot after
the key-on carries the same `voll/volr` side ratio.

| song | drum notes | kit records | Atten arg | VOL formula | EON vs bit7 | EON chain | Snapshot ratio |
|---|---|---|---|---|---|---|---|
| **908 Choir Chant** (`912`) | 12 | 16 used (all atten 127, pan 0xC0, reverb on) | **12/12** | **12/12** | **11/12** (1 = last note, trace ends before the next EON write) | **12/12** | **12/12** |
| **908 Bass Chant** (`908bass`) | 14 | 8 used (all 127/0xC0) | **14/14** | **14/14** | **14/14** | **8/8** | **7/7** |
| **104a Don't Be Afraid** (`104`) | 48 | 2 used (key55 80/0xBC, key72 120/0xC0) | **48/48** | **48/48** | **48/48** | **221/221** | **48/48** |
| **110 Force Your Way** (`110`) | 310 | 11 used (10 reverb-on, key36 reverb-off) | **310/310** | **310/310** | **309/310** (1 = last note) | **406/406** | **301/310** |
| **308 Odeka ke Chocobo** | 0 | **no kit at all** | — | — | — | — | — |

Totals: **384/384** drum key-ons for the attenuation argument and for the exact VOL reconstruction;
**382/384** for EON (both misses are trace-boundary, not driver behaviour); **647/647** for the
driver→SPU EON chain. The 9/310 snapshot-ratio misses in 110 are voices re-keyed between the driver
tick and the next 60 Hz snapshot in a song that keeps 19-24 voices busy; the register writes (the
authoritative values) all match.

### 79.6.3 Does EON latch per voice, or is it rewritten? Does voice reuse clear it?

**Rewritten every tick, from the current track→voice map.** `[D]` `0x80016C28` is called from the
voice-sync epilogue (`0x800168F4`-`0x800169BC`) on every tick that has voice work, reads
`player+0x40` afresh, and expands it through each track's `+0xF4`. `[M]` Measured write counts in 30 s:
EON writes / KON writes = **222/221** (104), **407/406** (110), **13/12** (912), **8/7** (908bass) —
one EON write per KON write, i.e. one per tick that keyed or flushed voices.

Consequences, all measured:

* a drum note's EON bit appears in the **same tick's** EON write, *after* the KON write (the driver
  writes voice registers, then KON, then the masks); the trace's key-on records therefore see the
  *previous* tick's EON value (12/48 of 104's drum key-ons match their record bit at note start,
  48/48 at end of tick — the direct evidence for the write order). `[M]`
* when a voice is reused by a track with a different reverb state, the bit follows the **new owner**;
  it is not sticky. In 104, 30 of 972 melodic key-ons end their tick with EON clear although every
  drum record in the song has reverb on; those are melodic tracks that never executed `C2`. `[M]`
* the only writer of `player+0x40` bits from a *record* is the drum path (`0x8001BA50`/`0x8001BA6C`);
  everything else is the sequence (`C2`/`C3`, and `CB ResetVoiceEffects`). `[D]`

### 79.6.4 What did not confirm / limitations

* **The absolute pregain is not observable.** `G` depends on the track's volume/expression state
  (`A3`/`A8`/fades) and the master scale `player+0x52 & 0x7F`; the SPU trace sees only the product.
  The attenuation multiply is therefore established by [D] and by the shared-gain cross-record tests,
  not by reading the individual factors. Both cross-record tests that *do* exist favour H1 strongly
  (0 pairs under H0), but they are not a proof of the factor's value independent of a track-state
  coincidence.
* **Track state changes between notes are normal**, so per-record intersections of the pregain are only
  non-empty where a track holds a constant volume during the window (this is why 104's key 55 shows no
  single pregain across all 41 hits — its track's volume ramps — while its 140 pairwise coincidences
  with key 72 do demonstrate the gain coincidence).
* **`player+0x52` (the 7-bit master multiplier in the gain path) was not pinned to a writer.** The
  measured pregains decompose exactly as `(expr × volume × 0x7F) >> 7`, so the runtime value for these
  songs is 0x7F, but the code that places it there was not identified (`[U]`, §79.9).
* **No record in these four songs has attenuation 0**, so the documented "0 = no scaling" branch is
  [D] only.
* **308 cannot be used as a drum fixture** (no kit) and the brief's premise that it is drum-heavy is
  wrong; the second drum-only song used here is 904 Bass Chant instead.

---

## 79.7 Q6 — what our model and Player would need (analysis, no code)

### 79.7.1 What exists today

* **Importer** (`core/src/codec/akao/akao_ff8_import.cpp`): already parses the record fully —
  `DrumRecord{art, relUnityKey, attack, sustainRate, sustainMode, releaseRate, attenuation,
  panReverb}` (`:216-217`, `:321-341`) — and copies the last two into `Ff8Voice`
  (`:1703-1711`; `akao_ff8_import.h:164-165` `int attenuation = 127; int panReverb = 0;`). Nothing
  downstream reads them: the converted song is an FF7-format sequence + bank, and `Ff8Voice` is an
  import-report structure. `Ff8Voice`'s values are the right *source*; there is no *sink*.
* **Bank model** (`core/include/akseq/play/akao_bank.h`): `AkaoArticulation` carries `spuStart`,
  `spuLoop`, `adsr`, `adsrFields`, `unityKey`, `fineTuneCents`, `storedRateHz` — **no pan, no reverb,
  no volume**. `AkaoBank` holds articulations and the sample data; it has no drum-record type.
* **Player** (`core/include/akseq/play/player.h:885`): `Player::DrumRecord{articulation, relUnityKey,
  attenuation (u16 0..127*128), pan (0..127, 64=centre), used}` and `DrumKit` of **12** records, used
  only by the FF7 `0xEC DrumOn` path. It already applies per-record attenuation as a gain scale
  (`player.cpp:2268-2271`: `atten == 0 ? 1.0 : atten/(127*128)`) and per-record pan
  (`player.cpp:2272` `pan = rec.pan`), and it has a per-track reverb send
  (`applyTrackReverbSend`, writes the chip's EON bits — `player.h` comment). **There is no per-record
  reverb flag and no way to give a voice an EON bit different from its track's send.**
* **Why the FF8 conversion does not use that path:** FF8 drum kits have up to 92 keys with arbitrary
  note→record indexing; the FF7 `0xEC` kit is 12 records indexed by `key % 12`. The FF8 importer
  therefore bakes each drum note as a program (docs/68 §68.7.4), and a baked program has no place to
  carry pan/attenuation/reverb.

### 79.7.2 Options

**Option A — bake the defaults as sequence events (no model change).**
At each drum note the converter emits, on the drum's track: `AA Pan` with the record pan; a volume
event (`A3`) scaled by `atten/128` relative to the track's current volume; and `C2`/`C3` when the
record's reverb bit differs from the track's current state. Works with today's Player (which already
handles `AA`, `A3`, `C2`, `C3`), costs ~1-4 extra bytes per drum hit, and has no model risk.
Limitations: (a) it is track state, so a drum track that also carries other material would be
affected; (b) the Player's pan law is the FF7 linear law (`player.cpp:1772-1773`: `left = pan<=64 ?
1.0 : (127-pan)/63`, `right = pan>=64 ? 1.0 : pan/64`), not FF8's equal-power table, so the
off-centre balance is approximate (direction and centre exact; up to ~2.5 dB of level error at strong
pans); (c) the reverb bit becomes the track's send, not the voice's — correct for dedicated drum
tracks, wrong if a track mixes records with different reverb bits and other voices share the track.

**Option B — extend the model with a real FF8 drum-kit layer (exact in-app playback).**
Add to the bank/import model a `DrumRecord`/`DrumKit` for VERSION_3_1, e.g.:

```
struct AkaoDrumRecord {
  std::uint16_t articulation;   // index into AkaoBank::articulations (the record's +0)
  std::uint16_t relUnityKey;    // +1: the driver's played pitch
  std::uint8_t  attackRate, sustainRate, sustainMode, releaseRate;  // +2..+5
  std::uint8_t  attenuation;    // +6: volume scale, 0 = x1, else a/128
  std::uint8_t  pan;            // +7 & 0x7F: 0x40 = centre (the AA units)
  bool          reverbEnable;   // +7 bit 7: this voice's EON bit
};
struct AkaoDrumKit { std::vector<AkaoDrumRecord> records; };
```

and give each baked drum note a `(kit, key)` identity (the importer already creates one program per
drum row; a `program → (kitIndex, recordIndex)` table is enough). The Player then, at note-on on a drum
program, applies: art from the record; `pitch = pitchFor(relUnityKey)`; gain × `atten/128`; a
**per-voice pan override** (the current pan is track-level `panOfTrack_` computed into
`voice.volumeLeft/Right` at key-on — the record pan would occupy that computation for this note only);
and a **per-voice reverb participation** — `applyTrackReverbSend` currently ORs the track's mask into
EON for every voice the track owns; it needs a per-voice "record reverb bit" input (or a per-voice
override mask) for this to be exact. This is the honest model: defaults live on the record, playback
applies them at note-on, and the melodic path is untouched. It is also the prerequisite for Option C.

**Option C — the native FF8 output driver** (the thing docs/78 is the research foundation for).
The record must reproduce `0x8001B820`'s writes: attenuation into the region-volume sink, pan into
`track+0x8C`, reverb bit into the player mask, record rates into the ADSR composition, relative unity
key into the pitch calculator. docs/78's R1-R14 checklist applies unchanged; this document adds that
R10's "region volume" is for drum tracks the record's attenuation and that pan/reverb are *also*
record-supplied (nothing in docs/78 contradicts this; §79.8 records the wording change).

**Recommendation (for the next implementation round, not this one):** Option B is the only route to
"the drums have reverb and panning" *in the app* without lying about the source; Option A is a cheap
interim if the user wants a quick audible improvement first. Option C is a separate project and should
consume the record model anyway.

### 79.7.3 What an FF7 export can and cannot express

* **FF7's articulation record (0x40 bytes) has no pan and no reverb field** — it is sample start, loop
  start, eight ADSR bytes and twelve base pitches. Per-record defaults cannot be represented there.
* **FF7's drum kit (`0xEC` DrumOn) is 12 records of 5 bytes**: articulation, relative unity key,
  attenuation (u16, 0..127*128) and pan (byte). It has **no reverb bit**, and 12 records cannot hold
  FF8's up-to-92-key kits — and FF8's kit is indexed by the written note, not `key % 12`.
* **FF7 sequences do have per-track `AA Pan` and `C2`/`C3 ReverbOn/Off`.** So the *information* can be
  baked into a converted FF7 sequence as events (Option A), but it cannot be stored as instrument data,
  and the reverb is a track-level send in FF7's driver just as in FF8's.
* Therefore the honest statement is: **an FF7 export cannot carry per-note pan/reverb as instrument
  defaults; it can bake them as track commands (pan in the FF7 pan units, reverb by toggling the track's
  send), and the in-app Player can play the FF8 defaults exactly only if it is given the record layer
  (Option B).** Attenuation is the one field that *does* exist in FF7's drum record, but only for the
  12-record `0xEC` kit; mapping FF8's byte to it (atten16 = atten8 × 127 gives the exact `a/128` scale
  under the Player's `/(127*128)` formula) is possible only if the kit fits 12 records.

### 79.7.4 What FF9 will need later (not done now, per the user)

FF9 is `VERSION_3_2`; docs/70/72 already establish that its drum kits are bounded by
`seq+4+blockSize-4` and that its keys are `pitchClass + 12*octave` with no transpose — a *different*
indexing from FF8's direct note index — and doc 72 resolves all 285 FF9 drum events. The open question
is whether FF9's 8-byte record has the same `+6` attenuation / `+7` pan+reverb fields and whether its
driver consumes them the same way. Doing that needs: the FF9 record layout check against docs/72, a
look at the FF9 drum voice-setup in the V3_2 driver (docs/70's scanner is not the voice path), and an
FF9 oracle — note that `ff8_pc_trace.exe` is **specific to the FF8 base image** (it knows FF8's VMA
map), so an FF9 equivalent would need either a new instrumented build or the register-trace-only method
used here (pan ratio + EON), which does not require the driver argument trace for the *effects* but
does for the *inputs*. Nothing in this round was done for FF9.

---

## 79.8 Corrections to the existing docs

These are the claims the driver and the traces contradict or refine. They are recorded here because
this round's write scope was `docs/79` + the index row only.

1. **docs/64 §8.4.1, pan formula.** It states
   `pan = ((track+0x8C pan) >> 8) + (track+0xF2 pan-LFO offset) + 0x80` and "*`0x80015Dxx` also adds
   `track+0x6A`*". The BGM track path (**`0x8001592C`-`0x8001593C`**) has **no `+0x80`** — the index is
   `((track+0x8C >> 8) + (s16)track+0xF2) & 0xFF`. The `+0x80` and the `+track+0x6A` occur in the
   *second copy* at **`0x80015D40`-`0x80015DB0`**, which is the per-tick update of the **extra-voice
   track array at `0x80072F70`**, called from `0x80016838` as `0x80015AC8(track, bit)` (its caller
   loads `s1 = 0x80072F70`; it is not the BGM array at `0x80070D60`). For the BGM tracks the trace
   settles the polarity: a centre record (`0xC0`) measures `VOLL == VOLR = 6644`, which is pan-law
   index 128; an extra `+0x80` on that path would have mapped it to index 0, i.e. silence — so the
   two copies genuinely differ and the `+0x80` must not be applied to the BGM formula.
   **Correct the formula; keep the `+0x80` copy labelled as the extra-voice layer.**
2. **docs/64 §6.10, "alternate volume/pan parameter path (FE 0E/0F, FE 17/18)".** The copy at
   `0x80015D40` does read `track+0xDE` (secondary volume) and add `track+0x6A`, and its
   `track+0x24 & 0x200` gate is real — but the gate **skips the pan computation and leaves
   `a0 = 0x80` (centre)** when set (`0x80015D60`-`0x80015D70`: `bnez` over the pan block with
   `addiu a0,zero,0x80` in the delay slot), i.e. bit `0x200` forces centre rather than "selects the
   alternate path". The block belongs to the extra-voice track array, not to the BGM tracks;
   whether the FE 0E/0F/17/18 commands can reach BGM tracks at all is unchanged by this round
   (`[U]`, docs/64 already says unused in retail).
3. **docs/62 §5.2, evidence tags and the pan convention.** `+6` attenuation: the VGMTrans
   `volume = raw/128` reading is **confirmed `[D]`** — the exact code is
   `(cachedVol * raw) >> 7`, raw = 0 meaning ×1 — not merely `[FROM-REFERENCE]`. `+7`: low 7 bits are
   pan in the **`AA` units (0x40 = centre, 0x00 = hard left, 0x7F = hard right)** and bit 7 is the
   voice's EON reverb-enable. The DRIVER reads all of them, so the existing row's `[FROM-REFERENCE]`
   tags should become `[D]`, and the pan column should say "0x40 = centre".
4. **docs/62 §9.3, drum composition.** The transcription is right for +2..+6, but the drum path has
   three further writes the melodic recursion does not: `track+0x10A = record[+6]` (attenuation),
   `track+0x8C = ((record[+7] & 0x7F) + 0x40) << 8` (pan) and the `player+0x40` OR/AND + dirty-`0x100`
   (reverb). Add them so the "identical except the record pointer" sentence is complete.
5. **docs/78 §78.2.2 and R7/R10, "region volume = track+0x10A".** That is the *melodic* meaning. For a
   drum track the same field is the kit record's `+6` attenuation (and the allocator's third argument
   is therefore "attenuation, not region volume" during drum hits). R7's "VOL_L/VOL_R (region-volume
   scaling when `track+0x10A != 0`)" and R10's wording become "...the region volume, or for the drum
   path the record's attenuation; the drum path additionally supplies pan and reverb-on from the same
   record".
6. **docs/68 §68.7.4 item 4.** "drum attenuation and pan/reverb byte" unmapped remains true of the
   shipped converter, but the item should now say the driver semantics are established (this document)
   and name the source fields in `Ff8Voice` (`attenuation`, `panReverb`) that carry the parsed values
   for the future mapping. docs/68 §68.7's summary can cite docs/79.
7. **This round's fixture correction:** 308 has **no drum kit** (docs/62 §5.1 already lists it among
   the eight without one); any future drum measurement should use 904/905/906/907/908 chant songs
   (`.psf` ids) / 908..912 (`.minipsf` ids) or a mixed song instead.

---

## 79.9 Open questions

1. **`[U]` `player+0x52 & 0x7F`** — the 7-bit master multiplier in the volume path. The measured
   pregains decompose exactly with 0x7F, but no writer was found (candidate stores at `0x800250CC`,
   `0x8003BA98`, `0x8004BAB4` are in the PSY-Q/library region, and `0x800250CC` stores `0x70`).
   Needs a store trace on `*(u32*)0x80074F08 + 0x52` when an FF8 output driver is built.
2. **`[U]` the block at `0x800158D0`** gated by `track+0x30 & 0x20` reads a 16-bit value at
   `track-0xC`; the pitch-to-volume side-chain flag is never set in retail, so the block is dormant
   and its operand does not affect this round's formula. Which memory it names (the previous track's
   `+0x104`?) is unresolved because the path never runs.
3. **`[U]` pan for a track that never executes `AA` nor a drum record.** The pan state is only ever
   written by `AA`/`AB`, the pan-fade tick, and the drum path; a zero state maps to pan-law index 0 =
   silence. FF8 streams appear to initialise volume/pan at tick 0 (docs/68), so this does not occur in
   the corpus; the driver-side default is not proved. The `0x8000` centre default seen at
   `0x800178B8` is inferred to belong to the extra-voice/SE layer (`0x80017xxx`), not the BGM tracks —
   `[U]`, based on its address region and its neighbouring track-offset writes.
4. **`[U]` reverb bit and `CB ResetVoiceEffects`.** `CB` calls `ReverbOff` on a track. Does a later
   drum note on that track restore its record's reverb bit? The drum path ORs/ANDs the track bit per
   note, so yes by code; no retail song exercises `CB` on a drum track in these four fixtures.
5. **`[U]` drum pan when the drum track has a pan LFO.** `BC`/`BD`/`DF` add `track+0xF2` to the pan
   index after the record pan is stored; retail has pan LFO in exactly one song (301 The Spy, docs/63),
   not measured here.
6. **`[U]` FF7 drum-kit attenuation semantics vs FF8's**: the Player's `DrumRecord` comment says
   "0..127*128 per the reference implementation"; FF8's driver uses 0..127 with `>>7`. There is a
   likely off-by-a-factor format difference between the two games' drum records that an FF7→FF8 or
   shared kit model must reconcile; not needed until a shared drum model is written.

---

## 79.10 Reproduction

Everything is under `scratch/ff8/drums/` (scratch only, not committed; fixtures are never committed).

**Traces** (30 s, `-RequireAkao`):

```
$env:Path="C:\msys64\mingw32\bin;C:\msys64\usr\bin;$env:Path"
$env:AKSEQ_SPU_CACHE="$PWD\scratch\verify\psf-cache"
$env:PSF_SPU_MCP_STATUS="$env:AKSEQ_SPU_CACHE\mcp-live.json"
pwsh -NoProfile -File tools\psf_trace.ps1 `
  -Psf "FF8PSF\FF8 912 Choir Chant.minipsf" `
  -Out "scratch\ff8\drums\traces\912_Choir_Chant-30.jsonl" -Seconds 30 -RequireAkao
# same for "FF8 104 Don't Be Afraid", "FF8 110 Force Your Way",
#           "FF8 908 Bass Chant", "FF8 308 Odeka ke Chocobo"
```

**Driver-argument traces** (external tool, read-only checkout):

```
C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\ff8_pc_trace.exe `
  "FF8PSF\FF8 912 Choir Chant.minipsf" - 30 `
  scratch\ff8\drums\watch-drums2.txt scratch\ff8\drums\traces\912-args2.txt
```

`watch-drums2.txt` = `8001B820`, `8001B42C`, `80014FFC`, `80014DC4`, `80014DFC`, `800150A8`,
`8001B690`, `8001C1A8` (one address per line). The side file is
`MARK <frame> ...` followed by `<func> <a0> <a1> <a2> <a3> <ra>` lines.

**Sample maps** (the bank truth next to each trace): `psfinfo.exe --ff8-sample-map <psf>`; the
`#drums` section is the record table (columns: key, art, relUnity, attack, sustainRate, sustainMode,
releaseRate, attenuation, panReverb; panReverb is **decimal**).

**Scripts:**

| file | what it does |
|---|---|
| `scratch/ff8/drums/analyze_drums.py` | first-pass per-song correlation (trace only): key-on → SSA → art → drum record via pitch; pan law ratio; EON check; writes `drum-analysis.json` |
| `scratch/ff8/drums/measure.py` | final measurement: joins the driver-argument trace to the register trace, prints the §79.6.2 table, attenuation H1/H0 cross-record tests, EON chain; writes `measure-report.json` + `measure-output.txt` |
| `scratch/ff8/drums/census.py` | §79.4 corpus census over `maps-psf/`; output `census-86docs.txt` |
| `scratch/ff8/drums/inspect_order.py` | dumps the write ordering around a key-on (used to establish KON-then-EON order) |
| `scratch/ff8/drums/find_eon.py` | locates the driver's mask writers and the EON-address constructions |

**Driver disassembly** was produced with the round's existing
`scratch/ff8/driver/dis_range2.py dis <lo> <hi>` (image `scratch/ff8/exe/ff8.bin`); the ranges that
matter are `0x8001B42C-0x8001B690` (melodic setup), `0x8001B820-0x8001BAA8` (drum setup),
`0x80015668-0x80015A44` (BGM per-tick update incl. the pan-law computation), `0x80014DC4-0x80014E50`
(the KON/EON/NON/PMON writers), `0x800168F4-0x800169BC` (the mask epilogue) and
`0x80016A1C`/`0x80016C28` (track-mask→voice-mask expansion), `0x80014E50`/`0x80014FFC` (the volume
programmer/flush with the attenuation multiply), `0x8001C968` (`AA Pan`), `0x80051854` (pan law).

**Trace / map artefacts referenced above:**

```
scratch/ff8/drums/traces/912_Choir_Chant-30.jsonl        8.3 MB
scratch/ff8/drums/traces/104_Dont_Be_Afraid-30.jsonl     9.8 MB
scratch/ff8/drums/traces/110_Force_Your_Way-30.jsonl    10.2 MB
scratch/ff8/drums/traces/908_Bass_Chant-30.jsonl         8.7 MB
scratch/ff8/drums/traces/308_Odeka_ke_Chocobo-30.jsonl   8.7 MB
scratch/ff8/drums/traces/{912,104,110,908bass}-args2.txt  (driver argument traces)
scratch/ff8/drums/maps/{104,110,308,908,912}-sample-map.tsv
scratch/ff8/drums/maps-psf/*-sample-map.tsv              86 documents (census input)
```

---

## 79.11 Bottom line

* The FF8 drum kit is an **instrument program with one 8-byte record per written key**, and the record
  is the per-key instrument: articulation, played pitch, the four envelope rates, **attenuation,
  pan and reverb-on**.
* The driver consumes all three defaults at note-on: attenuation through the region-volume sink
  (`0x80014FFC`/`0x80014E50` multiply), pan through the track-pan slot (`0x8001BA20`, the `AA` encoding,
  the 256-entry `0x80051854` equal-power pan law), reverb through the player reverb mask
  (`0x8001BA50`/`0xBA6C`) expanded to the voice EON mask and written by `0x80014DFC`.
* The oracle confirms it: **384/384** drum key-ons have the record's attenuation at the driver call and
  both channel volumes reproduced by the formula; **382/384** have EON = record bit 7 (two trace-end
  misses); **647/647** EON writes and **384/384** pan/volume reconstructions agree.
* The defaults are **per record (per kit key)**, not per sample: 15 corpus cases give one articulation
  two different default sets. The melodic path has **no** such defaults.
* Nothing was changed in `core/`, `ui/`, `tests/`, `tools/` or the locale files; this is a research
  document plus the docs index row.

---

## 79.12 Cross-driver: where "instrument defaults" actually live (asked after the round)

**The question.** Does the FF8 drum finding mean instruments in general can carry default pan/reverb
settings, and do FF4/5/6/7 need the same model support even though their instruments are mostly one sample
each?

**The answer.** Per-record defaults are real, but they are not one uniform feature: every driver has a
different subset, and **pan and reverb only ever appear on drum-instrument records**. FF4/5/6 have none at
the instrument level (their pan/echo are per-track sequence state); FF7 has them for drum kits only
(volume + pan, no reverb, and the kit lives in the sequence); FF8 has them for drum kits
(volume + pan + reverb) **plus** a default volume in melodic multisample regions. So model work is
justified for FF8 (and later FF9), matches playback FF7 already has, and is not needed for FF4/5/6.

| driver | what the instrument/sample data carries | pan / reverb at instrument level? | evidence |
|---|---|---|---|
| **FF4** (SNES AKAO v1) | per-song manifest program -> sample id (`0x40+k`); per-sample length/BRR, loop table, **1-byte tuning**; **no ADSR table** (v1 hard-codes `FF`/`E0`) | **No.** `F3 PanFade` is the per-track pan; `EA`/`EB` EchoOn/Off are per-track; echo is a per-voice EON send but driven by sequence state | docs/24 §4.0; docs/31 §0-1 |
| **FF5** (SNES AKAO v3) | per-song 10 samples; 8-entry tuning + ADSR tables (identical in every song, sequence-driven) | **No.** `$D4 Pan`, `$E2`/`$E3` EchoOn/Off, `$F5` EchoVolume are per-track commands | docs/44 §5.2, §6 |
| **FF6** (SNES AKAO v4) | per-song sample set; per-program tuning + ADSR tables built from the song's own data; **no drum table at all** | **No.** `C6`/`C7` Pan, `D4`/`D5` EchoOn/Off per group, `F2` EchoVolume | docs/49 §7, §10, §10A, §12; docs/50 |
| **FF7** (PS1 v1/v3) | bank articulation (0x40 B): start, loop, 8 ADSR fields, 12 base pitches. **No volume, pan or reverb field.** Drum kits are different: `0xEC` points at 5-byte records in the **sequence** (art id, relative unity, attenuation u16 0..127*128, pan 7-bit) | **Drums only: volume + pan.** The Player already applies both from the sequence (`player.cpp` drum branch: `attenuation`, `pan = rec.pan`); reverb on/off is per-track `C2`/`C3`, depth `EA` global. The bank has no place for them and needs none | `core/src/play/player.cpp:293-306, 2252-2276`; docs/08 §8-item-1; docs/12 §7 |
| **FF8** (PS1 v3_1) | multisample region (8 B): art, key range, 4 envelope fields, **volume** (+7). Drum record (8 B): art, relUnity, 4 envelope fields, **attenuation**, **pan + reverb-on** (+7) | **Drums only: volume + pan + reverb.** Melodic instruments carry a default **volume** only (no pan/reverb). Both are currently dropped by the conversion | this document §79.2-79.5; docs/62 §4.2, §5.2; docs/68 §68.7.4 |
| **FF9** (PS1 v3_2) | not measured this round - the user said hold off on FF9 work | **[U]** likely a similar drum-record shape (docs/72); do not assume | - |

**What this means for the model (design, still no code):**

* **Do not put the defaults on "Sample"/articulation identity.** One articulation is named by several
  records with different defaults (15 FF8 corpus cases; FF7 kits likewise reference shared articulation
  indexes at different volumes/pans). The defaults belong to the thing that *selects* the sound:
  the **region** (key-split zone) for a melodic volume, the **drum record** (kit key) for a drum's
  volume/pan/reverb.
* The minimum useful layer is therefore two fields where we already have a record, not a new global
  concept:
  1. a **default volume** on the articulation/program (0..127, unity 127) - needed for FF8 melodic region
     volume (*currently unmapped*, docs/68 §68.7.4) and for FF8 drum attenuation (*currently baked away*);
  2. a **drum-record layer** - key -> (articulation, relUnity, volume/attenuation, pan, reverb-on) - which
     is almost exactly the shape `Player::DrumRecord` already has for FF7's `0xEC` kits
     (`articulation`, `relUnityKey`, `attenuation`, `pan`); FF8 adds the reverb bit. The scales differ
     (FF7 attenuation 0..127*128 with 0 = unity; FF8 0..127 with `>>7`, 0 = unity) and must be normalized
     to one model field - open question 6 in §79.9.
* **In-app playback can be exact** (option B in §79.7.2). **FF7 export cannot carry pan/reverb as
  instrument data** - the 0x40-byte record has no such field - so an exported arrangement can only bake
  per-note pan/volume as track events, and per-record reverb-on becomes a track-level `C2`/`C3` (a
  documented scope loss when one drum track mixes reverb-on and reverb-off records).
* **FF4/5/6 need nothing at the instrument level.** What their instrument data does carry (loop, tuning,
  ADSR) is already modelled; their pan and echo are per-track sequence state we already convert, with the
  known per-voice EON -> PSX-global-reverb scope loss recorded in docs/31 and docs/32.
* **FF7 needs nothing imported.** Its `0xEC` kit defaults are already applied at playback from the
  sequence; the only gap is that the editor does not expose kit records as editable instruments, which is
  the `DrumKit` item already designed in docs/12 §2.
