// Akao Sequencer — the real FF7 sample bank.
//
// This closes dossier unknown U-5: how a `ProgramChange` number becomes a sample. The answer was in
// the psflib all along, and the format is documented by VGMTrans `Akao/AkaoInstr.cpp` (zlib), whose
// `AkaoSampColl` describes AKAO VERSION_1_0/1_1 exactly.
//
// Layout in the FF7 psflib image, found structurally rather than by hard-coded offsets:
//
//   instrAllOffset + 0x00  u32  SPU destination address      (0x1010 in FF7)
//   instrAllOffset + 0x04  u32  sample section size          (0x75F90 = 483,216 bytes)
//   instrAllOffset + 0x10       sample section, ADPCM, uploaded to SPU RAM at the destination
//   <after the samples>         93 articulation records, 0x40 bytes each
//
// An articulation record (VERSION_1_0 and 1_1 share this layout):
//
//   +0x00 u32  sample start address   (ABSOLUTE SPU address, not an offset)
//   +0x04 u32  loop start address     (ABSOLUTE SPU address)
//   +0x08 u8   ADSR attack rate       +0x09 u8  decay rate
//   +0x0A u8   sustain level          +0x0B u8  sustain rate
//   +0x0C u8   release rate           +0x0D u8  attack mode
//   +0x0E u8   sustain mode           +0x0F u8  release mode
//   +0x10 12 x u32 base pitch for C..B; the C entry gives the sample's natural rate
//
// Two things confirm this reading rather than it merely being plausible:
//   * `spuDest + sampleSize` lands exactly where the articulation table begins, so the two
//     independent halves of the structure agree on the same boundary;
//   * the first 16 bytes of the sample section are zero, which is what VGMTrans documents as the
//     marker that a sample begins there — and articulation 0's start address is exactly `spuDest`.
//
// The loop is NOT applied from the record: the ADPCM blocks in the sample data carry their own loop
// flags, and `applyLoopFlags` already honours them.

#pragma once

#include "akseq/chip/spu_voice.h"
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/codec/snes/lufia_spc.h"
#include "akseq/codec/snes/konami_spc.h"
#include "akseq/codec/snes/mmx2_spc.h"
#include "akseq/codec/snes/snesmod_spc.h"
#include "akseq/codec/snes/suzuki_spc.h"
#include "akseq/config/instrument_layout.h"
#include "akseq/config/instrument_model.h"
#include "akseq/config/fm_patch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The song model, forward-declared: `fitBankToSampleBudget` rewrites its program changes, and this header
// must not drag the codec's sequence definition into every play/ consumer (the function's definition in
// akako_bank.cpp includes the real header).
namespace akseq::codec::akao {
struct Sequence;
}

namespace akseq::play {

struct AkaoArticulation {
  std::uint32_t spuStart = 0;  // absolute SPU byte address
  std::uint32_t spuLoop = 0;   // absolute SPU byte address
  chip::spu::EnvelopeRegister adsr{};
  // The eight raw ADSR fields the register above was composed from:
  // attackRate, decayRate, sustainLevel, sustainRate, releaseRate, attackMode, sustainMode,
  // releaseMode. Kept because the SEQUENCE can override them one field at a time (0xAD..0xB2,
  // 0xB7, 0xBB, 0xBF), and a composed register cannot be edited field-wise without decomposing it.
  std::array<std::uint8_t, 8> adsrFields{};
  // THE DRIVER'S OWN RAW ENVELOPE REGISTER BYTES, when the source family's envelope is not an AKAO list. The Lufia
  // (Neverland) driver's `$FF` ADSR commands edit the S-DSP's x5/x6 registers directly, and the hub projection needs
  // those raw bytes to reconstruct the envelope the song actually plays. 0 means "this row does not carry raw driver
  // bytes"; a non-zero driverAdsr1 is the register byte the projection should start from.
  std::uint8_t driverAdsr1 = 0;
  std::uint8_t driverAdsr2 = 0;
  // THE DRIVER'S GAIN-MODE ROW (MMX2's SFX default, measured live: GAIN $B2, rate 18). When
  // nonzero it is the S-DSP GAIN register, and the envelope is a GAIN decay rather than ADSR;
  // `driverAdsr1 == 0` alone cannot say that (it also means "no raw bytes").
  std::uint8_t driverGain = 0;
  // True when this row is a GAIN-MODE row even if its GAIN byte is $00 (direct level 0, silence).
  // `driverGain` alone cannot say that because 0 is also its "no raw GAIN" sentinel. The N-SPC and
  // Suzuki snapshot builders set this for every row whose ADSR1 has bit 7 clear; a GAIN direct row
  // with a nonzero level is a CONSTANT level and a GAIN decrease row is a rate, neither an ADSR.
  bool hasDriverGain = false;
  // A PERCUSSION ROW WHOSE NOTE KEY SELECTS THE HIT, NOT ITS PITCH (MMX2's $1200/$1210 cymbal rows): the live
  // S-DSP PITCH stays near $1000 across keys 77-90, so key-tracking the row is wrong by octaves. The projection
  // plays such a note at the row's unity root. False for every melodic row.
  bool fixedPitch = false;
  // THE DRIVER'S OWN PITCH FACTS, next to the raw envelope bytes above. `unityKey`/`fineTuneCents` fold the
  // PSX-ADPCM stored rate into the key so the Player's 44100-unity register plays the RESAMPLED bank sample at
  // the hardware pitch. The native S-DSP engine instead sounds the ORIGINAL 32 kHz BRR from the snapshot's
  // ARAM, so its hub projection needs the UNFOLDED driver law: `driverPitchSemitones` is 12*log2 of the
  // register ratio the driver computes for `driverReferenceKey` (Lufia's VxPITCH law, ratio = 0x217D/8/4096 x
  // instrument tune; the percussion entry's pitch word for a drum row), and `driverReferenceKey` is the key
  // that ratio sounds (-1 = "this row does not carry driver pitch facts", every non-Lufia bank).
  double driverPitchSemitones = 0.0;
  std::int16_t driverReferenceKey = -1;
  // THE INSTRUMENT'S GAIN EXPONENTIAL-DECREASE RATE (0..31), for the families whose driver has no ADSR.
  //
  // FF4 is the family this exists for (docs/45 §3): every FF4 instrument carries a canonical GAIN rate —
  // strings/harp 3, guit/piano/cuica 17, flute/dbass/crash 13, bpianostr 10, the rest 0 (a HOLD) — measured on
  // hardware, and the driver writes it to the voice at note-on (`$02E1+X`, docs/45 §4.1). It is a FIXED
  // property of the game's instrument bank, not a per-song setting: the routine that loads the initial
  // `$02E1` values has not been located (docs/27 §2, §5), so there is nothing in a song stream that could
  // author it and nothing a writer could re-emit per instrument. The bank therefore CARRIES the measured
  // value so the interface can show it honestly; nothing edits it.
  //
  // 0xFF = "this row does not carry a GAIN rate" (every non-FF4 bank, and hand-built rows). FF4's 0 is a real
  // value (the hold), so it cannot double as the unknown marker.
  std::uint8_t gainRate = 0xFF;
  int unityKey = 72;           // the key that plays the sample at its natural rate
  int fineTuneCents = 0;       // residual tuning, in cents
  // THE KEY A PERCUSSION ROW'S NOTES MUST CARRY, or -1 for an ordinary articulation. A VERSION_1_0 drum kit
  // record has its OWN `relUnityKey` (player.cpp:347-352, 2647): the Player plays that drum at
  // `pitchFor(relUnityKey, articulation)`, NOT at the articulation's unity key. When the drum kit is baked
  // into ordinary program+note events the note must carry the record's key or the drum sounds at the wrong
  // pitch - measured 2026-10-19 on FF7 999 Unused, where a track of hi-hats (ohh/chh) was heard as
  // tom-high/rsnare because every row played at its sample's natural rate instead of the record's. Only
  // `play::buildSongDrumBank` sets this, on the twelve appended kit rows.
  std::int32_t drumUnityKey = -1;
  // A CHRONO TRIGGER PERCUSSION ROW: the drum index it answers (0..11) and the pan its percussion-table entry
  // carries, -1 when the entry's pan byte is "leave the track's pan alone" (bit 7 set).
  //
  // WHY THE PAN LIVES ON THE ROW RATHER THAN IN THE SEQUENCE. CT's percussion table entry is
  // `[SRCN, key, pan]` at ARAM $F120 (docs/94 section 7, VGMTrans' AkaoSnesDrumKitRgn). The driver writes the
  // entry's pan into the voice's pan shadow as it loads the drum, i.e. PER NOTE and over the track's pan -- so
  // a `0xAA Pan` emitted from the sequence would be the wrong owner: the next melodic note would keep the
  // drum's pan. The Player therefore reads it from the row it is about to key (percussionPan >= 0 wins over
  // the track's pan for that note only), which is also the only place a `.spc` and a cartridge bank can
  // state it identically (see AkaoBank::percussionRows).
  std::int16_t percussionPan = -1;
  // The drum index this row answers, or -1 for an ordinary articulation. `Player::resolveProgram` reaches the
  // row through `programMap[kPercussionProgramBase + index]`; the field is carried so the interface can name
  // a row "Drum 3" without re-deriving it from the bank's vectors.
  std::int16_t percussionIndex = -1;
  // True only for source instruments with no note-off envelope gate on one-shots (e.g. GameCube JAudio
  // `Perc`/`Pmap` drumkits): non-looped hits ring until the waveform finishes rather than gating on a short
  // written duration.
  bool ungatedOneShot = false;
  // ---- AN OCTAVE-UP COPY OF ANOTHER ARTICULATION (the pitch-range extension, docs/127) ----
  //
  // The PSX/S-DSP pitch register tops out at 4x unity (+24 semitones). A note above that cannot be played
  // by the base sample no matter what key it carries, so the resident SFX bank appends copies whose PCM is
  // decimated (content one or two octaves higher) and whose unity key is raised by the same amount. A note
  // routed to a copy at key-12*n then sounds at the SAME absolute pitch while asking the register for only
  // a quarter/half of it. `octaveCopyOf` is the base articulation index (-1 for an ordinary row);
  // `octaveShift` is 1 or 2. The player's clamp otherwise loses these notes entirely (the user's
  // "some sound effects sound like their pitch is getting clamped").
  std::int16_t octaveCopyOf = -1;
  std::uint8_t octaveShift = 0;
  // THE BYTES THIS SAMPLE OCCUPIES IN ITS SOURCE IMAGE: the BRR size a Super Famicom bank row was read from
  // (0 for samples that did not come from a cartridge/snapshot, e.g. synthesized banks). The player never reads
  // it; the ARAM meter does, and that is the user's rule of 2026-10-19 - an imported SNES song's memory figure
  // is the space its ORIGINAL BRR samples take, not the (larger) 44.1 kHz PSX-ADPCM copies this build plays.
  std::uint32_t sourceBrrBytes = 0;
  // WHERE THOSE BYTES ARE, for the cross-SNES SPC export. `sourceBrrOffset` is the offset of the BRR PAYLOAD
  // (the length delimiter excluded) in the image the bank was built from - a cartridge for the per-game
  // builders, or the `.spc` file for `buildSnesAutoBankForImport` - and `sourceBrrLoop` is the BRR byte offset
  // of the loop start inside that payload. The export copies the payload VERBATIM into the target snapshot
  // (`play::snes_sample_transplant`): the user's 2026-10-19 rule is that an unmodified sample must keep its
  // ORIGINAL BRR bytes, with no decode/re-encode, and a source game's bank must reach a different game's
  // driver that way. 0 in `sourceBrrOffset` means "this articulation does not carry an image location"
  // (a hand-built row, or FF5's rows whose sample is absent from the cartridge); the transplant names such a
  // row rather than copying bytes from offset 0.
  std::uint32_t sourceBrrOffset = 0;
  std::uint32_t sourceBrrLoop = 0;
  // THE TARGET SNAPSHOT'S SAMPLE-DIRECTORY SLOT THIS ARTICULATION WAS BUILT FROM, when the bank was built from
  // a `.spc` snapshot: the S-DSP DIR entry whose `start` points at these bytes (the snapshot's own loader copied
  // them there). 0xFFFF = unknown -- a bank built from a cartridge alone has no snapshot directory, so no slot
  // can be read; that is named rather than guessed. The PS1 -> SNES SPC export needs it: the exported file keeps
  // the supplied snapshot's bank, so the sequence's program-change operands must name those DIR entries
  // (`MainWindow::exportSpcWithOutputDriver` -> `encodeSnesSnapshot` builds the program map from this). It is NOT
  // read by the Player: playback resolves articulations through `programMap`/`articulationForProgram`.
  std::uint16_t sourceDirSlot = 0xFFFF;
  // THE SOURCE GAME'S OWN SAMPLE ID for these bytes, when the builder could prove it. -1 = unknown.
  //
  // THE INSTRUMENT CATALOGUES ARE KEYED BY IT, NOT BY PROGRAM, and the two are different number spaces for
  // every SNES family whose banks are per-song slot sets: an FF4 `.spc` bank's programs are `0x40 + slot`,
  // while `library/banks/ff4.instruments.json` is keyed by CARTRIDGE sample id (1..22, 100..106). Joining
  // that catalogue through `articulationForProgram` therefore wrapped (`102 % 6 = 0`, so the 6-row FF4
  // snapshot bank gave its FIRST row the text of sample 102) and the names never reached the pane at all.
  // The FF4 snapshot builder now resolves each record's cartridge id BY CONTENT
  // (`snes::ff4SampleIdForBrr`), so the id travels here and every sample-keyed join reads it.
  std::int16_t sourceSampleId = -1;
  // RAW SNES PER-SAMPLE / PER-SLOT TUNING WORD when the builder read one (FF4: 8-bit `$FF00` byte in the
  // low byte; FF5/FF6: 16-bit LE `$1A00` word). Used by arranged target-bank SPC exports so transplanted
  // samples keep their hardware pitch instead of inheriting the base snapshot's `$FFFF` sentinel.
  std::uint16_t sourceTuningWord = 0;
  bool hasSourceTuningWord = false;
  // RAW SNES PER-SLOT ENVELOPE (ADSR1/ADSR2) when the builder read one (FF5 `$1AC0`, FF6 `$1A80`,
  // CT `$1F80`, RD `$2380`). Used by arranged/cross-driver SPC exports so newly assigned slots keep
  // their hardware envelope instead of inheriting base-snapshot filler.
  std::uint8_t sourceAdsr1 = 0xFF;
  std::uint8_t sourceAdsr2 = 0xE0;
  bool hasSourceAdsr = false;
  // THE RATE THIS ARTICULATION'S SAMPLE BYTES ARE STORED AT, in Hz. 44100 (the SPU's own) for every bank
  // read out of a PSF image and for FF4's and FF5's builds, which resample to it.
  //
  // FF6's exact-loop build stores each row at the rate its loop alignment chose -- 32000 when the grid
  // already allowed it, which is the only case with no resampling at all, and 28000/56000 when the grid
  // forced the rate to move. The offset from 44100 is FOLDED INTO `unityKey`/`fineTuneCents` (see
  // `rateTuningShift`), which is what makes the exported record sound right on hardware; this field records
  // which rate the fold was for, so a report can state it and a check can undo it. It is NOT read by the
  // player: the register already carries the correction.
  std::uint32_t storedRateHz = 44100;
  std::uint8_t sourceVolume = 127;  // per-program/drum table volume (Suzuki $DE/$FE; 127 = unity)
  // THE LOOP-GRID PITCH CORRECTION THAT IS FOLDED INTO `fineTuneCents`, CARRIED SEPARATELY (measured
  // 2026-11-15, the SMRPG oracle A/B). The PSX-ADPCM transcode stretches a looped BRR row so its loop
  // lands on the ADPCM block grid; the stretch detunes the stored sample and the builders fold the
  // compensating cents into `fineTuneCents` -- correct for any consumer that sounds the TRANSCODED
  // sample (the Player's 44100-unity register, the IT/PSX exports). The native S-DSP engine instead
  // sounds the ORIGINAL BRR from the snapshot's ARAM, whose loop is the hardware's own and needs no
  // compensation, so the hub projections strip this field's cents along with the stored-rate shift.
  // Flower Garden 103's lead row: fine 185 -> +72c of table law plus a +417.7c correction folded for
  // its 44100 Hz store; the engine played +417c sharp until this field let the projection tell the
  // two facts apart. 0 on rows whose transcode needed no stretch.
  int loopPitchCorrectionCents = 0;
  // THE INSTRUMENT'S OWN VIBRATO OSCILLATOR (the Rare compact-sequence families: Conker, GoldenEye,
  // Banjo-Kazooie, Banjo-Tooie, DK64; docs/246 §246.2). Their `ALInstrument` carries vibType/vibRate/
  // vibDepth/vibDelay: type 0x80 is a sine pitch LFO, period `259 - vibRate` audio frames at 60 Hz,
  // depth = 1.0309929847717^vibDepth cents (peak), delay = vibDelay<<14 microseconds, and it only runs
  // when vibDelay > 0. This is a property of the INSTRUMENT, not of a track command, and it restarts per
  // note. The Player ignores these fields; the hub projection copies them onto HubInstrument and the
  // S-DSP/N64 engine applies them per note. 0 rate/depth = this row has no instrument vibrato.
  double instrumentVibratoRateHz = 0.0;
  double instrumentVibratoDepthCents = 0.0;    // peak-to-peak
  double instrumentVibratoDelaySeconds = 0.0;
};

// Compose the SPU's 32-bit ADSR register from the eight AKAO rate/mode bytes, as the reference
// implementation does. Public so the player can recompose a register after a sequence event has
// changed one field.
[[nodiscard]] chip::spu::EnvelopeRegister adsrFromFields(const std::uint8_t* fields) noexcept;

// THE EXACT INVERSE of the above: recover the eight AKAO fields from a composed register.
//
// WHY IT IS NEEDED. A sequence ADSR event edits ONE field of whatever envelope is in force. With a bank the
// other seven come from the articulation's stored fields, but with NO bank -- the synthetic preview path,
// which is what a ROM import plays through when no FF7 image is open -- the only record of the envelope in
// force is the voice's own register, so the fields have to be read back out of it.
[[nodiscard]] std::array<std::uint8_t, 8> fieldsFromRegister(
    const chip::spu::EnvelopeRegister& reg) noexcept;

// =============================================================================
// ONE SAMPLE SECTION, AND WHY THERE IS MORE THAN ONE
// =============================================================================
//
// The FF7 image holds two of these, and until now we read only the first. The reference says so
// outright - `AkaoScanner.cpp`, the hard-coded FF7 loader:
//
//   const AkaoInstrDatLocation instrLocation (0xe0000, 0x156000,  0, 128);
//   const AkaoInstrDatLocation instr2Location(0x158000, 0x196000, 53,  75); // One-Winged Angel
//   // Add choir samples for One-Winged Angel.
//
// (the field order is `(instrAllOffset, instrDatOffset, startingArticulationId, numArticulations)`),
// and `AkaoColl::mapSampleCollections` states how two collections combine:
//
//   * order them by `starting_art_id`, ascending;
//   * an articulation's id is `sampcoll->starting_art_id + i`;
//   * `artIdToSampleNumMap[artId] = akArts[i].sample_num + cumulativeSamples`.
//
// ITS SECOND LINE IS COMMENTED OUT IN THE REFERENCE, and its guard tests an address that does not
// hold that value - so the reference never loads collection 2 either, and one song in this whole
// collection is short of its choir because of it. That song is One-Winged Angel, and the choir is
// what the user asked for.
//
// WHY IT MATTERS SO MUCH MORE THAN IT LOOKS. Both collections upload into SPU RAM, and they
// OVERLAP: collection 1 occupies 0x1010..0x76FA0 and collection 2 occupies 0x38560..0x75A40. So the
// SAME articulation address (art 53's `spuStart`, 0x38560) means DIFFERENT SAMPLE BYTES depending on
// which collection was uploaded last. Uploading collection 2 second - which is the reference's
// order, and which a captured real SPU RAM confirms byte for byte - is therefore the whole
// mechanism. Measured on a real capture: reading its RAM at 0x38560 gives collection 2's bytes, not
// collection 1's.
//
// AND THAT IS WHY ARTS 53..58 HAD TO BE OVERRIDDEN. Collection 1's art 54 names 0x3BD40 and its art
// 55 names 0x3DF40; collection 2's name 0x46350 and 0x4BED0. Reading `program % 93` from collection 1
// alone cannot reach the choir, because the samples the choir lives in are the ones collection 2
// brings with it.
//
// ONLY COLLECTION 1'S FIELDS ARE MIRRORED IN `AkaoBank` ITSELF, so every existing consumer - the
// player's upload, the app's sample panel, `psfinfo --bank` - keeps working unchanged; the second
// collection lives in `collections`.
struct AkaoSampleCollection {
  std::uint32_t spuDest = 0;             // where this section belongs in SPU RAM
  std::uint32_t sampleOffsetInImage = 0; // the section's first byte in the flattened image
  std::uint32_t sampleSize = 0;
  std::vector<std::uint8_t> samples;
  // WHERE THIS COLLECTION'S ARTICULATION RECORD RUN STARTS IN THE IMAGE, 0 when unknown (a bank built
  // by hand has no image). `AkaoBank::find` locates the run structurally, and the WRITER needs the same
  // offset to put a different bank's records where the driver will read them - the FF4 export is the
  // caller. It is an image offset, not an SPU address.
  std::uint32_t tableOffsetInImage = 0;
  // The id of this collection's FIRST record. 0 for the primary; the reference hard-codes 53 for the
  // One-Winged Angel collection, and `find` DERIVES it instead - see `startingArtId` below.
  std::uint32_t startingArtId = 0;
  std::vector<AkaoArticulation> articulations;  // index 0 is art `startingArtId`

  [[nodiscard]] std::size_t articulationCount() const noexcept { return articulations.size(); }
};

struct AkaoBank {
  // THE BANK'S NUMBER, for sources that number banks (plan 122 §122.2.4; docs/123 §123.3/§123.8).
  // PS2/FFX sets it to the song's WD id (BGM +6 == WD +2, 92/92 fixtures) — instrument identity
  // becomes (bank, program). Every current source leaves it 0: FFX loads exactly ONE bank per song
  // (no multi-WD references exist in the corpus — docs/123 answered plan 122's open question), so
  // resolution below stays single-bank and `id` is provenance, the FF9 FE-14 slot mapping, and the
  // handle a future multi-bank source will need. Default 0 = "the bank" for all existing imports.
  std::uint16_t id = 0;

  // ---- collection 1, the primary: unchanged fields, so nothing else had to change ----
  std::uint32_t spuDest = 0;             // where the sample section belongs in SPU RAM
  std::uint32_t sampleOffsetInImage = 0; // why the image offset is kept: for reporting
  std::uint32_t sampleSize = 0;
  std::vector<std::uint8_t> samples;     // the sample section, copied
  // The primary collection's articulation-record run, mirrored from `collections[0]` so a writer can
  // find it without walking the vector. 0 for a bank built by hand.
  std::uint32_t articulationTableOffsetInImage = 0;

  // EVERY collection, primary first. Its `articulations` are this collection's own; `AkaoBank::
  // articulations` below is the MERGED view the player reads.
  std::vector<AkaoSampleCollection> collections;

  // THE MERGED ARTICULATION LIST, indexed by absolute articulation id - so `articulations[53]` is the
  // one the sequence reaches with a `ProgramChange 53`, whatever collection it came from. A later
  // collection overrides an earlier one for the ids it actually defines.
  std::vector<AkaoArticulation> articulations;

  // THE SOURCE'S OWN PCM, parallel to `articulations`, for the software-mixer engines. A tracker import keeps
  // the module's decoded frames and its loop points EXACTLY as the module stated them; the PSX ADPCM row stays
  // in the collection for the PSX Player and for export, and is not what the IT mixer sounds. This is the
  // distinction that fixes the owner's "it's importing the samples as playstation samples": the 28-sample
  // repeat-address grid is a PSX constraint, and snapping an IT loop start to it shifts the waveform's phase
  // by up to 13 frames (measured 339% RMS seam step on the user's trumpet/tuba loops; native seams are 5-38%).
  //
  // EMPTY for an image bank. For an octave copy the base sample's data is repeated here (the copy exists only
  // for the PSX pitch-register ceiling; the native mixer sounds the same frames at the same model key).
  //
  // `sampleRate`/`rootKey`/`tuneCents` are the TRACKER's own pitch law: the frames sound at `sampleRate` when
  // the model plays `rootKey` (C-5 = 72 for IT). 0 / -1 means "use the articulation's stored rate/key" (an
  // importer that did not state native pitch). The loop fields are the module's own frame indices: `loopEnd`
  // is exclusive, 0 means the sample's end, and `sustain` is the while-key-held loop (IT's `GetLoopInformation`
  // switches to the NORMAL loop at key-off, or disables looping when there is no normal loop).
  struct SourcePcm {
    std::vector<std::int16_t> pcm;  // exact source-domain frames, mono, untruncated
    std::uint32_t loopStart = 0;
    std::uint32_t loopEnd = 0;  // 0 = pcm.size()
    bool looped = false;
    bool pingPong = false;
    std::uint32_t sustainStart = 0;
    std::uint32_t sustainEnd = 0;  // 0 = pcm.size()
    bool sustainLooped = false;
    bool pingPongSustain = false;
    std::uint32_t sampleRate = 0;  // the rate at which these frames sound at `rootKey`
    int rootKey = -1;              // -1 = use the articulation's unity key
    int tuneCents = 0;
    config::TrackerEnvelope volumeEnvelope{};  // optional baked envelope (e.g. YM2612 ADSR / phase-mimic)
  };
  std::vector<SourcePcm> sourcePcm;
  // GENESIS-FAMILY VOICE METADATA, parallel to `articulations` (docs/250).  Each row says
  // which chip/voice class the row is (YM2612 FM, SN76489 tone/noise, RF5C164, PWM, DAC,
  // CDA or streamed audio), carries the FM patch when there is one, and names the source
  // channel for the VU strip.  Empty for every bank that is not Genesis-family.
  std::vector<config::GenesisPatch> genesisPatches;
  // PER-TRACK GENESIS VOICE ROUTING, parallel to the session's hub/schedule tracks.
  // Empty, or an entry with `active == false`, leaves the row's own `genesisPatches` kind
  // in charge.  An active entry lets the user push a whole track onto a different chip
  // (most importantly onto the PSG when a sample-based song has more than the six YM2612
  // melodic tracks).  A forced PSG entry carries the patch converted from that track's
  // own source row, so it does not change the patch other tracks sharing the row use.
  struct GenesisTrackRoute {
    bool active = false;
    config::GenesisVoiceKind kind = config::GenesisVoiceKind::Fm;
    config::GenesisPatch psgPatch{};
  };
  std::vector<GenesisTrackRoute> genesisTrackRoutes;

  // WHICH ARTICULATION A `ProgramChange` SELECTS, when the FF7 rule (`program % articulationCount()`)
  // is not the right one. Empty for every bank read out of a PSF image: the FF7 driver's own table IS
  // the modulo, so `Player::resolveProgram` keeps that rule untouched.
  //
  // It exists for the FF4 bank, and it is not a nicety. `buildFf4Bank` builds one articulation per FF4
  // ROM instrument, in sample-id order, and an FF4 sequence selects instruments by SAMPLE ID - but
  // sample ids are 1-based and the list is 0-based, so the modulo is off by one, and a bank restricted
  // to one snapshot's samples (`buildFf4Bank(rom, spc)`) is ordered by the driver's ARAM upload
  // address instead, where the modulo is off by whatever that order happens to be. Measured on The
  // Prelude: the looped string ensemble (sample 1) sits at index 0, and `1 % 22 = 1` is sample 2.
  // Keyed by PROGRAM, valued by articulation index; -1 (or an index past the end) means "no entry,
  // fall back to the FF7 modulo rule".
  std::vector<std::int32_t> programMap;

  // NAMES FOR THE ARTICULATIONS, when the bank was not read out of a PSF image. Empty for a PSF bank:
  // the FF7 bank's names live in the user's `instruments.json`, keyed by PROGRAM, and wiring them here
  // would put a second copy of that catalog in the wrong layer. The FF4 bank is built from a ROM plus a
  // name table, so it can carry them - and then a track row can say "flute" instead of "ch 7", which is
  // the user's report: "the names of the instruments are just ch1 ch2 etc and not using the instrument
  // names like they do in FF7". Parallel to `articulations`; a name may be empty.
  std::vector<std::string> articulationNames;

  // SOURCES FOR THE ARTICULATIONS, when the source definition carries them. This is the SAME free-text
  // provenance `config::Instrument::source` / `config::Sample::source` carry, kept on the BANK because a
  // cartridge build that has no `instruments.json` (FF6, Chrono Trigger) still has a sample library whose
  // rows say where each sample came from. The Instrument panel reads it when the model has no source of its
  // own, so every driver's Source box is fed by the same rule rather than FF6/CT being the exception.
  // Parallel to `articulations`; an entry may be empty.
  std::vector<std::string> articulationSources;

  // WHICH GAME'S DEFINITION THIS BANK WAS BUILT FROM ("ff4", "ff5", "ff6", "ct", ...). Empty when the
  // builder does not know. The interface uses it to read that game's own `instruments.json` for the Source
  // column: after an import converted to FF7 the running driver is FF7, but the instruments are still the
  // source game's, so the running driver id cannot answer this question.
  std::string sourceDriverId;

  // =============================================================================
  // THE BANK'S OWN INSTRUMENT GROUPING (config/instrument_layout.h)
  // =============================================================================
  //
  // ONE ENTRY PER SOURCE INSTRUMENT, each owning the regions that select its samples. It exists because
  // one instrument is NOT always one articulation: FFX's WD bank (the measured case, docs/123 §123.5)
  // has ONE instrument with a chain of key regions, and a stereo piano is ten L/R pairs of them. A
  // bank read 1:1 therefore lists "20 instruments" for one piano in the Instruments tab - the user's
  // "not 20 different regions in the list.. it should be one piano instrument with all samples assigned
  // to it", with the stereo halves "listed in rows hard panned left and right".
  //
  // EMPTY FOR EVERY BANK WHOSE FORMAT HAS NO SUCH RECORD, and that is the default rather than an
  // omission: FF7/FF8/FF9 PSF banks and the FF4/FF5/FF6 cartridge builds are one sample per program, so
  // their model is the 1:1 one it has always been. `modelFromBank` treats an empty list that way, which
  // is why no existing caller had to change.
  //
  // IT DOES NOT CHANGE PLAYBACK. The Player resolves programs through `articulations`/`programMap`
  // exactly as before; this is the description the interface and the model builder read. The region
  // pan is carried from the same byte the articulation's `percussionPan` came from, so the two cannot
  // disagree about which half of a pair is hard left.
  std::vector<config::BankInstrumentLayout> instrumentLayout;

  // CHRONO TRIGGER'S PWM INSTRUMENT (instrument 16), when this bank is a CT snapshot's.
  //
  // THE MECHANISM, MEASURED. CT's driver keeps a 45-byte BRR sample at ARAM $1DC2 in EVERY snapshot (DIR slot
  // 16; $1DAA in the one rip whose driver image sits $18 lower). Decoded it is a pulse: a silent attack block
  // and a 64-sample loop whose high run is a variable number of full-scale samples -- a pulse-width-modulated
  // square wave. The driver REWRITES that loop while the music plays.
  //
  // THE DUTY LAW, RE-MEASURED 2026-10-20 from a dense per-frame Mesen trace (`scratch/ct/pwm_fine_probe.py`,
  // 15,116 polls over 3,753 emulated frames of "313 World Revolution", ~4 polls/frame --
  // `scratch/ct/pwm_fine_313 World Revolution.json`). WHAT THE EARLIER 1.15 Hz SINE WAS: an ALIAS. The
  // 2026-10-19 capture polled every ~13 emulated frames and saw a four-poll recurrence, which is what a
  // once-per-frame staircase of period ~19.7 frames looks like through a 13.4-frame strobe. The dense trace
  // shows the payload is rewritten EVERY EMULATED FRAME (3,735 one-frame intervals; only 12 two-frame gaps),
  // and:
  //   * the duty is a TRIANGLE: mean rise 3.06 and fall 3.07 width units per frame, symmetric, no dwell;
  //   * the width runs 33..63 samples of the 64-sample loop, i.e. duty 33/64 = 0.515625 .. 63/64 = 0.984375
  //     (31 distinct values, all k/64 -- the driver's own quantisation);
  //   * the period is 19.7 (mean 19.716; peaks alternate 19/20) emulated frames = 3.048 Hz at 60.0988 Hz;
  //   * the PCM is exactly two levels (0 and the frame's full scale), so the waveform SHAPE was right and
  //     only the LFO's shape and rate were wrong.
  //
  // THE PLAYER SYNTHESISES IT; EXPORTS DO NOT. A snapshot/PSX export keeps the CAPTURED pulse (one duty
  // frame) as an ordinary sample -- the user's instruction for this round ("stick with the pulse sample on
  // SNES exportation for now. PSX will use a sample for now"). Only the Player animates the duty, by writing
  // these precomputed frames into SPU RAM. `frames` are whole PSX-ADPCM block runs (the same block count as
  // the row), `startAddress` is the row's spuStart, `loopAddress` its spuLoop (block 1: the attack block is
  // not part of the animation).
  struct PwmPulse {
    std::uint32_t startAddress = 0;
    std::uint32_t loopAddress = 0;
    std::size_t attackBytes = 0;   // 16 for CT: one silent block before the loop
    // THE MEASURED DUTY LAW (see the block above): triangle, once-per-frame update, 19.7-frame period.
    double lfoHz = 3.048;          // 60.0988 / 19.716, measured on the dense "313 World Revolution" trace
    double updateHz = 60.0988;     // the driver rewrites the payload once per emulated frame
    double dutyMin = 33.0 / 64.0;  // the narrowest width the driver was measured writing
    double dutyMax = 63.0 / 64.0;  // the widest
    std::vector<std::vector<std::uint8_t>> frames;  // duty 33/64 .. 63/64, equal length

    // THE DUTY AT A MOMENT, through the measured law. Quantised to the update rate first: the driver's own
    // output is a one-step-per-frame staircase, and reproducing that staircase (rather than a continuous
    // ramp) is what makes the render's duty series match the measured one.
    [[nodiscard]] double dutyAt(double secondsSinceStart) const noexcept {
      if (updateHz > 0.0) {
        // The frame the moment falls in: the driver's rewrite at the START of a frame applies for that
        // whole frame, so this is a floor, not a rounding.
        const double quantised = std::floor(secondsSinceStart * updateHz) / updateHz;
        const double cycles = quantised * lfoHz;
        const double phase = cycles - std::floor(cycles);  // 0..1
        const double triangle = phase < 0.5 ? 2.0 * phase : 2.0 * (1.0 - phase);
        return dutyMin + (dutyMax - dutyMin) * triangle;
      }
      return dutyMin;
    }
  };
  std::optional<PwmPulse> pwmPulse;

  // =============================================================================
  // A SAMPLE THE DRIVER REWRITES WHILE IT PLAYS (the "pitched noise" instrument)
  // =============================================================================
  //
  // THE SECOND ANIMATION KIND, built on the PwmPulse pattern rather than beside it: the PWM instrument's
  // pulse is not the only sample a driver rewrites in place. The user's ruling for the noise instrument is
  // the same trade as the pulse, verbatim: *"we do it like we did the pulse width modulation. It only PLAYS
  // in our player, and plays in the driver because the driver does it in real time, but then when it
  // converts to Playstation we use the sample, fair trade?"*
  //
  // WHAT THIS DESCRIBES. One articulation whose sample payload the driver rewrites while a voice sounds it:
  // `loopAddress` is the row's `spuLoop` (the PSX-ADPCM byte address the Player writes into SPU RAM), and
  // `frames` are the successive payloads the driver was MEASURED writing, precomputed as equal-length
  // PSX-ADPCM runs. The Player copies one frame per updated period; nothing retriggers, because the bytes
  // before the loop are not part of the animation (the same rule as the PWM pulse's silent attack block).
  //
  // THE DATA IS MEASURED, NEVER INVENTED. `updateHz`, `frames` and `staticFrame` come from a per-emulated-
  // frame Mesen 2 capture of the song (`tools/capture_streamed_sample.py`) baked into
  // `codec/snes/streamed_samples_generated.h` by `tools/make_streamed_sample_table.py`; a song whose payload
  // never changed in the capture gets NO entry here and keeps the static sample. Which songs were captured,
  // over how many frames, and which slots were static versus animated are printed by the capture report and
  // recorded in docs/94 section 6D4 -- never inferred from a plausible-looking sample.
  //
  // EXPORTS. The user's trade, exactly: a SNES-target `.spc` keeps the driver's own bytes -- the target's
  // unmodified driver performs the update itself, so the export writes NO animation frames and the base
  // snapshot's sample bytes stay -- while a PlayStation target has no such driver, so it writes
  // `frames[staticFrame]` as the articulation's sample. `staticFrame` is therefore the representative frame
  // the bank's own sample bytes carry, not an arbitrary index: the Player animates FROM it, and the PSX
  // writer already uses the articulation's sample bytes unchanged.
  struct StreamedSample {
    std::uint32_t startAddress = 0;  // the row's spuStart (absolute PSX byte address)
    std::uint32_t loopAddress = 0;   // the row's spuLoop: where the frames are written
    std::size_t attackBytes = 0;     // loopAddress - startAddress: bytes the animation never touches
    // HOW OFTEN THE DRIVER REWROTE THE PAYLOAD, measured in emulated frames per second (60.0988 Hz NTSC).
    // 0 means "no animation was measured for this row" and the field is not used: the streamed table never
    // carries a row with no measurement.
    double updateHz = 0.0;
    // THE FRAME THE ROW'S OWN SAMPLE BYTES ARE. The bank built the row from the snapshot's payload, and if
    // the capture saw that same payload as one of its states this is its index; the Player starts the cycle
    // there so playback and the stored sample agree at time zero.
    std::size_t staticFrame = 0;
    std::vector<std::vector<std::uint8_t>> frames;  // equal-length PSX-ADPCM runs, written from loopAddress
    // WHICH FRAME A MOMENT SELECTS. Quantised to the measured update rate first (the driver writes at frame
    // boundaries, so the frame a moment falls in is a floor, not a rounding), then the captured states are
    // played in capture order and repeat. That repetition is an approximation stated in docs/94 6D4: a
    // capture records a finite window of a driver's data, not a generator, so the Player reproduces the
    // measured SEQUENCE (the character of the noise), not the exact random stream the hardware produced.
    [[nodiscard]] std::size_t frameIndexAt(double secondsSinceStart) const noexcept {
      if (frames.empty()) return 0;
      if (!(updateHz > 0.0)) return std::min(staticFrame, frames.size() - 1);
      const double steps = std::floor(secondsSinceStart > 0.0 ? secondsSinceStart * updateHz : 0.0);
      const auto at = static_cast<std::size_t>(steps);
      return at % frames.size();
    }
  };
  // ONE ENTRY PER ANIMATED ROW. Empty for every bank that carries no measured animation -- including every
  // FF7/PSF bank and every SNES snapshot whose payloads the capture found static.
  std::vector<StreamedSample> streamedSamples;

  // WHAT THE MESEN CAPTURE MEASURED FOR THIS BANK'S SONG, when the snapshot is one of the captured
  // fixtures (`codec/snes/streamed_samples_generated.h`, docs/94 section 6D4). Set by
  // `buildSnesSpcSlotBankForImport`; empty for every bank whose snapshot was not captured. It exists so an
  // EXPORT REPORT can state the trade for the song ("N played slots measured static; no animation exists to
  // write" / "the one animated payload is the resident PWM pulse") instead of silently writing bytes, and so
  // the app can name what the capture covered. The Player does not read it.
  struct StreamedSampleCaptureSummary {
    std::string title;
    std::string game;
    std::uint32_t framesCovered = 0;
    std::uint32_t samples = 0;
    std::uint16_t playedSlots = 0;
    std::uint16_t staticPlayedSlots = 0;
    std::size_t animatedDirPayloads = 0;
    double residentPwmHz = 0.0;
    std::size_t residentPwmStates = 0;
  };
  std::optional<StreamedSampleCaptureSummary> streamedCapture;

  // =============================================================================
  // THE MULTI-ZONE STREAMED-NOISE INSTRUMENT (docs/172 section 6)
  // =============================================================================
  //
  // THE DEFECT THIS FIXES, MEASURED. The streamed-noise instrument is ONE row carrying ONE unity key
  // (the seed row's own tuning, ~71), while the songs play it across five octaves: FF5 "Musica Machina"'s
  // noise track runs keys 84 down to 21. A key 21 semitones-48 below unity asks the register for 0.0625x
  // the recorded rate, which is the user's "130 Hz sub-bass rumble": every high in the sample drops below
  // 350 Hz. The register itself is never illegal there, but a PSX/PS2 ceiling is the OPPOSITE end: a note
  // +24 semitones or more above unity would exceed the 4x-unity pitch register and clamp (or wrap, on an
  // S-DSP target).
  //
  // THE FIX IS A MULTI-SAMPLE INSTRUMENT, the plan's three pitch zones. The base row keeps its own unity
  // and serves keys 65..127 (its highest song note, key 84, asks +13..+15 st = 2.1..2.4x, under every
  // ceiling); a MID row with unity 18 below serves keys 45..64; a LOW row with unity 36 below serves keys
  // 0..44 (key 21 asks 2^(-14/12) = 0.45x instead of 0.06x -- bright hiss instead of rumble). All three
  // rows share ONE appended sample (the same `spuStart`/`spuLoop`), so the ARAM charge is one sample, the
  // Player's mid-slide zone switch is a pitch-register write only (no re-trigger, no click), and
  // `fitBankToSampleBudget` copies the shared bytes once (its "shared samples are one slot" rule).
  //
  // WHO READS THIS. The Player picks the zone row per note-on and follows slides across zone boundaries
  // (player.cpp, `noiseSplitOfTrack_`); the PSX/PS2 export bakes `0xA1 ProgramChange` events that name the
  // zone rows' programs (the FF7 driver's record table is the same multi-zone mechanism); the IT export
  // spans one IMPI keyboard table across the three samples. An SNES-target export never sees the zones:
  // the target's own driver plays the snapshot's bank, so the zone rows are a bank-building-time addition
  // only and `sourceDirSlot` stays 0xFFFF on them (they cannot be named by the SPC export's DIR mapping).
  struct NoiseKeySplit {
    std::int32_t baseArticulation = -1;  // keys 65..127: the row's own unity
    std::int32_t midArticulation = -1;   // keys 45..64:  unity 18 semitones below the base row
    std::int32_t lowArticulation = -1;   // keys 0..44:   unity 36 semitones below the base row
    std::int32_t midProgram = -1;        // the `programMap` slot naming `midArticulation` (-1: none)
    std::int32_t lowProgram = -1;        // the `programMap` slot naming `lowArticulation` (-1: none)
  };
  // ONE ENTRY PER ZONED NOISE ROW. Empty for every bank that has not had `installNoiseKeyZones` run.
  std::vector<NoiseKeySplit> noiseKeySplits;

  // The index of the NoiseKeySplit whose base, mid or low row IS this articulation, or -1.
  [[nodiscard]] int noiseSplitIndexForArticulation(std::size_t articulation) const noexcept {
    for (std::size_t i = 0; i < noiseKeySplits.size(); ++i) {
      const NoiseKeySplit& split = noiseKeySplits[i];
      if (static_cast<std::size_t>(split.baseArticulation) == articulation ||
          static_cast<std::size_t>(split.midArticulation) == articulation ||
          static_cast<std::size_t>(split.lowArticulation) == articulation) {
        return static_cast<int>(i);
      }
    }
    return -1;
  }
  // THE ZONE A NOTE PLAYS: 2 = low (note <= 44), 1 = mid (45..64), 0 = base (65 and up). The plan's
  // boundaries; a bank's own unity offset does not move them.
  [[nodiscard]] static int noiseZoneForNote(const NoiseKeySplit&, int note) noexcept {
    if (note <= 44) return 2;
    if (note <= 64) return 1;
    return 0;
  }
  // The articulation a zone selects, or -1 cast to size_t semantics when the row was never appended
  // (a split whose install was refused); callers compare against `articulations.size()`.
  [[nodiscard]] std::size_t noiseZoneArticulation(const NoiseKeySplit& split, int zone) const noexcept {
    const std::int32_t art = zone == 2 ? split.lowArticulation
                             : zone == 1 ? split.midArticulation
                                         : split.baseArticulation;
    return art >= 0 ? static_cast<std::size_t>(art) : articulations.size();
  }

  // =============================================================================
  // CHRONO TRIGGER'S PERCUSSION KIT (the driver's `$FB`/`$FC` drum mode)
  // =============================================================================
  //
  // THE MECHANISM, measured (scratch/ct/drums_probe*.py; docs/94 section 7's recorded next input). While a CT
  // track is in percussion mode the note byte selects a table entry instead of a pitch. That table is TWELVE
  // 3-byte entries at ARAM $F120 -- `[SRCN slot, key, pan]` -- because 12 is the largest note index a note
  // byte can carry (`noteIndex = byte / 14`, and only `< 12` plays a note). An entry whose SRCN is 0 is a HOLE
  // ("this index has no drum"); VGMTrans' drum kit makes no region for it, so a hole note is silence.
  //
  // The kit is PER SONG and runtime state: the .spc rips hold it live, and the CARTRIDGE holds the same
  // 36-byte records in a song-indexed array (ROM base 0x71871, stride 36, 83 records; 80 of the 82 canonical
  // snapshots agree byte for byte and the other two are one music-ID swap, see snes_auto_bank.cpp).
  //
  // HOW A DRUM REACHES A ROW. The bank appends one articulation per real entry and maps
  // `programMap[kPercussionProgramBase + drumIndex]` to it; the converter emits `0xA1 ProgramChange` with that
  // program and the note key `60 + drumIndex` for every percussion-mode note. `pitchFor(60 + k, row)` then
  // plays the drum at `entry.key` because the row's unityKey was built as
  // `sampleUnity + 60 - entry.key + k` (VGMTrans' AkaoSnesDrumKitRgn formula, with the k term moved from the
  // region key into the row so one articulation per drum can carry it). `percussionPan` overrides the track's
  // pan for that note only.
  //
  // THE PROGRAM RANGE IS RESERVED: a CT `$DC` operand is an S-DSP SRCN slot, and the S-DSP has 64 of them, so
  // 64..127 cannot be a melodic program in this driver.
  static constexpr std::int32_t kPercussionProgramBase = 64;

  // HOW MANY DRUM ROWS THIS BANK CARRIES, and where they start (the first appended row's articulation index).
  // The Player does not need them -- it resolves through the rows themselves -- but a report or a check should
  // be able to say "18 song rows + 12 drum rows" without searching for it.
  std::size_t percussionRows = 0;
  std::size_t percussionFirstRow = 0;

  // WHETHER `programMap` DESCRIBES ONE SONG OR THE WHOLE BANK -- and the interface needs to know, because it
  // decides what the instrument list is.
  //
  // FF4's map is PROPERTY OF THE BANK: a `ProgramChange` carries an FF4 sample id and always means the same
  // sample, so the entries that are not -1 ARE the bank's instruments and the list can show them all.
  //
  // FF6's map is PROPERTY OF THE SONG. `$DC ProgramChange`'s operand is written straight into SRCN, and which
  // library row that sample number is depends on the song's slot table (`ff6LibraryRowFor(song, program)`), so
  // `buildFf6BankForImport` fills the map from ONE song's table and every other entry stays -1. Listed from the
  // map, that is the user's report: "the instrument bank itself only shows what song is loaded which is not how
  // FF4 or FF7 does it" -- 15 rows of the 71 the bank actually holds. With this flag the interface lists the
  // LIBRARY instead, which is what the bank is.
  bool programMapIsPerSong = false;
  // True when `programMap` maps SOURCE-DIALECT program bytes to articulation rows (N-SPC / Suzuki / Lufia /
  // MMX2 / Konami SNES), while the AKAO playback bridge emits bank row indices directly in `0xA1`. Consumers
  // walking a bridged AKAO sequence must wrap the bank with `bankForBridgedAkao` so row indices do not collide
  // with source-dialect entries in `programMap`.
  bool programMapIsSourceDialect = false;

  [[nodiscard]] std::size_t articulationCount() const noexcept { return articulations.size(); }

  // WHICH ARTICULATION A `ProgramChange` SELECTS. One derivation, used by the Player to sound a note and
  // by the interface to name the row that sounds it, so a label cannot disagree with the audio:
  // `programMap` when it has an entry, otherwise the FF7 driver's own `program % articulationCount()`.
  // (The One-Winged Angel choir override is keyed by `sequenceId == 82` when passed; see overload below.)
  [[nodiscard]] std::size_t articulationForProgram(std::int32_t program) const noexcept;
  [[nodiscard]] std::size_t articulationForProgram(std::int32_t program,
                                                   std::uint16_t sequenceId) const noexcept;

  // The name for an articulation index, or an empty string when this bank does not carry one.
  [[nodiscard]] std::string nameForArticulation(std::size_t articulation) const;
  // The VGM Sound Sources attribution for an articulation index, or empty when the bank does not carry one.
  [[nodiscard]] std::string sourceForArticulation(std::size_t articulation) const;
  // Genesis-family banks carry their playable material as FM bytes / raw PCM
  // (`genesisPatches`, `sourcePcm`) rather than PlayStation SPU sample bytes.
  // They have articulations but no `samples` blob, and are still a real bank.
  [[nodiscard]] bool empty() const noexcept {
    return articulations.empty() || (samples.empty() && genesisPatches.empty());
  }

  // Locate the bank in a flattened PSF image. STRUCTURAL, NOT OFFSET-BASED, and that is now load
  // bearing rather than a preference: the reference's offsets and this project's own measurement of
  // them disagreed by exactly 0x800 for a whole round (the PSF frame offset), and a reader that finds
  // its sections by shape is immune to that. It looks for the destination/size header whose sample
  // section starts with the documented 16 zero bytes, then for the run of articulation records that
  // follows the samples; then, for each further section, identifies it by anchor record matching.
  // Primary articulations (0..92) are preserved without being overwritten; additional collections (such
  // as the 6 choir articulations) are assigned their own sample numbers (93..98) and mapped to
  // non-overlapping SPU RAM.
  [[nodiscard]] static std::optional<AkaoBank> find(std::span<const std::uint8_t> image);

  // Return the collection that owns the given articulation index.
  [[nodiscard]] const AkaoSampleCollection* collectionForArticulation(std::size_t index) const noexcept;

  // Copy EVERY collection's sample section into sound RAM at its own destination.
  void upload(chip::spu::Ram& ram) const noexcept;

  // The SPU pitch register for `key` on an articulation, relative to its own natural rate.
  //
  // `outputRate` IS NOT DECORATION. VxPitch is a step in SOURCE SAMPLES PER OUTPUT SAMPLE
  // (spu_rate.h), and the bank's samples are 44100 Hz ADPCM, so 0x1000 means "the sample plays at its
  // recorded rate" only when the output rate IS the chip's 44100. At 48000 a register of 0x1000 makes
  // the voice consume 48000 source samples a second instead of 44100, which plays the music
  // 48000/44100 = 1.0884x fast - +147 cents, nearly a semitone and a half sharp. So the register is
  // scaled by kSpuNativeRate/outputRate and 0x1000 means 44100 Hz at any output rate.
  //
  // The default is the native rate, so a 44100 caller is unaffected and a caller that forgets cannot
  // silently detune: it gets the hardware's own answer rather than 48000/44100 of a semitone.
  // `wrapRegister` is the SNES-target form of the 4x-unity ceiling: the S-DSP's pitch register is 14 bits,
  // so a value at or above 0x4000 wraps back to a low pitch on the hardware rather than being clamped.
  // `wrapPsxRegister` is the PSX software-driver form: Square PSX drivers (FF7/FF8/FF9/CC/PE/FFT/XG) mask
  // VxPitch with `andi ..., 0x3FFF` (modulo 0x4000) in native 44100 Hz register units before writing the SPU.
  // When both are false the historical clamp is kept. The output driver chooses; see PlayerOptions::PitchRange.
  [[nodiscard]] std::uint16_t pitchFor(int key, std::size_t articulation,
                                       unsigned outputRate = chip::spu::kSpuNativeRate,
                                       bool wrapRegister = false,
                                       bool noCeiling = false,
                                       bool wrapPsxRegister = false) const noexcept;
};

// =============================================================================
// THE SAMPLE BANK REPLACE METHOD: SNES BRR -> PSX SPU ADPCM -> AkaoBank
// =============================================================================
//
// The question this answers is the user's: "an FF4 song playing back with FF4 instruments on the FF7
// driver". The FF7 driver's bank is a byte range of SPU RAM plus 0x40-byte articulation records, so
// replacing the bank means producing those two things from a different console's samples. Nothing else
// in the player changes: `PlayerOptions::bank` is the whole interface.
//
// Three pieces did not exist in this tree and live here because `core/src/chip` owns the DECODER and
// its header is not this task's to extend:
//
//   1. `decodeBrr`  - the SNES S-DSP's 9-byte BRR blocks to 16-bit PCM. A faithful port of
//      tools/snes_sample_extract.py::decode_brr_stream, filter for filter and shift for shift,
//      because a port that is merely "close" drifts over a 16,000-sample instrument. The port was
//      checked against the Python sample for sample on all 22 FF4 instruments and the 7 resident
//      boot samples (tests/akao_bank_collections.cpp carries the digests).
//   2. `encodeSpuAdpcm` - the INVERSE of chip/spu_adpcm.h, which only decodes. Per block it searches
//      all five filters against all thirteen usable shifts and keeps the pair with the lowest
//      squared error, measured through the decoder's own arithmetic (split-product predictor,
//      clamped history), so the number it minimizes is the error the hardware will actually have.
//   3. `resamplePcm` - 32000 Hz (S-DSP) to 44100 Hz (SPU). Blackman-windowed sinc, 16 taps, unity DC
//      gain, loop-aware reads, and the loop point snapped to a 28-sample block boundary because the
//      SPU's repeat address is a block address in this project's model. The pitch consequence of
//      that snap is reported per sample (`loopLengthErrorCents`) rather than hidden.
//
// WHAT IS MEASURED, NOT ASSERTED: every encoded sample carries its signal-to-noise ratio in dB,
// computed by decoding the produced blocks back with chip::spu::decodeBlock and comparing against the
// PCM that went in. `Ff4BankRow::snrDb` is that number and the test fails below a floor that the
// measured figures justify.

// One decoded BRR stream. `pcm` stops at the block carrying the end flag, exactly as the hardware
// does; a stream with no end block decodes to the end of the input.
struct BrrStream {
  std::vector<std::int16_t> pcm;
  std::size_t blocks = 0;   // blocks decoded, including the end-flagged one
  bool ended = false;       // an end-flagged block was reached
  // THE LOOP IS THE END BLOCK'S BIT 1, NOT "ANY BLOCK'S BIT 1". Measured on FF4's own data: ten of
  // the twenty-two instruments carry bit 1 on EVERY block and the other twelve on none, so a decoder
  // that latched the first loop flag would report a loop for every sample and be unable to tell the
  // one-shots apart. The hardware reads bit 1 in the end block only, and so does this.
  bool looped = false;
};

// Decode BRR blocks (9 bytes each, 16 samples each). Shifts above 12 behave as the S-DSP's documented
// substitution: `(nibble >> 1) << 12`.
[[nodiscard]] BrrStream decodeBrr(std::span<const std::uint8_t> brr) noexcept;

// =============================================================================
// THE OTHER DIRECTION: PCM -> BRR, the half a PS1 -> SNES transcode needs
// =============================================================================
//
// `encodeBrr` is the INVERSE of `decodeBrr` above, and it is NOT the PSX encoder: `encodeSpuAdpcm` writes
// 16-byte PSX blocks (shift and filter in byte 0, 28 samples, flags in byte 1), while this writes the
// S-DSP's 9-byte blocks (range in bits 7-4 of byte 0, filter in bits 3-2, the two flags in bits 1-0,
// then 16 four-bit samples, high nibble first). A PS1 -> SNES export needs exactly this direction: the
// source bank is SPU ADPCM and the target hardware reads BRR.
//
// WHY A SEARCH RATHER THAN A FORMULA: a BRR block carries ONE range (0..12) and ONE filter (0..3) for all
// sixteen samples, and the decoder's predictor is recursive on its own CLAMPED output, so the pair that
// minimizes the error a listener hears is not computable in closed form. Per block this searches all
// 4 x 13 pairs, quantizes each sample to the nearest nibble against that pair's predictor output, and
// keeps the pair with the lowest squared error MEASURED THROUGH THE DECODER'S ARITHMETIC: the predictor is
// `brrPredict` in the .cpp, the same function `decodeBrr` calls, so the error minimized here is the error
// the decoder will actually produce. (The same construction as `encodeSpuAdpcm`'s search; the two differ
// only in block layout and in which decoder they model.)
//
// THE ROUND TRIP IS THE MEASUREMENT: `snrDb` is computed by running the produced blocks back through
// `decodeBrr` and comparing against the zero-padded input. A change that made the encoder look better
// against the source while decoding worse could not pass the test that reads it. Silence round-trips
// exactly and reports the 100 dB convention the other measurements in this file use; an EMPTY input is
// the only case with no measurement (there is nothing to decode) and reports 0.
//
// THE LOOP IS SNAPPED AND REPORTED, not silently moved. A repeat address is a block address, so a
// requested loop start is clamped into the sample and rounded DOWN to 16 samples; `loopLengthErrorCents`
// is the pitch consequence of that snap (1200*log2(ideal/actual) over the loop bodies, both measured in
// the ENCODED domain so end padding cannot masquerade as loop error). WHAT THIS DOES NOT DO: no
// resampling (the caller runs `resamplePcm` first - the target plays 32 kHz), no loop-seam warm-up copy
// (that is a bank-builder decision; see the FF4 builder's measurement of the predictor history entering
// the loop), and no lookahead across block boundaries - the search is greedy per block, which is what
// "closed-loop" means here.
struct BrrEncodeResult {
  std::vector<std::uint8_t> blocks;   // 9 bytes per block; 16 samples per block
  std::size_t sourceSamples = 0;      // PCM samples handed in
  std::size_t encodedSamples = 0;     // blocks.size()/9*16 - the input zero-padded to whole blocks
  std::size_t loopBlock = 0;          // block index carrying the loop-start flag (0 for a one-shot)
  std::size_t loopSample = 0;         // snapped loop start in samples (loopBlock*16)
  bool looped = false;
  double snrDb = 0.0;                 // measured by decoding the result with decodeBrr
  double loopLengthErrorCents = 0.0;  // pitch consequence of the 16-sample snap; 0 for a one-shot
};

// Encode 32000 Hz PCM to BRR. `pcm` is zero-padded to a whole 16-sample block. For a looped stream the
// final block carries Loop|End (flags 0x03) and the block at `loopBlock` carries Loop (0x02); a one-shot's
// final block carries End (0x01) and no Loop bit anywhere. `loopStartSample` is clamped into the input and
// rounded DOWN to a block boundary; a negative value means "the start" when `looped` (and is ignored for a
// one-shot). An empty input produces no blocks and reports `looped == false`, because no block exists to
// carry either flag.
[[nodiscard]] BrrEncodeResult encodeBrr(std::span<const std::int16_t> pcm,
                                        std::int64_t loopStartSample = -1,
                                        bool looped = false);

// The result of encoding one PCM buffer, with the per-block decisions kept so a caller can report
// which filters the search chose instead of guessing.
struct AdpcmBlockInfo {
  std::uint8_t shift = 0;
  std::uint8_t filter = 0;
  double squaredError = 0.0;  // sum over the block's 28 samples, measured through the decoder
};

struct AdpcmStream {
  std::vector<std::uint8_t> blocks;  // 16 bytes each
  std::vector<AdpcmBlockInfo> info;
  std::size_t sourceSamples = 0;   // samples handed in
  std::size_t codedSamples = 0;    // info.size() * 28
  std::size_t loopBlock = 0;       // block carrying the Loop-Start flag
  bool looped = false;             // the final block carries End|Repeat
};

// Encode PCM to SPU ADPCM. `pcm` is zero-padded up to a whole 28-sample block. `loopStartSample` is
// the loop point in source samples, or -1 for a one-shot; it is rounded DOWN to a block boundary and
// the block carrying it is flagged Loop-Start, while the final block is flagged End|Repeat for a
// looped stream and End|Mute for a one-shot.
[[nodiscard]] AdpcmStream encodeSpuAdpcm(std::span<const std::int16_t> pcm,
                                         std::int64_t loopStartSample = -1);

// Decode a whole encoded stream with the real decoder, ignoring loop flags: the round-trip half of the
// measurement above. Returns `blocks.size() / 16 * 28` samples.
[[nodiscard]] std::vector<std::int16_t> decodeSpuAdpcm(std::span<const std::uint8_t> blocks);

// Resample PCM. `loopStart`/`looped` make the reads wrap inside the loop so the seam is continuous; a
// one-shot clamps at both edges. The output is padded to a whole 28-sample block, and for a looped
// sample the padding is the loop's own continuation rather than silence.
[[nodiscard]] std::vector<std::int16_t> resamplePcm(std::span<const std::int16_t> pcm, double fromRate,
                                                    double toRate, std::int64_t loopStart = -1,
                                                    bool looped = false);

// One instrument of an FF4-derived bank, with the figures the build actually measured.
struct Ff4BankRow {
  int sampleId = 0;    // the ROM's 1-based instrument id
  std::string name;    // suggested name, from tools/snes_sample_extract.py's table
  std::size_t brrBytes = 0;
  std::size_t sourceSamples = 0;  // decoded at 32000 Hz
  std::size_t sourceLoopSample = 0;  // loop point in 32000 Hz samples; == sourceSamples if one-shot
  // HOW MANY TIMES THE ROM'S LOOP BODY WAS REPEATED IN THE ENCODED SAMPLE, for a loop short enough that
  // the PSX block grid would otherwise quantise its duration audibly. 1 = the ROM's own loop, unchanged.
  // The loop's START is untouched; the repeat only lengthens the loop's body, which is the same periodic
  // material, so the sustained waveform and its pitch are unchanged while the grid error falls as 1/N.
  std::size_t loopRepeats = 1;
  std::size_t spuSamples = 0;     // 28 * blocks at 44100 Hz
  std::uint32_t spuStart = 0;     // absolute SPU byte address
  std::uint32_t spuLoop = 0;      // absolute SPU byte address
  bool looped = false;
  double snrDb = 0.0;             // encoder round trip, measured through the decoder
  double worstError = 0.0;        // max |decoded - source| over that round trip, in LSB
  double loopLengthErrorCents = 0.0;  // the block snap's pitch consequence; 0 for a one-shot
  // THE PITCH REGISTER'S CORRECTION FOR THAT, in cents, applied to the ARTICULATION's `fineTuneCents`
  // (and deliberately NOT to `fineTuneCents` above, which stays the instrument's own tuning byte).
  // A PSX repeat address is a block address, so an encoded loop is a whole number of 28-sample blocks;
  // a looped tone's pitch is `periods / loopDuration`, so the residual length error IS a pitch error.
  // This field is `-round(loopLengthErrorCents)`.
  //
  // IT IS NOW A FEW CENTS RATHER THAN A FEW SEMITONES, because `loopRepeats` above lengthens short loops
  // first (see `chooseLoopRepeats` in the .cpp for why the register alone was not enough: it retunes the
  // attack too, and on FF4's short wavetables the attack is 90 % of the sample).
  int loopPitchCorrectionCents = 0;
  // 69: `ff4Tuning` overwrites this with `69 - coarse` from the cartridge's tuning byte (VGMTrans'
  // law), which is the anchor the SPC oracle agrees with. A 72 default here measured the whole
  // soundtrack 2.96 semitones flat.
  int unityKey = 69;
  int fineTuneCents = 0;
  // THE BRR DECODE ITSELF, kept rather than discarded because it is the only way to check this
  // decoder against an independent one sample for sample (tools/snes_sample_extract.py). It is 32 kHz
  // PCM and nothing in the render path reads it.
  std::vector<std::int16_t> brrPcm;
};

// The FF4 bank, the rows that describe it, and why it failed if it did. `error` empty means ok().
struct Ff4Bank {
  AkaoBank bank;
  std::vector<Ff4BankRow> rows;
  std::string error;
  // Aggregate over every row, weighted by coded samples: the one number to quote for the encoder.
  double snrDb = 0.0;
  [[nodiscard]] bool ok() const noexcept { return error.empty() && !bank.articulations.empty(); }
};

// Build a bank from an FF4 ROM's instrument sample table. `spc`, when non-empty, must be a 66,152-byte
// SPC snapshot: the bank is then restricted to the samples that snapshot actually had loaded (found by
// searching ARAM for each instrument's bytes), which is the exact per-song subset docs/24 section 1.3
// describes. An empty `spc` builds the full 22-instrument bank.
[[nodiscard]] Ff4Bank buildFf4Bank(std::span<const std::uint8_t> rom,
                                   std::span<const std::uint8_t> spc);

// The FF4 envelope's release, measured rather than described: key a voice on with the FF4 ADSR fields
// and return the milliseconds until the level falls below -60 dB (0.1% of full scale). `fields` is the
// eight-byte form; the returned figure is what the SPU model in chip/spu_adsr.h actually does with
// them, which is the only claim worth making about a release rate.
[[nodiscard]] double ff4ReleaseToSilenceMs(unsigned sampleRate = chip::spu::kSpuNativeRate) noexcept;

// THE SAME MEASUREMENT FOR A GIVEN RELEASE RATE, so the rate can be CHOSEN by measurement rather than
// assumed. The two chips' scales run in OPPOSITE directions - a higher S-DSP GAIN rate is a faster
// decrease, a higher PSX release rate is a slower one - which `psxReleaseRateForGainRate` must account
// for; see the definition for the numbers this returns.
[[nodiscard]] double ff4ReleaseToSilenceMs(unsigned sampleRate, unsigned releaseRate) noexcept;

// THE S-DSP GAIN DECAY LAW, MEASURED, in milliseconds to -60 dB for a GAIN rate 0..31 (docs/24 section 12,
// scratch/mesen_verify_report.md section 3a: rate 3 = 71.6 s, 13 = 7.07 s, 15 = 4.42 s, 17 = 2.44 s,
// 31 ~ 0.10 s, rate 0 holds). INFINITY for rate 0, which is a hold rather than a very slow decay, so an
// argmin over it cannot pick a field by tie-break.
[[nodiscard]] double ff4GainDecayToSilenceMs(unsigned gainRate) noexcept;

// THE SAME MEASUREMENT FOR A PSX DECAY FIELD (0..15): key a voice on with the FF4 fields, the decay field
// set to `decayRate` and sustain level 0 - which is what `0xB0 {field, 0}` means - and return the segment's
// own time scaled to -60 dB through the exponential law. The decay stops at the sustain floor (0x800,
// -24 dB), so the scaling is how the number becomes comparable with the GAIN law; the model measurement
// itself is whatever chip/spu_adsr.cpp does with the register. tests/akao_bank_collections.cpp sweeps every
// field, prints the table, and asserts the converter's mapping is the argmin of it.
[[nodiscard]] double ff4DecayToSilenceMs(unsigned sampleRate, unsigned decayRate) noexcept;

// The eight ADSR fields an FF4 instrument maps to. Exposed so the test can assert the mapping instead
// of trusting the builder that writes it.
[[nodiscard]] std::array<std::uint8_t, 8> ff4AdsrFields() noexcept;

// The calibrated eight ADSR fields for a specific FF4 instrument (1..22), derived from its canonical
// S-DSP GAIN envelope. Written into the sample bank articulation records for both playback and PSF export.
[[nodiscard]] std::array<std::uint8_t, 8> ff4InstrumentAdsrFields(int instrumentId) noexcept;

// THE CANONICAL GAIN RATE OF AN FF4 INSTRUMENT (1..22), measured on hardware in docs/45 §3: strings and harp 3;
// guit, piano and cuica 17; flute, dbass and crash 13; bpianostr 10; every other FF4 instrument 0 (a HOLD).
// The rate is the S-DSP GAIN exponential-decrease rate the driver writes at note-on (`$02E1+X`, docs/45 §4.1).
//
// IT IS A FIXED PROPERTY OF THE GAME'S INSTRUMENT BANK, NOT A SONG SETTING. The routine that loads the initial
// `$02E1` values has not been located (docs/27 §2/§5), so no stream command can author it per instrument and
// no writer can re-emit an edited value per instrument; the FF4 bank carries the measured rate so the interface
// can SHOW it, and nothing edits it. Ids outside 1..22 answer 0, which is also the hold value - a caller that
// must tell "unknown" from "hold" checks the id itself (the bank's `AkaoArticulation::gainRate` is 0xFF for
// unknown). The case groups here are the same instrument groups `ff4InstrumentAdsrFields` uses; a test pins
// that they cannot drift apart.
[[nodiscard]] unsigned ff4InstrumentGainRate(int instrumentId) noexcept;

// THE -60 dB TIME OF A GAIN RATE, in milliseconds, AS THE APP RENDERS IT: `ff4GainDecayToSilenceMs`, the
// theoretical chip law (256 periods of 32 kHz; tau*ln(1000)). INFINITY for rate 0 (a HOLD). This is the number
// the codec's own decay model uses, so the interface and the audio cannot quote different laws. (docs/45 §2
// also records a hardware measurement of the same law whose figures sit lower because the 11-bit envelope
// quantises to zero below about -42 dB; the two are different facts and the readout names this one as the
// chip law.)
[[nodiscard]] double ff4GainRateChipLawSilenceMs(unsigned gainRate) noexcept;

// AN S-DSP (ADSR1, ADSR2) PAIR AS THIS PROJECT'S EIGHT-FIELD ENVELOPE DESCRIPTOR, through docs/46's
// tables. The S-DSP field order is documented and measured (docs/46 section 2.1): AR = ADSR1 bits 3-0,
// DR = ADSR1 bits 6-4 (bit 7 is the ADSR/GAIN mode select), SL = ADSR2 bits 7-5, SR = ADSR2 bits 4-0.
// Exposed because the Chrono Trigger slot bank writes its rows from the cartridge's own per-program table
// (ARAM `$1F80 + 2*program`) with it, so the row envelope is the same one the `$DC` cues carry.
[[nodiscard]] std::array<std::uint8_t, 8> akaoSnesEnvelopeFor(std::uint8_t adsr1,
                                                             std::uint8_t adsr2) noexcept;

// Read a whole file into memory. False when the file cannot be read.
[[nodiscard]] bool readFileBytes(const std::string& path, std::vector<std::uint8_t>& out);

// Read a whole file into memory from a NATIVE path. The std::string overload above opens through the
// narrow C library path, which on Windows converts through the process ANSI code page and therefore
// cannot open a file whose name is not representable there (a Japanese song title on a Western machine,
// an emoji folder anywhere). A caller that already holds a `std::filesystem::path` - every caller that
// got the name from a Qt picker or the folder list - must pass it here instead.
[[nodiscard]] bool readFileBytes(const std::filesystem::path& path, std::vector<std::uint8_t>& out);

// =============================================================================
// THE BANK AN FF4 IMPORT PLAYS THROUGH
// =============================================================================
//
// This is the one call the import path needs, and it exists so the user's "Replace Soundbank" button is
// one line rather than a paragraph:
//
//     if (replaceBank) bank = akseq::play::buildFf4BankForImport(romBytes, spcBytes);
//     playback.load(seq, image, 0.0, 0.0, &error, bank);
//
// WHAT REPLACING MEANS, AND WHAT IT DOES NOT. The FF7 bank is not "merged with" the FF4 one: the caller
// stops asking for the FF7 bank at all (`Playback::load` skips `AkaoBank::find` when an override is
// supplied), so nothing from the FF7 image is ever uploaded and every voice's address resolves inside the
// FF4 section. `AkaoBank::upload` copies whole sections into SPU RAM, so if a caller DID upload both, the
// later one would own the bytes they share - which is why the replacement is done by omission at the call
// site rather than by hoping two destinations do not collide.
//
// THE HONEST LIMIT, said here because someone will try it: `Player::resolveProgram` is
// `program % articulationCount()` for a bank with no program map. That rule is the FF7 driver's and is
// right for the FF7 bank. It is WRONG for an FF4 bank, and this comment used to claim the opposite -
// "an FF4 sequence selects programs 0x40+n and those are exactly the FF4 instrument slots in order" -
// which was never true of the path that actually ran: the converter emitted an FF7 program, not 0x40+n,
// and even the sample id it should have emitted is 1-based against a 0-based list. `buildFf4Bank` now
// fills `AkaoBank::programMap` (FF4 sample id -> articulation index) so the FF4 bank selects the sample
// the FF4 driver selected, whatever order the list is in. Any OTHER song playing through this bank is
// still a modulo fold of its whole program range onto 22 (or 4) articulations, which is not a curated
// instrument set and is not claimed to be one.
//
// `spc` is the song's own snapshot when the caller has one: the bank is then restricted to the samples
// that snapshot had loaded, which is the exact per-song subset (see `buildFf4Bank`). Empty means the
// whole ROM set.
//
// `detail`, when given, receives one printable line: the articulation count and the measured encoder SNR
// on success, or the reason on failure. A null return always means failure and always sets it.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildFf4BankForImport(
    std::span<const std::uint8_t> rom, std::span<const std::uint8_t> spc = {},
    std::string* detail = nullptr);

// THE BANK AN INDIVIDUAL FF4 `.spc` PLAYS THROUGH. An FF4 snapshot is one loaded song: the driver's
// runtime (start, loop) record table at ARAM $1F00 is its loaded sample set, in PROGRAM-SLOT ORDER. This
// reads that table, decodes each BRR stream from the snapshot's own ARAM, transcodes it with the same
// pipeline the auto bank uses, and maps program `0x40 + k` to the record-k articulation -- which is the
// program number `decodeSpcToFf7` emits when the song's ROM sample manifest is not available.
// Returns null with `detail` set when the snapshot has no usable record table or no sample transcodes.
//
// WHY IT IS NEEDED. `buildFf4BankForImport` reads its sample table from the cartridge; a lone `.spc` has
// no cartridge, and the DSP `DIR` table at ARAM $1E00 lists only the seven resident boot samples (docs/24
// section 1.3), so it cannot enumerate the song's instruments either. The driver's own record table CAN:
// sixteen 4-byte records (u16 LE start address, u16 LE loop address) terminated by a record whose start is
// `0xFFFF`, measured on The Prelude as `(3000,3000) (5331,534C) (6AD1,6C42) (5FC7,6582) (72CC,72CC)
// (47A0,4911)`. A record with `loop == start` is a one-shot; `loop > start` is a loop at `loop - start`
// BYTES into the BRR stream (a whole number of 9-byte blocks).
//
// WHAT IS READ FROM THE SNAPSHOT AND WHAT IS NOT. The song's ROM sample manifest and the ROM's name
// table are cartridge data, so the record index is the whole mapping evidence -- `program 0x40+k selects
// loaded record k` -- and every row keeps the `Sample NN` placeholder. THE TUNING, THOUGH, IS IN THE
// FILE: the driver's ProgramChange reads one byte per slot from ARAM `$FF40 + slot` (`$0F13`), and the
// song's loaded values are snapshot state, so record k reads its own byte and folds it into
// `unityKey`/`fineTuneCents` through `ff4TuningByteToUnity` (2026-10-26: before this, Fight 1's lead slot
// `$E3` played -2.08 semitones flat -- the user's "SPCs are playing out of tune"). `programMapIsPerSong`
// is true: the map is this snapshot's song.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildFf4SpcBankForImport(
    std::span<const std::uint8_t> spc, std::string* detail = nullptr);

// THE FF4 TUNING-BYTE LAW, shared with the snapshot bank: the driver reads one byte per slot from ARAM
// `$FF40 + slot` at every ProgramChange (`$0F13`: `MOV A,!$FF00+Y` with Y = the `0xDB` operand), and that
// page is snapshot data - which is what tunes a lone `.spc` without its cartridge. Byte < 0x80 scales the
// pitch up by `1 + b/256`, byte >= 0x80 divides by 256 (the measured `docs/24` values: 00/01/02/E3/FF).
// `unityKey` moves by whole semitones and `fineTuneCents` carries the fraction; both are in/out.
void ff4TuningByteToUnity(std::uint8_t tuningByte, int& unityKey, int& fineTuneCents) noexcept;

// ---- THE FF5 BANK, and what it actually does to the samples ----------------------------------------
//
// The cartridge holds FF5's samples as BRR at 32 kHz; the PlayStation SPU plays 44.1 kHz SPU-ADPCM. So this
// bank is a TRANSCODE, exactly as FF4's is: every library row is decoded from the ROM's BRR
// (`decodeBrr`), RESAMPLED 32000 -> 44100 with the loop-aware sinc (`resamplePcm`), and RE-ENCODED to SPU
// ADPCM (`encodeSpuAdpcm`) -- which is why `chooseLoopRepeats` is used here too, and why the PSX block grid
// can move a loop start and detune a short loop. The bank's own report line states the measured count, e.g.
// "resampled 15 of 40 sample(s) from 32000 Hz to 44100 Hz" (`lead_census bank`, scratch/lead).
//
// THIS BLOCK USED TO CLAIM THE OPPOSITE -- "THE FF5 BANK ENCODES NOTHING ... the bytes are copied
// verbatim", "NO RESAMPLING, so no loop can be detuned by a ratio that is not 1", "EVERY LOOP IS ALREADY
// BLOCK-ALIGNED ... all 60 loop offsets are whole multiples of 9 bytes". All three were false against the
// code below them, and the falsehood reached the user: the import report printed a hard-coded "resampled 0
// (FF5's samples are already at the DSP's rate)". The loop offsets ARE whole BRR blocks in the library
// (`loopOffset % 9 == 0`, which is a fact about the SOURCE), but the loop that reaches the SPU is snapped
// to a whole number of 28-sample PSX blocks by `(outLoop + 14) / 28`, so its LENGTH can be wrong by up to
// half a block. That residual is measured per sample as `loopErrorCents` and folded into the articulation's
// `fineTuneCents`; it is a pitch correction, not a click correction, and the seam itself is not touched by
// it. See docs/44's round record for the loop-seam measurement.
//
// The bank is assembled from `ff5_sample_library_generated.h`, which is sourced FROM THE ROM: one
// articulation per unique sample, in library order. `programMap` maps an FF5 program (its sample slot) to
// the articulation that holds that sample, reached through the recorded slot table, because a song's slot
// number is not the library's index.
//
// `spc`, when the caller has the song's snapshot, and `songTitle` when it names a ROM song, currently
// RESTRICT the bank to the samples that song had loaded -- the same per-song subset rule
// `buildFf4BankForImport` follows. The user's requirement is the opposite for the ROM import: the ENTIRE
// GAME's sample library must be imported, not the opened song's subset (measured before the change:
// 10-15 articulations per FF5 song against a 40-row library, `lead_census bank`). The restriction is being
// removed in the FF5 work; this comment must be re-read against the code after it lands.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildFf5BankForImport(
    std::span<const std::uint8_t> rom, std::span<const std::uint8_t> spc = {},
    std::string* detail = nullptr, const char* songTitle = nullptr);

// ---- ONE CALL FOR ANY SNES DRIVER, keyed by the id the import registry assigns ---------------------
//
// WHY THIS IS HERE AND NOT A MEMBER OF `codec::snes::SnesImportDriver`. A driver's bank answers "give me a
// playable bank for this song" and both games answer it, so it looks like a member of that interface. It
// cannot be one: the bank type is THIS header's, and `play` already depends on `codec`, so naming
// `AkaoBank` there would make the dependency mutual to save one branch.
//
// So the dispatch is keyed by driver id instead, and the caller makes ONE call without branching on the
// game -- which is the whole point the member would have served. **`driverId` is validated**: an unknown id
// returns null with `detail` set rather than silently building some other game's bank, because a bank built
// by the wrong driver plays wrong samples and looks like success.
//
// `songTitle` is needed only by FF5, whose per-song bank is restricted through the recorded slot table keyed
// by snapshot ordinal. FF4 ignores it.
[[nodiscard]] std::shared_ptr<const AkaoBank> akaoSnesBankForImport(
    std::string_view driverId, std::span<const std::uint8_t> rom, std::span<const std::uint8_t> spc = {},
    const char* songTitle = nullptr, std::string* detail = nullptr);

// ---- THE BANK FOR A GAME THIS BUILD HAS NO LIBRARY FOR --------------------------------------------
//
// THE USER'S REQUEST, verbatim: *"if a game is imported but there's no instrument.json for it, that it should
// just replace the sample and the instrument libraries with its own samples and make instruments from it
// automatically"*, and on the limits: *"we just won't be able to auto-detect instruments because unknown games
// won't have instrument.jsons. In those instances, just list the samples like they are in the
// samples/instruments and keep the destination samples listed so users can manually assign if they wish"*.
//
// The three per-game builders above all REFUSE an image they were not built for -- which is right, and is why
// a foreign V4 image (Chrono Trigger is the fixture) imported its songs and played none of its samples. This
// builder has no per-game knowledge at all: it finds the image's packed BRR sample records by structure
// (`codec::snes::extractSnesBrrBankFromRom`, or the DSP directory for a `.spc`), transcodes each to SPU-ADPCM,
// and makes ONE INSTRUMENT PER SAMPLE named `Sample NN`. Those are the rows the instrument list and the sample
// list show, because `InstrumentPanel::setBank` rebuilds its model from the loaded bank.
//
// WHAT IT DELIBERATELY DOES NOT DO: no program -> sample map, because the operand of `$DC ProgramChange` is an
// SRCN whose meaning the game's loader assigns at run time (docs/49 section 14.5ao measured that this is not
// stored in FF6's cartridge; a foreign game offers this build no snapshot), and no per-sample tuning or
// envelope, which are the same runtime state. It says all of that in `detail` rather than presenting a guess
// as data. The mapping modal is unchanged and still lists the song's programs against the FF7 catalogue, so a
// user can assign by hand -- which is exactly what was asked for.
//
// `rom` is the cartridge when one is open; `spc` the snapshot when the import is a `.spc`. Neither is required
// to be the other: a ROM import passes only `rom`, and the Open modal's `.spc` path passes only `spc`.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildSnesAutoBankForImport(
    std::span<const std::uint8_t> rom, std::span<const std::uint8_t> spc = {},
    std::string* detail = nullptr);

// =================================================================================================
// THE RESIDENT SOUND-EFFECT BANK (docs/127 section 8, 2026-10-22)
// =================================================================================================
//
// AN SNES AKAO EFFECT PLAYS FROM THE DRIVER'S RESIDENT (boot-loaded) SAMPLES, and its programs ARE those
// DIR slots: FF6's `$DC ProgramChange n` writes n straight into SRCN (docs/49 section 10A); FF4's and
// FF5's effect streams select the resident sample the same way. The music builders cannot serve that -
// FF4's enumerates the 22 instrument ids (the boot FX are ids 100..106), FF5's fills a program map only
// from a song snapshot, FF6's refuses a title that is not one of the 77 songs - which is why the Effects
// tab played notes through FF7 samples (measured 2026-10-22 before this function existed).
//
// Rows = the game's resident SFX samples; `programMap[slot] = row` for slots 0..7. The row sets are the
// measured resident blocks in docs/127: FF4's boot DIR + payload (6 rows: the 7th DIR slot has no
// END-flagged BRR block, so it is excluded rather than decoded as garbage), FF5's eight runtime slots
// 0-7, and FF6's library rows 0-7 (the eight DIR slots 0-7). Null + `detail` when the image does not
// carry them; never a fabricated bank.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildSnesResidentSfxBankForImport(
    std::string_view driverId, std::span<const std::uint8_t> rom, std::string* detail = nullptr);

// THE SLOT-KEYED FORM OF THE SAME BANK, FOR A `.spc` WHOSE SONGS ADDRESS SAMPLES BY SRCN SLOT.
//
// Why the auto bank above is not enough for a Chrono Trigger (or FF6) snapshot: `$DC ProgramChange`'s
// operand IS the S-DSP's sample slot, and the snapshot's DIR page says which sample each slot holds
// (docs/94 measured CT's 102 to use slots 32..36, with 32..39 loaded in a packed chain). The auto bank
// orders its articulations by ARAM ADDRESS, so articulation index != slot; `Player` would then sound a
// different sample than the sequence names. This builder keeps the parent's transcoded bytes and tuning
// work and adds the one fact the snapshot can prove: PROGRAM == SLOT.
//
// It also applies the game's OWN per-slot tuning when it can be read: FF6-class V4 drivers load
// `tuning[slot]` from a two-byte table and the pitch law is the format's (`snesTuningKeyForWord`,
// base key 69). Chrono Trigger's table lives at ARAM `$1F00` and is reached through its own loader
// immediate, which `codec::snes::probeFf6SpcAram` reports (`Ff6AramProbe::tuningTableAram`). When that
// address is 0 the parent's default unity key is kept and the detail says so.
//
// Returns null when the snapshot has no samples with known DIR slots; `detail` always says why.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildSnesSpcSlotBankForImport(
    std::span<const std::uint8_t> spc, std::string* detail = nullptr);

// THE N-SPC BANK, from a decoded snapshot (docs/132 sections 2.5 and 4).
//
// One row per instrument slot the song's programs reach: melodic rows for the sorted logical
// programs (`NinSpcSong::programMap`'s order), then one row per real percussion slot. The tuning
// comes from the instrument table's own pitch bytes (the VGMTrans `calculatePitchTuning` law, with
// the 14-bit pitch-register wrap), the envelope from the slot's ADSR1/ADSR2 pair, the PCM from the
// snapshot's DIR entry through the same transcode pipeline every SNES bank uses. The bank carries
// NO `programMap` on purpose: the playback bridge emits articulation indices directly, and an
// articulation index resolves to itself through the FF7 modulo.
//
// `song` must be the decode OF `spc` — the rows are built from the tables the decode read.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildNinSpcBankForImport(
    std::span<const std::uint8_t> spc, const codec::snes::NinSpcSong& song,
    std::string* detail = nullptr);

// THE ROWS THE BANK ACTUALLY APPENDED, per logical program and per percussion slot. The decode's
// `NinSpcSong::programMap`/`slotToArticulation` assume every instrument slot decodes; a slot whose
// DIR entry does not bound a real sample is SKIPPED, and everything after it would shift onto the
// wrong row (measured: the user heard "samples are bad but sequence is sounding good"). A caller
// that bridges playback passes this to `buildNinSpcBankForImport` and points the bridge at THESE.
struct NinSpcBankMaps {
  std::vector<std::int32_t> programMap;          // logical program -> articulation (-1 = none)
  std::vector<std::int32_t> slotToArticulation;  // percussion slot -> articulation (-1 = none)
};

// The same builder, handing back the true row maps.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildNinSpcBankForImport(
    std::span<const std::uint8_t> spc, const codec::snes::NinSpcSong& song,
    NinSpcBankMaps* mapsOut, std::string* detail = nullptr);

// THE SUZUKI BANK, from a decoded snapshot (docs/134 sections 4 and 7).
//
// One articulation per VALID melodic program (0..0x7F, the probe's tables — SRCN, the ADSR
// pair, tuning fine@+0 / coarse@+1 per VGMTrans `SuzukiSnesInstr.cpp`, unity key 69 - coarse),
// then one row per drum-kit entry (key 60 + noteIndex, unity (69 - coarse + 60) -
// entryUnityKey + noteIndex, pan when the entry's pan byte < 0x80). The PCM comes from the
// snapshot's DIR entry through the same transcode pipeline every SNES bank uses. Like the
// N-SPC bank it carries NO `programMap` on purpose: the playback bridge emits articulation
// indices directly, and an index below the row count resolves to itself through the FF7
// modulo.
//
// `song` must be the decode OF `spc` — the rows are built from the tables the decode read.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildSuzukiSpcBankForImport(
    std::span<const std::uint8_t> spc, const codec::snes::SuzukiSong& song,
    std::string* detail = nullptr);

// THE ROWS THE BANK ACTUALLY APPENDED: program 0..0x7F -> articulation (-1 = none), and kit
// note index 0..127 -> articulation (-1 = none). The decode's instrument `valid` flags and the
// kit list assume the tables read cleanly; a row whose DIR entry does not bound a real sample
// is SKIPPED by the builder, and the bridge must follow THESE maps or every later program
// sounds the wrong row (the measured N-SPC defect this struct exists for).
struct SuzukiBankMaps {
  std::vector<std::int32_t> programMap;  // program -> articulation (-1 = none)
  std::vector<std::int32_t> kitRow;      // kit note index -> articulation (-1 = none)
  // THE MEASURED PERCUSSION STATE (docs/134 follow-up, 2026-11-07). The driver's runtime kit
  // entry is FOUR bytes [program, key, volume, pan] in zero page (SD3 base $75, SMRPG $6A),
  // and its percussion handler applies EVERY field per hit: the program (with the full
  // instrument-table reload), the pitch key the drum sounds at, the volume, and the pan
  // (0..255, $80 = center) which REPLACES the track's pan until the next pan event. A kit
  // entry therefore REUSES the program's own melodic row (kitRow -> programMap[program]; no
  // duplicated sample rows) and carries its state here for the bridge:
  std::vector<std::int32_t> kitKey;      // note index -> the pitch key the drum sounds at
  std::vector<std::int32_t> kitVolume;   // note index -> the entry's volume byte
  std::vector<std::int32_t> kitPan;      // note index -> entry pan >> 1 (model 0..127, 64 center)
  // The volume-table byte the driver loads with every program change (its $DE handler fetches
  // volume/ADSR/tuning for the new program; the volume multiplies the track's volume in the
  // DSP write). The bridge carries it as the model's expression so the two-volume product law
  // survives intact.
  std::vector<std::int32_t> programVolume;  // program -> volume-table byte (-1 = unknown)
};

// The same builder, handing back the true row maps.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildSuzukiSpcBankForImport(
    std::span<const std::uint8_t> spc, const codec::snes::SuzukiSong& song,
    SuzukiBankMaps* mapsOut, std::string* detail = nullptr);

struct LufiaBankMaps {
  std::vector<std::int32_t> programMap;  // prog -> articulation index (-1 = none)
  std::vector<std::int32_t> percRow;     // percussion table index -> articulation index (-1 = none)
};

[[nodiscard]] std::shared_ptr<const AkaoBank> buildLufiaSpcBankForImport(
    std::span<const std::uint8_t> spc, const codec::snes::LufiaSong& song,
    LufiaBankMaps* mapsOut = nullptr, std::string* detail = nullptr);

// MEGA MAN X2 (docs/237): the snapshot's shared instrument table ($39C8, 6-byte rows)
// decoded into articulations from the DIR page. The pitch law is the driver's own:
// `DSP pitch = instrPitch x semitoneTable >> 12` with the table's C at $10BE; each row is
// modelled at reference key 96 through the WRITTEN register value ($10B0 after the driver's
// low-nibble quantisation) — VGMTrans's MMX model, byte-receipted in the driver image.
// `programMapOut` receives program -> articulation row (-1 = no playable sample) for the
// bridge's 0xA1 events.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildMmx2SpcBankForImport(
    std::span<const std::uint8_t> spc, const codec::snes::Mmx2Song& song,
    std::vector<std::int32_t>* programMapOut = nullptr, std::string* detail = nullptr);

// KONAMI SNES V1-V6 (Contra III / Dracula X; docs/252 §252.4): melodic + percussion tables
// -> articulations with native BRR metadata and PSX ADPCM transcode.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildKonamiSnesSpcBankForImport(
    std::span<const std::uint8_t> spc, const codec::snes::KonamiSnesSong& song,
    std::vector<std::int32_t>* programMapOut = nullptr,
    std::vector<std::int32_t>* percMapOut = nullptr,
    std::string* detail = nullptr);

// SNESMOD (Impulse Tracker -> SPC700): one row per module sample, mapped by the module's own 1-based
// instrument table.  The S48 wavetable sample 0 is the Chrono Trigger-style PWM pulse row (the shared
// `appendCtPwmPulseRow` model: triangle LFO at 3.048 Hz, one duty step per 60.0988 Hz frame, 33/64..63/64);
// its row is mapped to the instruments that name sample 0.  `programMapOut` receives instrument index ->
// row (-1 = no playable sample).
[[nodiscard]] std::shared_ptr<const AkaoBank> buildSnesModSpcBankForImport(
    std::span<const std::uint8_t> spc, const codec::snes::SnesModSong& song,
    std::vector<std::int32_t>* programMapOut = nullptr, std::string* detail = nullptr);

// THE SLOT-KEYED FORM FOR A CARTRIDGE WHOSE PER-SONG SLOT TABLE THE SNAPSHOTS PROVED: Chrono Trigger.
//
// THE DEFECT THIS ANSWERS, measured on this tree. A CT song opened from the cartridge played the WRONG
// samples: `$DC ProgramChange`'s operand IS the S-DSP's SRCN slot, and the cartridge holds the sample BYTES
// but not the per-song directory that says which slot each one was loaded into -- that is runtime state the
// game's loader builds. The generic cartridge bank orders its rows by ROM ADDRESS, so the Player's
// `program % articulationCount()` resolved program 33 to address-order row 33: a different sample. It also
// had to CHOOSE the 30 loop starts (a packed record stores the flag, not the point) and had no per-slot tuning
// and no resident slot-16 PWM row, while the same music through a `.spc` snapshot was correct.
//
// WHERE THE TABLE COMES FROM. The CT snapshots in `CTSNES/` are the missing half, and they are an ORACLE,
// never an import input: 90 of them carry track data byte-identical (89) or pointer-relocated (1) to 82 of
// the 95 V4 song headers this tree's fixture cartridge carries. For each matched header the canonical
// snapshot's DSP DIR gives, per slot, the sample's bytes, the loop point and the tuning word, and
// `tools/make_ct_rom_slot_map.py` bakes that reading into
// `codec/snes/ct_rom_slot_map_generated.h`. The cartridge supplies the bytes; the snapshot says which slot
// they were in, where they looped and how they were tuned. Nothing here is guessed and nothing is invented:
// a header with no matched snapshot has no plan and this builder REFUSES it by name, so the caller keeps the
// auto bank and says why.
//
// WHAT THIS BUILDER DOES, per row of the plan:
//   * decodes the BRR payload from its recorded ROM offset (the packed record bank for the song's samples,
//     or the resident block the snapshots proved the ROM also holds),
//   * keeps the RECORDED loop start (`keepLoopStart`, the same flag the `.spc` slot bank uses) rather than
//     choosing one, and transcodes through the same `transcodeSnesBrrSample` pipeline, so a matched song's
//     ROM bank and `.spc` bank are the same rows byte for byte (`tests/ct_snes.cpp` pins that),
//   * applies the snapshot's per-slot tuning word through `snesTuningKeyForWord`,
//   * names rows exactly as the `.spc` slot bank does (`Sample <slot>`, or the user's name for that BRR
//     content hash from `CTSNES/sample_library.json`), and
//   * appends the driver-resident slot-16 PWM row through the shared `appendCtPwmPulseRow`, with no snapshot
//     file offset to name because a cartridge has no file (the row's bytes, tuning and frames are identical
//     to the `.spc` route's; only `sourceBrrOffset` is 0, so an export cannot copy the captured pulse's bytes
//     from the ROM -- CT has no SPC writer yet).
//
// INTEGRITY GATE. The plan records the matched song's track-region span; this builder compares it against the
// image's own discovered header before trusting the plan's ROM offsets, so a different or patched dump falls
// back with a named reason instead of reading the wrong bytes as samples.
//
// `songIndex` is a position in `codec::snes::ff6SongsForImage(rom)` -- the same list the Song List and the
// import driver use. Returns null when the image is not CT's V4-CT driver, the index is outside the list, the
// song has no matched snapshot, or the image's song does not have the span the plan was built for; `detail`
// always says which.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildSnesRomSlotBankForImport(
    std::span<const std::uint8_t> rom, int songIndex, std::string* detail = nullptr);

// THE AKAO SNES PER-SLOT TUNING LAW, exposed for the slot bank and for tests.
//
// The driver loads a two-byte word per sample slot and multiplies the note's pitch by
// `1 + word/65536`; the bank's unity key is `69 - 12*log2(scale)` with the fractional part in cents.
// This is the same law `buildFf5BankForImport` and `buildFf6BankForImport` apply (`akaoSnesTuningFromWord`),
// and it is measured on the cartridges (docs/44 section 9.1; docs/49 section 7), so a `.spc` snapshot's
// own table is read through the same function rather than a second transcription.
void snesTuningKeyForWord(std::uint16_t tuningWord, int& unityKey, int& fineCents) noexcept;

// =============================================================================
// CHRONO TRIGGER'S PERCUSSION KIT, READ THE WAY THE BANK BUILDERS READ IT
// =============================================================================
//
// Public so a check or a report can state a song's kit WITHOUT building a whole bank (a bank build
// transcodes every one of the song's samples). Both return the 12 entries the corresponding builder appends
// rows for, in drum-index order; `slot` 0 is the driver's HOLE ("no drum at this index"), which VGMTrans'
// kit models as no region and which the builders map to one shared silent row. See the percussion block in
// `snes_auto_bank.cpp` for the measurements: the live table is 12 x 3 bytes at ARAM $F120, and the cartridge
// carries the same records at ROM 0x71871, 36-byte stride, one record per song index, with one recorded
// music-ID swap (songs 14/15).
struct SnesPercussionEntry {
  std::uint8_t slot = 0;
  std::uint8_t key = 0;
  std::uint8_t pan = 0;
};

// The cartridge route for one V4 header index. `false` with a reason in `detail` when the image does not
// carry the records at the measured layout (a different or patched dump), or when the song has no plan.
[[nodiscard]] bool readSnesCtPercussionKitForRomSong(std::span<const std::uint8_t> rom, int songIndex,
                                                     std::array<SnesPercussionEntry, 12>* entries,
                                                     std::string* detail = nullptr);

// The snapshot route for one `.spc`: its live 12-entry table at ARAM $F120.
[[nodiscard]] bool readSnesCtPercussionKitFromAram(std::span<const std::uint8_t> aram,
                                                   std::array<SnesPercussionEntry, 12>* entries);

// =============================================================================
// "IMPORT FROM INPUT": ONE SOURCE SAMPLE BROUGHT INTO A TARGET BANK
// =============================================================================
//
// THE USER'S REQUEST, 2026-10-18: the mapping modal "should map into the TARGET driver's own samples", and
// "if samples don't exist then we need to add to the drop down list 'Import from input' which grabs that one
// sample and imports it into the driver". This is the bank half of that choice: the modal picks a source
// articulation (from the INPUT column's bank, which is often the FF7 project bank) and this function copies
// that ONE sample into the target game's bank as a new articulation, so the row's mapping has something real
// to point at.
//
// WHAT THE COPY IS. The source sample is SPU-ADPCM; it is decoded with the project's own decoder
// (`decodeSpuAdpcm`), its loop is read from the block flags the way the hardware reads it (loop-start bit on
// the block that owns it, repeat bit on the end block) and it is re-encoded with the same encoder every SNES
// bank builder uses (`encodeSpuAdpcm`). NO RESAMPLING IS DONE, and that is deliberate: every bank builder in
// this project folds the rate a sample was stored at into `unityKey`/`fineTuneCents`
// (`rateTuningShift`), so the decoded stream is already 44100-Hz-semantics audio and re-encoding it at the
// chip's rate preserves the pitch exactly. The articulation's envelope fields and tuning are carried from
// the source, so the imported instrument sounds the way it did where it came from.
//
// WHAT IT CHANGES IN `target`:
//   * appends the encoded blocks to the primary sample section (`samples`), 16-byte aligned, and keeps
//     `spuStart = spuDest + <byte offset in samples>` — the same cursor rule the SNES builders use
//     (`buildFf4Bank/Ff5Bank/Ff6Bank` write `spuStart = cursor` and start the section at `spuDest`);
//   * appends one `AkaoArticulation` (tuning/envelope copied) and one name;
//   * extends `programMap` so `articulationForProgram(program)` is the new articulation and returns that
//     program (`program` may be passed by the caller; -1 picks the first free number at or above the old
//     articulation count, deterministically).
//
// THE HONEST LIMIT: a bank read out of a PSF image carries `collections` whose samples live at fixed SPU
// addresses inside the image; growing one of those in memory would not reach the player, because `upload`
// copies whole sections at their recorded destinations. Such a bank is REFUSED with a named error rather
// than accepting a sample that would never be heard. The banks this is for — `buildFf4BankForImport`,
// `buildFf5BankForImport`, `buildFf6BankForImport` — are builder banks with the primary section only.
struct ImportedArticulation {
  std::size_t articulation = 0;  // index of the appended articulation
  int program = -1;              // the program number mapped onto it
  std::uint32_t spuStart = 0;    // absolute SPU byte address
  std::uint32_t spuLoop = 0;
  std::size_t bytes = 0;         // encoded bytes appended
  std::size_t samples = 0;       // decoded PCM samples (28 per 16-byte block)
  bool looped = false;
  double snrDb = 0.0;            // round trip through the encoder, measured by the decoder
  std::string error;             // empty on success; otherwise why nothing was added
  [[nodiscard]] bool ok() const noexcept { return error.empty(); }
};

// Copy `sourceArticulation` from `source` into `target` as a new articulation named `name`. `source` may be
// a PSF-image bank (the FF7 project bank is the ordinary INPUT column), even though a PSF-image bank cannot
// be a TARGET. `target` is mutated only on success. See the block comment above for exactly what changes.
[[nodiscard]] ImportedArticulation importArticulationFromBank(AkaoBank& target, const AkaoBank& source,
                                                              std::size_t sourceArticulation,
                                                              const std::string& name,
                                                              int program = -1);

// =============================================================================
// PUTTING A DIFFERENT BANK INTO A PSF IMAGE
// =============================================================================
//
// A PSF export of an FF4 import has to PLAY the FF4 bank, and the thing that decides is not this
// project's Player - it is the FF7 driver inside the image. The driver finds its bank through two
// structures the image already carries, and `AkaoBank::find` locates the same two:
//
//   * a header 0x10 bytes before the sample section: SPU destination, then section size
//     (image 0xE0000 / 0xE0010 in the FF7 psflib), and
//   * the run of 64-byte articulation records that follows the samples, at a FIXED image offset
//     (0x156000 in the FF7 psflib - measured, not assumed: patching record 21's start/loop there
//     moves the SSA/LSAX the real driver writes).
//
// This rewrites both in place, so the driver uploads `bank`'s samples and reads `bank`'s records:
//
//   * the section's SIZE and destination are LEFT ALONE, because the driver's record table sits at a
//     fixed image offset rather than at "samples + size" - growing or shrinking the section would move
//     the table the driver still reads where it always did.
//   * the 16 zero bytes the section begins with are preserved: they are the documented marker, and
//     `headerAt` requires them, so the bank's own first sample is written 16 bytes further on.
//   * every articulation address is shifted by the same amount, so a record's absolute SPU address
//     points at the byte the bank's own upload would have put there.
//   * RECORD INDEX p IS BUILT FROM `bank.articulationForProgram(p)`. This is the part a naive copy gets
//     wrong, and it is measurable: with a converted FF4 sequence (programs are FF4 sample ids) the
//     driver selects record index == program, while `buildFf4Bank` lays its records out in SAMPLE-ID
//     order (index 0 is sample 1). Copying the list as-is would play sample p+1 for program p.
//   * the rest of the record window is zeroed, so no sample from the bank being replaced survives
//     anywhere a program could reach it.
//
// Fails, with a reason, when the image carries no bank to replace or the bank does not fit the room
// the host's sample section has.
struct BankSplice {
  std::uint32_t sampleImageOffset = 0;  // where the samples were written
  std::size_t sampleBytes = 0;          // how many bytes of bank were written
  std::size_t recordsWritten = 0;       // records the driver will read from index 0
  std::uint32_t spuDest = 0;            // the SPU address the samples land at
  std::uint32_t tableImageOffset = 0;   // where the records were written
};

[[nodiscard]] bool replaceBankInImage(std::vector<std::uint8_t>& image, const AkaoBank& bank,
                                      BankSplice* out, std::string* error);

// A COPY OF A BANK THAT AN EXPORTED FF7 IMAGE CAN HOLD.
//
// `replaceBankInImage` writes one 64-byte record per program, indexed by the program number the driver is
// handed, into the host image's 128-record table. The FF8/FF9 imports synthesize a bank whose program map
// is deliberately larger - `max(256, programs)` - because the in-app Player can address programs a sequence
// never names; the exported FF7 driver cannot (its table is 128 records, and a `0xA1` operand is one byte),
// so a verbatim splice of an imported bank is refused with "N records do not fit the host's 128-record
// table". This returns a copy whose records are exactly programs `0..programs-1`, each keeping the same
// articulation it selected before, so nothing the exported sequence names changes meaning. Every sample is
// kept: the export is the sample bank, not a guess at which samples are referenced. Returns an empty bank
// when `programs` is 0 or exceeds the host table size.
[[nodiscard]] AkaoBank compactBankForExport(const AkaoBank& bank, std::size_t programs);

// Returns a copy of `source` adapted for a bridged AKAO playback/export sequence whose `0xA1` operands are
// bank row indices rather than source-dialect program bytes:
//   * `programMap` becomes the identity map `[0..articulationCount()-1]` and `programMapIsSourceDialect = false`.
//   * When `normalizeLowDrumUnityTo60` is true (Konami SNES, whose percussion notes are 0..11 with shifted
//     unityKey), each drum articulation with `drumUnityKey >= 0` is shifted so `drumUnityKey == 60` while
//     preserving `noteKey - unityKey` within `[0, 127]`.
[[nodiscard]] std::shared_ptr<const AkaoBank> bankForBridgedAkao(
    const AkaoBank& source, bool normalizeLowDrumUnityTo60);

// =============================================================================
// FIT A BANK INTO A TARGET'S SAMPLE-RAM BUDGET (plan 122 §122.2.8, the P4 ff9 downsize)
// =============================================================================
//
// THE PROBLEM, measured. An FFX (Square PS2) import carries the song's whole WD sample section: 324 KB
// to 1,004 KB over the 92-song fixture corpus (median 498 KB). The ff9 target is a PlayStation SPU with
// a 512 KB ARAM and this plan's usable sample profile is 448 KiB (458,752 B); 24 of the 92 songs are
// over it, and the ff9 V3_2 collection writer carries every sample byte it is handed, so those exports
// would need more sample RAM than the target has. The old plan text ("trims the bank to the target's
// 448 KB profile where necessary") had no implementation; this is that transform.
//
// THE POLICY (lossless first, never silent):
//   1. Walk the SONG (`sequence`) and find the articulation each sounding note actually uses (a track's
//      `0xA1 ProgramChange` sets its program; a note sounds the program in force, default 0). Keep every
//      articulation any note addresses.
//   2. Drop the rest: their samples are not heard by this song, so nothing musical changes. Their bytes
//      are removed from the rebuilt sample section and the kept samples are re-laid-out contiguously
//      (16-byte aligned), with each kept articulation's `spuStart`/`spuLoop` re-pointed.
//   3. If the used set STILL does not fit, drop the least-used articulations (deterministic: usage
//      ascending, then original index ascending) until it does. Every note that used a dropped
//      articulation is re-pointed to the nearest kept articulation by index: the fitted bank's
//      `programMap` carries that redirection (the sequence's own bytes are NOT rewritten, so the export
//      stays a picture of the song), and the report counts the notes and program numbers whose
//      articulation -- i.e. timbre -- changed. The loss is named, not hidden.
//   4. `programMap` is rebuilt for the fitted articulation list so every program 0..255 selects the
//      articulation it selected before (dropped ones select their replacement), which is what lets a
//      bank with no explicit map (the FF7 modulo rule) survive a shrink.
//
// WHAT THIS IS NOT. It does not decode, re-encode, resample or shorten a sample: the surviving bytes are
// copied verbatim, so the music keeps its timbre wherever its own samples fit. A single sample that is
// itself larger than the budget cannot be trimmed by this function; the report says so instead of
// producing a file that will not load, and the writer refuses the export. A MULTI-SECTION source bank
// (the FF7 image's two collections, which overlap in SPU RAM) is rebuilt as ONE contiguous section --
// which is what the V3 collection writer emits -- by copying each kept articulation's bytes out of its
// own section. The target-aware streamed-sample reserve (the PS1 export's real looping backup-noise
// sample, docs/94 6D4) is the CALLER's business: it passes an effective budget with that reserve
// subtracted (psf_writer.cpp does).
//
// `report` may be null. Returns the input unchanged (with a report that states the no-op) when the bank
// has no samples/articulations or the budget is zero.
struct BankFitReport {
  std::size_t sampleBudgetBytes = 0;   // the budget the caller supplied
  std::size_t sampleBytesBefore = 0;   // the bank's sample section as it stands
  std::size_t sampleBytesAfter = 0;    // the fitted section (<= budget unless the report says otherwise)
  std::size_t artsBefore = 0;
  std::size_t artsAfter = 0;
  int unusedArticulationsDropped = 0;  // no note in the song addresses them (no audible change)
  int usedArticulationsDropped = 0;    // least-used rows dropped because the used set did not fit
  int notesRepointed = 0;              // notes whose sounding articulation became the nearest kept one
  int programsRemapped = 0;            // distinct program numbers whose articulation changed
  // The largest single sample the fitted bank still carries (16-byte aligned as the collection writes
  // it). When `fits()` is false this is usually the reason: one sample larger than the whole profile
  // cannot be made to fit by this function, and a writer must refuse rather than emit a file that cannot
  // load on the target.
  std::size_t largestKeptSampleBytes = 0;
  std::vector<std::pair<int, int>> droppedPrograms;  // (old program, fitted articulation index it now selects)
  std::vector<std::string> diagnostics;  // printable, untranslated ledger lines (empty on a no-op)
  [[nodiscard]] bool trimmed() const noexcept {
    return sampleBytesAfter < sampleBytesBefore || artsAfter < artsBefore;
  }
  [[nodiscard]] bool fits() const noexcept {
    return sampleBytesAfter <= sampleBudgetBytes && sampleBytesAfter != 0;
  }
};

// Trim `bank` to fit `sampleBudgetBytes`, re-pointing the articulations in the fitted copy through its
// rebuilt program map. Deterministic: the same input always produces the same fitted bank and report.
//
// `sequence` is read, never modified (a null sequence is refused by the caller before this point).
[[nodiscard]] AkaoBank fitBankToSampleBudget(const AkaoBank& bank,
                                             const codec::akao::Sequence& sequence,
                                             std::size_t sampleBudgetBytes,
                                             BankFitReport* report = nullptr);

// The plan's usable ff9 sample profile (plan 122 §122.2.8): 448 KiB of the SPU's 512 KiB ARAM, leaving
// the driver's own work area/reserve. Named here so the writer and its tests cannot drift from the plan.
inline constexpr std::size_t kFf9UsableSampleBudgetBytes = 448u * 1024u;

// The 12-entry base-pitch table a record carries, for an articulation whose natural rate is
// `unityKey` plus `fineTuneCents`. Measured against the driver's own records: the driver plays key K
// as `table[K % 12] * 2^(floor(K/12) - 6)`, so `table[c] = 4096 * 2^((72 + c - unityKey +
// fineTuneCents/100) / 12)` reproduces `AkaoBank::pitchFor` exactly (checked entry for entry against
// the FF7 image's own records, which agree to the last unit).
[[nodiscard]] std::array<std::uint32_t, 12> basePitchTableFor(int unityKey, int fineTuneCents) noexcept;

}  // namespace akseq::play
