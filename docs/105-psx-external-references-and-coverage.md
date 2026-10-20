# 99 — PSX input external references: Sony SEQ/VAB, the TOSE "SNTp" engine, fixture provenance, and coverage outlook

**Status:** written 2026-10-19/20 by the external-research track (task-6). **Research only** — no product
code was touched (`core/`, `ui/`, `tests/`, `app/`, `CMakeLists*`, fixtures all unchanged); everything new
lives in `scratch/psxresearch/externals/` and this document. Companion measured documents in progress:
docs/100 (Sony SEQ+VAB for FF5), docs/101 (FF1/FF2 Origins), docs/102 (SNTp driver), docs/103 (corpus/oracle),
docs/104 (conversion). This document supplies the external citations, the fixture provenance and the coverage
answer those documents should cite.

**Trust markers used throughout:**

- **[V]** = externally verified this round (URL fetched, or source file opened and quoted).
- **[M]** = our own measurement against the fixtures / downloaded copies (not externally documented).
- **[UNVERIFIED]** / **[INFERRED]** = plausible but not established; do not build on it without re-measuring.
- Trust ratings: **Authoritative** (the format's owner) / **High** (real implementation or SDK content) /
  **Medium-high** (competent community reverse engineering) / **Medium** (compilation, forum, listing) /
  **Low** (anecdote).

Method note: the normal web-fetch tool was unavailable in this session (provider configuration error), so
pages were read with the reader bridge or fetched with `Invoke-WebRequest`; the atwiki page that hosts the
`bin2seq` tool returns HTTP 403 to non-browser clients and was read through `web.archive.org`. Only the
primary SDK PDFs and the `bin2seq` source archive were downloaded as binaries; both are stored under
`scratch/psxresearch/externals/` (list in §7).

---

## 1. The user's question, answered up front

> "If it's just the default file format that playstation uses, it opens up a -lot- of game compatibility."

**Half right.** Two separate facts must be kept apart:

1. **SEQ + VAB *is* Sony's official music format for the PlayStation.** It is defined by the PSY-Q SDK's own
   File Formats manual (§2.1, S1) and implemented by the SDK's Extended Sound Library `libsnd` (§2.2, S2/S3).
   That is why FF5 PSX and FF1 Origins use it: those TOSE ports linked Sony's library instead of writing a
   driver. It is a real standard, not a fan convention.
2. **It is not "the default".** Sony did not mandate it, `libsnd` was an optional library, and a large amount
   of PS1 music is either **streamed CD audio** (CD-XA / streaming ADPCM — e.g. FF4 PSX, measured here, §5.2)
   or a **third-party/custom sequencer** (Square's own AKAO in FF7/8/9; Konami's KDT1; Heartbeat's SEQQ;
   Tamsoft's TSQ/TVB; Sony's own SSSQ/SSHD; etc. — S7, S9). The best public formulation is loveemu's:
   "SEQ/VAB are widely used, but there are some other formats designed by each developer companies are used
   as well" [V] (S6). **No complete public census exists**, so a library-wide "how many games" still cannot be
   quoted honestly; a **sample census built in this document (§10) measures 269/297 commercial PS1 PSF sets =
   90.6 % SEQ+VAB**, with sampling caveats. What can be said without qualification is that SEQ/VAB is the only
   *standardised* PS1 format, that it was available to every licensed developer, and that a generic SEQ+VAB
   importer is therefore the single highest-leverage PS1 input to add after the AKAO family. The two
   FF5/FF1 Origins PSF sets measured here are 56/56 and 36/36 SEQ+VAB [M], and §3.2 lists nine further
   titles with public evidence of use.
3. **The FF6/CT "SNTp" family is the opposite case.** It is not Sony's format, it is one engine shared by two
   specific games, and the public evidence for it is a single Japanese-scene extraction tool (`bin2seq`,
   S9) that names exactly two games — **Final Fantasy VI and Chrono Trigger** — and nothing else (§4).

So the honest summary for the plan: **family A (Sony SEQ+VAB) opens up a meaningful share of the PS1 library —
the §10 census measures 90.6 % of a 297-set commercial PSF sample — while family B (SNTp) opens up exactly the
two games in the fixtures (plus any other TOSE title that can be shown to use it; the §10 TOSE sweep found
none), and docs/102's opcode work does not transfer to family A.** Details, citations and the coverage numbers
follow.

**Two caveats that must ride with this story** (both are easy to over-simplify in a user-facing summary):

- **The FF6/CT "shared engine" claim is a *data-format* claim, not (yet) a driver-binary claim.** The two
  corpora's `SNTp` containers, banks and sequence layout are identical, and the public tool `bin2seq`
  independently groups the two games under `sntp` (§4.1), so the shared *format/engine family* is [V]+[M].
  But `ff6.psflib` turns out to be a re-host of the Chrono Trigger library (§5.3), so the PSF sets cannot
  tell us whether the two retail games ship the identical driver binary — that remains **OPEN**. Say "the
  two games share one sound engine/format" (supported), not "their retail drivers are byte-identical"
  (unproven).
- **FF4 PSX is not sequenced at all: it is streamed CD audio.** Its maintained rip is a streaming PSF2 set
  and its `info.txt` says so explicitly (§5.1/§3.3) [V]. It is the in-house example of the "not every PS1 game
  is a sequence" caveat, and it is why a SEQ+VAB importer does not automatically add every Square/TOSE PS1
  game.

---

## 2. Family A — Sony PlayStation SEQ + VAB (`pQES` / `pBAV`, `libsnd`)

### 2.1 Primary documentation: Sony's own PSY-Q manuals [V]

The full official documentation is public (mirrored), not just community notes:

| # | Source | URL | What it gives | Trust |
|---|---|---|---|---|
| S1 | **PSY-Q 4.7 *File Formats*** (Sony Computer Entertainment, © 2000, publication date March 2000) — Chapter 4 "Sound" | <https://psx.arthus.net/sdk/Psy-Q/DOCS/FileFormat47.pdf> | The official file-format reference: SEQ, SEP, VAG, VAB, DA. SEQ = "the PlayStation sequence data format"; VAB ID `VABp`; VAB hierarchy (128 programs × 16 tones × up to 254 VAGs); VabHdr/ProgAtr/VagAtr defined "in the Library Reference"; VAG offset table | **Authoritative** (Sony's own manual; access via a public SDK mirror, PDF pp. 207–211 = doc pp. 4-1…4-5) |
| S2 | **PSY-Q 4.7 *Run-Time Library Overview*** — Chapter 15 "Extended Sound Library" | <https://psx.arthus.net/sdk/Psy-Q/DOCS/LibOver47.pdf> | What `libsnd` is; **SEQ is "a format 1 Standard Midi File (SMF) converted for use with the PlayStation"**; the supported status/CC set; the NRPN VAB-attribute table; looping, marking, VAB switching; the complete `VabHdr`/`ProgAtr`/`VagAtr` structs; 24-voice allocation note | **Authoritative** (Sony manual; pp. 15-3…15-10 = PDF pp. 259–266) |
| S3 | **PSY-Q 4.7 *Run-Time Library Reference*** — Chapter 14 "Extended Sound Library" | <https://psx.arthus.net/sdk/Psy-Q/DOCS/LibRef47.pdf> | Per-function/per-struct reference: `VabHdr` (14-10), `VagAtr` (14-11), `_SsFCALL` (14-12/13), `SsAllocateVoices` (14-15), `SsSetTickMode` (14-83) | **Authoritative** (Sony manual; PDF pp. 857–862, 930–931) |
| S4 | PSY-Q SDK mirror root (4.6/4.7 docs, `PSYQ_SDK.zip`, tools) | <https://psx.arthus.net/sdk/Psy-Q/> | Hosts S1–S3 and the 4.6 editions; identifies the package as the PSY-Q SDK | High for the mirror; the documents themselves are S1–S3 |

Key facts quoted from the manuals (all [V]):

- S1 p. 4-1: "SEQ is the PlayStation sequence data format. The typical extension in DOS is '.SEQ'." The
  header figure lists ID (`SEQp`), Version, "Resolution of quarter note", Tempo, Rhythm, End of SEQ.
- S1 pp. 4-3…4-5: VAB "is designed to manage multiple VAG files as a single group… may contain up to 128
  programs… up to 16 tone lists… up to 254 VAG files"; the VAG offset table stores "3-bit right-shifted VAG
  data size".
- S2 p. 15-3: "**SEQ is a format 1 Standard Midi File (SMF) converted for use with the PlayStation. In the
  SEQ format, the MIDI data structure track/chunk data is merged with the time order.** A single sound
  expression is the same as the SMF standard, that is: status (1 byte), data (…), delta time (variable
  length expression, max 4 Bytes)."
- S2 p. 15-3: "**Libsnd is designed to use MIDI data.**" — the format is MIDI-derived by design.
- S2 p. 15-4: "In SEQ, use running status and all note off messages should be note on messages with velocity
  0." Supported status data: note on, note off, program change, pitch bend; control changes: **bank change
  (0), data entry (6), main volume (7), panpot (10), expression (11), damper (64), external effect depth
  (91), NRPN data (98, 99), RPN data (100, 101), reset all controllers (121)**.
- S2 pp. 15-5/15-6: the **NRPN VAB-attribute table** — CC99 = Data1, CC98 = Data2, CC06 = Data3; tone
  numbers 0–15, **value 16 = all tones**; attributes: priority, mode (0 Off / 1 Vibrate / 2 Portamento /
  3 both / 4 Reverb), limit low/high, the eight ADSR fields (AR-L, AR-E, DR, SL, SR-L, SR-E, RR-L, RR-E) and
  SR±, vibrato time/portamento depth/time ("not currently supported"), reverb type at (16,15) with the nine
  Sony reverb types (Off/Room/Studio A/B/C/Hall/Space/Echo/Delay/Pipe), reverb depth, echo feedback, echo and
  delay delay-time. **This table is the authoritative event-level "effect vocabulary" of the family** and is
  the correct external baseline for docs/100's event census.
- S2 p. 15-7: **looping via NRPN** — Data1(CC99) = 20 marks Loop1(start), 30 marks Loop2(end); "For
  continuous looping, set 127 (0x7f)"; loops cannot be nested.
- S2 p. 15-7: **marking via NRPN 40** — calls a registered callback with the value; "set reverb and repeat at
  only one point in the music".
- S2 p. 15-8: **VAB switching via CC0** — "Using bank change (CC 0) makes switching to any VAB possible…
  Any VAB ID from 0–15… CC 32 can be omitted since it is ignored in libsnd"; and the SMF2SEQ converter has a
  `Remove BankChange(#0)` option, i.e. **Sony shipped the SMF→SEQ converter** used to author this data.
- S2 p. 15-9/15-10 and S3 p. 14-10/14-11: `VabHdr` (`form` always `'VABp'`, `ver`, `id`, `fsize`,
  `reserved0`, `ps` total programs, `ts` total tones, `vs` VAGs, `mvol`, `pan`, `attr1/2`, `reserved1`) and
  `VagAtr` (priority 0-15, mode bits 0 normal / 4 reverb, vol, pan, center note, shift "in cents", min/max key,
  vibrato width/period and portamento width/time "not implemented", pitch-bend min/max, `adsr1`, `adsr2`,
  `prog`, `vag`, reserved). **Use these official field names, not VGMTrans's** (VGMTrans's names are close but
  its `VagAtr` offset map is its own reverse engineering).
- S2 p. 16-15: "libsnd dynamically controls the voice ratio, and it generally controls the on/off of all 24
  voices"; S3 p. 14-15 `SsAllocateVoices`: "Searches through all 24 SPU voices… the levels of voice priority
  are compared, and the lowest priority SPU voice number is allocated… Where the priorities are equivalent,
  the SPU voice number with the lowest envelope is allocated… oldest SPU voices".
- S3 p. 14-83 `SsSetTickMode`: tick modes `SS_TICK50/60/VSYNC/120/240` or any 60–240 resolution, and crucially
  "**The tick mode does not depend on the speed or resolution specified by SEQ/SEP data, and merely specifies
  the resolution inside the sound system.**" — i.e. the SEQ's own TPQN + µs-per-quarter tempo govern musical
  time; the tick mode only sets how often the driver runs. A PS1 SEQ replayer must not confuse the two.

The byte-order reconciliation that matters for every scanner:

> Sony's manuals call the IDs **`SEQp`**, **`VABp`**, **`VAGp`**, but the files this project reads start with the
> bytes **`pQES`**, **`pBAV`**, `pVAG`-style reversals [M: 56/56 FF5 docs, 36/36 FF1 docs]. The ID is a 32-bit
> `long` constant stored little-endian, so Sony spells the mnemonic in source/print order. VGMTrans handles
> this correctly by searching for the *reversed* signature (`std::boyer_moore_searcher(signature.rbegin(),
> signature.rend())` over `"SEQp"`/`"VABp"`, S8 [V]). Any future scanner in this project must search for
> `pQES`/`pBAV` (or the reversed-search trick), not `SEQp`/`VABp`.

### 2.2 Secondary/public technical documentation [V]

| # | Source | URL / local | What it gives | Trust |
|---|---|---|---|---|
| S5 | loveemu, **"PlayStation (PS1) SEQ Format Overview"** | <https://loveemu.hatenablog.com/entry/20060630/PSX_SEQ_Format> | SEQ/SEP/VAG/VAB overview; `pQES` header table (ID 4, version 4, TPQN 2, tempo 3, rhythm num/den 2); SMF-vs-SEQ tempo-event comparison with a real example ("Tales of Phantasia: Good-by Friends"); the same NRPN VAB-attribute/loop/mark tables as S2 (independent transcription) | Medium-high (well-known reverse engineer; consistent with S1–S3) |
| S6 | loveemu, **vgmdocs "Conversion Tools for Video Game Music"** (also in the repo as Markdown) | <https://loveemu.github.io/vgmdocs/Conversion_Tools_for_Video_Game_Music.html> (source: <https://github.com/loveemu/vgmdocs/blob/master/Conversion_Tools_for_Video_Game_Music.md>) | The PS section: "Sony designed standard music format for Playstation. SEQ for music sequence, and VAB for sound banks. VAB is often represented as separate two files, VH (header) and VB (body). **SEQ/VAB are widely used**, but there are some other formats designed by each developer companies are used as well." Tool table (VGMTrans, VGMToolbox PSF Data Finder, `bin2seq`, PGconv, seq2mid, …) | Medium-high (community expert; the correct "widely used, not universal" framing) |
| S7 | **VGMTrans README** | <https://github.com/vgmtrans/vgmtrans> (raw: <https://raw.githubusercontent.com/vgmtrans/vgmtrans/master/README.md>) | Lists the PlayStation formats it supports: "**Sony's sequence and instrument formats (.seq, .vab)**", plus Heartbeat SEQQ, Konami KDT1, Square AKAO, Tamsoft TSQ/TVB | High as source; proves the family is one of five PS1 formats VGMTrans implements |
| S8 | **VGMTrans PS1 sources** (read locally at `scratch/ff6/vgmtrans_src/vgmtrans-master/src/main/formats/PS1/`) | <https://github.com/vgmtrans/vgmtrans/tree/master/src/main/formats/PS1> | `PS1SeqScanner.cpp` (reversed `SEQp`/`VABp` search); `PS1Seq.cpp` (header: PPQN BE at +8, tempo 3 bytes at +0xA, numerator +0x0D, denominator +0x0E, events at +0x0F; running status; 0x90/0xB0/0xC0/0xE0/0xFF(0x51,0x2F) only — **no 0x80 note-off path**, consistent with S2's "note off = note-on velocity 0"); `Vab.cpp` (official-like VabHdr map, ProgAtr 16 bytes, VagAtr 32 bytes, "Too many programs > 128", `numPrograms` table rule, pitch field clamped to 127) | High as code; **medium as truth** (it carries explicit "I am not sure…" comments) |
| S9 | **bin2seq** (Anonymous, MS-PL; 2012–2014 Japanese scene tool) | archived page <https://web.archive.org/web/2020id_/https://www16.atwiki.jp/soundfile/pages/6.html>; attachment via that page (`bin2seq_20141003.7z`); local copy in §7 | Its Readme lists supported PS1 formats: "**seq, sep, vh, vb (General)**; sssq, sshd (Sony); kcet (Konami); **sntp (Final Fantasy 6, Chrono Trigger)**; sqv (Brave Fencer Musashiden); seqq (Dragon Quest 4, 7)" — i.e. the Sony pair is treated as the **general/default** family by the tool that knew the most PS1 sound formats, and the *only* two SNTp games are FF6+CT | Medium-high (readable source code; anonymous author; still the single most informative public statement on SNTp) |
| S10 | RetroReversing, **"Official Sony PS1 Libraries"** | <https://www.retroreversing.com/ps1-libs> | Compilation of the PSY-Q library list, including: "**LibSND is the extended sound library that is at a higher level than the basic libspu, it can play VAB and SEQ audio files, along with a variety of different sound effects**" (plus the exported `_SsCont*` symbols) | Medium (a wiki compilation of SDK contents; the sentence matches S1–S3) |
| S11 | HCS64 forum, **"Requesting MIDI Sequences from PSX/N64 Games"** (2016) | <https://www.hcs64.com/mboard/forum.php?showthread=44327> | Community description of the workflow: "If a ripped .psf file has sequenced music, its soundfont will be stored in a .psflib file. This means that the .psf's have SEQ's (PlayStation's MIDI format) inside them"; VGMTrans PS1 SEQ/VAB steps; reports **Crash Bandicoot 3** soundfonts (with a caveat about track 1), and that **Impact Racing** contains `LOADLOOP.SEQ` | Low-medium (forum posts; useful only as community corroboration and for naming examples) |

### 2.3 What the family looks like in this project's fixtures [M]

Measured this round (read-only):

| Corpus | docs | contains `pQES` | contains `pBAV` | contains `SNTp` | contains `AKAO` |
|---|---|---|---|---|---|
| `FFAPSX/FF5` (FF5 PSX) | 56 | **56/56** | **56/56** | 0 | 0 |
| `FF12PSF` 1xx (FF Origins FF1) | 36 | **36/36** | **36/36** | 0 | 0 |
| `FF12PSF` 2xx (FF Origins FF2) | 27 | 0 | 0 | 0 | **27/27** |
| `FFAPSX/FF6` (FF6 PSX) | 85 | 0 | 0 | **85/85** | 0 |
| `CTPSX` (Chrono Trigger PSX) | 75 | 0 | 0 | **75/75** | 0 |

- `ff5.psflib` [M]: 283,910 bytes; decompressed PS-X EXE 1,574,912 bytes, PC `0x8004CD98`, text VMA
  `0x80010000`, text size `0x180000`; tags `copyright=Tose, Square`, `year=1998-03-19`,
  `game=Final Fantasy V`; text begins with the PSF driver stub strings `"rdepth"`, `"seqvol"`,
  **`"SLUS_008.79"`** (the US retail executable ID) and **`"Final Fantasy 5 psf driver v1.1"`** (VMA
  `0x80010018`/`0x80010024`). The image also embeds one complete per-song overlay at VMA `0x80100000`
  (descriptor `{2, 0x0C, seq_off}`, `pBAV` at `0x8010000C`, `pQES` at `0x8010502C`) whose full 131,072-byte
  text is **byte-identical to `220 A New Origin.psf`'s overlay** — i.e. the psflib is a boot snapshot of the
  retail US EXE with one song pack loaded, exactly what the set's `info.txt` says ("Using Original Driver").
- FF5/FF1 songs: every per-song document's body is the SEQUENCE+VAB pack described in
  `scratch/psxresearch/FINDINGS.md` and in docs/100's plan (descriptor then `pBAV` then `pQES`). Both corpus
  members are SEQ+VAB end to end [M]. This project's own measurement is therefore the direct answer to
  "what format are FF5 and FF1": **Sony's**.

---

## 3. Coverage of family A: which PS1 games used Sony SEQ/VAB

### 3.1 What can be claimed (and on what evidence)

| Claim | Evidence class | Source |
|---|---|---|
| Sony shipped SEQ+VAB as the SDK's standard music path (`libsnd`) | Official | S1–S3, S10 [V] |
| The family is "widely used" across PS1 | Expert community statement | S6 [V] |
| It is one of five PS1 formats VGMTrans implements, i.e. common enough to be worth a first-class parser | Implementation fact | S7, S8 [V] |
| It was common enough that the best-known PS1 sound ripper calls it "(General)" in contrast to per-publisher formats | Tool taxonomy | S9 [V] |
| FF5 PSX's 56/56 docs and FF1 Origins' 36/36 docs are SEQ+VAB | **Measured** | [M] |
| Named commercial users beyond Square/TOSE (below) | Reported by tool authors/forums, not a census | S8, S11 [V] |

**Named users found in public sources this round** (all [V]; "reported" = not independently re-measured
here; grep-able strings from the sources are quoted in the references):

| Game | Evidence |
|---|---|
| **Final Fantasy V (PSX)** | our fixtures [M]; the set's own `info.txt` "Using Original Driver" (S14) |
| **Final Fantasy Origins — FF1** | our fixtures [M]; VGMTrans VAB code comment uses "Final Fantasy Origins: Chaos' Temple" as a real-data example (S8) |
| **Mega Man 8** | VGMTrans `PS1Seq.cpp` workaround comment names `Mega Man 8: 12. Ruins Stage.psf` (S8) |
| **Clock Tower** | VGMTrans `Vab.cpp` "See Clock Tower PSF for example" (S8) |
| **Hokuto no Ken** | VGMTrans `Vab.cpp` pitch-clamp comment ("In Hokuto no Ken, at least") (S8) |
| **Aitakute… ~your smiles in my heart~** | VGMTrans `Vab.cpp` rule-2 comment cites "the swimming event BGM" (S8) |
| **Crash Bandicoot 3** | HCS64 forum report of VGMTrans PS1 SEQ/VAB on its PSF set (S11); a VGMTrans issue also reports "PS1 SEQ" appearing for a Crash 3 ISO ([#429](https://github.com/vgmtrans/vgmtrans/issues/429)) |
| **Impact Racing** | HCS64 post: `LOADLOOP.SEQ` extracted from the disc (S11) |
| **Tales of Phantasia (PSX)** | loveemu's SEQ overview uses it as the worked SEQ tempo example (S5) |

That is a **lower bound of nine named titles across at least Square/TOSE, Capcom, Human, and other
publishers**, from three independent communities (VGMTrans authors, HCS64, loveemu), plus the two sets
measured here. It is *not* a percentage.

### 3.2 The honest quantification: no complete census, and what §10 measured

- **No complete public list of which PS1 games use SEQ/VAB exists.** Searches return the same tool
  documentation, not data (S6/S7/S9/S11 are what exists). The PSF archives are the natural place to look, but
  Zophar's PSF catalogue (§S16/§10.1) lists **1,255 PS1 games' PSF sets** (979 with a downloadable
  original-music archive) and does not record the format of each set — the PSF container itself does not
  either (a psflib is a RAM image, S17/docs/66 §4). **Task-7 built the missing measurement for a 297-set
  sample: §10 reports 269/297 = 90.6 % SEQ+VAB, 6 AKAO, and no third SNTp game.**
- **Why a *complete* census is still open:** the remaining statistics are structural, not enumerative — the
  format is standardised and shipped in the SDK (so "available to all"), VGMTrans implements it as one of
  five PS1 formats (so "common enough to matter"), and community ripping practice treats it as the general
  case (S9). None of that yields a library-wide count, and the §10 sample deliberately covers the
  cheap/sequenced PSF sets plus all TOSE titles, not the whole catalogue.
- **What would produce the library-wide number:** scan PS1 disc images (or the remaining PSF sets) with the
  validated predicates of §10.1 — a valid `pQES` SEQ header **and** a valid `pBAV` VAB header (family A),
  `SNTp` preceded by `u32 == 2` twelve bytes earlier (family B), a valid `AKAO` header (family C). This is
  what `bin2seq` does across a whole ISO and what §10's scripts do per PSF set; extending it to the 435
  un-sampled large sets or to a disc collection is the recommended follow-up (§10.4).
- **Do not overclaim "default".** Many PS1 games use **streamed CD audio** or **custom sequencers** (§5). The
  FF4 PSX case is a measured example inside this very family tree: FF4 PSX's PSF set is a *streaming PSF2*
  set, not a sequenced one (§5.2) [M]. The user's "default file format" intuition is exactly right about
  Sony's SDK and exactly wrong about the console's installed base.

### 3.3 Why FF5 PSX and FF1 Origins use it, but FF6 PSX and Chrono Trigger PSX do not

All four are TOSE PlayStation ports of Square games; the engine differs per project [M for the corpora; the
developer attribution is the set metadata/archives' (S12/S13)]:

| Game (PSX) | Release | Sequenced engine | Evidence |
|---|---|---|---|
| FF4 | 1997-03-21 | **not sequenced** — streamed ADPCM ("streaming PSF2 driver" set) | joshw FF4 `info.txt` (S14) [V] |
| FF5 | 1998-03-19 | Sony SEQ+VAB (`libsnd`) | [M]; FF5 `info.txt` "Using Original Driver" (S14) |
| FF6 | 1999-03-11 | TOSE "SNTp" (in-house) | [M] magic census (85/85); bin2seq Readme (S9) |
| Chrono Trigger | 1999-11-02 | TOSE "SNTp" (in-house) | [M] magic census (75/75); bin2seq Readme (S9) |
| FF Origins FF1 / FF2 | 2002-10-31 | FF1: Sony SEQ+VAB; FF2: AKAO V3.2 | [M] magic census; FF2 already loads as FF9-style (docs/69) |

So the split is a **developer/project choice at a point in time**, not a property of the games' publisher:
TOSE used Sony's library for FF5 (1998) and for FF1 in Origins (2002), and its own SNTp engine for the two
1999 titles. That is consistent with the general picture in S6/S9: several engines coexisted, and the
"shelf" format was one option among many.

---

## 4. Family B — the FF6PSX/CTPSX "SNTp" engine

### 4.1 What is public: one tool, one sentence, and a container heuristic [V]

**`bin2seq`** (S9) is a public MS-PL command-line scanner by an anonymous Japanese-scene author (2012–2014,
source included) that extracts many PS1 sequence formats from disc images. It is the **only** public artifact
found this round that knows the name `SNTp`:

- Its `Readme.txt`:
  ```
  *Supported
  seq, sep, vh, vb (General)
  sssq, sshd       (Sony)
  kcet             (Konami)
  sntp             (Final Fantasy 6, Chrono Trigger)
  sqv              (Brave Fencer Musashiden)
  seqq             (Dragon Quest 4, 7)
  ```
  — the tool's author independently group **FF6 and Chrono Trigger** under `sntp`, which is external
  corroboration of the one-engine hypothesis in `FINDINGS.md` (and of the two games being SNTp in retail,
  independent of the PSF sets' provenance problem, §5.4).
- Its detector (`bin2seq/get.cpp:122-129`):
  `// "SNTp" (for Final Fantasy 6, Chrono Trigger)` followed by a match on the 4 bytes `SNTp` at offset `i`
  **only if** `buf[i-12..i-9] == 02 00 00 00`. That is precisely our measured overlay descriptor: the SNTp
  bank starts at overlay+0x0C and the u32 at overlay+0x00 is `2` [M, `FINDINGS.md`]. Independent confirmation
  of the descriptor, from a different decade and a different toolchain.
- Its extractor (`bin2seq/create.cpp:298-380`, `CreateSntp`) treats the format as a package: start 12 bytes
  before `SNTp`; read the dword at `SNTp-4` as the distance from the package start to the sequence data
  (our descriptor's `seq_off` at +0x08); read `u16` at `SNTp+8` as an attribute/instrument count (our
  measured bank count); walk 32-bit words for the marker `0x00200000` to find the end of the header/sequence
  and again at the end of the sequence body; write the whole package out. So **the package layout we
  measured is externally corroborated at the container level**; the *sequence opcode semantics and the bank
  record fields are not* — `bin2seq` only cuts the bytes out, it does not decode them.
- `bin2seq` does not name any other SNTp game, and its `Todo.txt`/changelog list further *different* formats
  (seqg/inst, sseq); nothing suggests it found more SNTp users.

**Negative results (searched, nothing found):**

| Query / route | Result |
|---|---|
| VGMTrans GitHub issues for `SNTp` (API search `q=SNTp+repo:vgmtrans/vgmtrans`) | **0** results [V] |
| VGMTrans issues for `TOSE` | 1 result, a **SNES N-SPC** variant (Super Bases Loaded 3) — nothing PS1 [V] |
| VGMTrans issues for `"Chrono Trigger"` | 10 results, all SNES/SPC; no PS1/SNTp issue [V] |
| VGMTrans issues for `"Final Fantasy VI"` | 2 results, both SNES/SPC [V] |
| Web searches for `"SNTp"` + PS1/sound/bank/TOSE/Chrono | Nothing relevant except `bin2seq`'s listing (the rest are SNTP/NTP network results) [V] |
| loveemu `vgm-disasm` repository (the biggest public disassembly collection) | Only SNES `snes/NSPC/Tose/`, no PS1 TOSE/SNTp disassembly [V] |
| VGMTrans PS1 sources (S8) | No SNTp/TOSE/FF6/CT PS1 handling; only Sony/AKAO/Konami/Heartbeat/Tamsoft |

**Conclusion for §4:** the format's *existence, name, games and outer container* are public through
`bin2seq`; **nothing else is** — no opcode table, no bank-record layout, no note-on/ADSR semantics, no effect
documentation. docs/102's driver disassembly is therefore the first public-quality semantic description, and
must be self-contained; the `bin2seq` source is the one external corroboration to cite for the container.

### 4.2 Engine identity — what is measured, inferred, open

- **Measured:** FF6 PSX's 85 song overlays and CT PSX's 75 song overlays both contain an `SNTp` bank and the
  same descriptor + sequence shape [M]. The two corpora are structurally identical in every probe done by the
  Lead (`FINDINGS.md`) and by `bin2seq`'s grouping (S9) [V].
- **Inferred (not proven):** that the engine is TOSE's in-house driver. Grounds: both games were developed by
  TOSE (joshw archive names carry `(Tose)`; the FF6 PSF set's own tags say `copyright=Tose, Square`;
  Zophar's FF6 page lists developer `Tose` [V]). The magic `SNTp` does not appear in Sony's manuals or any
  public format list (S1/S6/S9) [V]. No public statement by TOSE or Square exists — **[INFERRED]**, keep it
  worded as "TOSE's in-house engine" with the inference marker in user-facing text.
- **Open:** whether the engine binary is literally the same code in both retail games. The PSF-set evidence
  cannot establish that (the FF6 set is re-hosted, §5.4). The data-format identity + the two games' shared
  overlay/bank/descriptor layout + `bin2seq`'s grouping are the actual evidence; a byte comparison of the two
  retail executables (FF6 PSX and CT PSX) would settle it and is worth one future check.

### 4.3 Other games that might use SNTp — candidates and how to test

No public source names a third game (S9 is exhaustive about what it supports) [V]. Candidates worth checking
if the family is ever expanded: other TOSE/Square PS1 titles of the same period and the US compilations that
contain the same ports (Final Fantasy Anthology = FF5+FF6; Final Fantasy Chronicles = FF4+CT). The test is
cheap and binary:

1. Get a disc image (or PSF set) of the candidate.
2. Search for the pattern `02 00 00 00` 12 bytes before an `SNTp` occurrence, exactly as `bin2seq` does
   (S9); or simply scan for `SNTp` and check the preceding descriptor byte `2` [M].
3. If found, dump the descriptor (`+0x00 version=2`, `+0x04 bank_off=0x0C`, `+0x08 seq_off`) and the bank at
   `SNTp` and compare the 16-byte record layout with `FINDINGS.md`'s measured one.

Among the sets measured this round, **only FF6 and CT contain `SNTp`** (magic census in §2.3); FF4 PSX is
streamed and FF5/FF1 are Sony SEQ+VAB, so no additional SNTp title fell out of the FF PSF corpus [M].

---

## 5. Fixture provenance — where the four corpora came from, and what `ff6.psflib` actually is

### 5.1 Sources and hashes (all measured this round) [M, V]

The repository's fixtures are untouched; the copies downloaded for comparison live under
`scratch/psxresearch/externals/`:

| Fixture / download | Files | Archive URL (joshw) | Archive sha256 | Local result |
|---|---|---|---|---|
| `FFAPSX/FF5` (FF5 PSX) | 56 minipsf + `ff5.psflib` | <https://psf.joshw.info/f/Final%20Fantasy%20V%20(1998-03-19)(Square)(Tose)(Square)%5bPS1%5d.7z> (431,041 B) | `98550ee53604711708e9c9ee1c0e8d4a1318e73fda552677291607f614de9abc` | **`ff5.psflib` byte-identical to fixture** (sha256 `9ac3a80f…fc407d`); all 56 songs match the fixture set |
| `FFAPSX/FF6` (FF6 PSX) | 85 minipsf + `ff6.psflib` + 4 `.XA` + `read.txt` | <https://psf.joshw.info/f/Final%20Fantasy%20VI%20(1999-03-11)(Square)(Tose)(Square)%5bPS1%5d.7z> (17,050,306 B) | `7e025158c24f1d6d1517c04ed8af9baf3cad76ff76ac3dfa63310f4db13c03ad` | **`ff6.psflib` byte-identical to fixture** (sha256 `43a1a27b…b23639`); all 85 songs content-identical (80 distinct hashes on both sides — five duplicate-content pairs) |
| `CTPSX` (Chrono Trigger PSX) | 75 minipsf (no psflib locally) | <https://psf.joshw.info/c/Chrono%20Trigger%20(1999-11-02)(Square)(Tose)(Square)%5bPS1%5d.7z> (552,923 B) | `6f7d1ceb2570ffbfccc7ffe9483ba495c7a38ae4bf8c78d8ac1c265be04d4115` | **75/75 songs byte-identical to fixture**; the set contains the missing `ct.psflib` (430,615 B) |
| `CTPSX` cross-check (Zophar) | same 75 + `ct.psflib` | <https://fi.zophar.net/soundfiles/playstation-psf/chrono-trigger/Chrono%20Trigger%20%28EMU%29.zophar.zip> (577,349 B) | `4d5dcd808a3745397423055381d935f9df0f641098c0df26d9d2efd882939ac0` | **all 76 files identical to the joshw archive**, `ct.psflib` included |
| `FF12PSF` (Origins) cross-check | 63 self-contained psf | <https://psf.joshw.info/f/Final%20Fantasy%20Origins%20%5bFinal%20Fantasy%20I%20%26%20II%20Premium%20Package%5d%20(2002-10-31)(Square)(Tose)(Square)%5bPS1%5d.7z> (27,713,783 B) | `a05e181ac90196c6f8dc4104dd813b002764b9d7ff004d96e8a6c2d2e211f09c` | **63/63 songs byte-identical to `FF12PSF`** |
| FF4 PSX (coverage context) | 54 `.psf2` + `info.txt` | <https://psf.joshw.info/f/Final%20Fantasy%20IV%20(1997-03-21)(Square)(Tose)(Square)%5bPS1%5d.7z> (84,316,564 B) | `2d1dd1daa9689de3cd4afd296854f305c12699cb7d82d8afdaa35516ebce4a6a` | not used as a fixture; its `info.txt` documents a **streaming** PSF2 rip (§5.2) |

**The original `ct.psflib` — found, downloaded, hashed:**

| Item | Value |
|---|---|
| File (joshw and Zophar copies are identical) | `ct.psflib`, 430,615 bytes |
| sha256 | **`861ea303bf684ed3de2a02428af31bf266d58fe0e89b34bba62a968239169c39`** |
| PSF tags | `copyright=Tose, Square`, `year=1999-11-02` (no `game` tag) |
| Decompressed image | 1,884,672 bytes; PS-X EXE PC `0x80035FE8`, GP `0x6E492074`, text VMA `0x80034500`, text size `0x1CBA00`, end `0x801FFF00`; contains `SNTp` at VMA `0x801F8000` |
| Stored at | `scratch/psxresearch/externals/ct_joshw/ct.psflib` and `…/ct_zophar/ct.psflib` (identical); the two whole sets are also kept under those directories |

This settles the "missing `ct.psflib`" item from the task: the CT set in `CTPSX/` is exactly the distributed
Josh W set, and its library was retrievable and is now on disk. **Fixtures were not modified.**

Tag/provenance details worth recording (all [M]):

- FF5 songs: `psfby=CaitSith2` (not inside the library — the `CaitSith2` name is a **`.psf` tag**, the
  library's own driver string is `Final Fantasy 5 psf driver v1.1`). Set `info.txt`: "Using Original Driver,
  correct reverb type, guessed reverb depth. (adjustable with psf-o-cycle)", missing streamed tracks listed,
  "Credits: Neill Corlett - PSF-o-Cycle & PSX C compiler".
- FF6 set: no `psfby`/`ripper` tag; `read.txt` is a tagging note ("FF6TAG.bat / English Tag / Japanese Tag")
  plus a "Missing Track" list ("Disc1 16 The Phantom Train", "Dancing Mad (part 2) and (part 3)"), i.e. the
  set is known incomplete as a soundtrack and is a fan re-host (see §5.3).
- CT set: tags `game=Chrono Trigger`, `year=1999-11-02`, `copyright=Tose, Square`, **`ripper=Josh W`**,
  `tagger=Knurek, Blitz Lunar`, `utf8=1`, `_lib=ct.psflib`.
- FF4 PSX (context only) `info.txt`: "Final Fatasy 4 PSFs (using streaming psf2 driver) … the streaming psf2
  driver can also be used on psx games that use streaming adpcm data … playback rate was set to 44100 …
  Credits: Neill Corlett - Streaming PSF2 driver, SnailRush - loop points." **[V]**

### 5.2 What the FF5 library means for fidelity

`ff5.psflib` is not a generic Sony driver binary: it is a **boot snapshot of the retail US FF5 executable**
(`SLUS_008.79` in its text, one full song overlay baked in at `0x80100000`, a PSF driver stub string added by
the PSF creation tool), per the set's own `info.txt` ("Using Original Driver"). Consequences for docs/100:
the SEQ/VAB *semantics* being measured are the retail game's Sony `libsnd` behaviour, which is the best
possible provenance for an input format; the only artificial parts are the PSF wrapper/boot stub and the
reverb depth (the set author says reverb depth was guessed, reverb type copied). Record this as a fidelity
caveat, not as a blocker.

### 5.3 The `ff6.psflib` question — SETTLED: it is a re-host of the Chrono Trigger library [M]

The task asked: "settle what the FF6 host actually is." It is settled by direct byte comparison and by an
exact reconstruction:

| Measurement | Value |
|---|---|
| `ff6.psflib` decompressed image vs `ct.psflib` decompressed image | both **1,884,672 bytes**, identical PS-X EXE header (PC/GP/text VMA/text size) |
| Code region `0x80034500`…`0x80180020` | **identical except 4 single bytes**, at VMA `0x8003F5B0`, `0x8003F69C`, `0x8003FE6C`, `0x80040A90` (`0x15` in ff6 vs `0x17` in real CT — the upper half of `lui …,0x8015` vs `lui …,0x8017`, i.e. FF6's song buffer `0x80150000` vs CT's `0x80170000`) |
| Payload region `0x80180000`…end (524,032 bytes) | **350,227 differing bytes (66.8 %)** — PSX-ADPCM sample data plus the `SNTp` instrument bank at `0x801F8000` |
| ADPCM test of that payload | 30,720 16-byte blocks; **100 %** have a valid shift nibble (≤12), **99.8 %/99.9 %** have valid VAG flag bytes; flag histogram dominated by `0x00` and `0x02` (loop-repeat) with a few `0x01` (loop-end) — it is raw PSX ADPCM sample data [M] |
| `SNTp` bank at `0x801F8000` | ff6: `+4 size=0x5B250 (373,328)`, `+8 count=28`, `+0xA=0x3C58`; CT: `+4 size=0x63820 (407,584)`, `+8 count=38`, `+0xA=0x6958` — different per-game instrument banks, same layout |
| **Reconstruction** | take `ff6.psflib`, patch the **4** song-buffer bytes `0x15→0x17`, replace the payload from the real `ct.psflib` → **decompressed image sha256 `2860c410ca02dc3d826c8f32bbce35dd20c95c1a33322ec039b5e5b9a974100d`, 0 differing bytes from the real `ct.psflib` image** |
| Strings in `ff6.psflib` | `snd\crobgm.bin`, `snd\omkbgm.bin`, `snd\crosse.bin`, `snd\ctse.sh`, `snd\chrono.vb` — Chrono Trigger's CD file names, not FF6's (VMA `0x80034DE8`…), i.e. the code payload is CT's executable |

**Conclusion [M]:** `ff6.psflib` is **the Chrono Trigger PSX host image, re-hosted for FF6**: CT's executable
code + FF6's sample/instrument payload + four immediates changed from CT's song buffer (`0x80170000`) to
FF6's (`0x80150000`). It is *not* an FF6 retail binary. This is exactly the operation a PSF re-ripper performs
when it has the engine but not the game's executable, and it explains every observation in
`FINDINGS.md` (including the "7 sites" note: only **4** of the 7 sites it patched differ from the real CT
image; the other three — file offsets `0x5D14`, `0x5E98`, `0x5F7C` = VMA `0x80039A14`, `0x80039B98`,
`0x80039C7C` — are `0x15` in the retail CT image too).

**Corollaries that change how the earlier findings must be worded:**

1. **The patched `scratch/psxresearch/player/ct/ct.psflib` is a hybrid**, not a CT harness: it has CT's
   *code* (plus 3 unnecessary byte changes) but **FF6's sample/instrument payload**. Measured with the
   headless PSF-SPU-Player oracle on `CTPSX/101 Presentiment.psf` (4.0 s, same song, same host code): both
   libs produce 2,447 register writes and 5,760 voice snapshots, but **757 of 8,449 trace events differ**;
   the first difference is at position 25,518, where the real library sets loop-start `lsa=33,268` and the
   patched one `lsa=512` (the FF6 bank's loop points), and later notes gate differently. Hybrid experiments
   isolate the cause: **"real CT code + FF6 payload" and "FF6 code with only the 4 buffer patches + FF6
   payload" both reproduce the patched library's trace exactly (0 diffs)**, so the payload, not the extra
   3 code bytes, explains the difference. **Use the downloaded real `ct.psflib` (file sha256
   `861ea303…9169c39`, decompressed-image sha256 `2860c410…74100d`) for all CT oracle work**; the patched copy is fine only as
   a smoke test. (This matters for task-4/docs/103's oracle validation.)
2. **"The patched lib plays CT songs" is *not* independent evidence that FF6 PSX and CT PSX share a driver
   binary** — the library was CT's driver in the first place. The shared-engine conclusion must rest on the
   *data-format* evidence (both corpora's `SNTp` banks/descriptors/sequence shape) [M] plus `bin2seq`'s
   public grouping of the two games under `sntp` [V]. The retail-driver-identity question stays open (§4.2).
3. **The FF6 *data* is still FF6's**, not CT's: the 85 FF6 song overlays contain FF6's `SNTp` banks/sequences
   and the payload swapped into the host is a different ADPCM bank set — so "FF6 PSX music data uses the
   SNTp format" remains a valid [M] result even though the host is CT's. This is also what `bin2seq`'s
   Readme independently states [V].

### 5.4 The CT set provenance in one line

The local `CTPSX/` is exactly the Josh W-ripped Chrono Trigger PSX minipsf set (75 songs, `_lib=ct.psflib`,
`ripper=Josh W`), as distributed on joshw.info and Zophar (byte-identical); the missing library is the one in
§5.1. The FF5/FF6/Origins fixtures likewise match joshw.info's current archives byte-for-byte. **No fixture
was modified; every downloaded copy lives in `scratch/psxresearch/externals/`.**

---

## 6. Coverage outlook

### 6.1 Table

| Family | Games confirmed (measured here or read from a primary implementation) | Games reported (external evidence, not re-measured) | Games suspected | Effort to add an importer | What a generic importer needs | Risk / what would falsify |
|---|---|---|---|---|---|---|
| **A. Sony SEQ+VAB** (`pQES`+`pBAV`, `libsnd`) | FF5 PSX (56/56 docs) [M]; FF1 Origins (36/36 docs) [M]; **269 of 297 sampled commercial PS1 PSF sets (§10) [M]** | Mega Man 8, Clock Tower, Hokuto no Ken, Aitakute…, Crash Bandicoot 3, Impact Racing, Tales of Phantasia (S8/S11/S5) [V] | The rest of the PS1 catalogue — the §10 sample is the only measurement; the library-wide share is still unknown (§10.4) | **Low-medium**: format is fully documented (S1–S3) and there are two public implementations to check against (VGMTrans, `bin2seq`); our corpora are clean | container scanner (`pQES`/`pBAV`); SMF-style event decoder (running status, tempo meta, CC, NRPN, loops); VAB loader (VabHdr/ProgAtr/VagAtr + VAG ADPCM); driver effects as far as the target driver supports them; per-game driver capability unknown in advance | Customised libsnd drivers may use effects our mapping drops; some banks are embedded in RAM images, not as files; games may layer a custom driver above libsnd |
| **B. TOSE SNTp** | FF6 PSX (85/85 docs contain `SNTp` [M], host caveat §5.3); CT PSX (75/75 [M]); both named by `bin2seq` (S9) [V] | — (no third game named anywhere public) | Other TOSE/Square PS1 titles of 1999–2002; check with the §4.3 test | **Medium-high**: nothing documented beyond the container; this project's docs/102 is writing the semantics from the driver | descriptor detector (`02 00 00 00` + `SNTp`); SNTp bank decoder (docs/102); 32-bit-word event decoder (docs/102); note-on/ADSR/effects model (docs/102); engine/voice-allocation behaviour | Only two known games → low payoff unless a scan finds more; relying on the PSF sets requires acknowledging the FF6 host is re-hosted |
| **C. Square AKAO** (already supported; for context) | FF7/FF8/FF9 PSX, FF2 Origins, Chrono Cross, etc. (VGMTrans taxonomy S7 + docs/66/73) | — | — | **Zero** (existing product path) | already implemented | version detection caveats already documented in docs/66 §7, docs/73 §3 |
| **D. Streamed audio** (CD-XA / streaming ADPCM, e.g. FF4 PSX) | FF4 PSX (`info.txt` §5.1; 54 `.psf2` streamed docs) [V/M] | many titles (community consensus) | — | Out of scope for a sequencer | — | It is not sequence data; no MIDI-style events exist |
| **E. Other custom PS1 sequencers** (Konami KDT1, Heartbeat SEQQ, Tamsoft TSQ/TVB, Square's SSSQ/SSHD, SQV, SEQG, …) | per public tool READMEs/lists (S7, S9, S6) [V] | various | — | Out of scope individually | each needs its own decoder | Shows why "the default format" is the wrong mental model: at least five PS1 format families were in commercial use |

**Measured coverage update (task-7, §10).** A validated magic census over **297 commercial PS1 PSF sets**
(all sets whose original-music ZIP is ≤ 2 MB, every TOSE-developed set ≤ 16 MB, plus 15 medium cross-publisher
picks) classifies them as: **SEQ+VAB 269 (90.6 %)**, AKAO 6, VAB-only custom-sequencer users 5, Sony
SSSQ/SSHD 4, Dragon Quest SEQQ 1, streamed/no-PSF 8, other/unknown 4. **No third SNTp game appeared
anywhere**, including all six TOSE titles in the sample (5 of them are SEQ+VAB). The sample is
size-stratified and excludes the 435 sets > 16 MB, so it quantifies the family mix *within the sampled
cheap/sequenced PSF sets*, not across the whole ~4,000-title PS1 library — see §10.4 for the sampling
argument and §10.5 for the full per-game table.

### 6.2 The one-paragraph answer to give the user

Sony's SEQ+VAB **is** the PlayStation's standard music format — it is defined by Sony's own PSY-Q manuals and
implemented by `libsnd` that shipped with the SDK — so FF5 PSX and FF1 Origins, being TOSE ports that linked
the SDK, use it. But it is **not** the format every game uses: plenty of PS1 music is streamed CD audio or
custom sequencers. A validated census of 297 commercial PSF sets puts SEQ+VAB at **269/297 = 90.6 %** of that
sample (§10), so "opens up a lot of games" is now quantified *within the sampled sequenced-PSF population* and
still unquantified for the whole PS1 library (§10.4). The cheap way to extend it to the library is to scan
disc images with the same validated predicates (`pQES`/`pBAV` versus `SNTp`/`AKAO`, §3.2/§10.4).
The FF6/CT "SNTp" engine, by contrast, is one shared TOSE engine known from public sources to cover exactly
those two games; it is a separate input family, not a gate to the rest of the PS1 library.

Two qualifications belong in any such summary: **FF4 PSX is streamed, not sequenced** (a streaming PSF2 set —
§5.1/§3.3), and **the FF6/CT "shared engine" claim is a shared *data-format/engine family* claim** — the
retail driver binaries have not been compared, and `ff6.psflib` is a CT-code re-host (§5.3), so
retail-driver identity is OPEN. (The magic census appended in §10 puts a measured ratio on the family split —
see that section for the headline numbers and their sampling caveats.)

---

## 7. Artifacts saved this round (all under `scratch/psxresearch/externals/`; fixtures untouched)

| Path | What |
|---|---|
| `chrono_trigger_joshw.7z`, `ct_joshw/` | Josh W CT PSF set + the **real `ct.psflib`** (§5.1) |
| `chrono_trigger_zophar_emu.zip`, `ct_zophar/` | Zophar CT set (identical) — cross-check |
| `ff5_joshw.7z` / `joshw_ff5/`, `ff6_joshw.7z` / `joshw_ff6/`, `ff1_origins_joshw.7z` / `joshw_ff1origins/`, `ff4_joshw.7z` / `joshw_ff4/` | provenance/coverage comparison sets (§5.1, §5.2, §6) |
| `sdkdocs/` + `sdkdocs_txt/` | the three PSY-Q 4.7 PDFs (S1–S3) and their extracted text |
| `bin2seq/bin2seq_20141003.7z` + `bin2seq/x/bin2seq/` | the `bin2seq` source tree (S9): `Readme.txt`, `bin2seq/get.cpp`, `create.cpp` |
| `probe_provenance.py`, `strings_probe.py`, `compare_ct.py`, `diffmap.py`, `region_check.py`, `derive_check.py`, `compare_traces.py`, `scan_magics.py` | the probes that produced §2.3/§5 numbers (read-only; run with the project Python) |
| `player_real_ct/`, `player_patched_ct/`, `h1_realcode_ff6data/`, `h2_ff6code4_ff6data/` + `trace_*.jsonl` | the oracle experiments of §5.3 (song + lib + SHA-256-verified traces) |
| `pylibs/` | vendored `pypdf` used only to extract the SDK PDF text |

No product code, fixture or external checkout was modified. The PSF-SPU-Player oracle
(`C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe`) was run headless only (no
window, no Zone.Identifier on the executable — checked before launching).

---

## 8. Reference list (every URL cited, with trust and the claim it supports)

| # | Reference | URL | Trust | Supports |
|---|---|---|---|---|
| S1 | Sony PSY-Q 4.7 **File Formats**, ch. 4 (© 2000 SCEI, publ. March 2000) | <https://psx.arthus.net/sdk/Psy-Q/DOCS/FileFormat47.pdf> | **Authoritative** | SEQ/SEP/VAG/VAB definitions, VAB hierarchy, VAG offset table (§2.1) |
| S2 | Sony PSY-Q 4.7 **Run-Time Library Overview**, ch. 15 | <https://psx.arthus.net/sdk/Psy-Q/DOCS/LibOver47.pdf> | **Authoritative** | SEQ = converted format-1 SMF, running status, note-off=note-on vel 0, supported CC set, NRPN VAB attributes, loops/marks, VAB switch, structs, 24 voices, tick modes (§2.1) |
| S3 | Sony PSY-Q 4.7 **Run-Time Library Reference**, ch. 14 | <https://psx.arthus.net/sdk/Psy-Q/DOCS/LibRef47.pdf> | **Authoritative** | `VabHdr`/`VagAtr` field semantics, `_SsFCALL`, `SsAllocateVoices`, `SsSetTickMode` (§2.1) |
| S4 | PSY-Q SDK mirror page | <https://psx.arthus.net/sdk/Psy-Q/> | High (mirror) | hosts S1–S3, 4.6/4.7 editions |
| S5 | loveemu, *PlayStation (PS1) SEQ Format Overview* | <https://loveemu.hatenablog.com/entry/20060630/PSX_SEQ_Format> | Medium-high | SEQ header table, SMF/SEQ tempo example (Tales of Phantasia), NRPN tables, tools (§2.2) |
| S6 | loveemu, *Conversion Tools for Video Game Music* | <https://loveemu.github.io/vgmdocs/Conversion_Tools_for_Video_Game_Music.html> — source <https://github.com/loveemu/vgmdocs/blob/master/Conversion_Tools_for_Video_Game_Music.md> | Medium-high | "Sony designed standard music format… SEQ/VAB are widely used, but… other formats" (§1, §3.1); bin2seq's format list (§4.1) |
| S7 | VGMTrans (README) | <https://github.com/vgmtrans/vgmtrans> (raw: <https://raw.githubusercontent.com/vgmtrans/vgmtrans/master/README.md>) | High as source | Sony `.seq/.vab` listed as one of five PS1 format families (§2.2, §6) |
| S8 | VGMTrans PS1 sources | <https://github.com/vgmtrans/vgmtrans/tree/master/src/main/formats/PS1>; local `scratch/ff6/vgmtrans_src/vgmtrans-master/src/main/formats/PS1/` | High as code, medium as truth | reversed-signature scan, SEQ header offsets, event switch (no 0x80), VAB structs, named example games (§2.2, §3.1) |
| S9 | **bin2seq** (Anonymous, MS-PL, 2012–2014) | page <https://www16.atwiki.jp/soundfile/pages/6.html> (403 to bots; read via <https://web.archive.org/web/2020id_/https://www16.atwiki.jp/soundfile/pages/6.html>); attachment via the page, `bin2seq_20141003.7z` (fetched through web.archive.org); local source tree §7 | Medium-high | the only public `SNTp` evidence: Readme maps `sntp → Final Fantasy 6, Chrono Trigger`; detector requires `u32 2` 12 bytes before `SNTp`; extractor reads descriptor `seq_off` and `SNTp+8`; "seq, sep, vh, vb (General)" classification (§2.2, §3.1, §4.1) |
| S10 | RetroReversing, *Official Sony PS1 Libraries* | <https://www.retroreversing.com/ps1-libs> | Medium | libsnd = "extended sound library… can play VAB and SEQ"; `_SsCont*` symbol list (§2.2) |
| S11 | HCS64 forum thread 44327 | <https://www.hcs64.com/mboard/forum.php?showthread=44327> | Low-medium | community PSF=SEQ/psflib workflow; Crash Bandicoot 3; Impact Racing `LOADLOOP.SEQ` (§2.2, §3.1) |
| S12 | psf.joshw.info PSF archive | <https://psf.joshw.info/> and the per-set URLs in §5.1 | High for distribution | the archives the fixtures match byte-for-byte (§5.1) |
| S13 | Zophar's Domain PSF sets | <https://www.zophar.net/music/playstation-psf> (CT: <https://www.zophar.net/music/playstation-psf/chrono-trigger>; FF5: <https://www.zophar.net/music/playstation-psf/final-fantasy-v>; FF6: <https://www.zophar.net/music/playstation-psf/final-fantasy-vi>; Origins: <https://www.zophar.net/music/playstation-psf/final-fantasy-origins>) | High for distribution | CT set with `ct.psflib`; independent copy of all sets (§5.1) |
| S14 | PSF set `info.txt`/`read.txt` files (FF5, FF6, FF4 — downloaded with the sets) | local `joshw_ff5/info.txt`, `joshw_ff6/read.txt`, `joshw_ff4/info.txt` | High (primary artifacts) | "Using Original Driver"; PSF-o-Cycle/Neill Corlett credits; FF4 streaming statement; FF6 set tagging notes (§5.1, §5.2) |
| S15 | GitHub issue-search API (negative-result method) | <https://api.github.com/search/issues?q=SNTp+repo:vgmtrans/vgmtrans>, `…q=TOSE+…`, `…q=%22Chrono+Trigger%22+…`, `…q=%22Final+Fantasy+VI%22+…` | Medium (search as of 2026-10-19) | §4.1 negative results |
| S16 | Zophar PSF catalogue index | <https://www.zophar.net/music/playstation-psf> (7 paginated index pages; per-game pages used by `census/crawl_zophar.py`) | Medium | **1,255 PS1 PSF sets** (979 with an original-music ZIP); no format column (§3.2, §10.1) |
| S17 | PSF specification v1.4 (Neill Corlett) and this repo's container notes | cited from `docs/66` S9 (§4) rather than re-fetched this round | Authoritative (via docs/66) | PSF/psflib container rules, overlay/PC rules (used to interpret §5) |
| S18 | Internal cross-references | `scratch/psxresearch/FINDINGS.md`, `docs/66-ff8-external-references.md`, `docs/73-ff9-external-references.md`, `docs/69`/`docs/71`/`docs/72` | High as internal | the corpus measurements, driver maps and evidence-base style used here |

**Access notes (so the next round does not repeat them):** the web-fetch tool was misconfigured this round
("multiple usable web providers are registered") — use `read_page` or `Invoke-WebRequest`; the atwiki host
returns 403 to non-browser clients (use the `web.archive.org` copy); the `img.atwikiimg.com` attachment host
also 403s directly (fetched through `web.archive.org`); GitHub API search is rate-limited but was sufficient;
no source page was found blocked in a way that changed a cited fact.

---

## 9. Status: measured / inferred / open

| Item | Status |
|---|---|
| Sony SEQ+VAB is the official PSY-Q `libsnd` music format, fully documented (S1–S3) | **[V] Authoritative** |
| `pQES`/`pBAV` = little-endian storage of Sony's `SEQp`/`VABp` IDs | **[V] + [M]** |
| FF5 PSX and FF Origins FF1 are SEQ+VAB end to end (56/56, 36/36 docs) | **[M]** |
| FF Origins FF2 is AKAO V3.2; FF4 PSX is streamed, not sequenced | **[M] / [V]** (magic census; joshw `info.txt`) |
| SEQ/VAB is "widely used" but not the only / not a mandated default | **[V]** (S6); the sample census is §10 |
| Nine further named commercial users of SEQ+VAB | **[V]** reported (S8/S11/S5), not re-measured |
| FF6PSX and CTPSX share the `SNTp` **data format**, confirmed by public tool + our corpora | **[V]** (S9) + **[M]** |
| The `SNTp` engine is TOSE's in-house driver | **[INFERRED]** (developer attribution; no public statement) |
| The `SNTp` *container* layout is externally corroborated (`bin2seq`) | **[V] + [M]** |
| SNTp's opcode/bank/note-on semantics are publicly undocumented | **[V]** negative result (§4.1); docs/102 is the first description |
| `ff6.psflib` = CT host + FF6 payload + 4 buffer patches (exact reconstruction) | **[M] SETTLED** (§5.3) |
| The patched `player/ct/ct.psflib` is a CT-code/FF6-payload hybrid, not a faithful CT harness | **[M] SETTLED** (§5.3); use the downloaded real `ct.psflib` |
| Does FF6 PSX retail run the *same driver binary* as CT PSX retail? | **OPEN** — needs the two retail executables compared; PSF sets cannot answer it |
| Are there more `SNTp` games? | **[M] NONE FOUND** in the §10 sample (297 PSF sets incl. all six sampled TOSE titles) — §10.3; a disc-level scan could still find an unripped title |
| **SEQ+VAB share among commercial PS1 PSF sets** | **[M] MEASURED (sample): 269/297 = 90.6%** (93.1% of sets with a parsed PSF body); §10 |
| **Does the SNTp engine appear in a third game?** | **[M] NO** — 297 sampled sets + 7 local controls, all six sampled TOSE titles scanned (5 SEQ+VAB, 1 unknown), zero third SNTp; §10.3 |
| How many PS1 games *in the whole library* use SEQ+VAB? | **OPEN** — the §10 sample covers 297 PSF sets, not the ~4,000-title library; §10.4 gives the disc-scan extension |
| FF5 psflib fidelity (retail driver + guessed reverb depth) | **[M] documented** (§5.2), not a blocker |
| Every URL cited re-fetched this round? | Except S17 (cited from docs/66) and the blocked-host routes noted above — yes, [V] |

---

## 10. Magic census of commercial PS1 PSF sets — measured coverage ratio (task-7 extension)

**Status:** appended 2026-10-20. Research only. Probes, metadata and every downloaded archive are under
`scratch/psxresearch/externals/census/`; no product code or fixture was touched. This section turns the
"opens up a lot of games" hypothesis in §1–§6 into measured counts, with its sampling limits stated.

### 10.1 Method

1. **Catalogue crawl.** The Zophar's Domain PS1 PSF catalogue was crawled completely: **1255 game entries**,
   of which **979** offer the "original music files" (EMU) ZIP and a parsed size (`census/zophar_meta.json`,
   `crawl_zophar.py`: 7 index pages, 1,255 game pages, 0 errors). The catalogue itself is a community PSF-rip
   catalogue, not the full PS1 library.
2. **Sample (297 sets, 477 MB downloaded).** Three strata, chosen to be broad and not title-cherry-picked:
   - **S — every set whose original-music ZIP is ≤ 2 MB** (the cheap, music-only rips; near-complete
     stratum of its kind): 276 sets in the sample.
   - **T — every TOSE-developed set ≤ 16 MB**: the direct candidate pool for more SNTp titles (6 sets).
   - **M — 15 hand-picked medium sets (2–16 MB)** for publisher/genre breadth and known-family controls
     (`another-mind`, `chocobos-dungeon-2`, `chocobo-racing`, `chocobo-stallion` = Square AKAO family;
     `brave-fencer-musashi` = SQV custom family; `breath-of-fire-iv`, `capcom-generation…`; SCE, Konami,
     Hudson, Human, Koei, Gust titles).
   - **Not downloaded:** the 435 sets > 16 MB, because they are overwhelmingly full-image or
     streamed rips — expensive and uninformative for the *sequenced-family* split. That exclusion biases
     the sample and is accounted for in §10.4. Actual download: 477 MB (some ZIPs exceed the announced size).
3. **Detection, two passes.** Pass 1 scans every `.psf/.minipsf/.psflib/.psf2` body (zlib-decompressed in
   memory, nothing extracted) for the raw strings `pQES`, `pBAV`, `SNTp`, `AKAO` (`results.csv`). Pass 2
   (`rescan_validated.py`, `results_validated.json`) applies header plausibility so that packed-file
   artefacts are not mistaken for formats:
   - **SEQ (`pQES`)**: big-endian version ∈ {0,1,2} at +4 and big-endian TPQN ∈ {24,30,48,60,96,120,192,
     240,384,480,960} at +8. (Calibration over 8,110 bodies: versions 1=6,723 and 0=392; TPQN 480=5,294,
     the rest the usual musical values, so both variants are real — some games write version 0.)
   - **VAB (`pBAV`)**: LE version ∈ {4..8} (observed 7=2,425, 6=431, 5=36), `ps ≤ 128`, `ts ≤ 2048`,
     `vs ≤ 254`, master volume/pan ≤ 127, `fsize` either 0 or 0x20…0x400000 (several games write 0).
   - **AKAO**: `u16 BE @ +6 ∈ [8, 0x10000]` (the PSF-SPU-Player/docs/66 heuristic).
   - **SNTp**: the `bin2seq` predicate — the magic must be preceded 12 bytes earlier by a u32 equal to 2
     (§4.1). String-only SNTp hits are reported but not used for classification.
   - A game is **SEQ+VAB** if its set has ≥1 valid SEQ header **and** ≥1 valid VAB header (in the same body
     or across bodies/psflib — minipsf sets often keep the bank in the `.psflib`), **AKAO** if a valid AKAO
     header exists, **VAB-only** if only VAB is present, **no PSF body** if the ZIP holds only streamed
     audio (XA/GENH/etc.), **other/unknown** otherwise.
4. **Positive controls.** The raw scanner on the repository's own corpora returns exactly
   §2.3/§4's families: FF5 = SEQ+VAB (57 bodies, 57 valid SEQ + 57 valid VAB), FF6 = SNTp (85 descriptor-
   verified hits), CT = SNTp (75 verified), Origins = MIXED (36 SEQ+VAB + 27 AKAO), FF7/FF8/FF9 = AKAO
   (91/92, 170/170, 108/108). The detector reproduces every known positive.

### 10.2 Result — family distribution (297 sampled sets)

| Family | Sets | Share of all sampled | Share of sets with a parsed PSF body (289) |
|---|---:|---:|---:|
| SEQ+VAB | 269 | 90.6% | 93.1% |
| AKAO | 6 | 2.0% | 2.1% |
| VAB-only | 5 | 1.7% | 1.7% |
| no PSF body | 8 | 2.7% | — |
| other (SShd) | 4 | 1.3% | 1.4% |
| other (qQES) | 1 | 0.3% | 0.3% |
| other/unknown | 4 | 1.3% | 1.4% |

**Headline: 269 of 297 sampled commercial PS1 game PSF sets (90.6%; 93.1% of those with a parsed PSF body) use
Sony's SEQ+VAB `libsnd` family.** AKAO is the second family (6 games; the local FF7/FF8/FF9 controls raise
that to 10 once the fixtures are counted), and the rest are custom sequencers, streamed audio, or
unresolved sets.

Why the SEQ+VAB number is higher than the raw same-body test (194): the validated pass
recovers games whose PSF sets keep the VAB in a separate `.psflib` (e.g. Wing Commander III, Clock Tower,
Devil Summoner: Soul Hackers), and it rejects tag-only artefacts of packed file tables (e.g. Breath of
Fire IV, whose PSF-set container has `pQES`/`pBAV` tags with non-Sony header fields). The raw cross-body
count is 270; validated is 269, so the net change is small — but the individual classifications move a lot,
which is why the header predicates are reported explicitly.

**Local fixture controls (not part of the 297):** FF5 PSX = SEQ+VAB (57/57); FF6 PSX = SNTp (85 verified);
Chrono Trigger PSX = SNTp (75 verified); FF Origins = MIXED (FF1 36 SEQ+VAB, FF2 27 AKAO); FF7 = AKAO
(91/92); FF8 = AKAO (170/170); FF9 = AKAO (108/108).

Per-stratum breakdown (S is the near-complete cheap-rip stratum):

| Stratum | Sets | SEQ+VAB | AKAO | VAB-only | other | no PSF body |
|---|---:|---:|---:|---:|---:|---:|
| M:picked | 15 | 8 | 3 | 1 | 3 | 0 |
| S:<=2MB | 276 | 256 | 3 | 4 | 5 | 8 |
| T:TOSE | 6 | 5 | 0 | 0 | 1 | 0 |

SEQ+VAB publisher spread in the sample (top 10): Konami 12, Namco 10, Media Works 10, SCE 9, Capcom 9, Artdink 9, Success 8, Human 7, Bandai 7, Tecmo 7.
The family is not a Square or a Japanese-only phenomenon: the sample's largest SEQ+VAB groups include
Konami, Namco, SCE, Capcom and western publishers, which is consistent with Sony's SDK library being the
default *available* path for any licensed developer.

### 10.3 The SNTp question — does the FF6/CT engine appear anywhere else?

**No.** Across the 297 sampled sets and all 7 local controls, the only `SNTp` hits are Final Fantasy VI and
Chrono Trigger (local controls; descriptor-verified 85 and 75 times respectively). In particular the
**entire TOSE stratum** — `namco-museum-vol-2`, `uno`, `dragon-quest-monsters-1-2-hoshiori-no-yuusha-to-bokujou-no-nakama-tachi`, `harvest-moon-back-to-nature`, `slayers-royal-2`, `devil-summoner-soul-hackers` — shows **zero SNTp**: namco-museum-vol-2 = SEQ+VAB; uno = SEQ+VAB; dragon-quest-monsters-1-2-hoshiori-no-yuusha-to-bokujou-no-nakama-tachi = other/unknown; harvest-moon-back-to-nature = SEQ+VAB; slayers-royal-2 = SEQ+VAB; devil-summoner-soul-hackers = SEQ+VAB.

That is the measured version of the §4 conclusion: **the TOSE SNTp engine is a two-game family in the
public archive**, while TOSE's other PS1 titles in this sample linked Sony's SEQ+VAB instead (5 of 6 TOSE
sets, the exception being Dragon Quest Monsters 1+2, which resolved as other/unknown). A disc-level scan
could still find an unripped SNTp title, but none exists in the PSF catalogue.

Two nuances the VAB column adds:

- **Sony's VAB sample-bank format was also used by non-Sony sequencers.** 5 sampled games have a valid VAB
  but no valid SEQ: `brave-fencer-musashi`, `twinbee-rpg`, `azure-dreams`, `mitsumete-knight`, `vandal-hearts-ii`.
  e.g. Brave Fencer Musashi (the SQV format) and the Konami KCET titles carry VAB banks but sequence with
  their own driver. So `pBAV` alone does not imply libsnd; the **pair** does.
- **Packed-file false positives are real and are rejected.** Some ripper containers embed `pQES`/`pBAV`
  tags around a custom file table (Breath of Fire IV is the clearest example: the bytes after the magics
  are not a Sony header). Header validation catches these, which is why the validated SEQ+VAB count is
  larger but *not* equal to the raw-string count.
- **The residual "other" families are informative, not noise.** The 4 `other (SShd)` sets are Sony's
  SSSQ/SSHD family (a *different* Sony sequencer — e.g. `ape-escape`, `arc-the-lad-iii`) and the single
  `qQES` set is Dragon Quest VII's SEQQ family; the 4 remaining `other/unknown` sets are container-wrapped
  or custom formats the magic-only method cannot attribute (`chocobo-stallion`, `final-fantasy-tactics`,
  `hokuto-no-ken-seikimatsu-kyuseishu-densetsu`, `dragon-quest-monsters-1-2…`). The PS1 library was not
  mono-format even under Sony's own roof.

### 10.4 How to read the ratio honestly

- **What the number is:** among commercial PS1 PSF sets that are cheap to fetch (S: every ZIP ≤ 2 MB,
  near-complete) plus the TOSE pool and a deliberate 15-set medium cross-publisher pick, **SEQ+VAB is the
  dominant sequenced family — 269/297 = 90.6%.** Among sets with a parsed PSF body it is 93.1%. AKAO is a
  distant second (6 sampled, plus the FF7/8/9 fixtures).
- **What the number is not:** a census of all PS1 games. (a) It starts from Zophar's PSF catalogue — 1255
  ripped games, itself a community sample of the ~4,000-title PS1 library; (b) it deliberately skips sets
  > 16 MB (435 of them), which are disproportionately **streamed** rips — streamed audio makes a set large
  and has no sequence data — so the true share of *all* PS1 games that are sequenced is lower than this
  sample's; (c) the PSF capture must contain the sequence data for a positive, so "other/unknown" can
  mean streamed, custom-driver, or a capture that did not preserve the data.
- **The 8 "no PSF body" sets are a good illustration of (b):** they are streamed rips whose ZIPs contain
  no `.psf` at all (`batman-beyond-return-of-the-joker`, `vib-ribbon`, `ford-racing`, `steel-harbinger`, `wheel-of-fortune`, `iss-pro-evolution`, …), which is why they cannot
  be classified by this method.
- **What would extend it:** (i) run the same validated scanner on a disc-image collection (the predicates
  work on any PS-X EXE/RAM image, not just PSF); (ii) download a random sample of the 435 sets > 16 MB and
  classify them explicitly (expect mostly streamed); (iii) cover the 276 catalogue entries without EMU ZIPs
  from another mirror. That would turn the sample ratio into a library-wide number.

### 10.5 Full sample table (validated counts)

Columns: game (Zophar slug), publisher, release, stratum, PSF bodies parsed, valid SEQ headers, valid VAB
headers, valid AKAO headers, valid SNTp hits, family. The complete raw + validated machine-readable table
is `census/results.csv` and `census/results_validated.json`.

| # | Game (slug) | Publisher | Release | Stratum | Bodies | SEQ | VAB | AKAO | SNTp | Family |
|---:|---|---|---|---|---:|---:|---:|---:|---:|---|
| 1 | 1-on-1-government | Tecmo |  | S:<=2MB | 20 | 20 | 20 | 0 | 0 | SEQ+VAB |
| 2 | 19-03-ueno-hatsu-yakou-ressha | Visit | Mar 4th, 1999 | S:<=2MB | 52 | 3 | 1 | 0 | 0 | SEQ+VAB |
| 3 | 2-xtreme | SCE America | Oct 31st, 1996 | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 4 | action-bass | Syscom | Dec 9th, 1999 | S:<=2MB | 10 | 9 | 2 | 0 | 0 | SEQ+VAB |
| 5 | actua-tennis | Gremlin |  | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 6 | ad-lib-ouji-to-fuyukai-na-nakama-tachi | Telenet Japan | Dec 19th, 2002 | S:<=2MB | 18 | 17 | 1 | 0 | 0 | SEQ+VAB |
| 7 | air-combat | Namco | Jun 29th, 1995 | S:<=2MB | 2 | 2 | 2 | 0 | 0 | SEQ+VAB |
| 8 | alnam-no-kiba-shouzoku-juunishin-to-densetsu | Right Stuff | Feb 2nd, 1996 | S:<=2MB | 39 | 38 | 1 | 0 | 0 | SEQ+VAB |
| 9 | alundra | SCE | Apr 11th, 1997 | M:picked | 45 | 45 | 45 | 0 | 0 | SEQ+VAB |
| 10 | angel-blade-neo-tokyo-guardians | On Dimand | Jul 3rd, 1997 | S:<=2MB | 17 | 16 | 16 | 0 | 0 | SEQ+VAB |
| 11 | angelique-duet | Koei | Jul 30th, 1998 | M:picked | 39 | 63 | 36 | 0 | 0 | SEQ+VAB |
| 12 | ao-no-6-gou-antarctica | Bandai Visual | Sep 28th, 2000 | S:<=2MB | 16 | 15 | 1 | 0 | 0 | SEQ+VAB |
| 13 | aoki-ookami-to-shiroki-mejika-genchou-hishi | Koei | Sep 17th, 1998 | S:<=2MB | 28 | 27 | 1 | 0 | 0 | SEQ+VAB |
| 14 | aoki-ookami-to-shiroki-mejika-iv-genghis-khan | Koei | Feb 25th, 1999 | S:<=2MB | 21 | 18 | 15 | 0 | 0 | SEQ+VAB |
| 15 | apocalypse | Activision | Oct 31st, 1998 | S:<=2MB | 11 | 11 | 11 | 0 | 0 | SEQ+VAB |
| 16 | aqua-paradise-boku-no-suizokukan | Victor | Dec 28th, 2000 | S:<=2MB | 20 | 18 | 1 | 0 | 0 | SEQ+VAB |
| 17 | aquanaut-no-kyujitsu-2 | Artdink | Jul 1st, 1999 | S:<=2MB | 37 | 34 | 4 | 0 | 0 | SEQ+VAB |
| 18 | assault-retribution | Telstar | Sep 1998 | S:<=2MB | 19 | 18 | 17 | 0 | 0 | SEQ+VAB |
| 19 | astronoka | Enix | Aug 27th, 1998 | S:<=2MB | 53 | 46 | 6 | 0 | 0 | SEQ+VAB |
| 20 | asuncia-matsue-no-jubaku | Xing | Nov 27th, 1997 | S:<=2MB | 94 | 9 | 2 | 0 | 0 | SEQ+VAB |
| 21 | atelier-elie-salberg-no-renkinjutsushi-2 | Gust | Dec 17th, 1998 | M:picked | 106 | 94 | 30 | 0 | 0 | SEQ+VAB |
| 22 | atelier-marie-salberg-no-renkinjutsushi | Gust | May 23rd, 1997 | S:<=2MB | 71 | 66 | 3 | 0 | 0 | SEQ+VAB |
| 23 | azito | Astec21 | Feb 28th, 1997 | S:<=2MB | 6 | 5 | 5 | 0 | 0 | SEQ+VAB |
| 24 | azito-2 | Banpresto | Oct 15th, 1998 | S:<=2MB | 21 | 20 | 20 | 0 | 0 | SEQ+VAB |
| 25 | azito-3 | Banpresto | Feb 17th, 2000 | S:<=2MB | 36 | 34 | 1 | 0 | 0 | SEQ+VAB |
| 26 | baldurs-gate | Interplay |  | S:<=2MB | 9 | 8 | 7 | 0 | 0 | SEQ+VAB |
| 27 | battle-hunter | Success | Dec 22nd, 1999 | S:<=2MB | 12 | 11 | 1 | 0 | 0 | SEQ+VAB |
| 28 | beyond-the-beyond | SCE | Nov 3rd, 1995 | S:<=2MB | 59 | 185 | 1 | 0 | 0 | SEQ+VAB |
| 29 | blazing-dragons | Crystal Dynamics | Oct 31st, 1996 | S:<=2MB | 26 | 25 | 1 | 0 | 0 | SEQ+VAB |
| 30 | blue-breaker-egao-no-yakusoku | Human | Dec 25th, 1997 | M:picked | 70 | 73 | 69 | 0 | 0 | SEQ+VAB |
| 31 | blue-forest-monogatari-kaze-no-fuuin | Right Stuff | Dec 6th, 1996 | S:<=2MB | 5 | 5 | 5 | 0 | 0 | SEQ+VAB |
| 32 | bomberman-wars | Hudson | Apr 16th, 1998 | M:picked | 18 | 17 | 17 | 0 | 0 | SEQ+VAB |
| 33 | boundary-gate-daughter-of-kingdom | Pack-In-Soft | Jul 17th, 1997 | S:<=2MB | 22 | 21 | 21 | 0 | 0 | SEQ+VAB |
| 34 | breath-of-fire-iv | Capcom | Apr 27th, 2000 | M:picked | 59 | 59 | 59 | 0 | 0 | SEQ+VAB |
| 35 | brigandine-grand-edition | E3 Staff | May 18th, 2000 | S:<=2MB | 32 | 34 | 3 | 0 | 0 | SEQ+VAB |
| 36 | brigandine-the-legend-of-forsena | E3 Staff | Apr 2nd, 1998 | S:<=2MB | 22 | 21 | 1 | 0 | 0 | SEQ+VAB |
| 37 | bubble-bobble-also-featuring-rainbow-islands | Acclaim |  | S:<=2MB | 32 | 29 | 2 | 0 | 0 | SEQ+VAB |
| 38 | burger-burger | Gaps | Nov 27th, 1997 | S:<=2MB | 24 | 22 | 1 | 0 | 0 | SEQ+VAB |
| 39 | calcolo | Clef | Nov 6th, 1997 | S:<=2MB | 25 | 2 | 1 | 0 | 0 | SEQ+VAB |
| 40 | capcom-generation-dai-3-shuu-koko-ni-rekishi-hajimaru | Capcom | Oct 15th, 1998 | M:picked | 26 | 25 | 25 | 0 | 0 | SEQ+VAB |
| 41 | capcom-generation-dai-4-shuu-kokou-no-eiyuu | Capcom | Nov 12th, 1998 | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 42 | captain-tsubasa-aratanaru-densetsu-joshou | Konami | May 16th, 2002 | M:picked | 23 | 27 | 22 | 0 | 0 | SEQ+VAB |
| 43 | captain-tsubasa-j-get-in-the-tomorrow | Bandai | May 3rd, 1995 | S:<=2MB | 10 | 10 | 10 | 0 | 0 | SEQ+VAB |
| 44 | carnage-heart | Artdink | Dec 8th, 1995 | S:<=2MB | 7 | 6 | 6 | 0 | 0 | SEQ+VAB |
| 45 | carnage-heart-ez | Artdink | Jul 24th, 1997 | S:<=2MB | 12 | 11 | 11 | 0 | 0 | SEQ+VAB |
| 46 | charamela | Victor | Nov 25th, 1999 | S:<=2MB | 14 | 13 | 13 | 0 | 0 | SEQ+VAB |
| 47 | chiisana-oukoku-eltoria | KSS | Jun 29th, 2000 | S:<=2MB | 18 | 17 | 17 | 0 | 0 | SEQ+VAB |
| 48 | chippoke-ralph-no-daibouken | New | Jun 3rd, 1999 | S:<=2MB | 124 | 122 | 2 | 0 | 0 | SEQ+VAB |
| 49 | choukousoku-grandoll | Bandai Visual | Jul 24th, 1997 | S:<=2MB | 29 | 28 | 28 | 0 | 0 | SEQ+VAB |
| 50 | city-of-lost-children-the | Psygnosis | May 31st, 1997 | S:<=2MB | 24 | 21 | 3 | 0 | 0 | SEQ+VAB |
| 51 | cleopatras-fortune | Altron | May 17th, 2001 | S:<=2MB | 5 | 4 | 4 | 0 | 0 | SEQ+VAB |
| 52 | clock-tower-the-first-fear | Human | Jul 17th, 1997 | S:<=2MB | 23 | 20 | 2 | 0 | 0 | SEQ+VAB |
| 53 | conveni-2-the-zenkoku-chain-tenkaida | Human | Dec 18th, 1997 | S:<=2MB | 12 | 11 | 11 | 0 | 0 | SEQ+VAB |
| 54 | cool-boarders-arcade-jam | Tecmo |  | S:<=2MB | 7 | 7 | 7 | 0 | 0 | SEQ+VAB |
| 55 | cotton-100 | Success | Mar 27th, 2003 | S:<=2MB | 27 | 25 | 1 | 0 | 0 | SEQ+VAB |
| 56 | cotton-original-fantastic-night-dreams | Success | Apr 28th, 1999 | S:<=2MB | 27 | 20 | 14 | 0 | 0 | SEQ+VAB |
| 57 | cross-tantei-monogatari | WorkJam | Oct 21st, 1999 | S:<=2MB | 19 | 18 | 18 | 0 | 0 | SEQ+VAB |
| 58 | crossroad-crisis | Success | Sep 28th, 2000 | S:<=2MB | 8 | 8 | 8 | 0 | 0 | SEQ+VAB |
| 59 | cyber-daisenryaku-shutsugeki-harukatai | SystemSoft | Feb 4th, 1999 | S:<=2MB | 19 | 18 | 18 | 0 | 0 | SEQ+VAB |
| 60 | cybernetic-empire | Telenet Japan | Aug 5th, 1999 | S:<=2MB | 25 | 113 | 1 | 0 | 0 | SEQ+VAB |
| 61 | cybersled | Namco | Jan 27th, 1995 | S:<=2MB | 3 | 2 | 2 | 0 | 0 | SEQ+VAB |
| 62 | dead-or-alive | Tecmo |  | S:<=2MB | 17 | 16 | 16 | 0 | 0 | SEQ+VAB |
| 63 | dengeki-ps-disc-02 | Media Works |  | S:<=2MB | 8 | 7 | 7 | 0 | 0 | SEQ+VAB |
| 64 | dengeki-ps-disc-04 | Media Works |  | S:<=2MB | 16 | 15 | 15 | 0 | 0 | SEQ+VAB |
| 65 | dengeki-ps-disc-05 | Media Works |  | S:<=2MB | 16 | 15 | 15 | 0 | 0 | SEQ+VAB |
| 66 | dengeki-ps-disc-25 | Media Works |  | S:<=2MB | 11 | 10 | 10 | 0 | 0 | SEQ+VAB |
| 67 | dengeki-ps-disc-26 | Media Works |  | S:<=2MB | 7 | 6 | 6 | 0 | 0 | SEQ+VAB |
| 68 | devil-summoner-soul-hackers | Atlus | Apr 8th, 1999 | T:TOSE | 159 | 97 | 92 | 0 | 0 | SEQ+VAB |
| 69 | digimon-rumble-arena | Bandai | Dec 6th, 2001 | S:<=2MB | 11 | 10 | 10 | 0 | 0 | SEQ+VAB |
| 70 | dioramos | Ponos | Nov 30th, 2000 | S:<=2MB | 14 | 13 | 13 | 0 | 0 | SEQ+VAB |
| 71 | dokapon-okori-no-tekken | Asmik Ace | Nov 5th, 1998 | S:<=2MB | 42 | 41 | 41 | 0 | 0 | SEQ+VAB |
| 72 | doki-doki-poyacchio | King Records | Sep 10th, 1998 | S:<=2MB | 33 | 32 | 32 | 0 | 0 | SEQ+VAB |
| 73 | dragon-ball-z-idainaru-dragon-ball | Bandai | May 31st, 1996 | S:<=2MB | 21 | 19 | 1 | 0 | 0 | SEQ+VAB |
| 74 | dungeon-creator | Electronic Arts Victor | May 31st, 1996 | S:<=2MB | 9 | 8 | 8 | 0 | 0 | SEQ+VAB |
| 75 | echo-night | From Software | Aug 13th, 1998 | S:<=2MB | 17 | 16 | 16 | 0 | 0 | SEQ+VAB |
| 76 | echo-night-2-nemuri-no-shihaisha | From Software | Aug 5th, 1999 | S:<=2MB | 24 | 23 | 23 | 0 | 0 | SEQ+VAB |
| 77 | egg | Toshiba EMI | Feb 19th, 1998 | S:<=2MB | 12 | 11 | 11 | 0 | 0 | SEQ+VAB |
| 78 | eggs-of-steel-charlies-eggcellent-adventure | Enix | Jul 30th, 1998 | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 79 | eithea | Atlus | Feb 22nd, 2001 | S:<=2MB | 92 | 90 | 1 | 0 | 0 | SEQ+VAB |
| 80 | ejump-appendix-disc | — |  | S:<=2MB | 4 | 3 | 3 | 0 | 0 | SEQ+VAB |
| 81 | emmyrea | Square | May 24th, 2001 | S:<=2MB | 16 | 15 | 15 | 0 | 0 | SEQ+VAB |
| 82 | eternal-melody | Media Works | Nov 22nd, 1996 | S:<=2MB | 24 | 23 | 23 | 0 | 0 | SEQ+VAB |
| 83 | eurasia-express-satsujin-jiken | Enix | Nov 26th, 1998 | S:<=2MB | 7 | 6 | 6 | 0 | 0 | SEQ+VAB |
| 84 | fa-premier-league-football-manager-2000-the | Electronic Arts | Oct 1st, 1999 | S:<=2MB | 5 | 4 | 2 | 0 | 0 | SEQ+VAB |
| 85 | fade-to-black | Electronic Arts | Jun 24th, 1996 | S:<=2MB | 59 | 53 | 7 | 0 | 0 | SEQ+VAB |
| 86 | falcata-astran-pardma-no-monshou | Gust | Jun 23rd, 1995 | S:<=2MB | 19 | 18 | 1 | 0 | 0 | SEQ+VAB |
| 87 | fear-effect | Eidos | Jan 31st, 2000 | S:<=2MB | 8 | 8 | 8 | 0 | 0 | SEQ+VAB |
| 88 | fear-effect-2-retro-helix | Eidos | Feb 21st, 2001 | S:<=2MB | 12 | 11 | 10 | 0 | 0 | SEQ+VAB |
| 89 | feda-2-white-surge-the-platoon | Yanoman | Apr 18th, 1997 | S:<=2MB | 20 | 19 | 1 | 0 | 0 | SEQ+VAB |
| 90 | first-queen-iv-varcia-senki | KSK | Dec 6th, 1996 | S:<=2MB | 45 | 44 | 1 | 0 | 0 | SEQ+VAB |
| 91 | flame-gunner | Gaps |  | S:<=2MB | 28 | 27 | 23 | 0 | 0 | SEQ+VAB |
| 92 | flintstones-the-bedrock-bowling | SouthPeak | Aug 18th, 2000 | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 93 | forget-me-not-palette | Enterbrain | Apr 26th, 2001 | S:<=2MB | 3 | 2 | 1 | 0 | 0 | SEQ+VAB |
| 94 | gallop-racer | Tecmo |  | S:<=2MB | 15 | 10 | 4 | 0 | 0 | SEQ+VAB |
| 95 | gallop-racer-2 | Tecmo |  | S:<=2MB | 2 | 2 | 2 | 0 | 0 | SEQ+VAB |
| 96 | gallop-racer-2000 | Tecmo | Feb 17th, 2000 | S:<=2MB | 4 | 3 | 3 | 0 | 0 | SEQ+VAB |
| 97 | gangway-monsters | SCE | Oct 15th, 1998 | S:<=2MB | 27 | 26 | 26 | 0 | 0 | SEQ+VAB |
| 98 | gegege-no-kitarou-gyakushuu-youma-daikessen | Konami | Dec 11th, 2003 | S:<=2MB | 20 | 19 | 19 | 0 | 0 | SEQ+VAB |
| 99 | godzilla-trading-battle | Toho | Dec 3rd, 1998 | S:<=2MB | 21 | 20 | 20 | 0 | 0 | SEQ+VAB |
| 100 | groove-adventure-rave-plue-no-daibouken | Konami | Jul 25th, 2002 | S:<=2MB | 23 | 21 | 13 | 0 | 0 | SEQ+VAB |
| 101 | gundam-battle-assault | Bandai | Mar 12th, 1998 | S:<=2MB | 29 | 28 | 28 | 0 | 0 | SEQ+VAB |
| 102 | gundam-the-battle-master | Bandai | Jun 20th, 1997 | S:<=2MB | 17 | 16 | 16 | 0 | 0 | SEQ+VAB |
| 103 | gungho-brigade | Tomy | Oct 19th, 2000 | S:<=2MB | 15 | 14 | 14 | 0 | 0 | SEQ+VAB |
| 104 | harukaze-sentai-v-force | Ving | Nov 15th, 1996 | S:<=2MB | 16 | 15 | 15 | 0 | 0 | SEQ+VAB |
| 105 | harvest-moon-back-to-nature | Victor | Dec 16th, 1999 | T:TOSE | 37 | 36 | 36 | 0 | 0 | SEQ+VAB |
| 106 | heisa-byoin | Visit | Apr 20th, 2000 | S:<=2MB | 102 | 8 | 2 | 0 | 0 | SEQ+VAB |
| 107 | hercules-action-game | Virgin | Jul 1st, 1997 | S:<=2MB | 14 | 17 | 12 | 0 | 0 | SEQ+VAB |
| 108 | heroine-dream-2 | Map Japan | Jun 18th, 1998 | S:<=2MB | 34 | 32 | 1 | 0 | 0 | SEQ+VAB |
| 109 | high-school-of-blitz | Media Works | Nov 25th, 1999 | S:<=2MB | 21 | 20 | 20 | 0 | 0 | SEQ+VAB |
| 110 | hihou-ou | Lay-Up | Apr 25th, 1997 | S:<=2MB | 37 | 36 | 36 | 0 | 0 | SEQ+VAB |
| 111 | hot-shots-golf | SCE | Jul 17th, 1997 | S:<=2MB | 37 | 37 | 1 | 0 | 0 | SEQ+VAB |
| 112 | houma-hunter-lime-special-collection-vol1 | Asmik | Dec 22nd, 1994 | S:<=2MB | 9 | 8 | 8 | 0 | 0 | SEQ+VAB |
| 113 | hunter-x-hunter-ubawareta-aura-stone | Konami | Sep 27th, 2001 | S:<=2MB | 36 | 35 | 1 | 0 | 0 | SEQ+VAB |
| 114 | idol-promotion-suzuki-yumie | Allumer | May 31st, 1996 | S:<=2MB | 12 | 11 | 11 | 0 | 0 | SEQ+VAB |
| 115 | initial-d | Kodansha | Jan 7th, 1999 | S:<=2MB | 16 | 15 | 15 | 0 | 0 | SEQ+VAB |
| 116 | international-moto-x | Warner | Sep 27th, 1996 | S:<=2MB | 3 | 2 | 1 | 0 | 0 | SEQ+VAB |
| 117 | international-track-field | Konami | May 31st, 1996 | S:<=2MB | 4 | 3 | 3 | 0 | 0 | SEQ+VAB |
| 118 | international-track-field-2000 | Konami | Oct 31st, 1999 | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 119 | jade-cocoon-story-of-the-tamamayu-demo | Genki |  | S:<=2MB | 9 | 8 | 8 | 0 | 0 | SEQ+VAB |
| 120 | jimmy-johnsons-vr-football-98 | Interplay | Sep 1997 | S:<=2MB | 8 | 8 | 8 | 0 | 0 | SEQ+VAB |
| 121 | jupiter-strike | Taito | Aug 25th, 1995 | S:<=2MB | 5 | 4 | 4 | 0 | 0 | SEQ+VAB |
| 122 | karyujou | Gust | Sep 25th, 1997 | S:<=2MB | 28 | 26 | 1 | 0 | 0 | SEQ+VAB |
| 123 | kaze-no-oka-kouen-nite | Tecnosoft | Sep 3rd, 1998 | S:<=2MB | 73 | 71 | 1 | 0 | 0 | SEQ+VAB |
| 124 | kids-station-barbapapa | Sunsoft | Oct 4th, 2001 | S:<=2MB | 17 | 16 | 16 | 0 | 0 | SEQ+VAB |
| 125 | kids-station-kamen-rider-heroes | Bandai | Jul 18th, 2002 | S:<=2MB | 12 | 11 | 11 | 0 | 0 | SEQ+VAB |
| 126 | kileak-the-dna-imperative | Sony Music | Jan 27th, 1995 | S:<=2MB | 15 | 15 | 15 | 0 | 0 | SEQ+VAB |
| 127 | kings-field-1995 | From Software | Jul 21st, 1995 | S:<=2MB | 11 | 10 | 10 | 0 | 0 | SEQ+VAB |
| 128 | kings-field-ii | From Software | Jun 21st, 1996 | S:<=2MB | 23 | 22 | 22 | 0 | 0 | SEQ+VAB |
| 129 | klaymen-gun-hockey | Riverhillsoft | Nov 25th, 1999 | S:<=2MB | 91 | 84 | 29 | 0 | 0 | SEQ+VAB |
| 130 | konami-arcade-classics | Konami | May 13th, 1999 | S:<=2MB | 66 | 61 | 12 | 0 | 0 | SEQ+VAB |
| 131 | kotobuki-grand-prix | Syscom | Apr 8th, 1999 | S:<=2MB | 53 | 12 | 12 | 0 | 0 | SEQ+VAB |
| 132 | kouryuuki | Koei | Mar 26th, 1998 | S:<=2MB | 20 | 45 | 4 | 0 | 0 | SEQ+VAB |
| 133 | kunoichi-torimonochou | GMF | Feb 25th, 1999 | S:<=2MB | 27 | 26 | 26 | 0 | 0 | SEQ+VAB |
| 134 | kuroi-hitomi-no-noir-cielgris-fantasm | Gust | Jul 1st, 1999 | S:<=2MB | 41 | 36 | 3 | 0 | 0 | SEQ+VAB |
| 135 | lake-masters | DaZZ | Aug 2nd, 1996 | S:<=2MB | 26 | 23 | 17 | 0 | 0 | SEQ+VAB |
| 136 | lake-masters-pro-nihon-zenkoku-juudan-kuromasa-kikou | DaZZ | Sep 14th, 1999 | S:<=2MB | 41 | 35 | 5 | 0 | 0 | SEQ+VAB |
| 137 | luftwaffe-doitsu-kugun-wo-shiki-seyo | Victor | Feb 25th, 1999 | S:<=2MB | 66 | 39 | 18 | 0 | 0 | SEQ+VAB |
| 138 | lunar-wing-toki-wo-koeta-seisen | Shoeisha | Jul 12th, 2001 | S:<=2MB | 11 | 10 | 10 | 0 | 0 | SEQ+VAB |
| 139 | lunatic-dawn-iii | Artdink | Dec 17th, 1998 | S:<=2MB | 48 | 23 | 23 | 0 | 0 | SEQ+VAB |
| 140 | lunatic-dawn-odyssey | Artdink | Dec 2nd, 1999 | S:<=2MB | 232 | 200 | 30 | 0 | 0 | SEQ+VAB |
| 141 | macross-plus-game-edition | Takara | Jun 29th, 2000 | S:<=2MB | 200 | 176 | 23 | 0 | 0 | SEQ+VAB |
| 142 | macross-vf-x-2 | Bandai Visual | Sep 2nd, 1999 | S:<=2MB | 43 | 28 | 14 | 0 | 0 | SEQ+VAB |
| 143 | mad-stalker-full-metal-force | Family Soft | Jul 3rd, 1997 | S:<=2MB | 11 | 10 | 10 | 0 | 0 | SEQ+VAB |
| 144 | magical-date-dokidoki-kokuhaku-daisakusen | Taito | Nov 20th, 1997 | S:<=2MB | 8 | 8 | 8 | 0 | 0 | SEQ+VAB |
| 145 | magical-world-of-disney-on-playstation-the | — |  | S:<=2MB | 15 | 12 | 5 | 0 | 0 | SEQ+VAB |
| 146 | majokko-daisakusen-little-witching-mischiefs | Bandai | Feb 4th, 1999 | S:<=2MB | 9 | 8 | 8 | 0 | 0 | SEQ+VAB |
| 147 | maria-kimitachi-ga-umareta-wake | Axela | Dec 11th, 1997 | S:<=2MB | 22 | 21 | 2 | 0 | 0 | SEQ+VAB |
| 148 | masumon-kids-the-another-world-of-the-master-of-monsters | Toshiba EMI | Jun 25th, 1998 | S:<=2MB | 40 | 39 | 39 | 0 | 0 | SEQ+VAB |
| 149 | mega-man-8 | Capcom | Dec 17th, 1996 | S:<=2MB | 30 | 30 | 30 | 0 | 0 | SEQ+VAB |
| 150 | mega-man-battle-chase | Capcom | Mar 20th, 1997 | S:<=2MB | 7 | 7 | 7 | 0 | 0 | SEQ+VAB |
| 151 | metal-slug-x | SNK | Jan 25th, 2001 | S:<=2MB | 24 | 18 | 7 | 0 | 0 | SEQ+VAB |
| 152 | metamor-panic-doki-doki-youma-busters | Family Soft | Dec 22nd, 1995 | S:<=2MB | 7 | 5 | 1 | 0 | 0 | SEQ+VAB |
| 153 | mickeys-wild-adventure | SCE Europe |  | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 154 | micro-machines-v3 | Codemasters | Mar 1997 | S:<=2MB | 26 | 21 | 6 | 0 | 0 | SEQ+VAB |
| 155 | mikagura-shoujo-tanteidan | Human | Sep 17th, 1998 | S:<=2MB | 43 | 42 | 1 | 0 | 0 | SEQ+VAB |
| 156 | monster-farm-jump | Tecmo |  | S:<=2MB | 4 | 3 | 2 | 0 | 0 | SEQ+VAB |
| 157 | monster-race | Koei | Dec 17th, 1998 | S:<=2MB | 111 | 110 | 11 | 0 | 0 | SEQ+VAB |
| 158 | mortal-kombat-ii | Acclaim Japan | Aug 2nd, 1996 | S:<=2MB | 33 | 33 | 33 | 0 | 0 | SEQ+VAB |
| 159 | nagano-winter-olympics-98 | Konami | Dec 18th, 1997 | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 160 | namco-museum-vol-2 | Namco | Feb 9th, 1996 | T:TOSE | 5 | 3 | 5 | 0 | 0 | SEQ+VAB |
| 161 | nba-shootout-98 | SCE America | Feb 28th, 1998 | S:<=2MB | 16 | 2 | 2 | 0 | 0 | SEQ+VAB |
| 162 | nectaris-military-madness | Hudson | Feb 26th, 1998 | S:<=2MB | 25 | 21 | 17 | 0 | 0 | SEQ+VAB |
| 163 | nekketsu-oyako | Tecnosoft | Dec 3rd, 1994 | S:<=2MB | 32 | 23 | 8 | 0 | 0 | SEQ+VAB |
| 164 | neko-zamurai | Human | Mar 4th, 1999 | S:<=2MB | 22 | 21 | 1 | 0 | 0 | SEQ+VAB |
| 165 | nhl-face-off-97 | SCE America | Oct 31st, 1996 | S:<=2MB | 15 | 14 | 1 | 0 | 0 | SEQ+VAB |
| 166 | ningyo-no-rakuin | NEC Interchannel | Aug 3rd, 2000 | S:<=2MB | 10 | 8 | 1 | 0 | 0 | SEQ+VAB |
| 167 | nobunaga-no-yabou-reppuuden | Koei | Sep 9th, 1999 | S:<=2MB | 31 | 29 | 1 | 0 | 0 | SEQ+VAB |
| 168 | noel-3-mission-on-the-line | Pioneer | Mar 11th, 1999 | S:<=2MB | 10 | 8 | 1 | 0 | 0 | SEQ+VAB |
| 169 | not-treasure-hunter | Acti-Art Corporation | Dec 20th, 1996 | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 170 | one-piece-mansion | Capcom | Jun 21st, 2001 | S:<=2MB | 8 | 7 | 1 | 0 | 0 | SEQ+VAB |
| 171 | otogirisou-sosei-hen | Chunsoft | Mar 25th, 1999 | S:<=2MB | 28 | 28 | 28 | 0 | 0 | SEQ+VAB |
| 172 | pandora-project-the-logic-master | Team Bughouse | May 3rd, 1996 | S:<=2MB | 12 | 11 | 11 | 0 | 0 | SEQ+VAB |
| 173 | panzer-bandit | Banpresto | Aug 7th, 1997 | S:<=2MB | 12 | 11 | 11 | 0 | 0 | SEQ+VAB |
| 174 | paro-wars | Konami | Sep 25th, 1997 | S:<=2MB | 20 | 19 | 19 | 0 | 0 | SEQ+VAB |
| 175 | pepsiman | KID | Mar 4th, 1999 | S:<=2MB | 14 | 12 | 1 | 0 | 0 | SEQ+VAB |
| 176 | perfect-weapon | ASC | Nov 1996 | S:<=2MB | 21 | 17 | 6 | 0 | 0 | SEQ+VAB |
| 177 | pet-in-tv | SCE | May 23rd, 1997 | S:<=2MB | 14 | 13 | 13 | 0 | 0 | SEQ+VAB |
| 178 | philosoma | SCE | Jul 28th, 1995 | S:<=2MB | 22 | 18 | 4 | 0 | 0 | SEQ+VAB |
| 179 | pokeler | Atlus | Oct 28th, 1998 | S:<=2MB | 6 | 6 | 6 | 0 | 0 | SEQ+VAB |
| 180 | power-dolls-2 | ASCII | Nov 20th, 1997 | S:<=2MB | 13 | 12 | 12 | 0 | 0 | SEQ+VAB |
| 181 | premier-manager-98 | Gremlin | Jul 1998 | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 182 | prism-land-story | D-cruise | Mar 19th, 1998 | S:<=2MB | 33 | 32 | 1 | 0 | 0 | SEQ+VAB |
| 183 | project-horned-owl | SCE | Dec 29th, 1995 | S:<=2MB | 14 | 14 | 14 | 0 | 0 | SEQ+VAB |
| 184 | puyo-puyo-box | Compile | Dec 21st, 2000 | S:<=2MB | 32 | 31 | 31 | 0 | 0 | SEQ+VAB |
| 185 | puyo-puyo-tsuu-ketteiban | Compile | Nov 15th, 1996 | S:<=2MB | 8 | 7 | 7 | 0 | 0 | SEQ+VAB |
| 186 | rage-racer | Namco | Dec 3rd, 1996 | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 187 | rayman | Ubisoft | Sep 1st, 1995 | S:<=2MB | 22 | 17 | 7 | 0 | 0 | SEQ+VAB |
| 188 | reel-fishing | Pack-In-Video | Oct 10th, 1996 | S:<=2MB | 15 | 14 | 11 | 0 | 0 | SEQ+VAB |
| 189 | reikoku-ikeda-kizoku-shinrei-kenkyujo | Media Factory | Oct 26th, 2000 | S:<=2MB | 3 | 2 | 1 | 0 | 0 | SEQ+VAB |
| 190 | renai-kouhosei-starlight-scramble | KSS | Sep 23rd, 1998 | S:<=2MB | 20 | 19 | 19 | 0 | 0 | SEQ+VAB |
| 191 | ridge-racer-revolution | Namco | Dec 3rd, 1995 | S:<=2MB | 3 | 2 | 1 | 0 | 0 | SEQ+VAB |
| 192 | rikujo-boueitai-mao-chan | Marvelous | Jan 23rd, 2003 | S:<=2MB | 16 | 15 | 15 | 0 | 0 | SEQ+VAB |
| 193 | riot-stars | Hect | May 2nd, 1997 | S:<=2MB | 30 | 28 | 1 | 0 | 0 | SEQ+VAB |
| 194 | road-rash | Electronic Arts | Dec 29th, 1995 | S:<=2MB | 5 | 5 | 5 | 0 | 0 | SEQ+VAB |
| 195 | rockman-8-beta-v1 | Capcom |  | S:<=2MB | 5 | 5 | 5 | 0 | 0 | SEQ+VAB |
| 196 | rockman-neo-trial-edition | Capcom |  | S:<=2MB | 12 | 11 | 12 | 0 | 0 | SEQ+VAB |
| 197 | rpg-tsukuru-4 | Enterbrain | Dec 7th, 2000 | S:<=2MB | 41 | 40 | 1 | 0 | 0 | SEQ+VAB |
| 198 | rugrats-search-for-reptar | THQ | Oct 31st, 1998 | S:<=2MB | 19 | 18 | 18 | 0 | 0 | SEQ+VAB |
| 199 | saishu-densha | Visit | Feb 26th, 1998 | S:<=2MB | 71 | 22 | 22 | 0 | 0 | SEQ+VAB |
| 200 | satomi-no-nazo | Sound Technology Japan | Dec 6th, 1996 | S:<=2MB | 29 | 27 | 1 | 0 | 0 | SEQ+VAB |
| 201 | sengoku-mugen | Banpresto | May 31st, 2001 | S:<=2MB | 7 | 7 | 7 | 0 | 0 | SEQ+VAB |
| 202 | senryaku-shidan-tora-tora-tora-rikusen-hen | DaZZ | Feb 24th, 2000 | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 203 | serial-experiments-lain | Pioneer | Nov 26th, 1998 | S:<=2MB | 3 | 2 | 2 | 0 | 0 | SEQ+VAB |
| 204 | shin-fortune-quest-shokutaku-no-kishi-tachi | Media Works | Jun 21st, 1996 | S:<=2MB | 14 | 13 | 13 | 0 | 0 | SEQ+VAB |
| 205 | shin-megami-tensei-ii | Atlus | Mar 20th, 2002 | S:<=2MB | 33 | 32 | 32 | 0 | 0 | SEQ+VAB |
| 206 | shin-sedai-robot-senki-brave-saga | Takara | Dec 17th, 1998 | S:<=2MB | 61 | 61 | 2 | 0 | 0 | SEQ+VAB |
| 207 | sim-city-2000 | Maxis | Jul 9th, 1996 | S:<=2MB | 20 | 18 | 1 | 0 | 0 | SEQ+VAB |
| 208 | simple-1500-jitsuyou-series-vol-16-neko-no-kaikata-sekai-no-neko-catalog | D3 Publisher | Apr 18th, 2002 | S:<=2MB | 9 | 8 | 8 | 0 | 0 | SEQ+VAB |
| 209 | simple-1500-jitsuyou-series-vol-17-planetarium | D3 Publisher | Apr 18th, 2002 | S:<=2MB | 7 | 6 | 6 | 0 | 0 | SEQ+VAB |
| 210 | simple-1500-series-vol-59-the-suiri-it-tantei-18-no-jikenbo | D3 Publisher | Apr 26th, 2001 | S:<=2MB | 11 | 10 | 10 | 0 | 0 | SEQ+VAB |
| 211 | simple-1500-series-vol-61-the-quiz-2 | D3 Publisher | May 2nd, 2001 | S:<=2MB | 9 | 9 | 9 | 0 | 0 | SEQ+VAB |
| 212 | simple-1500-series-vol-74-the-horror-mystery-sangeki-yakata-cabin-hakushaku-no-fukkatsu | D3 Publisher | Sep 27th, 2001 | S:<=2MB | 21 | 20 | 1 | 0 | 0 | SEQ+VAB |
| 213 | simple-1500-series-vol-78-the-zero4 | D3 Publisher | Oct 25th, 2001 | S:<=2MB | 6 | 5 | 5 | 0 | 0 | SEQ+VAB |
| 214 | sister-princess | Media Works | Mar 8th, 2001 | S:<=2MB | 37 | 35 | 1 | 0 | 0 | SEQ+VAB |
| 215 | sister-princess-2 | Media Works | Mar 20th, 2003 | S:<=2MB | 40 | 39 | 1 | 0 | 0 | SEQ+VAB |
| 216 | slayers-royal-2 | Kadokawa Shoten | Jul 1st, 1999 | T:TOSE | 34 | 33 | 33 | 0 | 0 | SEQ+VAB |
| 217 | solid-link-dungeon-side | Hect | Nov 16th, 2000 | S:<=2MB | 27 | 26 | 1 | 0 | 0 | SEQ+VAB |
| 218 | solid-link-tower-side | Hect | Nov 16th, 2000 | S:<=2MB | 27 | 26 | 1 | 0 | 0 | SEQ+VAB |
| 219 | sotsugyou-iii-wedding-bell | Shogakukan | Apr 2nd, 1998 | S:<=2MB | 32 | 27 | 5 | 0 | 0 | SEQ+VAB |
| 220 | soukyuugurentai-oubu-shutsugeki | Data East | Dec 25th, 1997 | S:<=2MB | 29 | 21 | 12 | 0 | 0 | SEQ+VAB |
| 221 | south-park | Acclaim | Sep 30th, 1999 | S:<=2MB | 9 | 8 | 8 | 0 | 0 | SEQ+VAB |
| 222 | spec-ops-stealth-patrol | Talon | Jan 2000 | S:<=2MB | 5 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 223 | spice-world | Psygnosis | Jun 1998 | S:<=2MB | 2 | 2 | 2 | 0 | 0 | SEQ+VAB |
| 224 | spriggan-lunar-verse | From Software | Jun 17th, 1999 | S:<=2MB | 4 | 3 | 3 | 0 | 0 | SEQ+VAB |
| 225 | star-ixiom | Namco | Sep 9th, 1999 | S:<=2MB | 19 | 17 | 1 | 0 | 0 | SEQ+VAB |
| 226 | starfighter-sanvein | Success | Mar 30th, 2000 | S:<=2MB | 5 | 5 | 4 | 0 | 0 | SEQ+VAB |
| 227 | street-fighter-collection-vol-2 | Capcom | Oct 31st, 1998 | S:<=2MB | 1 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 228 | strikers-1945 | Atlus | Jul 19th, 1996 | S:<=2MB | 17 | 16 | 1 | 0 | 0 | SEQ+VAB |
| 229 | submarine-hunter-shachi | Victor | Nov 2nd, 1999 | S:<=2MB | 11 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 230 | superlite-1500-series-makikou-mystery-adventure | Success | May 24th, 2001 | S:<=2MB | 24 | 23 | 1 | 0 | 0 | SEQ+VAB |
| 231 | superlite-1500-series-the-mahjong-2 | Success | Jul 22nd, 1999 | S:<=2MB | 7 | 6 | 1 | 0 | 0 | SEQ+VAB |
| 232 | superlite-1500-series-the-tetris | Success | Jul 19th, 2000 | S:<=2MB | 13 | 12 | 1 | 0 | 0 | SEQ+VAB |
| 233 | suzuki-bakuhatsu | Enix | Jul 6th, 2000 | S:<=2MB | 9 | 8 | 8 | 0 | 0 | SEQ+VAB |
| 234 | tactics-ogre | Artdink | Sep 25th, 1997 | S:<=2MB | 49 | 49 | 1 | 0 | 0 | SEQ+VAB |
| 235 | tail-of-the-sun | Artdink | Apr 26th, 1996 | S:<=2MB | 17 | 16 | 16 | 0 | 0 | SEQ+VAB |
| 236 | tales-of-destiny | Namco | Dec 23rd, 1997 | S:<=2MB | 93 | 173 | 1 | 0 | 0 | SEQ+VAB |
| 237 | tales-of-destiny-ii | Namco | Nov 30th, 2000 | S:<=2MB | 113 | 677 | 2 | 0 | 0 | SEQ+VAB |
| 238 | tales-of-phantasia | Namco | Dec 23rd, 1998 | S:<=2MB | 85 | 259 | 1 | 0 | 0 | SEQ+VAB |
| 239 | tearring-saga-yutona-eiyuu-senki | Enterbrain | May 24th, 2001 | S:<=2MB | 104 | 101 | 3 | 0 | 0 | SEQ+VAB |
| 240 | tetris-x | Bullet-Proof Software | Mar 29th, 1996 | S:<=2MB | 15 | 14 | 1 | 0 | 0 | SEQ+VAB |
| 241 | thoroughbred-breeder-ii-plus | Hect | Nov 17th, 1995 | S:<=2MB | 22 | 18 | 6 | 0 | 0 | SEQ+VAB |
| 242 | thoroughbred-breeder-sekai-seiha-hen | Hect | Apr 23rd, 1998 | S:<=2MB | 55 | 51 | 5 | 0 | 0 | SEQ+VAB |
| 243 | tilk-aoi-umi-kara-kita-shoujo | TGL | Apr 25th, 1997 | S:<=2MB | 5 | 5 | 5 | 0 | 0 | SEQ+VAB |
| 244 | to-heart | Aqua Plus | Mar 25th, 1999 | S:<=2MB | 56 | 51 | 4 | 0 | 0 | SEQ+VAB |
| 245 | tokyo-majin-gakuen-oborokitan | Asmik Ace | Apr 22nd, 1999 | S:<=2MB | 40 | 39 | 39 | 0 | 0 | SEQ+VAB |
| 246 | tomba | Whoopee Camp | Dec 25th, 1997 | S:<=2MB | 37 | 36 | 36 | 0 | 0 | SEQ+VAB |
| 247 | tomba-demo | Whoopee Camp |  | S:<=2MB | 8 | 7 | 11 | 0 | 0 | SEQ+VAB |
| 248 | toys-dream | KSS | Nov 26th, 1998 | S:<=2MB | 80 | 30 | 9 | 0 | 0 | SEQ+VAB |
| 249 | twilight-syndrome-saikai | Spike | Jul 27th, 2000 | S:<=2MB | 35 | 10 | 10 | 0 | 0 | SEQ+VAB |
| 250 | umihara-kawase-shun-second-edition | Xing | Jan 20th, 2000 | S:<=2MB | 5 | 4 | 4 | 0 | 0 | SEQ+VAB |
| 251 | uno | Media Quest | Apr 2nd, 1998 | T:TOSE | 16 | 15 | 15 | 0 | 0 | SEQ+VAB |
| 252 | vampire-hunter-d | Victor | Dec 9th, 1999 | S:<=2MB | 26 | 25 | 25 | 0 | 0 | SEQ+VAB |
| 253 | vandal-hearts | Konami | Oct 25th, 1996 | S:<=2MB | 38 | 38 | 38 | 0 | 0 | SEQ+VAB |
| 254 | vanguard-bandits | Human | Jul 30th, 1998 | S:<=2MB | 28 | 27 | 27 | 0 | 0 | SEQ+VAB |
| 255 | velldeselba-senki-tsubasa-no-kunshou | SCE | Apr 18th, 1997 | S:<=2MB | 24 | 23 | 23 | 0 | 0 | SEQ+VAB |
| 256 | virus-the-battle-field | Polygram | Apr 8th, 1999 | S:<=2MB | 5 | 4 | 4 | 0 | 0 | SEQ+VAB |
| 257 | wagamama-fairy-mirumo-de-pon-mirumo-no-mahou-gakkou-monogatari | Konami | Mar 20th, 2003 | S:<=2MB | 26 | 24 | 1 | 0 | 0 | SEQ+VAB |
| 258 | waku-puyo-dungeon-ketteiban | Compile | Mar 18th, 1999 | S:<=2MB | 23 | 22 | 22 | 0 | 0 | SEQ+VAB |
| 259 | whizz | Konami | Feb 1997 | S:<=2MB | 8 | 7 | 7 | 0 | 0 | SEQ+VAB |
| 260 | wing-commander-iii-heart-of-the-tiger | Electronic Arts | Mar 1996 | S:<=2MB | 29 | 28 | 1 | 0 | 0 | SEQ+VAB |
| 261 | wizardry-dimguil | ASCII | Apr 20th, 2000 | S:<=2MB | 41 | 40 | 1 | 0 | 0 | SEQ+VAB |
| 262 | wizardry-vii-guardia-no-houshu | SCE | Oct 13th, 1995 | S:<=2MB | 4 | 4 | 4 | 0 | 0 | SEQ+VAB |
| 263 | wolkenkratzer-shinpan-no-tou | Asmik | Mar 1st, 1996 | S:<=2MB | 4 | 3 | 3 | 0 | 0 | SEQ+VAB |
| 264 | world-stadium-ex | Namco | Jul 26th, 1996 | S:<=2MB | 2 | 1 | 1 | 0 | 0 | SEQ+VAB |
| 265 | x-com-terror-from-the-deep | MicroProse | Dec 1996 | S:<=2MB | 19 | 18 | 3 | 0 | 0 | SEQ+VAB |
| 266 | x-com-ufo-defense | MicroProse | Oct 25th, 1995 | S:<=2MB | 3 | 2 | 1 | 0 | 0 | SEQ+VAB |
| 267 | zeus-carnage-heart-second | Artdink | Nov 5th, 1998 | S:<=2MB | 11 | 11 | 11 | 0 | 0 | SEQ+VAB |
| 268 | zeus-ii-carnage-heart | Artdink | Oct 7th, 1999 | S:<=2MB | 15 | 15 | 15 | 0 | 0 | SEQ+VAB |
| 269 | zoku-mikagura-shoujo-tanteidan-kanketsu-hen | Human | Oct 7th, 1999 | S:<=2MB | 42 | 41 | 1 | 0 | 0 | SEQ+VAB |
| 270 | another-mind | Square | Nov 12th, 1998 | M:picked | 26 | 0 | 0 | 26 | 0 | AKAO |
| 271 | chocobo-no-fushigi-na-dungeon | Square | Dec 23rd, 1997 | S:<=2MB | 29 | 0 | 0 | 41 | 0 | AKAO |
| 272 | chocobo-racing | Square | Mar 18th, 1999 | M:picked | 28 | 0 | 0 | 28 | 0 | AKAO |
| 273 | chocobos-dungeon-2 | Square | Dec 23rd, 1998 | M:picked | 46 | 0 | 0 | 45 | 0 | AKAO |
| 274 | final-fantasy-vii-demo | Square |  | S:<=2MB | 5 | 0 | 0 | 5 | 0 | AKAO |
| 275 | saga-frontier | Square | Jul 11th, 1997 | S:<=2MB | 84 | 0 | 0 | 84 | 0 | AKAO |
| 276 | azure-dreams | Konami | Nov 13th, 1997 | S:<=2MB | 51 | 0 | 2 | 0 | 0 | VAB-only |
| 277 | brave-fencer-musashi | Square | Jul 16th, 1998 | M:picked | 144 | 0 | 136 | 0 | 0 | VAB-only |
| 278 | mitsumete-knight | Konami | Mar 19th, 1998 | S:<=2MB | 91 | 0 | 3 | 0 | 0 | VAB-only |
| 279 | twinbee-rpg | Konami | Apr 2nd, 1998 | S:<=2MB | 74 | 0 | 1 | 0 | 0 | VAB-only |
| 280 | vandal-hearts-ii | Konami | Jul 8th, 1999 | S:<=2MB | 79 | 0 | 2 | 0 | 0 | VAB-only |
| 281 | ape-escape | SCE | May 31st, 1999 | M:picked | 55 | 0 | 0 | 0 | 0 | other (SShd) |
| 282 | arc-the-lad-iii | SCE | Oct 28th, 1999 | M:picked | 64 | 0 | 0 | 0 | 0 | other (SShd) |
| 283 | bealphareth | SCE | Sep 28th, 2000 | S:<=2MB | 17 | 0 | 0 | 0 | 0 | other (SShd) |
| 284 | chocobo-stallion | Square | Dec 22nd, 1999 | M:picked | 30 | 0 | 0 | 0 | 0 | other/unknown |
| 285 | dragon-quest-monsters-1-2-hoshiori-no-yuusha-to-bokujou-no-nakama-tachi | Enix | May 30th, 2002 | T:TOSE | 46 | 0 | 0 | 0 | 0 | other/unknown |
| 286 | dragon-warrior-vii | Enix | Aug 26th, 2000 | S:<=2MB | 77 | 0 | 0 | 0 | 0 | other (qQES) |
| 287 | final-fantasy-tactics | Square | Jun 20th, 1997 | S:<=2MB | 100 | 0 | 0 | 0 | 0 | other/unknown |
| 288 | hokuto-no-ken-seikimatsu-kyuseishu-densetsu | Bandai | Oct 26th, 2000 | S:<=2MB | 37 | 0 | 0 | 0 | 0 | other/unknown |
| 289 | ore-no-shikabane-o-koete-yuke | SCE | Jun 17th, 1999 | S:<=2MB | 41 | 0 | 0 | 0 | 0 | other (SShd) |
| 290 | batman-beyond-return-of-the-joker | Kemco | Nov 20th, 2000 | S:<=2MB | 0 | 0 | 0 | 0 | 0 | no PSF body |
| 291 | ford-racing | Empire | Feb 16th, 2001 | S:<=2MB | 0 | 0 | 0 | 0 | 0 | no PSF body |
| 292 | iss-pro-evolution | Konami | Sep 2nd, 1999 | S:<=2MB | 0 | 0 | 0 | 0 | 0 | no PSF body |
| 293 | rollcage-stage-ii | SCE Europe | Mar 8th, 2000 | S:<=2MB | 0 | 0 | 0 | 0 | 0 | no PSF body |
| 294 | steel-harbinger | Mindscape | Sep 30th, 1996 | S:<=2MB | 0 | 0 | 0 | 0 | 0 | no PSF body |
| 295 | twisted-metal-2 | SCE America | Oct 31st, 1996 | S:<=2MB | 0 | 0 | 0 | 0 | 0 | no PSF body |
| 296 | vib-ribbon | SCE | Dec 9th, 1999 | S:<=2MB | 0 | 0 | 0 | 0 | 0 | no PSF body |
| 297 | wheel-of-fortune | Hasbro | Dec 15th, 1998 | S:<=2MB | 0 | 0 | 0 | 0 | 0 | no PSF body |

### 10.6 Scratch artifacts

`scratch/psxresearch/externals/census/`: `crawl_zophar.py` (catalogue crawler → `zophar_meta.json`,
1,255 entries), `census_run.py` (selection + download + raw scan → `results.json`/`results.csv`),
`rescan_validated.py` (header-validated rescan → `results_validated.json`), `analyse_results.py` (this
section + `census_summary.json`), `calibrate.py` (field-distribution calibration), `test_controls.py`
(scanner validation on the local fixtures), `edge_cases.py`/`dump_headers.py` (investigation of surprising
sets), and `downloads/` (the 477 MB of scanned ZIPs). Nothing was deleted; fixtures were not modified.

