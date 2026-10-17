# 69 — The FF9 PSF container, its EXE layout, and how a document is detected

**Status:** measured 2026-10-17 against all **108** documents in `FF9PSF/` (never committed; `*.psf` is
gitignored). This document is the container half of the FF9 research set. The companion evidence:

* `docs/70` — the driver code map (boot path, decode routine, tables, timer).
* `docs/71` — the sequence language and the corpus census.
* `docs/72` — instruments, drums, sample collections and the ADPCM payload.
* `docs/73` — external references (VGMTrans, PSF sets, PSF-SPU-Player) with trust ratings.
* `docs/74` — the implementation plan for the input driver.
* `docs/75` — the corpus-wide sound-library census and the organization model.

Every number here was produced by the probes in `scratch/ff9/` (`ff9model.py`, `probe_*.py`); §9 lists the
commands.

---

## 1. Inventory

| Property | Measured value |
|---|---|
| Documents | **108** `.psf` files |
| Container | **PSF1** (`PSF\x01`), 16-byte header, `u32 compressedSize` at `+8`, zlib |
| `_lib` tags | **0 of 108** — every document is self-contained |
| Tags | `game=Final Fantasy 9` on all 108; `psfby=Neill Corlett` on at least the first; `length` on all 108 (13 s … 354 s) |
| Compressed size | **24.52 MiB** total (matches the public "24.5 MB" figure) |
| Decompressed program | a complete **PS-X EXE**: `PS-X EXE` signature, 0x800-byte header, one text segment |
| Text VMA | `0x80010000` on all 108 |
| Entry PC | `0x80012B68` on all 108 |
| Stack pointer | `0x801FFFF0` on all 108 |
| Text size | `0x1241E0` … `0x17B6E0`; **93 distinct sizes** (the text carries the per-song data) |
| Text bytes total | **143.45 MiB** (the files are small only because the text is one zlib stream) |

The 108 file names carry the game's own track numbers and titles (`101 The Place I'll Return to
Someday.psf`, `416 Final Battle.psf`, …); the title is a *tag and a file name*, never a detection signal.

## 2. Where the song lives: two fixed VMAs

All 108 documents have an `AKAO` magic at exactly two VMAs inside the text:

| VMA | Text offset | What it is |
|---|---|---|
| `0x80100000` | `0xF0000` | the **sequence block** (`AKAO` sequence header + track streams + instrument set + drum kit) |
| `0x80120000` | `0x110000` | the **sample collection** (`AKAO` collection header + `0x10`-byte art records + ADPCM data) |

**Correction to the preliminary probe.** The kickoff recorded the collection at VMA `0x80110000`
(text `0x110000`). The text offset is right; the VMA is not: `0x80010000 + 0x110000 = 0x80120000`.
The driver's own boot patch proves it — it loads the collection pointer with `lui $4, 0x8012` and then
reads `0x1C($4)` (the art count), multiplies by 16, adds `0x40` and passes the result to the sample
loader (see §4 and `docs/70`). VMA `0x80110000` (text `0x100000`) is plain zero padding in every
document: the two structures are **0x20000 bytes apart**, not 0x10000.

Exactly two `AKAO` magics exist in the text of each document. There is **no third/global collection**
inside the image (the "is there a global sample bank?" question — answered `no` in `docs/72` §7).

## 3. Text geometry and the one anomaly

For **104** of the 108 documents the text length is exactly

```
text = 0x110000 + 0x40 + 16*nArts + sampleSize + 0x20
```

where `nArts` and `sampleSize` come from the collection header (`+0x1C`, `+0x14`). The trailing `0x20` is
alignment padding; every byte of it is zero.

* **104 documents**: exactly `0x20` trailing bytes.
* **`416 Final Battle.psf`**: `0x420` trailing bytes — the standard `0x20` pad **plus an extra `0x400`
  appendix**. Ten bytes of the appendix are non-zero (at `+0x140` of it: `db 01 00 00 04 00 00 07 07 01
  00 00 47 00 00 00 08 00 00 00 88 33`); the rest is zero. It has no `AKAO` magic, no table shape, and
  nothing in the sequence, instrument set, drum kit or art table reaches it: the largest art
  `sampleOffset` is `299712` while `spuDest + sampleSize = 323840`, and the drum table ends at the
  sequence block's own end. It is inert rip padding; the importer parses only the declared structures,
  and `tests/ff9_import.cpp` opens 416 and asserts the import reads nothing past the declared sample
  data. **Do not** use text length as a song-size formula without allowing this one appendix.

All other documents fit the formula exactly, so the appendix is a per-file artefact of that one rip, not
a format feature.

## 4. The boot patch: how a PSF starts the song

The PSF is not the game's main executable — it is a small program that arranges the two structures at the
fixed VMAs and posts one message to the AKAO driver. In `101` the relevant code cluster is at
`0x800123BC`:

```
0x800123BC  jal 0x80055DF4          ; sound-system init (clears a driver flag)
0x800123C4  lui  $4, 0x8012        ; $4 = collection
0x800123C8  lw   $5, 0x1C($4)      ; $5 = nArts
0x800123D0  sll  $5, $5, 4         ; $5 = nArts * 16
0x800123D4  addiu $5, $5, 0x40     ; $5 = collection + 0x40 + 16*nArts  (sample data start)
0x800123D8  addu $5, $5, $4
0x800123DC  jal  0x80055E14        ; load the collection's samples into SPU (arg3 = 1)
0x800123E0  addiu $6, $0, 1
0x800123E4  lui  $4, 0x8010        ; $4 = sequence
0x800123E8  jal  0x80055290        ; AkaoPostMessage(0x10) - "load the prepared song"
```

`0x80055E14` is the sample-collection loader and `0x80055290` is a one-instruction wrapper around
`AkaoPostMessage` (`0x8005C8BC`) that posts message `0x10`. So the container contract is exactly the FF8
one — *place data, post 0x10* — with FF9's own addresses.

**The patch code is not byte-identical between documents.** `101` uses `$4/$5/$6` in that cluster; `106`
uses `$16/$17`. Comparing `0x0..0xF0000` across the corpus gives **108 distinct SHA-256 hashes** — every
document's driver region differs from every other's (register allocation in the patch, plus writable
globals left in whatever state the rip captured). This is why a whole-code-region hash, a size test or a
register-specific instruction poke **cannot** be the detection signal (§8).

## 5. The runtime-state tables are NOT a format table

The FF8 importer reads its opcode-length / FE-width / delta tables out of the base image at fixed VMAs.
The FF9 image **has** a table at the corresponding place — `0x8006F374` (96 bytes, indexed by
`opcode-0xA0`), `0x8006F3D4` (32 FE widths) and `0x8006F3F4` (11 `u16` note lengths) — and the driver's
decoder at `0x8005DB40` reads those addresses. **But their bytes are per-document runtime state, not the
format's static tables.** Measured across the 108 documents:

| Table | Distinct contents | Notes |
|---|---|---|
| length (96 bytes) | **32** variants | entries are the same values as FF8's static table where present, and **0 where absent** |
| FE width (32 bytes) | **8** variants | e.g. `103` carries only `FE 04`, `FE 05`, `FE 14`, `FE 15`, `FE 16` |
| delta (22 bytes) | **11** variants | some documents carry only the first four durations |

The union of all 108 copies has **no conflicting byte**, and for opcodes `0xA0..0xE0` it is **byte-identical
to the FF8 base image's static length table** (`FF8PSF/ff8.psflib` VMA `0x800516F8`; `scratch/ff9/read_ff8_tables.py`).
That is the reconstruction rule the importer uses: **the FF8 static tables, plus the V3_2 additions**
(`docs/71` §4). It is also the reason the decoder must not trust the per-image copy when another
document's copy says the opcode is wider: a song only carries entries for the opcodes it exercised.

Do not read this section as "the tables are unreliable noise". They are the driver's live tables as the
rip captured them; they are simply *incomplete* per document (the set is pruned to the song's own use),
which is exactly why the union works and any single copy does not.

## 6. Self-contained vs miniPSF + psflib

The user's rule is "only formats that carry their data should be accepted", and the earlier round's rule
was "miniPSF and psflib; PSFs can be imported but must have the psflib". FF9's local set is the
**opposite shape** and the importer must accept both:

| Form | What the loader hands the importer | FF9 documents |
|---|---|---|
| `.minipsf` + `_lib=<game>.psflib` | the flattened chain (base text overlaid with the song at its text VMA) | **0 in this set** — but the interface must take it |
| self-contained `.psf` | the file's own text (a full PS-X EXE) | **108/108** |

The import entry point takes a flattened image plus its load VMA (the FF8 signature), so both forms work
unchanged: a self-contained PSF flattens to itself. A `.minipsf` whose `_lib` did not resolve is refused,
never guessed at (`Code::NoSequence`), because the sequence is absent from the per-song part.

**Does a miniPSF split exist, and would it save anything?**

* The maintained public sets distribute the **full self-contained** form:
  [Zophar's Domain](https://www.zophar.net/music/playstation-psf/final-fantasy-ix) and
  [OC ReMix](https://ocremix.org/chip/11988) both carry the 108-file ~24 MB set;
  [Hell and Heaven Net](https://www.hellandheavennet.com/music) lists FF9 as 24.5 MB while its FF8 entry
  is explicitly miniPSF; the [`psf.joshw.info`](https://psf.joshw.info/) FF9 archive (a local copy is in
  `scratch/ff9/ff9_joshw.7z`, 61 MB) was inspected in the preliminary probe and contains **108 `.psf`,
  8 `.mp3` and a `Notes.TXT`, with no `.minipsf` and no `.psflib`**. (This session could not re-open the
  archive: the local `py7zr` wheel under `scratch/ff9/pylibs` has a `bcj` extension built for CPython 3.12
  while the interpreter here is 3.13. The claim above is the earlier probe's recorded result, and the
  108 local fixtures independently all report **no `_lib` tag**.)
* **A derived split would not save the samples and would not be shareable.** The per-song part of every
  document is the sequence block **and the sample collection** (96 arts, its own ADPCM payload), so a
  psflib can only hold text below `0xF0000`. But all **108** documents have a *distinct* `0x0..0xF0000`
  region (108/108 SHA-256), so no single `ff9.psflib` reproduces more than one document byte-for-byte.
  A derived per-song split is possible (lib = text `[0,0xF0000)`, overlay at `0x80100000` = the rest) and
  would prove the container contract, but it saves nothing for a single song and mis-serves a shared one.
* Conclusion recorded for the product: **the FF9 importer accepts flattened images in general** (so a
  miniPSF set found later works), and the local set is used as self-contained PSFs. No derived fixture is
  committed; the measurement is the paragraph above.

## 7. Why the text is large even though the PSF is 24 MB

The text is a *memory image*: the sample collection is stored uncompressed inside it (the ADPCM payload
plus a small art table), and the whole 1.2–1.5 MB text is zlib-compressed in the file. The 24.5 MB is
therefore mostly ADPCM; the 143.45 MiB text sum is the same data decoded. `docs/72` measures the
collection sizes (81,792 … 438,400 bytes per song) and `docs/75` the corpus-wide unique-sample census.

## 8. Detection signature (structural; there is no string to look for)

`looksLikeFf9Image(image)` is a structural predicate. There is no FF9-branded string in the text to key
on: the preliminary probe searched for `FF9`, `SQUARE` and `Final Fantasy` in the text and found none,
and this session's design does not depend on any string. The predicate, which the boot patch behaviour
in §4 corroborates:

1. the image contains a PS-X EXE text at its load VMA (the loader already flattened it);
2. **`AKAO` at VMA `0x80100000`** and **`AKAO` at VMA `0x80120000`** — the two fixed structures;
3. sequence header sanity: `blockSize` at `+0x06` in `0x100..0x10000`; `trackMask` at `+0x20` non-zero
   with 1..32 bits; `instrRel` at `+0x30` non-zero and `seq+0x30+instrRel` inside the block; `drumRel`
   at `+0x34` either 0 or inside the block;
4. collection header sanity: `nArts` in `1..256`, `startArt + nArts <= 256`, `sampleSize != 0`, and
   `0x40 + 16*nArts + sampleSize` inside the image.

Measured: **108/108** FF9 documents match, and the predicate does not read any tag, file name or code
bytes. It is deliberately checked **after** the FF8 predicate (FF8's sequence magic is at
`0x80100000+0x14` behind the overlay descriptor and its collections are not at `0x80120000`) and
**before** the FF7 decode, so an FF7 image never reaches it: FF7's PSF has no `AKAO` at those two VMAs.

## 9. Reproduction

```powershell
cd C:\AI_Work\Akao_Sequencer
python scratch\ff9\probe_ff9_corpus.py            # inventory, PSF1, _lib count, AKAO offsets
python scratch\ff9\probe_ff9_headers_and_banks.py # seq/collection header census
python scratch\ff9\probe_details.py               # collection ids, spu dests, non-zero startArt
python scratch\ff9\probe_final.py                 # detection predicate 108/108, census, 416 appendix
python scratch\ff9\read_ff8_tables.py             # the FF8 static tables the union matches
python -c "import sys; sys.path.insert(0,'scratch/ff9'); import ff9model as m, hashlib; \
  print(len({hashlib.sha256(s['text'][:0xF0000]).hexdigest() for s in m.load_all('FF9PSF')}))"  # 108
```

The probes need only Python 3 + `zlib` (standard library). They never write to `FF9PSF/`.

## 10. Open items

1. The 416 appendix's ten bytes are unexplained beyond "inert, unreferenced". They are not needed by the
   importer and no maintained source documents them.
2. A miniPSF + `ff9.psflib` form has never been observed publicly. If one appears, §6's reasoning says it
   would either be a per-song split (no saving) or lossy for the documents whose `0..0xF0000` differs.
   The importer handles it through the flattened-image interface regardless.
3. The preliminary probe's "`+0x04` collection id looks like 0 in 104 documents" is correct but the id is
   **not used by the loader**: the boot patch addresses the collection by VMA, not by id. `docs/72` §3
   records the four non-zero ids and the two 32-art collections (`startArt` 96 and 192) that share the
   same loader path.
