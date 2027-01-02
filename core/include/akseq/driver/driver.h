// Akao Sequencer — the input/output DRIVER plugin contract (v1).
//
// WHY THIS EXISTS. The user's words, 2026-10-18: "we need to try to keep input and output 'drivers'
// modular ... people [should be] able to create their own input and output drivers for this tool."
// An input driver turns a container into the canonical song model; an output driver turns the model
// back into bytes for a target container. The built-in FF7/FF8/FF9 paths are registered through this
// same API a third-party driver uses, so the contract is exercised by the project itself.
//
// THE CANONICAL SONG MODEL is `codec::akao::Sequence` plus `play::AkaoBank` — the FF7-shaped model
// every importer already produces and the Player already plays. A driver therefore never needs to
// know which game a song came from. The cost of that choice is stated where it belongs: an effect the
// FF7 model cannot express cannot survive a conversion even if the target driver has it, and the
// mapping report counts it rather than pretending (docs/83 Section 5, docs/77).
//
// DESIGN RULES (docs/83 Section 2; a plugin that breaks them will not pass review):
//   1. A driver is a PURE FUNCTION of its bytes plus an options struct. No UI, no globals, no I/O,
//      no thread state. Report through `base::Result` and the diagnostics vector.
//   2. `id()` is STABLE and PERSISTED (the settings file, exported tags). Titles are catalogue keys.
//   3. Capabilities are published, not sniffed: version, allocation policy, whether a driver base is
//      needed. The UI reads this instead of hard-coding driver-id checks.
//   4. Static registration only in v1 — see registry.h.
//   5. Fixtures are never embedded. FF8/FF9 export takes the user's own container as the base.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/n64/conker_import.h"
#include "akseq/codec/n64/n64_bank.h"
#include "akseq/codec/n64/n64_import.h"
#include "akseq/codec/n64/musyx_info.h"
#include "akseq/play/gc_material.h"
#include "akseq/collection/song_catalog.h"
#include "akseq/config/driver.h"
#include "akseq/config/instrument_model.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <memory>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::driver {

// WHAT KIND OF CONTAINER A DRIVER READS. Not every input is a flattened PSF image: the SNES path reads
// an SPC snapshot and the NES path reads a ROM. The enum is separate from the driver id so a driver can
// declare what it accepts and the shell can refuse to offer it for the wrong file.
enum class InputKind : std::uint8_t {
  PsfImage = 0,     // a flattened PSF program image (PS-X EXE text, loadVma = its address)
  SpcSnapshot = 1,  // a .spc SPC700 snapshot
  RomImage = 2,     // a cartridge ROM
  // A STANDALONE MODULE FILE: the whole song is these bytes, with no container, no overlay and no
  // library to pair it with. Impulse Tracker's `.it` is the first (docs/138); the enum member exists so
  // a driver declares what it accepts and the shell can refuse to offer it for the wrong file, exactly
  // as the three above do. A module file has no load address (loadVma = 0) and no overlay.
  ModuleFile = 3,
  // A LOADER-BUILT SET IMAGE: the whole input is a multi-blob bundle a loader assembled for a family
  // whose song is several files (an N64 extracted set: sequence + descriptor tables + soundfont + sample
  // bank). The bytes follow the family's own envelope (N64: "N64S", docs/167 §167.2.8); loadVma = 0 and
  // there is no overlay. The driver receives ONE span, so a loader-built bundle keeps `InputBytes`'s
  // "the whole input is these bytes" contract instead of adding companion-span fields every driver would
  // inherit (the approved Q1 decision).
  SetImage = 4,
};

// The bytes handed to an input driver.
struct InputBytes {
  std::span<const std::uint8_t> image{};
  // The load address of `image[0]`. For a PSF image this is the PS-X EXE's text address; for a ROM it
  // is 0; for an SPC snapshot it is 0.
  std::uint32_t loadVma = 0;
  InputKind kind = InputKind::PsfImage;
  // Diagnostics only. A driver must NEVER branch on a path: the same bytes must import the same way
  // whether they came from a file, a psflib, or a test buffer.
  std::string path;
  // 2SF ONLY: the SONG MEMBER'S OWN OVERLAY — the bytes the `.mini2sf` patched into the library image —
  // and the address they were patched at (`psf::Program::overlayVma` / `overlay`). A 2SF song selection is
  // two bytes at a per-rip stub address inside a 20 MB image, so the container hands it out rather than
  // making a driver guess the address. Empty for every other container, and for a PSF1 image.
  std::uint32_t overlayVma = 0;
  std::span<const std::uint8_t> overlay{};
};

struct ImportOptions {
  // FF8/FF9: consolidate tracks whose parts never overlap into a channel when the source has more
  // tracks than the target has voices (the user's "merge tracks with empty parts" switch).
  bool mergeEmptyTracks = true;
  // WHICH MEMBER OF A MULTI-SONG INPUT TO IMPORT (2026-11-09, the N64 `SetImage` route). The driver
  // contract hands a driver ONE span, and a loader-built set image carries a whole game's sequences in
  // that span (docs/167 §167.2.8): "the whole input is these bytes" still holds, but the shell has to say
  // WHICH song of it it asked for. 0 is the input's first/primary member, which is the honest answer for
  // every driver that has no member selection, so this is a no-op for all existing inputs. The N64 driver
  // maps it to `N64ImportOptions::sequenceIndex`; an out-of-range value is the importer's NAMED refusal,
  // never a silent fallback to member 0 (docs/124 D3's "a row must decode to a real document" rule).
  int sourceSlot = 0;
  // OPTIONAL SAMPLE CACHE for the N64 B1 bank builders (Conker and the SDK bank families):
  // the shell owns one per open N64 source so switching songs reuses the decoded/encoded rows.
  std::shared_ptr<codec::n64::ConkerSampleCache> n64ConkerCache;
  // WHICH KIND OF CATALOGUE ROW `sourceSlot` NAMES, when the driver has a browsable catalogue
  // (`InputDriver::hasCatalogue()`, docs/185 §185.7 G-1). A multi-song container's catalogue has TWO
  // lists — music rows and sound-effect rows — and their index spaces are separate, so an index alone
  // is ambiguous: the caller says which list the index came from and the driver decodes that list's row.
  // The default is Music, which is what every driver without a catalogue ignores (the field is new, so
  // every pre-existing caller's behaviour is unchanged).
  collection::SongKind sourceSlotKind = collection::SongKind::Music;
  // OPEN THE DOCUMENT'S CHANNEL GROUP INSTEAD OF THE DOCUMENT (2026-12-06, the user's "Open Group"). A game
  // whose composer split one song into several documents — Mega Man 9/10 name them `SEQ_<song>_S1/_S2/_TR/_NO`,
  // one per 2A03 channel, so real-time sound effects could mimic the NES's channel limits — stores the song as
  // a GROUP of documents. With this set the driver imports every member and consolidates them onto new tracks
  // of ONE song, in the source's own channel order; without it, `sourceSlot` opens that one document exactly as
  // before. Drivers whose sources have no such split ignore the field.
  bool groupSequences = false;
  // The container's `length` tag, in seconds, when the caller has it. Some drivers' execution-order
  // walks run longer than the tag says to listen (FF9: median 1.70x, docs/76 Section 5); the tag is
  // what the set intends to be heard, so it clamps the converted span. 0 = no clamp.
  double maxSeconds = 0.0;
};

// The canonical model an input driver produces, plus what a caller needs to show a user about it.
struct ImportedSong {
  codec::akao::Sequence sequence;
  play::AkaoBank bank;
  // THE SOURCE ENGINE'S OWN RENDERER MATERIAL, when the family's playback engine is not the PlayStation SPU and the
  // material cannot be recovered from the canonical model (docs/189 189.18). The N64 input driver fills it with the bank
  // build's VADPCM-decoded PCM, parallel to `bank.articulations`; nullptr for every other family and for an N64 import
  // whose bank path degraded (its report names the reason). Shared because the shell hands it to Playback while the
  // imported value is moved/copied by the adoption funnel.
  std::shared_ptr<const codec::n64::N64NativeBank> n64NativeBank;
  // THE SOURCE'S NOTE POOL (docs/200 §200.9): OoT/MM's audio spec is 24 notes (`gAudioSpecs[0]`), SM64 keeps the
  // renderer's 16. `Playback::load` sizes the N64 renderer from it instead of from the renderer's own default,
  // because a 16-voice engine steals the notes the game would have released into a free one (measured: 16 of 20).
  int n64NotePoolSize = 16;
  // THE SOURCE'S NOTE-ALLOCATION PRIORITIES (2026-12-18, docs/200 §200.17): the N64 import's channel
  // notePriority/releasePriority timeline and the model-track -> source-channel map the hub projection uses
  // to fill each track's priority lane. Empty for every other family.
  std::vector<codec::n64::N64Import::PriorityPoint> n64Priorities;
  std::vector<int> n64ModelTrackChannel;
  // N64 EAD AudioSeq's velocity gain is (velocity/127)^2 (docs/200 §200.18); Conker's compact engine is
  // linear. The hub carries the bool; this side table lets a document re-projection re-apply it.
  bool n64VelocitySquared = false;
  // CONKER'S EFFECT USAGE (2026-11-28): the per-track volume/pan/reverb-send/surround/filter state the Effects
  // tab's Conker page shows (`conkerFxReport` renders the same data as text). Null for every other family,
  // whose effect state rides INSIDE the model as AKAO events.
  std::shared_ptr<const codec::n64::ConkerFxUsage> conkerFx;
  // FACTOR 5 MUSYX (Rogue Squadron N64): the exact macro LFO/effect measurements and the song's DSP
  // reverb preset. Null for every other family. The Effects rack reads this to list the source's
  // oscillators and reverb taps; the hub lanes carry the editable musical effect values.
  std::shared_ptr<const codec::n64::MusyxEffects> musyxFx;
  // THE COMPACT SEQUENCE'S LOOPS (GoldenEye 007, 2026-11-28): the song loop the expansion found and what it
  // unrolled or replaced to get there (`ConkerLoopFacts`, conker.h). Default-constructed for every family that
  // does not run the expansion, whose report then says so by its zeros.
  codec::n64::ConkerLoopFacts compactLoops;
  // THE GAMECUBE DSP RENDERER'S OWN MATERIAL (2026-11-14): the import's GC ADPCM4 frames decoded to PCM, one
  // entry per hub sample identity. The GC engine sounds these directly (no PSX bake), exactly as the N64 renderer
  // sounds its VADPCM-decoded PCM above. nullptr for every other family and for a GC import whose decode failed
  // (the report names it); Playback then keeps the PS1 SPU fallback.
  std::shared_ptr<const play::GcNativeMaterial> gcNativeMaterial;
  // A human label for the bank ("FF8 sample bank (2 collections)"), already localised by the caller
  // if it wants; drivers emit English diagnostic text.
  std::string bankLabel;
  // The id of the driver that produced this song, copied into `ImportedSong` so a session can say
  // "imported as FF9" without consulting the registry again.
  std::string sourceDriverId;
  // Everything the driver wants the user to know about this import: dropped effects, clamped spans,
  // merged tracks, unresolved references. Ordered; deterministic.
  std::vector<std::string> report;
  // =========================================================================
  // THE SOURCE'S INSTRUMENT LIST AND PER-NOTE VELOCITY (2026-10-24, docs/138)
  // =========================================================================
  //
  // Two model extensions a source can carry, both optional and both empty for every driver that does
  // not fill them (so FF7/FF8/FF9/NDS sessions are unchanged):
  //
  //   * `instrumentModel` is what the Instruments tab lists — the source song's own instruments and the
  //     samples they assign, names included. Impulse Tracker fills it from its 99 instruments and their
  //     120-key maps; the FF8/FF9 path has always built this through `instrumentModelFromSourceInstruments`
  //     in the shell, which is why it is a separate field here rather than a replacement for that path.
  //     Empty means "this driver has no instrument list of its own" and the shell falls back to the
  //     bank-derived model it built before this field existed.
  //
  //   * `velocities` is the per-note Velocity extension (`edit/effect_lanes.h`). AKAO has no velocity
  //     byte, which is why it is a side table keyed by (track, note event byte offset). Impulse Tracker
  //     fills it from the volume column's Set Volume, and the user's ruling is that the Velocity tab is
  //     enabled for IT only for now: "We don't currently support note Velocity tabs. We should start
  //     supporting that but only use it for Impulse Tracker for now". Empty = "no velocity state", which
  //     is what every existing driver answers.
  config::InstrumentModel instrumentModel;
  edit::NoteVelocities velocities;
  // The SOURCE FORMAT's own version text, for the Song Info provenance row ("IT 2.15", "OpenMPT 1.29").
  // Untranslated like every format identifier; empty when the driver has nothing to add.
  std::string versionText;
  // The song's own title from the file, when the container carries one (an IT module's 26-byte song
  // name). Empty means "the caller's file-name label stands", which is what every existing source does.
  std::string songName;
  // =========================================================================
  // THE HUB CARRIER (docs/189 item A, started 2026-11-14)
  // =========================================================================
  //
  // The imported song PROJECTED INTO THE ONE CENTRAL FORMAT, so an input driver hands the shell both its native
  // model and the neutral one. Filled at the adoption funnel by `driver::attachHubProjection` (import_hub.h) rather
  // than by each driver, because the projection needs the song's own bank and the source id - facts the contract
  // already carries. Optional, so every existing driver and caller is unchanged; `hubProjectionAttempted`
  // distinguishes "not filled yet" from "projected or refused", and `hubReport` names the outcome in either case.
  hub::HubScore hubScore;
  std::vector<std::string> hubReport;
  bool hubProjectionAttempted = false;
  // THE DRIVER'S OWN INPUT->HUB PROJECTION (2026-11-14, docs/189 D189-1/D189-2). A hub-first family
  // (`gc`) fills `hubScore` + `hubReport` itself, because its song lives in the central model and not in a
  // canonical AKAO-shaped sequence (docs/194). `attachHubProjection` ADOPTS that score instead of
  // re-projecting `sequence`+`bank`, which the family may not have. Every existing driver leaves this
  // false, so the funnel's behaviour for them is unchanged.
  bool hubProjectionProvided = false;
};

class InputDriver {
 public:
  virtual ~InputDriver() = default;
  [[nodiscard]] virtual std::string_view id() const noexcept = 0;
  [[nodiscard]] virtual config::AkaoVersion version() const noexcept = 0;
  [[nodiscard]] virtual InputKind kind() const noexcept = 0;
  // Is this file for me? MUST be cheap and structural, and MUST NOT call read(). Later drivers are
  // asked only after earlier ones decline, so a driver that answers true on everything shadows the rest.
  [[nodiscard]] virtual bool canRead(const InputBytes& bytes) const noexcept = 0;
  [[nodiscard]] virtual base::Result<ImportedSong> read(const InputBytes& bytes,
                                                        const ImportOptions& options) const = 0;

  // =========================================================================
  // OPTIONAL: THE BROWSABLE CATALOGUE OF A MULTI-SONG CONTAINER (docs/185 §185.7 G-1)
  // =========================================================================
  //
  // A ROM/disc/set container offers a list the user browses before opening a document. That list is
  // `collection::SongCatalog` (music rows + sound-effect rows, each carrying the family's own
  // `sourceIndex` handle that the UI never interprets — `collection/song_catalog.h`). It belongs to
  // the DRIVER rather than to the shell because the shell cannot know a new family's table layout;
  // that is exactly why docs/185 records this capability as the thing that lets a user-written driver
  // behave like a built-in instead of needing a shell edit.
  //
  // RULES (standards S-01/S-06/S-IN-03/S-IN-05):
  //   * `hasCatalogue()` MUST be true only when `list()` can answer honestly.
  //   * `list()` MUST NOT invent rows: an empty list plus a report line is the honest answer, never a
  //     fabricated row. `SongCatalog::report` carries the "why" and is driver-authored English.
  //   * Every row's `sourceIndex` MUST be the handle `read()` accepts in `ImportOptions::sourceSlot`
  //     with the row's `SongKind` in `sourceSlotKind`.
  // The default publishes no catalogue, and `list()` refuses by name rather than returning an empty
  // success — "no catalogue" and "a catalogue with nothing in it yet" are different facts.
  [[nodiscard]] virtual bool hasCatalogue() const noexcept { return false; }
  [[nodiscard]] virtual base::Result<collection::SongCatalog> list(const InputBytes&) const {
    return {.value = {},
            .error = {.code = base::Code::UnsupportedValue,
                      .detail = std::string(id()) + ": this driver has no browsable catalogue"}};
  }
};

// WHAT AN OUTPUT DRIVER HANDS BACK.
//
// The forms are separate because the containers are: FF7's export patches a host image that the caller
// already owns; FF8's is a per-song overlay for a MiniPSF whose driver lives in the user's psflib;
// FF9's public set is self-contained, so the encoder composes a full text image; FF4/FF5/FF6 write a
// complete .spc snapshot built around the user's own unedited snapshot. The container-level bytes (PSF
// header, compression, tags; the .spc header) belong to the caller (core/psf + edit::exportSong; the
// shell's file write), not to a driver, which is what keeps a driver testable with plain byte vectors.
enum class OutputForm : std::uint8_t {
  SequenceBlock = 0,  // a V1_0 sequence block to patch into the caller's host image (FF7)
  Overlay = 1,        // a per-song overlay for a MiniPSF; `libraryName` names the required `_lib` (FF8)
  TextImage = 2,      // a full text image the caller wraps in a PSF header (FF9)
  SpcSnapshot = 3,    // a complete .spc file (header + 64 KiB ARAM + DSP registers), built on the
                      // user's own unedited snapshot; the caller writes the bytes as-is (FF4/FF5/FF6)
  // A COMPLETE .minipsf2 (PSF2 container with its own filesystem), built by the ffx writer: the
  // bytes already ARE the file, exactly like SpcSnapshot — writePsf passes them through unchanged.
  // `libraryName` names the driver bundle the file's `_lib` tag points at (ffx.psf2lib, user-supplied
  // beside the export; the app never emits Sony/Square code, docs/122 §122.2.8).
  Psf2Container = 4,
  // A COMPLETE STANDALONE MODULE FILE — Impulse Tracker's `.it` today (docs/138). The bytes are the
  // whole file: no container header, no host image, no library. The caller writes them verbatim, exactly
  // like SpcSnapshot, and the file is self-contained by construction because the module carries its own
  // orders, patterns, instruments and samples.
  ModuleFile = 5,
  // A COMPLETE STANDALONE SEQUENCE SCRIPT FOR A CARTRIDGE TARGET — the N64 MML writer's `.m64`/`.aseq`
  // output (docs/167 §167.10). The bytes are the whole FILE and the caller writes them verbatim, exactly
  // like ModuleFile/SpcSnapshot, but the file is NOT self-contained: it is the song program and plays
  // only with the target game's own sound bank/set, which the writer does not emit. The report says so;
  // the export dialog must describe the bank/set requirement rather than offer a "self-contained" file.
  SequenceFile = 6,
  // A COMPLETE VGM 1.71 file (YM2612 + SN76489, optionally RF5C164 / 32X PWM). The bytes ARE the whole file and
  // the shell writes them verbatim; it is a self-contained playback log, not a PSF or a tracker module.
  VgmFile = 7,
};

struct OutputRequest {
  // The song to encode. Not null.
  const codec::akao::Sequence* sequence = nullptr;
  // THE DOCUMENT'S LANDED SOURCE-BYTE MODEL, when `sequence` is the PREPARED/BRIDGED copy. The verbatim SPC writers
  // fingerprint the prepared model (their base's own conversion), but a RE-ENCODER that writes the source dialect needs
  // the landed decode: an AKAO-bridged model is the wrong vocabulary for the Suzuki/SD2 streams, and feeding it there
  // silently encoded the wrong song (measured 2026-11-15: an edited SMRPG export wrote 384 notes from a 188-note
  // document). Optional: null means `sequence` is all the caller has, which is the ordinary cross-driver case.
  const codec::akao::Sequence* sourceByteSequence = nullptr;
  // The bank to carry, when the target has one. Null for the FF7 host-image path, whose samples are
  // already in the host image.
  const play::AkaoBank* bank = nullptr;
  // THE SESSION'S CENTRAL DOCUMENT, when the caller has one. A writer that must carry a SOURCE fact the landed
  // model does not hold reads it here. The one reader today is the Impulse Tracker writer, which takes an
  // instrument's envelope from the hub's ADSR lanes when the target bank carries only the bake's transparent
  // pair (a GameCube/Wii PS1 fallback bake, docs/194 §194.11) — without it every TP instrument in the module is
  // attack-instant, hold-at-full, shortest release, which is not what the song sounds like. Null is the
  // ordinary case and every other writer ignores the pointer.
  const hub::HubScore* hub = nullptr;
  // THE DRIVER THE MODEL CAME FROM, when it is not the target's. The SNES writers cannot execute a foreign
  // driver's drum-mode markers, slurs or legato commands; the model must be baked for the target before it is
  // written (`bakeForTargetDriver`). The shell sets this from the loaded document's driver so every export
  // path gets the same conversion playback uses. Empty means "unknown/same": no bake.
  std::string sourceDriverId;
  // FF7: the caller's host image to patch, and the address `hostImage[0]` carries.
  std::span<const std::uint8_t> hostImage{};
  std::uint32_t hostVma = 0;
  // FF8/FF9: the user's own container flattened the same way the importers flatten it. This is the
  // driver base (FF9's boot patch + driver code, or an FF8 psflib). FF4/FF5/FF6: the user's own unedited
  // `.spc` snapshot of the same game, whose driver, tables and sample bank the exported snapshot keeps
  // (docs/87 §1). A driver that needs it says so through `wantsDriverBase()` and refuses encoding without
  // it.
  std::span<const std::uint8_t> driverBase{};
  // OPTIONAL: THE SOURCE GAME'S OWN SAMPLE IMAGE, for a cross-SNES export (source driver ff4/ff5/ff6, target
  // a DIFFERENT one of the three). The user's conversion rule of 2026-10-19: a song converted between the SNES
  // games must KEEP THE SOURCE GAME'S SAMPLE SET, and an unmodified sample must keep its ORIGINAL BRR bytes.
  // So the exported snapshot is the TARGET driver's snapshot with the USED source samples transplanted: this
  // span carries the image whose packed BRR records hold them -- the loaded SOURCE `.spc` bytes when the song
  // came from a snapshot, otherwise the source cartridge's bytes -- and `play::transplantSnesSamples` copies
  // the used payloads verbatim into the target base snapshot and re-points its S-DSP directory at them.
  // EMPTY IS THE ORDINARY CASE: same-game export (source == target, byte-identical to before) and the
  // PS1 -> SNES path (the target game's own bank, which is the user's rule for those sources).
  std::span<const std::uint8_t> sourceSampleImage{};
  // WHAT THOSE BYTES ARE: "rom" or "spc". Empty lets the exporter decide from the image's own shape, and an
  // image it cannot classify is refused by name rather than searched. Only read when `sourceSampleImage` is
  // non-empty.
  std::string sourceSampleKind;
  // THE SOURCE GAME whose sample-slot numbering the model's program numbers address: "ff4", "ff5" or "ff6".
  // Normally the same as `sourceDriverId`; kept separate because the TRANSPLANT is about which game's sample
  // slots the model names, not which driver wrote it, and the two could differ for a re-imported document.
  // Empty means the source driver id is used.
  std::string sourceGameId;
  // PS1 -> SNES CONVERT: encode the USED SOURCE samples as BRR into the target snapshot.
  //
  // The user's rule for a PlayStation source (2026-10-19): FF7/8/9 -> FF4/5/6 must play and export the
  // SOURCE song's own samples, converted from the PS1 ADPCM to BRR - the exported `.spc` carries ONLY the
  // samples the song uses, never the target game's library, and every emitted ProgramChange operand must
  // address a slot the encoder wrote. When this is set the SNES writers run
  // `play::transcodePs1SamplesToBrr` on the BAKED model: the used source articulations are decoded
  // (`decodeSpuAdpcm`), resampled to 32 kHz, encoded BRR (`encodeBrr`), placed in the target base
  // snapshot's free ARAM, the target S-DSP directory is re-pointed at them, every other assignable slot is
  // zeroed, and the writer's program map becomes the transcoder's (see `ps1_sample_transcode.h`). A
  // transcode that cannot be done FAILS the export with its reason; there is no target-library fallback and
  // the old "translate model programs onto the target snapshot's own DIR slots" path is not taken.
  bool transcodeSourceSamples = false;
  // TRUE when the user arranged the song onto the TARGET driver's own sound library ("Arrange to Driver").
  // Tells the SNES writers to carry the arranged target samples (transplanting from `sourceSampleImage`
  // when the library came from the target ROM, translating to `sourceDirSlot` when it came from the
  // supplied base snapshot, or transcoding via BRR if the user also imported an input sample into the bank).
  bool arrangedTargetBank = false;
  // OPTIONAL: THE TARGET'S PROGRAM NUMBER FOR EACH PROGRAM IN THE MODEL. The SNES writers address the
  // base snapshot's OWN sample slots (FF4/FF5's sample-directory id, FF6's SRCN), while an import that
  // went through the mapping modal carries FF7 program numbers. The shell fills this with the reverse of
  // the mapping it applied, so a mapped import exports to the slots the song actually plays. EMPTY IS THE
  // NORMAL CASE and means "the model's numbers already are the target's", which is what the converters do
  // when no mapping was applied (their documented default). Drivers other than the SNES trio ignore it.
  std::map<int, int> programMap;
  // =========================================================================
  // THE SESSION'S TWO MODEL EXTENSIONS, when the target can carry them (docs/138)
  // =========================================================================
  //
  // Most writers ignore both. The Impulse Tracker writer is the one that consumes them today: an `.it`
  // export from an IT document must keep the per-note Velocity table (the tab the user edits — requirement
  // 7) and the source instrument list (its key-split regions and names — requirement 6), and neither lives
  // in `Sequence`/`AkaoBank`. Null is the ordinary FF7/FF8/FF9/SNES/NES case and changes nothing: those
  // writers read exactly the fields they read before these existed.
  //
  // LIFETIME: borrowed for the duration of `encode()` only; the caller owns both and must keep them alive.
  const edit::NoteVelocities* velocities = nullptr;
  const config::InstrumentModel* instrumentModel = nullptr;
  // The song title, already resolved by the caller. Used only for the tag it writes (never for logic).
  std::string title;
};

// The effect-mapping accounting a driver must fill in. Every class of event it writes is counted so the
// export dialog can tell the user what a conversion could not carry. The struct lives here (not inside
// the effect map module) because it is part of the output contract: a third-party driver must report too.
struct OutputReport {
  int identity = 0;      // written with the same opcode and operands the model holds
  int relocated = 0;     // same effect, target-specific opcode or sub-op (e.g. E8 -> FE 00)
  int converted = 0;     // same effect, rescaled (tempo divisor, tuning law, explicit-length note form)
  int approximated = 0;  // representable but lossy
  int dropped = 0;       // no representation in the target; every dropped class is named
  std::vector<std::string> diagnostics;
};

struct OutputResult {
  OutputForm form = OutputForm::SequenceBlock;
  std::vector<std::uint8_t> bytes;
  // Overlay form: the `_lib` value the exported file must carry. Empty for the other forms.
  std::string libraryName;
  OutputReport report;
};

class OutputDriver {
 public:
  virtual ~OutputDriver() = default;
  [[nodiscard]] virtual std::string_view id() const noexcept = 0;
  [[nodiscard]] virtual config::AkaoVersion version() const noexcept = 0;
  // THE HARDWARE POLICY THE TARGET USES. The Player selects its channel-allocation mode from this, so
  // the question "why is the output staggered?" is answered by the chosen driver, not by a UI flag.
  [[nodiscard]] virtual config::ChannelAllocation allocation() const noexcept = 0;
  // Does encode() require `OutputRequest::driverBase`? FF8/FF9 yes, FF7 no (it patches a host image).
  [[nodiscard]] virtual bool wantsDriverBase() const noexcept = 0;
  // Can this driver encode this song at all? Called before encode() so the UI can say "needs your
  // ff8.psflib" instead of failing after the user picked a filename.
  [[nodiscard]] virtual bool canEncode(const OutputRequest& request) const noexcept = 0;
  // A READ-ONLY / PLAYBACK-ONLY TARGET: this build has no native writer for it, so it can never
  // produce a file (GC DSP, Xenogears SMD/WDS and the pending Capcom V3 SPC writer). Distinct from
  // canEncode(request) == false, which also covers a real writer that merely needs a base this song
  // has not supplied yet. The export dialog must not offer a native PSF/SPC/IT tab for a read-only
  // driver, and the Song Info and driver-info surfaces must say so.
  [[nodiscard]] virtual bool isReadOnly() const noexcept { return false; }
  [[nodiscard]] virtual base::Result<OutputResult> encode(const OutputRequest& request) const = 0;
};

// WHETHER THE DRIVER'S HARDWARE HAS A REVERB UNIT PLAYBACK CAN ROUTE INTO. The PlayStation families
// carry the SPU reverb (SPU2 on the PS2 rows), the SNES families the S-DSP echo, and the N64 engine its
// simulated reverb (docs/171); the module driver (`it`) and the NDS rows have no reverb hardware at all, so
// their songs must play dry whatever the model carries — no 0xC2 send may reach a unit that does not exist
// (the user's 2026-11-06 item: "remove reverb playback for output drivers that doesn't support it").
//
// THE LAW IS CATALOGUE DATA SINCE 2026-11-12 (docs/185 §185.7 G-2): `config::MusicSystemDriver::reverbHardware`.
// It used to be an id chain HERE, which a driver registered through the plugin API could never join — the
// second-class treatment the driver kit's standards S-08 exists to make impossible. This function stays the
// one accessor, so no caller has to know whether the answer came from a row or a default; an id with no
// catalogue row keeps the historical permissive answer (true — "has not declared otherwise"), exactly what
// the old chain answered for an id it did not know.
[[nodiscard]] inline bool driverSupportsReverb(std::string_view id) noexcept {
  const config::MusicSystemDriver* row = config::driverById(id);
  return row == nullptr ? true : row->reverbHardware;
}

}  // namespace akseq::driver
