# PlayStation input research — Final Fantasy 1 (Origins), FF5, FF6 and Chrono Trigger PSX

**Research only, and now implemented.** The research round that wrote this document changed no product
code: `core/`, `ui/`, `tests/`, `app/`, the CMake files and all fixtures were untouched here. Everything
below is a measurement, a mapping specification, or an evidence trail. **The implementation round landed
on 2026-10-20**: all four sets are first-class input drivers that convert to the FF9 VERSION_3_2 writer by
default — see [107-psx-input-drivers-implementation.md](107-psx-input-drivers-implementation.md) for what
ships, the tests, the real-FF9-driver oracle verification, and the named limits. This document remains the
research record its implementation cites.

Scope, from the request: research the **input** side of the PlayStation versions of FF1 (Origins), FF5,
FF6 and Chrono Trigger PSX — every opcode, every effect, what the driver can do — and be ready to convert
them, with the **Final Fantasy IX AKAO VERSION_3_2 driver** as the default output target. The user's
working hypothesis was that FF6PSX/CTPSX share FF5PSX's format ("the music is so bad in those games"), and
that if the format is "just the default PlayStation format", it opens up a lot of game compatibility.

## 0. Verdict in one table
| Corpus | Docs | Format family | Same as FF5 PSX? |
|---|---|---|---|
| FF5 PSX (`FFAPSX/FF5`) | 56 songs + `ff5.psflib` | **Sony PSY-Q `libsnd`: `pQES` SEQ v1 + `pBAV` VAB v7**, 480 ticks/quarter, one shared 35-program VAB across all songs | — |
| FF1 Origins PSX (`FF12PSF/1xx` + 901/902) | 36 docs | **Sony `pQES` SEQ + `pBAV` VAB**, but the PSF is a whole game image and the playing song is a VAB+SEQ pair loaded in RAM (no per-song overlay) | Yes: same libsnd family as FF5 |
| FF6 PSX (`FFAPSX/FF6`) | 85 songs + `ff6.psflib` | **Undocumented TOSE "SNTp" engine**: overlay descriptor + `SNTp` instrument bank + 32-bit-word sequence language | **No** |
| Chrono Trigger PSX (`CTPSX`) | 75 songs (real `ct.psflib` found) | **The same TOSE "SNTp" engine as FF6 PSX** — same container, bank and sequence layout, and the same sequence-parsing code | **No** |
| FF2 Origins PSX (`FF12PSF/2xx`) | 27 docs | **AKAO VERSION_3_2** (FF9 generation) at the FF9 VMAs; it already loads through the FF9 importer as FF9 | No — it is AKAO, not Sony/TOSE |

**The hypothesis is half right.** FF6PSX and CTPSX really are one family — the same undocumented TOSE
engine, the same data layout, and the same driver code (the FF6 PSF host is literally Chrono Trigger's
driver binary with FF6's sample payload and four song-buffer bytes patched; the real `ct.psflib` was found
and the reconstruction matches it byte-for-byte). **FF5PSX is not that family**: it is Sony's official
`libsnd` SEQ+VAB format, and so is FF1 Origins. That generic family is the one with third-party PS1
coverage potential; the TOSE engine explains FF6/CT's sound specifically.

## 1. Why FF5/6/CT PSX sound the way they do (the legato question)

The ports sound "mostly legato" for measurable reasons, and the two families achieve it differently:

* **FF5 PSX (Sony SEQ):** note lengths are explicit — a note ends at its `9n key 00` note-off. Of the
  63,795 note-ons (63,517 pairable after the 278 same-key re-triggers), **68.9 % end exactly when the next
  note starts and 10.3 % start while another note is still sounding on the same channel** (docs/104 §2.2
  with docs/100 §2.10); the rest have gaps. The audible "connection" beyond that is the VAB tone's ADSR
  release plus PSX reverb, not a legato command: this format has no legato/slur command at all.
* **FF6/CT PSX (TOSE SNTp):** there are **no note-off events either** — a note is a 32-bit word carrying
  pitch, a 10-bit gate duration and a 4-bit velocity; the tick engine counts the gate down and keys the
  voice off. Measured over every adjacent note pair on a track: **FF6 59.8 % are exact butt joints
  (next note starts on the old note's release frame), 7.4 % overlap (old voice still sounding), 32.8 %
  have a gap; CT 47.2 % / 13.6 % / 39.2 %.** CT's higher true-overlap figure matches the ear: CT is the
  more legato-sounding port. Release tails and reverb (65 %/78 % of instrument records enable reverb send)
  smooth the joins further. (docs/102 §7.2, docs/103 §6.)

So "legato" is not a hidden command in either format: it is gate length + ADSR release + note overlap.
That is good news for conversion (FF9 reproduces both mechanisms; see §5).

## 2. Family A — Sony PSY-Q SEQ + VAB (FF5 PSX, FF1 Origins)

Fully documented by Sony's own PSY-Q 4.7 manuals (File Formats ch. 4, Run-Time Library Overview ch. 15,
Reference ch. 14), and measured here end to end on two corpora.

* **Container (FF5 PSX):** self-contained per-song PSF with `_lib=ff5.psflib`; the overlay is a PS-X EXE
  whose text is a pack: descriptor `{2, bank_off, seq_off}` at the overlay base, `pBAV` VAB v7 at +0x0C,
  `pQES` SEQ v1 at +seq_off. The shared `ff5.psflib` is the retail US `SLUS_008.79` image with a PSF
  host stub and a 39-VAG raw-ADPCM sample bank. All 56 songs use **the same VAB** (35 programs / 43 tone
  records / 39 VAGs) and differ only in their SEQ. (docs/100 §1.)
* **SEQ:** reconstructed from Sony's "format-1 SMF converted for PlayStation" definition: delta VLQ,
  running status (17.3 % of events), note-on/note-off (`9x` velocity 0), CC (7/10/99/6/0 only), program
  change, 16-bit pitch bend (LSB-first, centre 0x2000), tempo meta. Corpus census: **150,951 events,
  63,795 notes, 492 program changes, 6,528 CCs, 16,117 pitch bends, 168 tempo events, 0 decode
  desyncs**. Loops are the Sony protocol: CC99=20 (loop start), CC6=127 (continuous), CC99=30 (loop end);
  54/56 FF5 songs loop. (docs/100 §2.)
* **VAB:** header/program/tone/VAG structures as in the manual and the library reference; key splits,
  centre (unity key), shift (fine tune), ADSR1/ADSR2, vibrato/portamento widths, pitch-bend range per
  tone. Corpus-wide: 936 tone records, pb ranges 0/2/6/12 semitones, 10.33 % of note-ons overlap on the
  same channel, max simultaneous notes 10 (libsnd: 24 voices). (docs/100 §3.)
* **Driver effects, measured with synthetic packs on the PSF oracle:** velocity² × CC7² volume law,
  squared pan split (centre = both full), pitch bend 14-bit LSB-first with range from the VAB tone's
  pbmin/pbmax, ADSR from the tone, reverb per-tone via tone mode bit 2, per-channel program/tone
  selection. (docs/100 §4.)
* **Fidelity caveat:** the `ff5.psflib` is a *host* built around the retail image; the retail driver is
  not directly observable from the PSF. The data (SEQ/VAB) is the retail rip; effect laws were measured
  from the PSF host's libsnd behaviour and cross-checked against the official manual. (docs/100 §1.6.)

## 3. Family B — the TOSE "SNTp" engine (FF6 PSX, Chrono Trigger PSX)

Previously undocumented except for a container heuristic in a 2012-2014 Japanese-scene tool (`bin2seq`,
public MS-PL, which names exactly "sntp (Final Fantasy 6, Chrono Trigger)"). All semantics below are this
project's measurement against the driver code in the PSF library image. (docs/102.)

* **Container:** overlay = PS-X EXE whose text begins with `{u32 2, u32 bank_off, u32 seq_off}`. Bank magic
  `SNTp`; header has a size field, a 16-byte **instrument record** count and a per-bank volume byte; then
  records, then a u16 table of sample starts in 8-byte units. Samples live in the shared library image
  (instrument bank at VMA `0x801F8000`, payload at `0x80180000`), are uploaded at boot to SPU `0x1010`,
  and a note's sample address is `SSA = 0x202 + table[sample_id]`. The address chain was confirmed by
  patching a sample and watching the rendered audio change. (docs/102 §2-§3; docs/103 §2/§5.)
* **Sequence:** header `u8 version (0x22/0x23), u8 ppqn=48, u8 tempo BPM, u8 track_count`, then
  `track_count` u32 offsets; track pointer = `seq + 4 + 4*count + (offset & ~3)`. Each track is a stream of
  32-bit words `[time-delta:10][opcode:8][argument:14]`; delta 0x3FF escapes to a full 32-bit Q14 time.
  Per-track state machine: instrument (`0x87`), volume (`0x83`), pan (`0x84`), transpose/detune (`0x88`),
  reverb send (`0x89/0x8A`), LFOs (`0xD0`-`0xD5` auto-pan/vibrato/tremolo), pitch slide (`0xD6`-`0xDA`,
  unused in the corpora), per-track pitch offset (`0xC0`), loops/calls (`0x90`-`0x97` + `0x85`,
  0x7F = infinite). **All 128 jump-table entries are decoded to 32 handlers; every opcode 0x80..0xFF is
  accounted for.** (docs/102 §4/§6.)
* **Note semantics:** one word = one note-on; pitch = opcode + track transpose + player transpose + per-track
  offset; velocity = 4-bit field scaled by 8 (16 levels); duration = 10-bit gate (escape to 32-bit), counted
  down by the tick engine and keyed off at expiry. No note-off/tie/slur opcodes exist. (docs/102 §7.)
* **Corpus:** FF6 85 docs = 877 tracks / 206,649 events (78,752 notes); CT 75 docs = 798 tracks /
  141,469 events (84,517 notes). Same opcode vocabulary, same geometry; loop start appears in 73/85 FF6
  and 59/75 CT songs. FF6 107 is the one document whose header has an extra "conductor" track (an `0xA5`
  tempo track). (docs/102 §9, docs/103 §3/§4.)
* **Provenance (settled):** `ff6.psflib` = Chrono Trigger's 1999 TOSE driver code + FF6's sample/instrument
  payload + four song-buffer bytes (`lui 0x8015` vs CT's `0x8017`); the real CT library (430,615 B,
  sha256 `861ea303…9169c39`) was downloaded and the reconstruction matches it byte-for-byte. Therefore:
  **the data format is shared and measured; the FF6 *retail* driver binary is not observed (open) — the
  FF6 PSF set is hosted on CT's driver.** (docs/102 §12, docs/105 §5.3.)
* **Oracle validation:** on FF6 101a and CT 101/105/111, **419/419 key-ons match the statically predicted
  sample address in order**, pitch ratios match to ≤0.021 semitone over 859/859 decoded notes, loops
  execute live (35 `0x85` jumps in 8 s of one song), and the PSF-SPU-Player oracle's clock runs ~2-6 %
  fast (an oracle-environment caveat, not a format defect). (docs/102 §10, docs/103 §7.)

## 4. Fixture provenance (why the evidence is trustworthy)

All four fixtures are joshw.info PSF sets (Zophar mirrors, byte-identical): FF5 56 songs + `ff5.psflib`,
FF6 85 + `ff6.psflib`, CT 75 + `ct.psflib` (found; our starting copy was missing it), FF Origins 63 docs.
The FF1 Origins PSF is a full game image (the song is a VAB+SEQ pair loaded in high RAM); FF2 Origins is
AKAO V3.2. FF4 PSX is streamed CD audio, not sequenced. Details, hashes and the exact archive URLs:
docs/105 §5.

## 5. Converting to the FF9 AKAO VERSION_3_2 driver

The target is a good fit for both families. The measured target laws (synthetic V3_2 document run on the
PSF-SPU-Player) confirmed what the conversion needs: **the FF9 driver does not apply FF7's two-tick note
cut — a note sounds its full written span and the next note's key-on lands in the same frame as the
previous note's key-off; a tie extends without re-attack.** That is exactly the PSX sources' articulation
model, so abutting notes convert structurally with no slur emulation. (docs/104 §1.4, §4.2.)

* **Family A (Sony SEQ+VAB) → FF9: HIGH feasibility.** Both are PSX ADPCM with the same PSX ADSR words,
  a fixed-point pitch/unity-key model, and VAB program → FF9 16-slot key-split instrument is a direct map.
  **89.3 % of the 150,951 events have an exact target**; the 10.7 % approximated/dropped are pitch-bend
  *modulation shapes* (LFO/ramp analysis can preserve periodic vibrato; arbitrary stepped waveforms
  flatten), concentrated in 40/56 songs (3 songs hold 37 % of the bends). Timing quantises 480→48 ppqn
  (≤0.5 tick on 3.85 % of events); tempo law is exact; pitch and ADSR are bit-faithful; pan/volume are
  identity; loops map to native `C8`/`CA`. (docs/104 §2/§4/§5.)
* **Family B (SNTp) → FF9: HIGH feasibility after docs/102.** Tick rate is identical (48 ppqn), so no timing
  quantisation; notes/durations/volume/pan/tempo map directly; loops map to `C8`/`CA`; the SNTp record
  (sample, volume, pan, base-note word, ADSR, reverb flag) is close to an FF9 art record. **≈99.7 % of FF6
  and ≈99.4 % of CT events fall into mapped classes**; the residual risk is structural (the 7.4 %/13.6 %
  overlap pairs need chord-split lanes, 8-slot loop nesting must unroll to FF9's 4-deep stack, and the
  `0x88`/`+4` pitch arithmetic must be carried as driver state). (docs/104 §3/§5/§6/§9.)
* **One product-side gap named, not fixed (research-only):** the current FF9 *writer* emits a minimal
  instrument set and direct-art notes only, so VAB multisample key splits flatten until a writer increment
  emits the 16-slot instrument set (docs/104 §4.5.3). This is implementation work, not a format unknown.
* **A separate product-fidelity note for the app team:** the FF9 *importer* applies FF7's two-tick note cut
  (`core/src/codec/akao/akao_ff9_import.cpp`, the `written - 2` path), while the measured V3 driver has no
  such cut. Research finding only — no code was changed; it should be verified and routed separately.

The phased plan, worked event-by-event examples (FF5 `101 Ahead on Our Way`, FF6 `102 The Mines of Narshe`)
and the verification method are in docs/104 §6/§7.

## 6. The compatibility question ("opens up a lot of games") — now measured

Sony SEQ+VAB **is** the PlayStation's standardised music format — defined in Sony's own PSY-Q manuals and
implemented by the optional `libsnd` SDK library — so FF5 PSX and FF1 Origins use it because they linked the
SDK. But it is **not the default**: PS1 music is a mix of streamed CD audio, Sony's SEQ+VAB, Square's AKAO,
and several third-party sequencers (Konami KDT1, Heartbeat SEQQ, Tamsoft TSQ/TVB, …).

The magic census measured this (docs/105 §10): **297 commercial PS1 PSF sets** sampled across publishers
(every set ≤2 MB plus all TOSE sets and a cross-publisher sample of larger ones), two-pass validated:
**269 = 90.6 % are Sony SEQ+VAB (93.1 % of sets with a parsed PSF body)**; 6 AKAO (+ local FF7/8/9), 5
"VAB-only" custom sequencers, 4 Sony SSSQ/SSHD, 1 Dragon Quest SEQQ/`qQES`, 8 streamed/no body, 4 other.
Publisher spread includes Konami 12, Namco 10, Media Works 10, SCE 9, Capcom 9, Artdink 9, Success 8,
Human 7, Bandai 7, Tecmo 7, plus western publishers — so the family is not Square/Japan-only.

**The TOSE SNTp engine appears in exactly two games.** All 297 sets scanned: zero SNTp outside the local
FF6/CT controls; the complete TOSE stratum (6 TOSE sets) uses Sony SEQ+VAB in 5 of 6 and still zero SNTp.
So: a generic SEQ+VAB importer is the highest-leverage non-AKAO PS1 input; the SNTp work buys FF6 and CT
PSX (plus any TOSE title a future scan can prove), not the whole catalogue. (docs/105 §1, §6, §10.)

## 7. Deliverables and evidence

| Document | What it is |
|---|---|
| `100-psx-ff5-sony-seq-vab.md` | FF5 PSX container, Sony SEQ format + full corpus census, VAB v7, measured effect laws, oracle validation |
| `101-psx-ff1-ff2-origins.md` | FF1 Origins image model + per-document table + differences from FF5; FF2 Origins as AKAO V3.2 |
| `102-psx-ff6-ct-tose-format.md` | The TOSE SNTp engine: container, bank, sequence bitfields, complete 0x80-0xFF opcode table, note semantics, effects catalogue, driver architecture |
| `103-psx-ff6-ct-corpus-and-validation.md` | Independent FF6/CT corpus census (160 docs), structural identity, loop/legato census, oracle validation, anomalies |
| `104-psx-to-ff9-conversion.md` | Target capability summary, per-family mapping laws, effects coverage, phased conversion plan and feasibility verdict, worked examples |
| `105-psx-external-references-and-coverage.md` | Sony PSY-Q documentation, public traces, engine attribution, fixture provenance/hashes, coverage outlook |
| `106-psx-input-research-overview.md` | This document |
| `scratch/psxresearch/` | Every probe script, census JSON, disassembly dump and oracle trace used above (not shipped in the product) |

Reproduction commands live at the end of each document. The measurement oracles were the PSF-SPU-Player's
headless `psf_spu_trace`/`ff8_pc_trace` tools (never the GUI) plus static MIPS disassembly with capstone;
fixtures were never modified (scratch copies only).

## 8. Status: what is measured, inferred, open

**Measured:** every container/bank/sequence layout for all four corpora; the Sony SEQ/VAB field structures
and effect laws; the complete TOSE SNTp opcode set and note semantics; all corpus counts cited above;
legato/loop censuses; FF9 target laws (legato/tie/release) and the mapping coverage; fixture provenance
(the real `ct.psflib`, the `ff6.psflib` reconstruction); the FF6/CT oracle validation.

**Inferred (named as such in the documents):** TOSE engine attribution (developer metadata; the name is
nowhere public); some SNTp command field names (`0xA1`, `0xA3`, `0xA4`, `0xB0`-`0xB8`); the FF6 retail
driver binary (data format is confirmed; the PSF host is CT's code).

**Open:** exact per-tick scheduling/interleaving for the SNTp engine's very first events (docs/102 §13);
per-song-vs-library sample-table divergence for some SNTp songs; `0x86` marker-scan semantics (zero
occurrences); VAB program-volume × tone-volume exact product law; FF9 `0xCC` slur semantics; the FF9
importer's two-tick-cut question above.
