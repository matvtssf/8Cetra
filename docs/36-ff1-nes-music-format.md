# Final Fantasy (NES, 1987) — the complete 2A03 music engine, format and modulators

**Documentation only.** Nothing here is implemented, and no product code was touched.

## 0. Sources

| source | what it is | tag |
|---|---|---|
| **Entroper/FF1Disassembly** = Disch's complete, reassemblable, commented disassembly of the US FF1 NES ROM, https://github.com/Entroper/FF1Disassembly (music engine = `Final Fantasy Disassembly/bank_0D.asm`; NMI/frame hookup = `bank_0F.asm`; the raw score data = `bin/0D_8000_scoredata.bin`). Local copies of the same content: `scratch/ff1dis/` (BenWenger's mirror of the same tree) | The music engine's own code with its format documentation as comments, and every table (frequencies, six length tables, envelope speeds, 16 envelope patterns) dumped verbatim | **[D]** |
| **GilGalad75, "FF1 Music Driver.asm"** (ASM6 rebuild, 2010), GameFAQs https://gamefaqs.gamespot.com/boards/522595-final-fantasy/56045215, ZIP via Wayback (`web.archive.org/web/20140127212211/http://gilgalad.arc-nova.org/junk/NSF/FF1 Music Driver.zip`) | An independent re-organizable driver built from Disch's disassembly plus notes from Dienyddiwr Da and Sliver-X; agrees with the disassembly on every overlapping byte (one typo'd envelope line excepted) | **[D]** |
| Quantam's FF2/FF3 specifications (docs/37, docs/38) | the lineage statements and the cross-engine comparisons | **[Q]** |
| NESdev wiki APU pages | hardware laws | **[V]** — docs/35 |

The two [D] sources were cross-checked against each other and against a direct decode of the ROM's
score-data blob (pointer table, credit text, all 72 channel streams walked); they agree everywhere
they overlap. FF1 has no standalone format document like Quantam's FF2/FF3 specs; the disassembly's
engine comments *are* the format documentation. Where this document infers something the comments do
not say, it is marked [inference].

---

## 1. Driver overview

* **Three music channels: square 1, square 2, triangle** — the pointer table has exactly three
  pointers per song, plus two padding bytes [D, `bank_0D.asm` lines 25–29: "Each song/track has 8 bytes.
  That 8 bytes is 3 2-byte pointer (one for each of the squares and the tri), followed by 2 bytes of
  padding"].
* **No noise in music, no DPCM.** The noise channel has *remnants* of music support in the note routine
  ("This routine seems to have remnants of support for the noise channel in music... the noise section of
  this routine goes completely unused" [D, `Music_ApplyTone`; the remnant would map the note nibble to
  noise periods `$04–$0F`]), and the driver's init zeroes a fourth loop counter "probably was supposed to
  be noise -- but since noise isn't part of the music engine -- this is worthless" [D]. `$4015` is written
  `%00001111` (no DMC bit), and the **only `$4010`–`$4013` access in the entire ROM is the boot-time
  `STA $4010 ; disable DMC IRQs`** [D]. All FF1 percussion is ad-hoc sound-effect code outside the music
  engine (the airship "waves" fade, battle SFX — `bank_0F.asm`).
* The engine lives in **bank `$0D`** (MMC1 mapper, 16×16 KB PRG): score data occupies CPU `$8000–$9DA0`
  (file offset `0x34010` +), engine code `$B003–$B5C8` (~1,478 bytes) [D]. `MusicPlay` is called from the
  fixed bank every frame via `CallMusicPlay` (`bank_0F.asm`), so the tick is the NMI at 60.0988 Hz
  (docs/35 §2). One channel is *primed* per frame when a song starts; the request variable
  `music_track` doubles as the state machine: `0` = playing, `|$40` = new-song request, `$80` = ended,
  `$81` = ended and channels silenced [D, `Music_NewSong`/`MusicPlay`].
* **Authorship: the driver is attributed to Toshiaki Imai, and it is explicitly NOT one of Hiroshi
  Nakamura's engines** — the split matters because "Nakamura" is the name attached to the other two
  (docs/37 §1, docs/38 §1), and FF1 is the odd one out. The evidence:
  * Quantam's spec calls it *"Toshiaki Imai's Final Fantasy engine"*, against *"the subsequent engines
    by **Hiroshi Nakamura**"* [Q] — and the FF3 spec repeats the pairing in as many words.
  * Outside the ROM: the Final Fantasy Wiki says Imai *"designed the sound driver used for the original
    Final Fantasy"*, and IMDb credits him with the game's sound programming. VGMPF's NES sound-driver
    list files Nakamura's driver under *"Final Fantasy I & II (**Final Fantasy II only**)"* — the FF1
    side of that cartridge is explicitly not his. And **VGMdb, whose FF3 product page carries
    `Music Program: Hiroshi Nakamura` outright (docs/38 §1), records no music programmer at all for
    FF1** — its Famicom block is just *Music: Nobuo Uematsu* (<https://vgmdb.net/product/163>).
    [external]
  * The cart itself names **no sound author**: it credits *"**PROGRAMMED BY NASIR**"* (Nasir Gebelli,
    the game's programmer), and the anti-piracy check exists *"to prevent you from removing NASIR's
    name in the credits"* [D]. Uematsu composed the music. GilGalad's rebuild header still says
    *"It is unknown who actually wrote the code for this music driver"* [D].

  So: **Imai wrote FF1's engine, Nakamura wrote FF2's and FF3's** [Q + external]; the ROM's silence on
  the sound author is why this rests on those sources rather than on the cart, and that is recorded
  rather than smoothed into a certainty.

---

## 2. Sequence format

### 2.1 The pointer table and the 24 tracks

`lut_ScoreData` at `$8000` (file `$34010`), **8 bytes per song**: words for square 1, square 2,
triangle, then 2 padding bytes (never read); the music data follows the table [D]. Pointers are
absolute within the bank's `$8000–$BFFF` window, which also means the table can never exceed one
256-byte page (32 entries) [inference from the code]. **24 entries exist, 23 unique** — entry 21
duplicates entry 1 (both the Prelude) [D, decoded from `bin/0D_8000_scoredata.bin`; every pointer
cross-checked against GilGalad's preserved "ORIGINAL POINTER" comments]:

| # | id | name | Sq1 | Sq2 | Tri |
|---|---|---|---|---|---|
| 1 | $41 | Prelude | $80C0 | $81BD | $82BC |
| 2 | $42 | Prologue (bridge scene) | $82C1 | $830B | $8357 |
| 3 | $43 | Ending (epilogue) | $9B4E | $9C1B | $9CB7 |
| 4 | $44 | Overworld | $883C | $888C | $8903 |
| 5 | $45 | Ship | $89FF | $8A6B | $8B3D |
| 6 | $46 | Airship | $8C0F | $8C90 | $8CDE |
| 7 | $47 | Town | $8F3A | $8F6D | $8FB0 |
| 8 | $48 | Coneria | $8D54 | $8D84 | $8DE4 |
| 9 | $49 | Dungeon 1 | $90F3 | $91F4 | $927B |
| 10 | $4A | Dungeon 2 | $8385 | $841C | $84E7 |
| 11 | $4B | Dungeon 3 | $85C0 | $8628 | $866A |
| 12 | $4C | Dungeon 4 | $9304 | $9340 | $9410 |
| 13 | $4D | Dungeon 5 | $8FE4 | $9045 | $90B8 |
| 14 | $4E | Dungeon 6 | $86C5 | $870D | $87D5 |
| 15 | $4F | Shop | $8E01 | $8E5D | $8EA3 |
| 16 | $50 | Battle | $948C | $959F | $96BE |
| 17 | $51 | Menu | $97CC | $9801 | $9836 |
| 18 | $52 | Dead (game over) | $988D | $98CB | $98F3 |
| 19 | $53 | Fanfare | $9919 | $997E | $99DB |
| 20 | $54 | Item Get 1 | $9A63 | $9A7D | $9A95 |
| 21 | $55 | Prelude (duplicate of #1) | $80C0 | $81BD | $82BC |
| 22 | $56 | Treasure jingle 1 | $9AAA | $9AC4 | $9AD1 |
| 23 | $57 | Item Get 2 | $9AE3 | $9AFA | $9B12 |
| 24 | $58 | Treasure jingle 2 | $9B2B | $9B37 | $9B44 |

Trigger values found in the code: `$42` bridge scene, `$43` epilogue, `$44` overworld, `$45` ship,
`$46` airship, `$4F` shop, `$51` menu, `$54` fanfare, `$56` save jingle [D]; names for the rest follow
GilGalad's labels [C]. Streams are packed back-to-back with no alignment or length fields (pointers
into the middle of other tracks' data are normal) [D]. Every track except the Ending ends with
`$D0 + pointer`; the Ending's three streams end with `$FF` (a true one-shot) [D, full-stream walk].

### 2.2 The command set

The engine header documents it; every line below is also the code path in `Music_DoScore` [D]:

| byte | effect |
|---|---|
| `$00–$BF` | **note**: high nibble = pitch class (0=C … $B=B) within the current octave; low nibble = length index into the current tempo's length table (§2.4) |
| `$C0–$CF` | **rest** for the length index — **but only the triangle rests**: "rests are really only rests for the triangle, and are more like 'sustain note' for the squares" [D, `Music_Rest`; the triangle is silenced via its frequency high byte `$FF`] |
| `$D0` | **infinite loop**: a 2-byte pointer follows; jumps back to it forever |
| `$D1–$D7` | **counted loop**: low bits = repeat count; a 2-byte pointer follows. The state machine (`Music_LoopCode` [D]): first encounter sets the counter to n and jumps; each later arrival decrements — **so the body plays n+1 times per pass** (the count is REPEATS, not total plays). **You cannot nest loops in loops** — the loop counter is one per channel — "however you can nest a loop in an infinite loop" [D, and the code shows why: `$D0` never occupies the counter (it re-enters with counter 0 every pass), so an inner `$D1–$D7` can use it] |
| `$D8–$DB` | **octave select**, 4 octaves |
| `$DC–$DF` | **bugged octave select**: the code masks `$07`, but the frequency table has only 4 octaves (the offset LUT itself is 6 entries, "last two entries are useless") — `$DC–$DF` index past the table and produce garbage frequencies [D, `Music_SetOctave` + `lut_OctaveOffset`] |
| `$E0–$EF` | **envelope pattern select**, 16 patterns (§4) |
| `$F0–$F7` | **does absolutely nothing** — skipped [D] |
| `$F8` `n` | **envelope speed**: low 4 bits index `lut_EnvSpeeds` (§4) |
| `$F9–$FE` | **tempo select** (§2.4) — and note the code: the length-table pointer is **per channel** (`ch_lentblptr,X`), so a tempo code changes tempo for its own channel's stream [D] |
| `$FF` | **end of song**: writes `$80` to `music_track`; "All channels will be silenced next frame" [D] |

The octave base comes from the frequency table: lowest C is `$0357` → `1789773/(16·(855+1))` ≈
**130.9 Hz = C3** [D table + V APU law], so FF1 spans **C3–B6** for the squares (triangle one octave
lower, as on all NES drivers). FF2's "2 additional octaves" [Q] is exactly this: FF2 starts at C2 and
runs to B7 (docs/37 §2.3).

### 2.3 What FF1 does *not* have

No tempo value in BPM (six fixed length tables instead), no rests that silence squares, no pitch
envelopes or vibrato of any kind, no noise/kick channels, no duty selection (§4), no per-note volume —
the volume curve is the envelope pattern playing. Every one of those is an FF2 addition [Q's
comparison list, docs/37 §6], and the FF2/FF3 length-table semantics (dots and triplets) do not exist
here: FF1's 16 length indices are **eight distinct durations, duplicated** in the tables [D, see §3].

### 2.4 Tie and legato: the engine has neither

**Asked directly (2026-10-11): does FF1 have a legato mode? No - and it has no tie either.** The whole
command space is the dispatch in `Music_DoScore` (`bank_0D.asm`, quoted): `$00–$BF` note, `$C0–$CF`
rest, `$D0–$D7` loop, `$D8–$DF` octave, `$E0–$EF` envelope pattern, `$F0–$F7` nothing, `$F8` envelope
speed, `$F9–$FE` tempo, `$FF` end. There is no per-note tie byte - the note encoding leaves no room
(`$00–$BF` is 12 pitch classes × 16 lengths and `$C0–$CF` is the rest family) - and no sticky flag.

**There is also nowhere for a mode to live.** The per-channel state is eleven bytes
(`variables.inc:207–217`): `ch_scoreptr`, `ch_envptr`, `ch_envpos`, `ch_lenctr`, `ch_frqtblptr`,
`ch_lentblptr`, `ch_envrate`, `ch_envrem`, `ch_vol`, `ch_loopctr`, `ch_freq` — each one is accounted
for by the disassembly's own comments, and none is a mode bit. A note re-arms the envelope by calling
`Music_Note` → `Music_ApplyTone` + `Music_ApplyLength`, and nothing gates that — the two length
routines are separate and the difference between them *is* the re-arm:

```
Music_ApplyLength:        ; for notes
    ...                   ; (the length lookup)
    LDA #0
    STA ch_envpos, X      ; reset the envelope counter (and env fraction) to restart the envelope pattern
    STA ch_envrem, X
    RTS

Music_ApplyLength_Rest:   ; for rests
    AND #$0F              ; exact same process -- except don't restart envelope pattern
    ...
```

[D, `bank_0D.asm`: `Music_ApplyLength` is documented at `$B292 :: 0x372A2`, and
`Music_ApplyLength_Rest` follows it directly]

**What FF1 has instead is a square-channel sustain.** `Music_Rest` applies the length and then silences
**only the triangle** (`CMP #CHAN_TRI` / `STA CHAN_TRI + ch_freq+1` with `$FF`), because a rest cannot
reach the squares: *"rests are really only rests for the triangle, and are more like 'sustain note' for
the squares, in that the squares will keep playing normally"* [D, `Music_Rest`]. The envelope pattern
does not restart at a rest either (§4). So a rest between two square notes **extends** the first note at
its current envelope position — audibly the same idea as a tie — but it is a property of the rest, not a
command, not per-note, and it can never change pitch. docs/38 §7 has the three-engine answer.

**How much of the music this actually affects** (measured over the NSF's 24 tracks,
`scratch/verify/ff1_env_census.py`, which walks every stream with the same rules as the decoder):

* The envelope position caps at `$1F` and **the 32nd entry is sustained forever**, so a square goes
  silent only if that entry is `$00`. Exactly **six of the sixteen patterns end at `$00`** — `$E0`–`$E3`
  (the decays) and `$EC`/`$ED` (decay with tremolo). The other ten end between `$01` and `$0F`; `$E4`
  ends at `$0F`, full volume.
* **20 of the 24 tracks select at least one square pattern with a non-zero tail** (most often `$EE`,
  tail `$0B`). For those, a rest does not silence the square: the previous pitch keeps sounding and its
  envelope keeps stepping through the rest, tremolo and all.
* The song data shows the composers knew it. The triangle — the only channel a rest *can* silence —
  carries **1,677 rests against 3,064 notes** (one rest per 1.8 notes), while the squares carry
  **1,276 rests against 6,839 notes** (one per 5.4). Rests are the triangle's tool.

**Open, and not modelled by the converter.** `nes_hub.cpp` emits an AKAO `Rest` for `$C0`–`$CF` on
every channel and ends the sounding note at its written span, so on conversion a square rest becomes
silence where the hardware holds the tone. That is the 20 tracks above. The faithful representation is a
**hold** — the note carries on at its pitch while the envelope runs on — which is a conversion decision
with fixture and pinned-digest consequences, so it is recorded here rather than changed in passing.

---

## 3. Timing

One tick = one frame = 1/60.0988 s [V docs/35 §2]. There is no tempo divider: `ch_lenctr` is
decremented once per frame [D, `MusicPlay`]. **Tempo** (`$F9–$FE`) selects one of **six length
tables** of 16 frame-counts each [D, `Music_SetTempo` + `lut_NoteLengths`, verbatim]:

```
tempo $F9: C0 60 30 18 0C 90 48 24 C0 60 30 18 0C 90 48 24
tempo $FA: 78 3C 1E 0F 07 5A 28 14 78 3C 1E 0F 07 5A 28 14
tempo $FB: 90 60 48 30 24 18 12 0C 09 06 03 03 04 10 08 08
tempo $FC: 78 50 3C 28 1E 14 0F 0A 07 05 03 02 0E 0D 07 06
tempo $FD: 6C 48 36 24 1B 12 0E 09 07 04 03 03 0E 60 40 30
tempo $FE: 60 40 30 20 18 10 0C 08 06 04 02 02 0B 0A 06 05
```

(frames per length index 0–F; the first two tables are two groups of eight repeated — eight distinct
durations per tempo. The `$FB`–`$FE` tables' irregular tails — e.g. `0E 60 40 30` in `$FD` — are the
driver's data as it ships; quote-and-use, do not "fix" them.) The tempo range is therefore six steps,
not FF2's 2–360 BPM or FF3's 1–255 BPM — and because the length-table pointer is per channel, **two
channels can play at different tempos** by issuing different `$F9–$FE` codes, which the later engines
made impossible with their global tempo [D + inference from the per-channel pointer].

---

## 4. Instrument "macro": the 16 envelope patterns

FF1's instrument is **one envelope pattern** (`$E0–$EF`) plus the **envelope speed** (`$F8`). There is
no duty selection — the driver forces it per channel [D, `MusicPlay`]:

* square 1 is written with duty bits `01` (**25%**) every frame ("Square 1 is fixed to output 25% duty
  all the time (or 75% -- but that's audibly identical)");
* square 2 writes **no duty bits** → **12.5%**; the pattern bytes could carry duty bits, but "no duty
  bits in the envelope tables are set" in the original data;
* both squares write the **constant-volume** configuration (`$4000` = volume ∣ `$70`/`$30`) every frame,
  so the APU's own envelope unit is bypassed and `ch_vol` — the pattern byte — is the level;
* the **sweep unit is disabled every frame** with `$7F` (negate set — the docs/35 §1.3 full-disable
  recipe, applied per frame);
* the frequency is written **only when it changes** — "writing to the last channel reg ($4003 for sq1)
  to change the freq resets the duty. If this was done every frame, the sound would crackle" [D] — the
  phase-reset law of docs/35 §1.1, respected in code.

The 16 patterns are 32-entry volume tables (`$0F` = full, `$00` = silence), traversed at the envelope
speed with **3 bits of fraction** (`lut_EnvSpeeds` = `80 60 40 30 20 18 10 0C 08 06 04 03 02 01 00 00`
steps-per-frame ×8 — e.g. `$0C` = 1.5 steps/frame); the position **caps at `$1F` and the last entry is
sustained infinitely**; the pattern **restarts at every new note but not at a rest** [D, all four
behaviours in `MusicPlay`/`Music_ApplyLength`/`lut_EnvPatterns` comments].

The 16 patterns themselves, with the disassembly's own annotations [D, verbatim]:

| pattern | shape | disassembly's comment |
|---|---|---|
| `$E0` | `F→0` linear | gradual decay from F |
| `$E1` | `C→0` linear | gradual decay from C |
| `$E2` | `8→0` linear | gradual decay from 8 |
| `$E3` | `4→0` slow | gradual decay from 4 |
| `$E4` | `F→8→F` | fade from F→8→F |
| `$E5` | `C→4→B` | fade from C→4→B |
| `$E6` | `8→1→8` | fade from 8→1→8 |
| `$E7` | hold `F`, decay | hold, then decay from F |
| `$E8` | hold `C`, decay | hold, then decay from C |
| `$E9` | hold `4`, decay | hold, then decay from 4 |
| `$EA` | `8→F→8` | fade from 8→F→8 |
| `$EB` | `4→C→4` | fade from 4→C→4 |
| `$EC` | decay + zigzag | decay from F **with tremolo** |
| `$ED` | decay + zigzag | decay from C with tremolo |
| `$EE` | fade + zigzag | fade C→4→B with tremolo |
| `$EF` | fade-in/out + zigzag | fade in then out with tremolo |

(The full 32 bytes of each are in `bank_0D.asm` at `lut_EnvPatterns`, `$B3C9`/file `$373D9`, and in
`scratch/ff1dis/bank_0D.asm` lines 2085–2132.)

---

## 5. Modulators: what FF1 has and has not

* **No vibrato.** There is no pitch modulation anywhere in the engine — no pitch envelope, no LFO, no
  portamento. Pitch changes only when a note changes, the frequency register is written **once per
  note** (a RAM high-bit flag suppresses rewrites), and the hardware sweep is force-disabled every
  frame (`$4001/$4005 = $7F`) [D: the command set has no pitch-modifying code, and all four grounds
  are in `MusicPlay`/`Music_ApplyTone`]. Any "vibrato" heard in FF1 music is in the note data, not
  the driver — for a faithful port, pitch-LFO depth is 0 on every channel.
* **Tremolo exists as envelope patterns**: `$EC`/`$ED`/`$EE`/`$EF` are zigzag volume curves riding a
  decay. The ripple is an **8-step up/down cycle** (e.g. `$EC`: `…09 08 | 09 0A 0B 0C | 0B 0A 09 08…`),
  depth **±4 of the 15-step volume scale (≈ ±26.7% of full scale), symmetric above and below the
  decaying trend** — bipolar around a falling mean, which no AKAO tremolo matches (docs/32 §1.1).
  Ripple frequency: one cycle = 8 pattern steps, steps per frame = `lut_EnvSpeeds[speed]/8` (8.3
  fixed point — the top entry `$80` is 16 steps/frame), so **f = steps-per-frame × 7.512 Hz**
  (60.0988/8); examples: speed `$0C` (1.5 steps/frame) → 11.3 Hz, `$08` (1) → 7.5 Hz, `$04`
  (0.5) → 3.8 Hz [D tables + V frame rate + inference for the Hz]. No depth or rate parameter
  exists — both are baked into the table shape and the `$F8` selection; the speed census over the
  songs is **[U]** (the observed *tempo* codes at track starts are `$FB` ×12, `$FC` ×6, `$FD` ×4
  songs [D, ROM decode]).
* This gives FF1 its docs/32 §9.1 row and badge: tremolo → base shape **09** (triangle), mapped,
  with the rate quantised to the 16-entry speed LUT and the composition caveat above.
* **No pan of any kind** — mono output (docs/35 §3).

---

## 6. Looping

`$D0`/`$D1–$D7` are **jump-with-counter** commands: the 2-byte destination is *inside* the command
(the loop command sits at the loop's end), the counter is one per channel, and the nesting rules are
"no loop in a loop; a loop inside an infinite loop is fine" [D]. There is no break-out command and no
goto — FF2's `$FC`-with-explicit-destination and odd-pass break, and FF3's second loop level, are
later additions [Q]. docs/39 §6's edge-based loop model covers FF1 with `loopExits[]` holding the
single implicit edge per loop.

---

## 7. Extraction procedure (per song, from an iNES ROM)

1. Map bank `$0D` (MMC1); the pointer table is at file offset `$34010`, 24 entries × 8 bytes (§2.1).
2. For each of the three words: walk bytes from `$8000`-window addresses with the §2.2 widths until
   `$FF` (or forever, for `$D0` loops). Practical notes from the full-ROM decode [D]:
   * tracks commonly open with setup bytes before the first note (e.g. `FD F8 05 E0` = tempo `$FD`,
     envelope speed 5, pattern `$E0`) — parse them, don't treat them as notes;
   * **one note/rest is processed per frame** and interleaved commands are consumed on the same
     tick as the note that follows them;
   * the Prelude's triangle stream is intentionally silent (`FD C7 D0 …` = tempo, rest, infinite
     loop over the rest) — a `$FFFF`-free header can still carry a silent channel;
   * do not count bytes across loop jumps — emulate the counter (§2.2: the body plays **n+1**
     times for `$Dn`);
   * every track except the Ending ends with `$D0 + pointer` (e.g. Prelude sq1 ends `D0 C4 80` →
     `$80C4`); the Ending's three streams end with `$FF`.
3. Envelope patterns and all LUTs are at the fixed addresses in §2/§4 (bank `$0D`); the raw score
   blob is `bin/0D_8000_scoredata.bin` in the disassembly repo.
4. There is no noise, DPCM or sample data to extract [D].

## 8. Evolution: FF1 → FF2 → FF3

The three-engine table lives in docs/38 §7 / docs/37 §6; the FF1 column is now filled from this
document. The short form: FF1 is the minimal engine (fixed duties, six tempos, volume-pattern-only
instruments, triangle-only rests, jump-counted loops); FF2 adds two octaves, real tempo (a **rewritten
engine** — a fractional tempo accumulator compared against 75 per frame, vs FF1's six hand-authored
length tables [D, `ff2j.asm`]), proper rests, address-addressed volume+pitch envelopes, the odd-pass
break and the resume-previous-track feature; FF3 adds indexed ASR envelopes with auto-release, noise +
kick channels, the hardware sweep, a second loop level and per-channel ends. The `kL` note byte and
the length-index idea are constant across all three [Q]. FF2 also keeps FF1's square-2/SFX arbitration
(`sq2_sfx` in FF1, an SFX counter in FF2) — the one piece of engine structure that visibly survives
the rewrite [D].

## 9. Source list

* **Authorship, per game (2026-10-12).** VGMdb product pages: *Final Fantasy III* (NES, 1990)
  <https://vgmdb.net/product/173> carries **`Music Program: Hiroshi Nakamura`**; *Final Fantasy* (NES,
  1987) <https://vgmdb.net/product/163> carries **no music programmer** — only *Music: Nobuo Uematsu*.
  Corroborating FF1's attribution to Imai: the Final Fantasy Wiki (<https://finalfantasy.fandom.com/wiki/Toshiaki_Imai>,
  "designed the sound driver used for the original Final Fantasy"), IMDb's FF1 full credits, and VGMPF's
  NES sound-driver list (<https://vgmpf.com/Wiki/index.php?title=Famicom/NES_Sound_Driver_List>), whose
  Nakamura entry is scoped to *"Final Fantasy I & II (Final Fantasy II only)"*. The same list of sources
  is recorded in docs/37 §1 (FF2) and docs/38 §1 (FF3); **the three documents must agree**.

* Entroper/FF1Disassembly (= Disch's FF1 NES v1.0 disassembly) —
  https://github.com/Entroper/FF1Disassembly (`Final Fantasy Disassembly/bank_0D.asm` for everything
  music — the format comment at lines 25–49 and the engine + tables at lines 1292–2161;
  `bank_0F.asm` for the NMI/`CallMusicPlay` hookup and the ad-hoc noise SFX outside the engine;
  `bin/0D_8000_scoredata.bin` for the raw score blob; `readme.txt` signed by Disch). Local copies of
  the same tree (BenWenger's mirror): `scratch/ff1dis/bank_0D.asm`, `scratch/ff1dis/bank_0F.asm`.
* GilGalad75, "Final Fantasy 1 Music Driver Reverse Engineered Source Code" (GameFAQs, 2010) —
  https://gamefaqs.gamespot.com/boards/522595-final-fantasy/56045215, driver ZIP via Wayback
  (`web.archive.org/web/20140127212211/http://gilgalad.arc-nova.org/junk/NSF/FF1 Music Driver.zip`).
* Quantam, *Final Fantasy II (NES) Music Format* and *Final Fantasy III (NES) Sound Format* —
  https://github.com/TheRealQuantam/RetroDocs (lineage and comparisons).
* NESdev wiki APU pages via docs/35.
* Sibling documents: docs/35 (APU baseline), docs/37 (FF2), docs/38 (FF3), docs/39 (conversion).
