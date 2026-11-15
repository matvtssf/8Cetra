# 13 — PlayStation disc images: every gate, and what the admitted families actually list

**Status: REPORT ONLY (2026-11-15). No code, locale or test was changed.** This document exists so the
user can rule on each gate. Every row names the file and line that implements it, what it refuses, and what
was measured on the discs that are actually in this workspace.

The request that opened the round:

> "This disc image is not a disc this build can read (Playstation: Final Fantasy VII AKAO or TOSE SNTp game
> such as Chrono Trigger PSX" etc etc.. Why are we gate keeping Playstation discs? How will a user know if
> their playstation ISO works or not if we don't allow it? We should be looking into the project and finding
> out what gate keepings exist and I will tell you if I want it in there or not."

So this is an inventory, not a plan of record. Section 5 is the decision list.

---

## 0. The sentence, and the route that produces it

`locales/en.txt:1382`:

```
status.iso.unsupported = This disc image is not a disc this build can read (PlayStation: Final Fantasy VII
AKAO or a TOSE SNTp game such as Chrono Trigger PSX; GameCube/Wii: JAudio .baa/.aw audio): {detail}
```

It is raised at `ui/shell.cpp:22332-22336`, at the end of `MainWindow::openIsoDisc` (`ui/shell.cpp:22269`):

1. `scanFf7Disc(discPath)` — a **full** FF7 scan, which first requires the disc to *identify* as FF7
   (`ui/shell.cpp:22277`).
2. If that fails: `probeSntpDisc` then `scanSntpDisc` — the TOSE SNTp family (`ui/shell.cpp:22282-22284`).
3. If neither claims the image: the one sentence above, in the status bar. No picker, no file list, no
   report of what was on the disc.

The same two-family claim is repeated in `--iso`'s help (`ui/command_line.cpp:529-535`) and in the
headless check's error (`ui/shell.cpp:17332`).

The disc layer itself (`core/src/codec/psx/disc_image.cpp`) is generic: ISO9660, 2048-byte and raw-2352
images, `.cue` resolution. **The gate is not in the disc reader — it is in the two detectors above it and in
the router that knows only those two.**

---

## 1. Measured on the discs in this workspace

Three retail images exist here. Nothing was written to them.

| Disc | What the build does today | What is actually in the image |
|---|---|---|
| `FF7PSF/disc/Final Fantasy VII (Japan) (Disc 1).bin` (744,974,832 B) | **Accepted as FF7.** Probe: volume `FINALFANTASY7`, boot `SLPS_007.00`, 3349 files, `SOUND/INSTR.ALL 483232 B`, `INSTR.DAT 8192 B`, `INSTR2.ALL/DAT`, `EFFECT.ALL 51200 B`. Scan: **12 music rows, 721 sound-effect rows**, 14 decodable AKAO sequences, 2 duplicates, 0 invalid, 45 decompressed carriers. | **79 distinct valid AKAO ids between 1 and 96** in the LZSS payloads of the `FIELD/*.DAT` files — see §1.1. The shipped scan lists 12 music rows in total. |
| `CTPSX/iso/Chrono Trigger (Japan).bin` (610,367,520 B) | **Accepted as SNTp.** 200 `SNTp` strings in the image; 0 `AKAO`, 0 `pQES`/`pBAV`. `docs/124` §124.5 measured the offer this path lists: 199 overlay blocks dedupe to **158 unique sequences**, 75 of them titled from the PSF table, plus the embedded SNES cartridge (95 songs). | The TOSE SNTp overlay/bank layout, as measured in `docs/102`/`docs/103`. |
| `CCPSX/Chrono Cross (USA) (Disc 1).bin` (736,651,104 B) | **Refused.** `ff7_iso.exe --iso` prints: `probe FAILED: BadSignature: not an FF7 disc: SOUND/INSTR.ALL is absent (SOUND/ holds: (none))`. The SNTp probe then finds 0 `SNTp` overlays, so the router shows the sentence above. | Volume `CHRONOCROSS`; the ISO9660 tree holds **two files only** (`SLUS_010.41`, 606,208 B, and `SYSTEM.CNF`). **59 structurally valid AKAO headers** sit in raw sectors outside every ISO9660 extent: ids 2–73 with the game's gaps (58 distinct; id 22 appears twice), all `reverb = 4`, 2–7 tracks, sizes `0x158`–`0x3FD8`, starting at raw offset `0x10B37D58`. |

### 1.1 The FF7 gap is a real, named cause — not "the disc has no more songs"

The `.DAT` payloads decode with the project's own LZSS routine (`core/src/codec/psx/ff7_iso.cpp:340-389`),
minus one guard. Reproduced with that routine re-implemented in Python:

* 781 `FIELD/*.DAT` files; 705 decode; **79 distinct music ids** across them, e.g. id 8 in 167 carriers,
  id 1 in 85. The id set is coherent with the game's numbering (1, 3–96 with the soundtrack's gaps) and the
  same id's sequence bytes are **byte-identical** across its carriers (id 1: 28 bytes, header
  `41 4b 41 4f 01 00 0c 00 03 00 …`), which is what a shared, real song looks like rather than decode noise.
* The shipped decoder **rejects the carriers that hold these ids**: they consume about 60 % of their file,
  and `decompressLzssPayload` ends with (`ff7_iso.cpp:382-387`):

  ```cpp
  if (static_cast<std::uint64_t>(at) * 10u < static_cast<std::uint64_t>(file.size() - 4u) * 9u) {
    return std::nullopt;   // "leaves most of the file unread = false positive"
  }
  ```

  A real `FIELD/4SBWY_1.DAT` (6187 B) declares 6183 output bytes and its LZSS stream ends at byte 3712 —
  it consumes **60 %** of the file, so it fails the 90 % rule and is discarded before `findSequences` ever
  sees it. In the carriers checked, the bytes after the stream are not another LZSS section (the next word is
  not a plausible size); the `.DAT` carrier simply has data after the stream.
* The only LZSS carrier the test suite builds is `lzssAllLiterals(padTo(...))` (`tests/ff7_iso.cpp:512`,
  `:676-678`), which expands and consumes the whole file by construction — so the guard has never been
  exercised against a real FF7 carrier.

**Consequence:** the one PlayStation disc family the message advertises gives a user 12 songs out of ~79 on
a retail disc 1, and reports success. `docs/125` §125.8 predicted exactly this ("where the 90 music
sequences are visible … the mechanism is proved, the retail file map is not"); the retail disc is now in
the workspace and the answer is that they are in the `.DAT` payloads, behind this guard.

### 1.2 The Chrono Cross case

Chrono Cross is **AKAO VERSION_3_2** (`docs/02`), and the build already imports 66/68 of its songs through
the FF9 reader when they arrive as PSF (`docs/118` §16). Its disc carries 59 headers that pass the project's
own `findSequences` predicate (`core/src/codec/akao/akao_seq.cpp:810-846`: `AKAO`, 24-bit track mask with
1–24 bits, declared size inside the image, every track pointer inside the sequence). They are invisible to
both detectors for two independent reasons:

* the FF7 detector requires FF7's `SOUND/INSTR.ALL` + `INSTR.DAT` collection before it looks at anything
  (`core/src/codec/psx/ff7_iso.cpp:199-239`), and this disc has no `SOUND/` directory at all; and
* both scanners walk **ISO9660 files only** (`ff7_iso.cpp:777-799`, `sntp_iso.cpp:420-435`), and these
  sequences are in raw sectors the game addresses through its own table.

So this is the concrete answer to "how will a user know if their PlayStation ISO works": today they cannot.
A disc whose music is the same AKAO family the build decodes is refused with a sentence that says the build
cannot read the disc, and no part of the UI shows that 59 sequences were right there.

---

## 2. The gates, one by one

Legend for the last column: **KEEP** = load-bearing, removing it loses safety or correctness; **RELAX** =
keep the guard but stop it from deciding what the user is allowed to see; **REMOVE** = no technical reason
left for it; **ADD** = missing capability behind the same sentence.

### 2.1 Entry routes

| # | Gate | Where | What it refuses | Why it exists | Proposal |
|---|---|---|---|---|---|
| G1 | Extension whitelist | `ui/shell.cpp:8966-8968` (`.iso .bin .cue .img .gcm .rvz`) | A disc saved as `.mdf`, `.mds`, `.ccd`, `.nrg`, `.chd`, `.7z`, or an extracted disc *folder*, never reaches `openIsoDisc`; it falls to the PSF loader and reports `chain: BadSignature: first three bytes are not "PSF"` | Each loader is chosen by extension; the disc row was added to the picker when `.iso/.bin/.cue/.img` were the only forms | RELAX/ADD: sniff the file's first bytes and route by content, not by name |
| G2 | Positional argument / "Open with" | `ui/main.cpp:518-528` | `8Cetra.exe disc.iso`, a double-click association or a shell "Open with" goes to `openSong` (PSF) for **every** extension; only the File picker and `--iso` reach `openIsoDisc` | The positional path predates the disc route and was never given the picker's dispatch | REMOVE: use the same extension/content dispatch as `onFileOpenRequested` |
| G3 | Picker filter | `locales/en.txt:1383` (`*.iso *.bin *.cue *.img`) | The disc row lists four extensions; `*.mdf`/`*.nrg`/`*.ccd` are hidden (the `*.*` escape hatch exists but the loader then refuses them, see G1) | The label mirrors G1 | RELAX with G1 |

### 2.2 The disc container reader (`core/src/codec/psx/disc_image.cpp`)

| # | Gate | Where | What it refuses | Why it exists | Proposal |
|---|---|---|---|---|---|
| G4 | ISO9660 primary volume descriptor at LBA 16, exactly | `disc_image.cpp:519-553` | A `.bin` with a 150-sector pregap and no `.cue`, a `.nrg`, an `.mdf` without its `.mds`, or any image whose data starts at another LBA | It is the cheapest way to prove "this is an ISO9660 disc" | RELAX: if LBA 16 misses, search the first ~400 sectors for `CD001` and report the offset it found (keeps the malformed case a named error) |
| G5 | Sector modes: 2048, raw-2352 mode 1 (16) and mode 2 form 1 (24) | `disc_image.cpp:525-552`; cue modes at `:296-308` | `MODE2/2336`, `CDI/2352` and any unknown cue track type are named refusals | Only the modes the fixtures used were implemented; a guess would misread data | ADD: accept 2336 (user data at 16) and `CDI/2352`; keep unknown types a named error |
| G6 | `.cue` = first data track only | `disc_image.cpp:245-340` | Multi-file cues where the data track is split, a cue that names only audio tracks ("names no data track"), `PREGAP`/`POSTGAP` lines are ignored rather than applied | Only the data track carries the filesystem; audio tracks carry CD-DA, which this build cannot read anyway | KEEP (audio tracks are out of scope); the ignored `PREGAP` is worth a look, because a pregap inside the file shifts the data |
| G7 | Caps: 20 000 files, 16 MiB per directory, depth 8, 64 KiB `SYSTEM.CNF` | `disc_image.cpp:24-30` | A disc that exceeds them fails as `CorruptHeader`; multi-extent files are silently skipped (`:438`) | A crafted image must not allocate unbounded memory | KEEP the caps; report the skipped multi-extent files instead of dropping them silently |

### 2.3 Family identification — the actual gate

| # | Gate | Where | What it refuses | Why it exists | Proposal |
|---|---|---|---|---|---|
| G8 | FF7 = `SOUND/INSTR.ALL` + `SOUND/INSTR.DAT` + a valid AKAO collection header + 93×64 B articulation table whose first record starts at the collection's SPU destination | `ff7_iso.cpp:199-239` | Every AKAO disc that is not FF7 (FF8, FF9, Chrono Cross, SaGa, Legend of Mana, Front Mission, …), even though the sequences would decode | The decode needs an instrument bank and the game's own opcode table; `INSTR.*` is FF7's. There is **no** boot-executable or volume-label check — the gate is FF7's *file set*, not its identity | RELAX: identify the family by what is found (see D1/D2), keep the FF7 layout as one detector among several |
| G9 | FF7 music discovery = files in the ISO9660 tree only, each ≤ 64 MiB, optionally 8-byte+gzip or LZSS | `ff7_iso.cpp:777-799`; caps at `:49-52` | Anything outside an ISO9660 extent (Chrono Cross's 59 sequences); any file > 64 MiB (skipped and counted in `filesSkipped`) | FF7's music is in files; the scan was written for it | ADD: also scan the image's user-data space (raw sectors) for AKAO/SNTp/Sony signatures, and report what is outside the tree |
| G10 | LZSS carrier must consume ≥ 90 % of its file | `ff7_iso.cpp:382-387` | **79 real FF7 music ids** behind `.DAT` payloads (§1.1) | A false-positive guard against random data decompressing into something that looks like a sequence | RELAX: the 90 % assumption is wrong for FF7's own `.DAT` layout. Accept a stream that ends at a sane boundary and validate by decoding (which the scan already does); keep a floor on the consumed fraction |
| G11 | SNTp = 12-byte descriptor `{2, 0x0C, seq_off}` + `SNTp` magic + sequence header version `0x22`/`0x23`, ppqn `0x30`, 1–64 tracks, 1–64 records | `sntp_iso.cpp:82-107` | Any SNTp-like engine whose constants differ (a third TOSE game, a revision) | Measured layout of the two games that have it (`docs/102`/`docs/103`) | KEEP the predicate as the *strict* claim; when it fails, report the near misses it saw |
| G12 | SNTp song rows need the sample payload | `sntp_iso.cpp:487-491` | Opening a row when `payloadScore < 60` identified no payload: the rows are listed **unverified** and refuse to open with a named error | Samples must come from the disc; the importer needs a bank | KEEP — this is the honest shape to copy for other families: **list the song, say what is missing** |
| G13 | The router: FF7 first, then SNTp, then one sentence | `ui/shell.cpp:22277-22336` | Every other Playstation family, and every malformed-image detail that is not the FF7 error's | It was grown game by game: FF7 (2026-10-22, the user's own scope "start with FF7 … we will work on FF8 and 9 later"), then SNTp (2026-10-25, "I really don't think our ISO support should only work on FF7") | REPLACE: a disc survey + a report, then play what is playable (D1) |
| G14 | No detectors at all for: FF8 (AKAO 3.1), FF9 / Chrono Cross / SaGa / Legend of Mana / Front Mission (AKAO 3.2), Sony SEQ+VAB (FF5 PSX, FF1 Origins), XG (SMD/WDS), PS2 (FFX, SPU2) | absent — only `ff7_iso.cpp` and `sntp_iso.cpp` exist | Every disc of those families, although the **importers for all of them already exist** for the PSF route (`core/src/driver/builtin_inputs.cpp:276-287`, `:295-325`, `:792-848`) | Each needs its sample/instrument bank located on the disc, not only its sequence (see §3) | ADD one at a time (D4–D6); the Sony family is the cheapest because its import takes a SEQ+VAB pair the disc scan can find by magic |

### 2.4 After the load

| # | Gate | Where | Effect | Why | Proposal |
|---|---|---|---|---|---|
| G15 | A disc song cannot be exported | `ui/shell.cpp:9181`, `:9436`; `locales/en.txt:1400` | "Exporting it needs the PSF driver base that only a ripped `.psflib` supplies, and that is not supported yet" | The writer patches a PSF container; a disc row has no `psflib` base | KEEP for now; it is a real missing piece, not a gate on reading |
| G16 | An unlabelled disc is titled "Final Fantasy VII" | `ui/shell.cpp:15152` | `catalog.sourceName` falls back to the FF7 name for any FF7-path disc with no volume label | Written when FF7 was the only family | REMOVE: use the file name / "PlayStation disc" |
| G17 | `open.info` File-types sentence omits PlayStation disc images entirely | `locales/en.txt:811` | The in-app help lists `.nes`, `.sfc/.smc`, `.spc`, `.psf`, `.psf2`, `.2sf`, `.gcset`, **GameCube** ISO/GCM/RVZ, `.wad` — and says nothing about PlayStation discs; `README.md:38` likewise | The sentence was written before the disc work and not extended | FIX: name the disc forms and their real coverage (both locales) |
| G18 | The refusal is pinned as correct by tests | `tests/ff7_iso.cpp:1074-1103` ("a non-FF7 ISO is a structured BadSignature refusal"); `tests/sntp_iso.cpp` | Any change to the router or the FF7 identification must update these tests | They encode the 2026-10-22 scope | KEEP the tests' *named error* requirement; change what counts as an error when the router changes |

---

## 3. Why the gate exists (the honest reason)

A PlayStation disc is only useful once **two** different things are found: the **sequence** and the
**instrument/sample bank** the sequence addresses. The sequence is easy — `AKAO` is a 4-byte signature and
`findSequences` already validates it anywhere in a byte span. The bank is the hard half, and it is different
for every engine:

* FF7 — `SOUND/INSTR.ALL` + `INSTR.DAT` (+ INSTR2), assembled into the 0x801d0000 playback image.
* TOSE SNTp — the per-song `SNTp` bank plus the shared payload at `0x80180000`, located by scoring the
  payload's sample chains.
* FF8 / FF9 / CC — the sequence container carries its own instrument tables; the samples come from the
  game's collection, which a PSF set supplies as a `.psflib`.
* Sony SEQ+VAB — a `pQES` sequence plus a `pBAV` bank; the importer already reads the pair.
* PS2 / FFX — a `.bgm` + `.wd` pair inside a PSF2 filesystem.

So each family is a decoder **plus** a bank locator, and the ISO route knows two of them. The gate is a
genuine capability frontier — but it is expressed as *"are you one of the two games whose bank layout I
know?"* and reported as *"this is not a disc this build can read"*. Those are different claims, and the
second one is false: the build read the ISO9660 tree, the volume label and the boot executable of the
Chrono Cross disc in milliseconds; what it could not do was play the music it found.

The design that already solves this is in the tree: the SNTp path **lists unverified rows** and refuses to
*open* one with a sentence naming the missing payload (`sntp_iso.cpp:94-98`, `:487-491`). That is the shape
the other families should use.

---

## 4. What a user can learn today, and what they cannot

* Can learn: the disc was accepted as FF7 or SNTp, and how many songs/effects it listed (status bar,
  `--iso` output, Song List).
* Cannot learn: that the image is a valid PlayStation disc but the music is another family; that sequences
  were found but their bank was not; that the disc has 79 songs and 12 were listed; that a `.mdf` is a disc
  at all. In every one of those cases the answer is one of two sentences, and neither names what was found.

---

## 5. Decision list (for the user to rule on)

Effort is a rough size for one round in this tree (S < 1 h, M = a session, L = a multi-session research
item).

**A. Stop hiding the disc (no new game support needed)**

| # | Change | Effort | Effect |
|---|---|---|---|
| D1 | Always walk the disc and produce a **disc report**: format, label, boot exe, file count, every family signature found (FF7 set, SNTp overlay, AKAO headers anywhere, Sony `pQES`/`pBAV`, FF8/FF9-style containers), with counts and offsets. Show it in a modal / the info pane when nothing is playable, instead of the single sentence | M | The user sees "this is a PlayStation disc; it has 59 AKAO sequences at these offsets; they cannot play because no instrument bank was identified" |
| D2 | Scan the **whole image**, not just ISO9660 files, for the signatures above | M | Finds Chrono Cross's 59 sequences; also finds music in discs whose ISO tree is a stub |
| D3 | Fix the LZSS 90 % guard so FF7's real `.DAT` carriers decode | S | Retail FF7 disc 1 goes from 12 music rows to (up to) the 79 ids the payloads carry — some may still fail to decode, and the invalid count says so |
| D4 | Route by content, not extension (G1), and give the positional/Open-with path the same dispatch (G2) | S | `.mdf`/`.nrg`/double-click stop being "not a PSF" |
| D5 | Container widening: `CD001` search when LBA 16 misses, `MODE2/2336`, `.ccd`/`.mds` | S–M | The common dump forms all open |
| D6 | Fix the help/README/fallback-title items (G16, G17) | S | The app stops advertising GameCube discs in Help while saying nothing about PlayStation discs |

**B. Admit more families (each is its own research item)**

| # | Change | Effort | Effect |
|---|---|---|---|
| D7 | Sony SEQ+VAB disc detector (`pQES` + `pBAV` scan, then the existing `importSonySeq`) | L | FF5 PSX and a large slice of the PS1 catalogue |
| D8 | AKAO V3.1/V3.2 disc detector (FF8, FF9, Chrono Cross, SaGa, Legend of Mana) with a bank locator | L | The other AKAO discs, including the one measured in §1.2 |
| D9 | PS2 / FFX disc detector | L | FFX and SPU2 discs |

**C. Do not change**

| # | Keep | Why |
|---|---|---|
| D10 | Named errors for malformed images, wrong sector modes, unreadable extents, index out of range | They are the difference between "not a disc" and "a disc with a problem"; the disc layer's error texts are good |
| D11 | Memory/work caps (G7) | A crafted image must not allocate unbounded memory; report the counts rather than removing the caps |
| D12 | Listing unverified rows and refusing to *open* them with the missing piece named (G12) | The only honest shape; extend it to the other families |

---

## 6. What was measured, and how

* `build-ui/tests/ff7_iso.exe --iso <image>` (built 2026-11-14 11:06) on the FF7 and Chrono Cross images.
  Its output is quoted in §1. No binary was rebuilt, no test suite was run, no process was started beyond
  that diagnostic.
* A read-only Python census of the three images: ISO9660 walk (PVD at LBA 16, user offset 24 of a
  MODE2/2352 sector), AKAO header validation copied from `akao_seq.cpp:810-846`, and the LZSS routine from
  `ff7_iso.cpp:340-389` with and without the 90 % guard. The census is a probe, not product code, and was
  not added to `tools/`.
* Nothing in `CCPSX/`, `CTPSX/`, `FF7PSF/` or any other fixture was modified.

## 7. The same pattern elsewhere (context only, not audited here)

The project-wide shape is "one loader per family, chosen by content, refusing by name" — NES
(`openNesRom`, FF1–FF3), SNES (the driver registry's per-game entries), N64 (SM64/Zelda64 locators),
GameCube/Wii (JAudio sets). Each of those refuses games outside its family the same way, and each has the
same two questions worth asking: does the refusal name what *was* found, and is the family list the real
capability or a historical frontier? That audit is not in this round; the PlayStation one is what was asked.
