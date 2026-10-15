# 54 — The driver-import gates: identity is the DRIVER, not the game's name

**The request, verbatim:** *"we have an LLM working on slur support for music but I also know that we have an
issue where we're locking down our driver imports to the games I mentioned and no others that utilize the
same game. Remove all gate keeping for any of the games that are not FF4/ff5/ff6/ff7 so games that use the
same drivers can be imported. Don't update the UI explaining this, we'll keep that a secret for now."*

This document records what the gates were, what replaced them, the numbers each replacement was measured
against, and what was deliberately left alone. It is written for the next round, because the same trap can
be reintroduced in one line.

---

## 1. What was gated, and on what

Three ROM probes in `core/src/codec/snes/`, plus one duplicate in the shell. All four tested **which game the
cartridge says it is**, never **which music system it carries**:

| Where | The gate | Why it refused work |
|---|---|---|
| `akao_snes_v1.cpp` `probeSnesRom` | internal title contains `FINAL FANTASY 4/IV/2/II` **OR** CRC-32 is one of four numbers | a translated, renamed or re-dumped image of the same game; any other V1 cartridge |
| `akao_snes_v3_rom.cpp` `probeFf5Rom` | `memcmp(rom + 0xFFC0, "FINAL FANTASY 5", 15)` | same, for V3; plus it required the driver only to be "not mostly empty" |
| `akao_snes_v4_rom.cpp` `probeFf6Rom` | `memcmp(rom + 0xFFC0, "FINAL FANTASY 6", 13)`, then the driver window at **FF6's** `0x050710` and the note ladder at **FF6's** `0x051CE1` | same, for V4; the two absolute addresses are facts about one cartridge, so a game whose driver is assembled elsewhere failed on them too |
| `ui/shell.cpp` `MainWindow::openRom` | a second, independent `"FINAL FANTASY 5"` compare **before** the probe ran | the FF5 branch was never even offered a renamed image |

A fifth, quieter one lived inside the V4 decode path: `decodeFf6RomSongToFf7` re-probed and refused any image
the title test had rejected, so the gate sat on every decode as well as on the import.

## 2. What replaced them

Each probe now asks about the **driver's own content**, and the two facts it needs are the two the import
actually depends on:

* **FF4 / AKAO SNES V1** — the driver's 20-byte `VCmdExec` fingerprint (`kDriverPattern`, already used by
  `buildAramImageFromRom` to place the driver in ARAM) must be in the image, and the song catalog must
  resolve at least `kMinPlausibleRomSongs = 8` of its 70 entries. The title and the CRC are still computed
  and still reported in `SnesRomInfo` — they label the Song List — they are simply no longer the gate.
* **FF5 / AKAO SNES V3** — the ROM copy of the driver image must equal the generated `kFf5DriverImage`
  **byte for byte** over ARAM `$0200-$18FF` at `kFf5RomDriverBase`, which is the window
  `tools/ff5/driver/ff5_driver_reference.md:26` documents (`file offset = 0x4044F + ARAM address`). The low
  512 bytes are deliberately excluded: they are the driver's runtime state, and a snapshot's copy of them
  differs per song (measured: **505 of 512** bytes differ). This is strictly stronger than the old
  "not mostly empty" check it replaces.
* **FF6 / AKAO SNES V4** — the driver's own 14-byte **note ladder is searched for anywhere in the image**
  (`findFf6DriverRomBase`), and the place it is found **is** the driver's base; then the format's own song
  predicate must find at least one V4 header (`discoverFf6Songs`). The decode reads the driver's three
  static tables at `base + (aram - $0200)` instead of at FF6's absolute addresses, and the command-length
  table is now **checked against the documented values** like the ladder and the pitch table already were —
  it used to be taken from the ROM unconditionally, which is a silent wrong-table failure.
* **The generated FF6 table is kept, and is used only when the image's own bytes prove it applies**
  (`ff6ImageIsTheGeneratedTable`, all 77 headers at the table's offsets with the table's window and
  addresses). That is what preserves the 77 researched titles and the verified flags. Any other V4 image
  gets the headers found in it, titled by position (`Song 07 (ROM 0x086420)`) — the cartridge names none of
  them and inventing a name would be putting words in the game's mouth.
* **`ui/shell.cpp`** — the duplicate title compare is gone; the FF5 branch is entered on `probeFf5Rom`
  alone, and an image it does not claim falls through to the FF6 registry probe and then to FF4, exactly as
  an unsupported image should.

The FF6 sample **names** are FF6's data (program → FF6 library row → FF6 name), so `ff6NameForRow` now
answers only for the image the generated table describes and returns empty otherwise. `akaoSnesBankForImport`
already refuses by name when the song title is not one of the 77, so a foreign V4 image plays through the
FF7 bank with a stated detail rather than through FF6's samples — the honest outcome, and the one its own
comments demand.

## 3. The measurements the replacements rest on

Measured over the three SNES images in this tree (`FF4SNES/Final Fantasy IV (Japan).sfc`,
`FF5SNES/Final Fantasy V (Japan).sfc`, `FF6SNES/Final Fantasy VI (Japan).sfc`):

| Probe | FF4 image | FF5 image | FF6 image |
|---|---|---|---|
| FF4 driver pattern (`kDriverPattern`, 20 B) | **1 hit** (`0x20AF8`) | 0 | 0 |
| FF4 catalog resolves | **70 / 70** | 0 | 0 |
| FF5 driver fingerprint (`$0200-$18FF`) | 0 | **1 hit** (`0x4064F`) | 0 |
| V4 note ladder (14 B) | 0 | 0 | **1 hit** (`0x051CE1`) |
| V4 header predicate | 0 | 6 | **99** (all 77 table entries + 22 others) |

Two of these are why the new gates are **discriminators and not merely relaxations**: the FF4 catalog test
alone accepts **0** songs in the other two images, the driver-pattern test hits **only** FF4; and the V4
header predicate alone finds **6** headers in the FF5 image, which is why the ladder — the driver's own
static table, absent from FF5 entirely — is required before the header scan is trusted. Probe order is still
FF4 → FF5 → FF6, and `tests/snes_import_driver.cpp` now asserts the cross-refusals in **both** directions,
including `probeFf5Rom(ff6Rom) == false`, because `openRom` asks FF5's probe first and a claim there would
swallow the FF6 import.

## 4. What this makes importable, and what it does not

Importable now, that was not before:

* a **renamed, translated or differently-dumped** copy of FF4/FF2-US, FF5 or FF6 — the title and the CRC
  are no longer consulted;
* a **V4 cartridge other than FF6** (Romancing SaGa 2, Chrono Trigger and the rest of that generation):
  its own song headers are discovered, listed and decoded, with no wrong bank and no invented names;
* a **V1 or V3 cartridge** whose driver is at the address that driver's data assumes, which the driver's
  own bytes now decide.

Deliberately **not** changed:

* the NES probes (FF1/FF2/FF3). Their engines are per-game modules with per-game signatures; there is no
  "same driver" family to open up, and loosening them would accept arbitrary iNES images;
* the FF4 `.spc` refusal in the SPC open path (a single snapshot has no song table, so the song cannot be
  identified yet) and FF6's absent SPC entry point (the user's standing constraint);
* the bank builders' per-song lookups. Those are *data* lookups — the per-song program map, the sample
  library, the tuning words — and no probe change can supply another game's samples;
* **the UI text.** Per the request, nothing on screen explains that other games are now accepted; the
  existing status strings are reused unchanged (`status.rom.ff5Loaded`, `status.rom.loaded`,
  `status.rom.unsupported`). The now-unused `status.rom.ff5BadImage` key is left in the catalogue rather
  than deleted, so a translation that references it does not break.

## 5. Verification, and what would fail without the change

Built in `build-ui` (Ninja + MSVC, `tools/ninja_locked.ps1`), **74 of 74 `ctest` tests pass**. The four
checks that are evidence for this round specifically:

| Check | Where | What it asserts | What it would do if the gate were still in place |
|---|---|---|---|
| `test_akao_snes` | `tests/test_akao_snes.cpp` | a copy of the FF4 image with its title **and** CRC rewritten is still accepted, still measures 70 songs, still lists 70 | **FAIL** — the old title/CRC gate rejected exactly this image |
| `ff5_rom` | `tests/ff5_rom.cpp` | a renamed FF5 image is accepted, **and** one byte changed inside the driver image is refused; an emptied driver region is still refused | "renamed" **FAIL**s; the two driver checks are the calibration that the probe was re-founded rather than loosened |
| `snes_import_driver` | `tests/snes_import_driver.cpp` | a renamed FF6 image is accepted and still resolves to the FF6 driver; an image the generated table does **not** describe is accepted, lists **positional** titles, hands out **no FF6 sample names**, and decodes **103 Awakening** with the same event count as the table route; the FF5/FF4/FF6 probes each refuse the others' images; `findFf6DriverRomBase(ff6Rom) == 0x050710` | the renamed check **FAIL**s; the discovery path does not exist at all before this round |
| `ff5_decode` | `tests/ff5_decode.cpp` | the pinned per-song digest for *101 Ahead on our Way* | see section 6 — this pin was **already stale at HEAD** |

**NOT RUN, and this is stated rather than glossed:** the GUI smoke (`tools/verify_both.ps1`'s app step), the
`--selftest-*` flags and `--ui-strings`, because an `akseq-qt.exe` (**pid 50016**, started 07:41, holding
the link with `LNK1104`) was already running and neither this round nor `tools/verify_both.ps1` is allowed
to kill it. `ui/shell.cpp` **compiled** (−W4, no warnings) and the removed precondition is a deletion, but
the shell path has not been *executed* against a fresh binary; the first round with a free tree should run
the `--rom` import of a renamed image to close that gap.

## 6. Pre-existing red test, re-pinned here

`ctest` was **red at HEAD before this round began**: `ff5_decode` failed on *101 Ahead on our Way*. The cause
is commit `fdc9b5a` ("a track is percussion only if it changes program AND never steps the octave"), which
changed that song's decode — its own diagnostic says so ("track 7 issues `$EA` … but also steps the octave,
so it is melodic") — while the pinned digest still dated from the 2026-10-14 octave-origin re-pin. The old
value (`0x6176AD1480A8C169`), the new value (`0x6E850EE5F54B25E9`) and the cause are recorded at the pin.

## 7. Open items

1. **Run the GUI check** for a renamed/foreign image once no `akseq-qt.exe` is holding the link.
2. **A foreign V4 image has no sample bank.** Its sequence decodes and plays through the FF7 bank; sourcing
   another game's BRR library, per-song program map and default envelope is the work that would make the
   replacement bank real. The refusal is already honest and named.
3. **The V4 header predicate finds 22 extra headers in the FF6 image** (windows other than `0x080000`/
   `0x090000`). They are invisible for FF6 — the generated table is used there — but a foreign image will
   list its own incidental matches alongside its songs. Tightening the predicate (the generated table's own
   tool restricted the window to two values) is the next step if that proves noisy in use.
4. **Copier-headered `.smc` images are still refused by FF5/FF6** (only FF4's path strips a 512-byte
   header), while the file dialog offers `*.smc`. That is a separate gate, and it is not a game-identity
   one.
