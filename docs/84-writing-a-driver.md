# 84 — Writing an input or output driver for 8Cetra

> **SUPERSEDED by the driver kit ([`drivers/README.md`](../library/drivers/README.md)) and its templates (2026-11-12;
> moved into a `library/drivers/` folder on 2026-11-13).** This file is kept as history and must not be
> maintained: it predates the release-ordered catalogue row, the platform-name/group build laws, the
> locale-key step, the driver-status/STATE documentation step and the neutral-hub adapter rule, and it
> enumerates 3 of today's 5 `InputKind`s and 4 of 7 `OutputForm`s. Read the kit instead. The one
> part this file still states that the kit repeats: the contract is a pure function of bytes, and the canonical
> model is the FF7-shaped `Sequence` plus `AkaoBank`.

This is the contributor guide for the plugin contract in `core/include/akseq/driver/driver.h`. It is
written for someone who wants to add a music system this build does not read — the user's own list:
Game Boy Advance AKAO, the PlayStation versions of FF5/FF6, FF Origins, the DS versions of FF3/FF4 — or a
new export target.

Read `docs/83` first for why the contract looks the way it does. This document is the "how".

---

## 1. Which one are you writing?

| You have… | You need an… | See |
|---|---|---|
| a file format that contains music (PSF, SPC, ROM, a custom container) | **input driver** | §2 |
| a target format to write music into (PSF for a driver generation, a ROM patch, a MIDI file) | **output driver** | §3 |
| a new instrument bank format to go with either | neither by itself; a bank builder called by your driver | `core/include/akseq/play/akao_bank.h`, and `docs/81` for the FF8/FF9 standard |

Both are **pure functions of bytes plus an options struct**. They get no window, no audio device and no
filesystem handles; they return `base::Result<T>` plus a report of what they did. That is what makes a
driver testable, embeddable, and safe to fail inside a session.

## 2. An input driver

```cpp
class MyInput final : public akseq::driver::InputDriver {
 public:
  std::string_view id() const noexcept override { return "mygame"; }       // stable, persisted
  akseq::config::AkaoVersion version() const noexcept override { ... }      // or Unknown for a non-AKAO system
  akseq::driver::InputKind kind() const noexcept override { ... }           // PsfImage / SpcSnapshot / RomImage

  bool canRead(const akseq::driver::InputBytes& bytes) const noexcept override {
    // CHEAP and STRUCTURAL. This runs before every other driver's read(). Never call read() here.
  }

  akseq::base::Result<akseq::driver::ImportedSong> read(
      const akseq::driver::InputBytes& bytes,
      const akseq::driver::ImportOptions& options) const override {
    // 1. decode the container into a canonical model:
    //      ImportedSong song;
    //      song.sequence = ...;   // codec::akao::Sequence: tracks of Event{opcode, raw operands, tick}
    //      song.bank = ...;       // play::AkaoBank: one SPU sample image + articulations
    // 2. fill song.bankLabel with what a user should see in the transport ("FF8 sample bank (...)").
    // 3. fill song.report with every drop/merge/clamp, in deterministic order.
    // 4. set song.sourceDriverId to id().
    return {.value = std::move(song), .error = {}};
  }
};
```

The canonical model is the **FF7-shaped `Sequence`**, for every source. Two consequences to accept up
front:

* A source effect that the FF7 vocabulary cannot express is **not expressible downstream** either. The
  model's `Event` carries the FF7 opcode byte plus raw operands, and `Sequence::driver` marks a
  non-AKAO source (`Nes`) so a consumer can tell. If your system needs a richer event vocabulary, the
  right move is a model extension discussed in the open — not encoding target opcodes into an import.
* The model's note encoding is FF7's (`opcode` byte = pitch class + duration index, `duration`, `key`
  fields filled by the decoder). A decoder must fill `duration` and `key` for every note/rest/tie event;
  the Player and every view read them.

**Detection order matters.** `detectInputDriver()` asks drivers in registration order and takes the first
`canRead()`. Register the most specific predicate first; an FF7-style decoder that claims everything
shadows every later driver. The built-ins register FF8, FF9, then FF7 for exactly this reason.

**Sample bank.** `AkaoBank` holds one contiguous SPU image (`spuDest` = its SPU address) and a list of
articulations whose `spuStart`/`spuLoop` are absolute SPU addresses (or bank-relative — the header
documents the rule), composed ADSR registers, and program mapping. An importer that has no samples (the
FF7 path) returns an empty bank and a label that says the host image supplies them.

**Fixtures are never committed.** Tests must exit 3 (CTest `SKIP_RETURN_CODE`) when the user's files are
absent, and they should also contain a synthetic-input check that runs in CI without them.

## 3. An output driver

```cpp
class MyOutput final : public akseq::driver::OutputDriver {
 public:
  std::string_view id() const noexcept override { return "mytarget"; }
  akseq::config::AkaoVersion version() const noexcept override { ... }
  akseq::config::ChannelAllocation allocation() const noexcept override { ... }  // §4
  bool wantsDriverBase() const noexcept override { return false; }               // true if it needs
                                                                                 // the user's own container
  bool canEncode(const akseq::driver::OutputRequest& request) const noexcept override {
    // Called before the export dialog commits, so "needs your psflib" is a message, not a mid-write failure.
  }
  akseq::base::Result<akseq::driver::OutputResult> encode(
      const akseq::driver::OutputRequest& request) const override;
};
```

`OutputResult::form` says what the bytes are:

| form | bytes | caller does |
|---|---|---|
| `SequenceBlock` | a sequence block for the caller's host image | patches its own image (FF7) |
| `Overlay` | a per-song overlay for a MiniPSF | writes a PSF with `_lib = libraryName` (FF8) |
| `TextImage` | a full text image | writes a self-contained PSF (FF9) |
| `SpcSnapshot` | a complete `.spc` file (header + 64 KiB ARAM + S-DSP registers) | writes the bytes as-is (FF4/FF5/FF6/**ct**) |

The SPC writers (`ff4`, `ff5`, `ff6`, `ct`) are **data-only**: they copy the user's own unedited `.spc`
snapshot wholesale — driver code, static tables, sample bank and directory, zero page — and replace only the
song's own bytes, the pointers/start state it owns, the driver tables that belong to the written song, and the
S-DSP echo registers (`docs/87`, `docs/94` §8). `ct` is Chrono Trigger's rearranged AKAO SNES V4 ("V4-CT"):
the same encoder parameterised by the base snapshot's variant, with a **required** variant so an FF6 base is
refused by name instead of booting the wrong driver. A driver of this shape must therefore report its base's
usable song region (`SpcExportResult::regionBytesUsed` / `regionBytesAvailable`) and refuse a song that does
not fit **by name** — never truncate one to fit (the user's memory constraint).

`OutputResult::report` is **part of the contract, not a courtesy**. Every event class the writer handles
is counted (`identity`, `relocated`, `converted`, `approximated`, `dropped`), each dropped class is named,
and the export dialog shows the report. The user's requirement is "all imported converted effects map to
their equivalents"; a driver that silently loses an effect is a defect even when the file plays.

**Effect mapping is a shared module, not per-driver prose.** `mapEffects()` in
`core/include/akseq/codec/akao/akao_effect_map.h` converts an FF7-vocabulary `Sequence` to a target
generation's vocabulary and produces the report. Use it, or produce an equivalent report with your own
rules and say why in the header. `docs/77` is the authoritative comparison table.

**NEVER embed or redistribute a game's driver code.** An output driver may take the user's own container
as `driverBase` (see `--ff9-extract-base` for the FF9 prefix) and compose the file around it; it may not
carry Square's binary.

## 4. The allocation policy is part of the driver

`OutputDriver::allocation()` tells the Player how the target hardware assigns voices:

| policy | meaning | used by |
|---|---|---|
| `OneToOne` | track N always sounds on voice N | FF7 |
| `OneToOneWithReleaseAlternation` | prefers voice N but may move a ringing release | FF8/FF9's measured rule in a 1:1 harness (future) |
| `LowestPriority` | lowest free voice, else steal the lowest ENVX, else drop | FF8, FF9 |

The Player implements the policy in `core/src/play/player.cpp` (`docs/83` §3, measured in `docs/78` and
`docs/82`). The VU meters read `Player::voiceStatus()` — engaged/level/track/steals — so a new driver's
policy shows up in the transport without any UI change.

## 5. Registering it

```cpp
// In your driver's translation unit:
namespace {
const MyInput kMyInput;
const MyOutput kMyOutput;
}
// Registration is a pointer to a static; call these from an initializer at start-up.
[[maybe_unused]] const bool kRegistered =
    akseq::driver::registerInputDriver(&kMyInput) &&
    akseq::driver::registerOutputDriver(&kMyOutput);
```

Then add your translation unit to `core/CMakeLists.txt` and your test to `tests/CMakeLists.txt`. A
duplicate id is refused and reported by `registryDiagnostics()` — the first registration wins, so a
plugin cannot shadow a built-in.

**Status honesty.** The driver catalogue (`core/include/akseq/config/driver.h`) has a `status` field
(`Current`/`Future`/`Todo`) and `docs/STATE.md` records it. Do not flip a row to `Current` until the
driver actually plays or exports; the dialogs filter on it, so the flag is a promise to the user. The
built-ins' history is the cautionary tale: FF4 and FF5 sat at `Future` while their importers worked, and
FF7's status is what the UI trusts.

## 6. Tests a driver needs before it goes in

1. **A synthetic round trip.** Build a small model of your own, encode it, decode it back, compare the
   model field by field (notes, programs, tempo, bank payload where relevant). This is the test that runs
   in CI with no game data.
2. **A refusal test.** Wrong container, truncated file, an unresolved `_lib`: each returns an error code
   and detail, never a half-built model. For importers this is where the structural predicate is pinned.
3. **The adapter equivalence test** (built-ins only): the plugin interface must produce the same result as
   the direct implementation call — `tests/plugin_registry.cpp` does this for FF8/FF9 with the sequence
   transcription.
4. **The whole-corpus run** where fixtures exist: every document imports or exports, and the report
   prints per-failure names rather than a total.
5. **Zero warnings.** The project builds `/W4 /permissive-` (MSVC) and treats warnings as defects.
6. **Documentation:** a companion document in `docs/` naming the format facts you measured, with the
   commands that reproduce them; `docs/README.md` gets a row.

## 7. What is deliberately not in v1

* **Dynamic `.dll` loading.** A driver is compiled into the build. Loading third-party binaries needs an
  ABI version gate and a threat model, and the user's goal ("people can create their own drivers") is met
  by the static registry plus this guide.
* **A driver marketplace / remote installs.** Out of scope.
* **A rich shared model.** The FF7 vocabulary is the interchange; a future model extension is a separate
  design (see `docs/83` §9).
