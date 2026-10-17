# 75 — FF9's sound library: the corpus census, the ARAM budget, and the organization model

**Status:** census measured 2026-10-17 over all 108 documents; the model is the design the round adopts,
with the parts implemented this round marked **[shipped]** and the parts deferred to a follow-up marked
**[follow-up]**.

The user's instruction that created this document, verbatim: *"there's so many samples. SO many. we
definitely need to increase instrument and sample count maxes, and we definitely need to figure out a
better way to organize all the instruments and samples."* That is the requirement; the numbers below are
why it is a real design problem and not a matter of raising a constant.

---

## 1. The corpus census (measured)

| Quantity | Value | Evidence |
|---|---|---|
| Documents | 108 | `docs/69` |
| Art records (total) | **10,240** | 96 each, 32 in two documents (`docs/72` §2) |
| Distinct art records by parameters | **2,353** | `census_sound_library.py` |
| Instrument regions | **7,720** | `docs/72` §3 |
| Distinct region tuples | **1,785** | census |
| Distinct slot configurations | **533** | census |
| Drum records (total / distinct) | 386 / **365** | census |
| Sample payload instances | 2,278 per-document starts | `psfinfo --ff9-library` |
| **Globally unique sample payloads** (SHA-256-prefix of the payload bytes) | **2,033** | product census |
| Per-song sample bytes (sum) | **28.54 MiB** (29,923,392 B) | collection `sampleSize` sums |
| **Unique sample bytes after dedupe** | **25.42 MiB** (26,657,424 B) | product census |
| Cross-song dedupe saving | **10.9 %** | product census |
| Largest per-song collection | **438,400 B** (428.1 KiB) = 83.6 % of ARAM | `204b Song of Memories (Alternate)` |
| Smallest per-song collection | 81,792 B (79.9 KiB) | `119 Fanfare` |
| Songs with a drum kit | 73 | `docs/72` §4 |
| Songs with >24 tracks | 14 | `docs/71` §1.2 |

**The canonical numbers are the product census's** — `psfinfo --ff9-library FF9PSF` prints them and
`tests/ff9_import.cpp` asserts 10,240 arts / 7,720 regions / 2,033 unique payloads / 28,544,392 per-song
bytes / 26,657,424 unique bytes. The earlier independent probe (`scratch/ff9/probe_final.py`) used a
slightly different span rule (art starts counted per song after dropping filler offsets) and reported
1,966 unique / 25.64 MiB; the difference is the rule, not the data. Both agree that the corpus is
~25.5 MiB of mostly-unique sample data.

The raw-to-unique difference is the measurement of reuse: **10.9 %** of the ADPCM bytes are shared between
songs (mostly short percussive hits and jingles reused by the battle and fanfare families). The product
census is the canonical figure; the independent probe's 1,966 / 25.64 MiB used a different span rule
(per-song art starts after dropping filler) and both agree on the order of magnitude and the conclusion:
the corpus is ~25.5 MiB of mostly-unique sample data.

## 2. The union versus the hardware: why "increase the maximum" is not the answer

* **512 KiB ARAM** total (`docs/72` §8).
* **25.42 MiB of unique sample data** in the corpus — 51× the whole sound RAM.
* Even one song can be 83.6 % of ARAM (`204b`), and 24-voice playback also needs the driver's tables and
  sequence.
* The FF8 round's lesson holds: a *single* song's bank is what can be resident; the corpus is a library
  that lives **on disk**.

So the organization model must be: **a small resident per-song bank** (what the AKAO driver would upload
to ARAM) built from the song's own collection, plus **an on-disk catalogue** of sample/instrument records
that can be searched, grouped and assigned — never "one giant uplinked bank". `docs/72` §6 proves FF9 has
no global collection to fall back on, so the per-song bank is irreducible.

## 3. The identity model (this round defines it; names are a later job)

A library record's identity must not depend on a name, a file path, or an ordinal that changes when the
corpus changes. The rule adopted:

```
LibrarySampleId   = 128-bit content hash of the decoded payload bytes   (SHA-256 prefix or full)
LibraryArtId      = (sourceGame, sourceDocumentId, collectionId, absoluteArtId)
LibraryProgramId  = (LibraryArtId, composedAdsr1, composedAdsr2, regionKeyRange?)
LibraryInstrument = (sourceGame, sourceDocumentId, kind, slot, region list, program ids)
```

with the following fields on a catalogue record:

| Field | Meaning |
|---|---|
| `game` | `ff9` (future: `ff8`, `ff7`, …) |
| `documentId` | stable id for the source PSF (its `length`-tagged title is a *display* name, not identity) |
| `documentHash` | hash of the source container bytes, so a replacement file is detectably different |
| `collectionId`, `startArt`, `artIndex` | where the art came from |
| `absoluteArtId` | `startArt + artIndex` — what a sequence's `A1` operand can name |
| `sampleOffset`, `loopOffset`, `sampleBytes`, `sampleHash` | the payload and its dedupe key |
| `pitchMultiplier`, `unityKey`, `adsr1`, `adsr2` | the art parameters |
| `regions`/`drumRecord` | for programs/instruments, the composition inputs |
| `contentHash` | program identity (`art`, `adsr1`, `adsr2`, region) |
| `dedupeGroup` | the `sampleHash`, shared by every art that points at the same payload |
| `usage` | which documents/sequences reference the record (`[follow-up]` computed lazily) |
| `name` | **empty this round**; a later job fills it without changing any id |

Dedupe is by **content** (decoded payload hash), never by offset: two songs' collections can place
different bytes at the same offset, and the census already relies on this (`docs/72` §5).

## 4. Resident bank versus library: two different spaces, two different ids

| | Resident song bank | Library |
|---|---|---|
| Built for | exactly one opened song | the whole corpus (or a selected set) |
| Size | the song's own arts (≤ 96, or 32) | thousands of samples, 25.6 MiB |
| Address space | the AKAO art space the sequence speaks: 256 absolute ids (`startArt`), and the FF7 model's articulation list | arbitrary 128-bit content ids, **not addressable by a sequence** |
| Lifetime | the opened song | on disk, survives restarts |
| Who reads it | the Player and the mapping modal | the catalogue UI / assignment dialog `[follow-up]` |

**The one-byte `A1` projection rule (stated explicitly).** An emitted FF7 `0xA1 ProgramChange` operand is
one byte, so a converted sequence can name at most **256** programs. The library may hold thousands of
programs; the *song's sequence* must be a projection of them onto its own ≤256 program table. Therefore:

1. The importer's `kMaxPrograms = 256` stays — it is the sequence-addressed ceiling.
2. `kMaxLibraryPrograms = 4096` is the **mapping-modal audition** space (programs that exist only so a
   row's play button has a voice); it is not sequence-addressable and must never be named by a converted
   stream.
3. A library entry assigned to a song gets a *per-song program index* in that song's table; if the song
   already uses 256, the assignment is refused with a report, not silently renumbered.

FF7's own PSF export has a further, separate ceiling (its 128-record table); that is why the export path
is not part of this round's library work.

## 5. Organizing and presenting it `[follow-up, design fixed here]`

The grouping model the UI must use, so the data model built now supports it:

* **Tree**: game → source document → collection → instrument/kit → program → sample (dedupe group).
* **Facets**: melodic vs drum; used by the current song vs unused; unique vs shared (dedupe group size);
  key range; unity key; encoded size.
* **Search/filter/sort**: by name (later), by absolute art id, by size, by reuse count, by document.
* **Assignment**: drag a library program onto a song program row; the row then plays that sample set
  through the mapping modal's audition engine. Assignment writes the per-song program table (§4's rule).
* **Usage marks**: which songs reference the record, computed lazily from the documents actually opened.
* **Grouped mapping rows**: the mapping modal already lists *instruments*; when a library is loaded it
  shows them grouped by the tree above instead of a flat list.

## 6. Loading: lazy, paged, never the whole corpus

* Opening a song parses only that document and builds its resident bank (this round's path).
* The library index is built by the headless census (`psfinfo --ff9-library`, §7) and loaded on demand.
* Sample bytes are fetched from the source PSF when auditioned, cached by content hash; never uploaded
  wholesale to ARAM.
* The synth bank used for playback is always the per-song bank and is bounded by the song's own arts.

## 7. Persistence and rebuildability

* **Source of truth**: the PSF files. The catalogue is a **cache/index** that can be rebuilt from them at
  any time; correctness never depends on it.
* The index stores: record fields of §3, the content hashes, the source path + document hash, and a format
  version. A stale index is detected by `documentHash` mismatch and rebuilt for that document.
* Where it lives: `[follow-up]` decides between the project file, the settings directory and a cache
  directory; this round ships the census JSON/TSV only, which is reproducible by re-running the command.

## 8. What this round changes in the codebase (safe, tested increases)

The FF8 round already raised the shared structures to `kMaxLibraryPrograms = 4096` and made
`AkaoBank::programMap` a `std::vector`. This round adds only what FF9's measured shapes need, and *tests*
each increase:

| Change | Why FF9 needs it | Guard |
|---|---|---|
| `AkaoBank` articulation list / `programMap` must address the **absolute art id space 0..255** for a single collection with `startingArtId != 0` | FF9's `119`/`209` collections start at 192/96 (`docs/72` §2); the current per-collection model already stores `startingArtId`, so the importer maps absolute ids onto the merged list | test: import `119` and `209`; assert every program's art resolves and the bank's articulation count covers `startArt+nArts` |
| FF9 importer's per-song program table `≤ 256` | `A1` operand | test: assert `programs.size() <= 256` for every document; assert no emitted operand > 255 |
| Drum table capacity: FF8 capped a kit at 128 records; FF9's measured maximum is **98** (and the driver indexes by key, so the cap is the block bound) | no increase needed; keep 128 | test: `118`/`106` kits parse with the measured record count |
| Mapping rows: rows are instruments (≤16 slots + direct arts + kit), labels `FF9 program N (art A)` / slot / kit | user's request for instrument rows rather than samples | test: row list for `105` and `416` |
| Library census output must be **deterministic** (sorted, hashes stable) | makes `docs/75`'s numbers reproducible and a regression nameable | test: run the census twice; byte-identical output; assert the unique counts `1966` / `25.64 MiB` |

No hard-coded 128 limit is raised blindly: FF7's export table ceiling (128 records) is a *different*
limit and is untouched; FF8/FF9's art space is 256 absolute ids in one song and is already modelled.

## 9. What is explicitly deferred (and why it is not "untouched")

* **The full library browser** — on-demand paging, tree/facets, drag assignment: designed here (§5), data
  model fixed here, UI deferred because it is a distinct feature with its own verification burden.
* **Names** — the user's "names are later" rule stands; no name is required for any id.
* **Corpus extraction to a cache on first load** — recorded as an option, not implemented. It would make
  the first FF9 open slow (25.6 MiB hashed + indexed) for no playback benefit; the census is a manual
  command this round.
* **Dynamic channel allocation** — the real answer for the 14 >24-track songs; explicitly a later design
  round (`docs/74` §7). Merging is the static workaround and is what this round ships.
* **An FF9 output driver / catalogued sample library upload** — out of scope by the user's instruction.

## 10. Reproduction

```powershell
python scratch\ff9\census_sound_library.py   # arts/regions/samples: totals, unique, dedupe
python scratch\ff9\probe_final.py            # unique payloads/bytes; 7720/7720 art refs in range
python scratch\ff9\probe_bank2.py            # slots/regions/drums
```

and, once the round's tool is built, the shipped form:

```powershell
.\build-ui\tools\psfinfo.exe --ff9-library "FF9PSF"
```

which prints the same census from the product code (deterministic output; the numbers above are its
assertions in `tests/ff9_import.cpp`).
