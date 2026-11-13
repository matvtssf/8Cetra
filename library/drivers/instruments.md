# The instrument-library catalogue format (schema v1)

**Part of the driver kit** — the entry file is [`README.md`](README.md) and the normative rules are
[`standards.md`](standards.md) (S-IN-04 and S-IN-17 are the catalogue rules). This file is the format a
driver author or a tool has to write when it wants to give a sound library its names, General-MIDI
mappings, drum flags and sample metadata.

Status: **design of record for the format; the loader migration is not shipped yet.** The reader that
exists today is `core/include/akseq/config/instrument_catalog.h` and it still uses the legacy scheme
described under "What is wrong with the current scheme". Treat this file as the target; when the loader
lands, this file becomes the reference and the legacy path becomes the documented migration fallback.

---

## 1. What an instrument catalogue is (and is not)

An instrument catalogue is **metadata that describes one sound library**: the instrument list a program
number addresses, the instrument names, the General-MIDI patch a MIDI import should suggest for it, which
entries are drums, and the sample names/loop/tuning metadata a bank row carries. It is *not* a bank and
never carries sample data or driver code ([`README.md`](README.md) S-09: no game content ships).

It is per-**library**, not per-game: a game can have several libraries (a ROM bank, an extracted set, a
transcoded replacement bank, a per-disc library), and each one can name its samples differently.

## 2. What is wrong with the current scheme

Measured in `core/include/akseq/config/instrument_catalog.h` and its callers:

* A catalogue is keyed by the detected **game id** only: `library/banks/<game>.<kind>.json` with
  `kind` ∈ `instruments | names | sample_library | sample_names` (legacy locations such as
  `FF7PSF/instruments.json` and `FF5SNES/sample_library.json` are still searched after the move).
* **Nothing links the catalogue to the bytes it describes.** Change the cached bank (a different ROM
  revision, an extracted set, a user's replacement library, a transcoded PSX bank) and the same catalogue
  is still applied — its program numbers, drum flags and sample names now describe a library that is not
  there. A wrong name is a small lie; a wrong GM/drum/sample assignment is an import decision made from a
  stale fact.
* **The file name carries no identity and no version.** `instruments.json` says nothing about which game,
  which library or which schema it is; it cannot be copied between cache folders safely, cannot be
  diffed meaningfully, and cannot be rejected by an old reader.
* **It lives outside the library store.** The portable cache is `library/drivers/<id>/` and
  `library/banks/<gameId>/` (`core/include/akseq/driver/driver_repository.h`); a catalogue beside it would
  travel with the library that needs it. Today a catalogue copied with a library is a separate manual step.
* **Several kinds for one library** means four files that must stay in step, with no atomic write and no
  cross-file validation.

The user's summary of the requirement: *"they're not exactly in a modular format at the moment... we need
to have them in a format that links them to whatever sound library is cached... there's gotta be a better
naming convention than 'instruments.json'"*.

## 3. The model

| term | meaning |
|---|---|
| **library id** | `<driverId>.<sourceKey>`, e.g. `ff6.rom-us`, `ff7.psf-disc1`, `ffx.set-usa`. Stable, lower-case, no spaces; it is also the cache folder name under `library/banks/`. |
| **content hash** | SHA-256 of the library's cached primary payload (`bank.bin`, or the sample payload list for a transcoded library), lower-case hex. Written by whoever stores the library (`driver::storeSoundBank`) and repeated in the catalogue. |
| **catalogue** | one JSON file per library, named `<libraryId>.instruments.v1.json`. |
| **legacy catalogue** | any of the old `library/banks/<game>.<kind>.json` files (or their pre-migration locations). Readable, reported as unlinked, never treated as library-linked. |

**Location.** `library/banks/<libraryId>/<libraryId>.instruments.v1.json`, beside the `bank.bin` it
describes. A driver-engine-only cache (`library/drivers/<id>/`) has no instruments and no catalogue.

**Naming, and why not `instruments.json`.**

| bad | good | why |
|---|---|---|
| `instruments.json` | `ff6.rom-us.instruments.v1.json` | identity + schema version travel in the name; two libraries can sit side by side; an old reader refuses an unknown version instead of guessing |
| `library/banks/<game>.<kind>.json` (unlinked today) | `library/banks/<libraryId>/<libraryId>.instruments.v1.json` | the catalogue lives with the bytes it describes, so a copied library carries it |
| `FF5SNES/sample_library.json` (pre-migration legacy) | same as above | one file per library replaces the four `kind` files (the kinds become sections) |

## 4. Schema v1

```json
{
  "schema": "akseq.instrument-catalogue",
  "schemaVersion": 1,
  "library": {
    "id": "ff6.rom-us",
    "driverId": "ff6",
    "sourceKind": "rom",
    "sourceName": "Final Fantasy VI (USA)",
    "contentSha256": "<64 lower-case hex chars>",
    "sizeBytes": 65920
  },
  "instruments": [
    {
      "program": 0,
      "name": "Sine Wave Mid",
      "gmPatch": 80,
      "gmBank": 0,
      "isDrum": false,
      "samples": [
        {"index": 0, "name": "flute", "keyLow": 0, "keyHigh": 127, "rootKey": 60, "loop": true}
      ]
    }
  ],
  "sampleNames": ["flute", "..."],
  "provenance": {
    "tool": "tools/make_ff6_sample_library.py",
    "measurement": "docs/76",
    "generatedAt": "2026-11-13T03:30:00Z",
    "notes": ["names from the cartridge's own table; rows 40+ are the SFX bank"]
  }
}
```

| field | required | meaning |
|---|---|---|
| `schema` | yes | the literal `"akseq.instrument-catalogue"` — a file for something else is refused by name |
| `schemaVersion` | yes | integer; must equal the `.v1` in the file name. Unknown version → the catalogue is IGNORED and a report line says so (never partially read) |
| `library.id` | yes | the library id; must equal the cache folder name and the file-name prefix |
| `library.driverId` | yes | the driver whose bank this is (same id space as `config/driver.h`) |
| `library.sourceKind` | yes | `rom` / `psf` / `spc` / `set` / `module` / `transcoded` / `user` — how the library was obtained |
| `library.sourceName` | no | provenance text for the Song Info row ("Final Fantasy VI (USA)") |
| `library.contentSha256` | yes | the link: the hash of the cached payload this catalogue describes |
| `library.sizeBytes` | yes | the payload size, a cheap second check |
| `instruments[]` | yes | one row per program number the library defines; unknown/invented programs are a defect |
| `instruments[].program` | yes | the program number the sequence addresses (bank's own numbering) |
| `instruments[].name` | yes | the display name; never empty (a structural label is a legitimate name, see README S-IN-02) |
| `instruments[].gmPatch` / `gmBank` / `isDrum` | no | the MIDI-import suggestion; `isDrum` also drives the percussion paths |
| `instruments[].samples[]` | no | the samples the program uses, with the bank's own indices |
| `instruments[].samples[].index` | yes in a sample row | the library sample index; MUST resolve inside the library or the row is reported as unmapped |
| `instruments[].samples[].name` | no | the sample's display name |
| `instruments[].samples[].keyLow/keyHigh/rootKey` | no | key range and tuning; omitted = the whole range / the bank's own root |
| `instruments[].samples[].loop` | no | one-shot/looping flag when the bank's own data alone is ambiguous |
| `sampleNames[]` | no | the flat sample list when the format keeps one (the section replaces `sample_names.json`) |
| `provenance` | no | tool, measurement document, generation time, notes — what an LLM or reviewer needs to judge the file |

Readers MUST ignore unknown fields (forward compatibility) and MUST report, not guess, on: an unknown
`schemaVersion`, a `library.id` that disagrees with its folder, a `contentSha256` that does not match the
cached payload, a duplicate `program`, or a sample index outside the library.

## 5. Lookup, linking and staleness

Resolution order for a bank the application has loaded:

1. **Library-linked catalogue**: `library/banks/<libraryId>/<libraryId>.instruments.v1.json` whose
   `library.contentSha256` equals the hash of the cached payload → use it; report `catalogue: linked
   <libraryId>` once.
2. **Hash mismatch** (the library changed under the catalogue): report
   `catalogue: library <libraryId> is stale (sha256 <expected> != <actual>); ignored` and continue to step
   3. The stale file is never applied — not even for names.
3. **Legacy catalogue**: `library/banks/<game>.<kind>.json` (and the pre-migration locations). Read it as
   before, but report `catalogue: legacy unlinked <path>` so the fallback is visible, not silent.
4. **Miss**: no catalogue. Existing placeholder behaviour (numbers, not invented names); the import report
   says the catalogue was not found.

The catalogue is metadata: a stale one cannot corrupt audio. It can, however, mislabel an instrument in
the UI and mis-suggest a GM patch on MIDI import — which is why staleness is a report line and not a
shrug (S-01's discipline applied to metadata).

## 6. Migration from the current scheme

1. **Reader first**: teach `config/instrument_catalog` to resolve (1)–(4) above. Until then this file is
   the target, not the behaviour. The legacy search stays for at least one release and is always reported.
2. **Writer second**: `driver::storeSoundBank` gains the library id + `contentSha256` and writes/updates the
   cache manifest (`library/banks/<libraryId>/manifest.json`) at the same moment it writes `bank.bin`.
3. **Packing tool**: a `tools/` script (one named tool, documented what it measures — AGENTS.md §6b) turns
   an existing `library/banks/<game>.<kind>.json` into `<libraryId>.instruments.v1.json` with
   `provenance.tool` naming itself and the measurement document. It must refuse to guess a hash: without
   the library payload it writes nothing.
4. **Ships empty**: the packaged application carries no catalogues for third-party libraries by design
   ([`README.md`](README.md) S-09); the user's own cache acquires them when their library is cached.

## 7. Rules this format exists to enforce

* **S-IN-04** — instruments come from the source, never from a foreign catalogue: with a library-linked
  catalogue the reader can prove the names describe *this* bank (`library.id` + hash), so a mismatch is
  detectable instead of masquerading as a name.
* **S-IN-17** — catalogues are library-linked: a catalogue that cannot prove which bytes it describes is
  reported as legacy/stale and is never silently applied.
* **S-01** — absence is reported: no catalogue, a stale catalogue and an unreadable catalogue are three
  different report lines, and none of them becomes an invented name.

## 8. Open questions (recorded, not decided)

* **Multi-bank libraries.** NDS/PS2 sets can hold several banks; v1 expects one library per bank set. If a
  family needs per-bank catalogues, the library id gains a bank suffix (`<driverId>.<sourceKey>.<bank>`) in
  a v1-minor decision, not by overloading `instruments[]`.
* **Hash helper.** The project has no portable SHA-256 helper yet; the tool can hash in Python, but the
  C++ store must hash the same bytes deterministically. A small `base::sha256` (or a documented FNV-1a
  fallback with a `contentHashKind` field) is the prerequisite for step 2 above.
* **Effect names** (LFO/ADSR preset names) are not in v1; they belong to a second section with the same
  linkage when a family needs them.
