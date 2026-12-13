// The instrument standard's driver table and the value-level rules. See the header for why this is DATA
// rather than a switch: a driver's capability is a claim beside its justification, and the compile-time
// checks below refuse a row that contradicts the format's own generation.
//
// Sources for every row (the documents, not memory):
//   * FF7   - docs/77 sections 1-2 (the opcode matrix), docs/79 section 79.7.3 and section 79.12
//             (its 0xEC kit: articulation, relative unity, attenuation u16, pan - no reverb bit);
//   * FF8   - docs/79 sections 79.2-79.5 (region fields, drum record fields, no melodic pan/reverb);
//   * FF9   - docs/72 sections 3-4 and 7, docs/77 section 2 (the same record shapes; the same composition);
//   * FF4/5/6 - docs/77 section 1 rows for volume/pan/echo/ADSR and sections 5.4-5.6 (their command sets);
//   * FF1-3 - docs/77 section 1 and section 5 (no pan, no echo; volume by envelope/level commands).

#include "akseq/config/driver.h"
#include "akseq/config/instrument_standard.h"

#include <cstddef>

namespace akseq::config {
namespace {

// ---------------------------------------------------------------------------------------------------
// Rows, written with one constructor per storage so the difference between "the format stores it here"
// and "this build bakes it as that command" is visible in the row itself.
// ---------------------------------------------------------------------------------------------------

constexpr EffectMethod unsupported() noexcept { return EffectMethod{}; }

// AN UNSUPPORTED EFFECT THAT STILL HAS SOMETHING TO SAY. Some drivers shape an effect by a mechanism that is
// not a per-effected instrument field and not a sequence command: FF4's envelopes are the clearest case
// (docs/45). The storage stays `Unsupported` — this build must not pretend a command exists — while the
// carrier column carries the driver's OWN answer, so the destination report educates instead of printing a
// bare dash. The text is a format/driver fact and is deliberately untranslated, like every other carrier.
constexpr EffectMethod unsupportedWith(std::string_view explanation) noexcept {
  return EffectMethod{EffectStorage::Unsupported, explanation, EffectStorage::Unsupported, {}};
}

constexpr EffectMethod nativeData(std::string_view field) noexcept {
  return EffectMethod{EffectStorage::NativeInstrumentData, field, EffectStorage::NativeInstrumentData,
                      field};
}

constexpr EffectMethod sequenceInstrument(std::string_view field) noexcept {
  return EffectMethod{EffectStorage::SequenceInstrument, field, EffectStorage::SequenceInstrument, field};
}

constexpr EffectMethod baked(std::string_view command) noexcept {
  return EffectMethod{EffectStorage::SequenceEvent, command, EffectStorage::Unsupported, {}};
}

constexpr EffectMethod bakedOverSequenceInstrument(std::string_view command,
                                                   std::string_view field) noexcept {
  return EffectMethod{EffectStorage::SequenceEvent, command, EffectStorage::SequenceInstrument, field};
}

using Methods = std::array<EffectMethod, kInstrumentEffectCount>;

constexpr DriverInstrumentProfile makeProfile(std::string_view id, bool streamWritable,
                                              Methods melodic, Methods drum) noexcept {
  DriverInstrumentProfile profile;
  profile.driverId = id;
  profile.melodic = melodic;
  profile.drum = drum;
  profile.streamWritable = streamWritable;
  return profile;
}

// ---- AKAO VERSION_1_0 (FF7): the only output stream this build writes ------------------------------
//
// It has no instrument-level volume or pan in the sample bank (docs/79 section 79.5: the melodic voice
// setup writes no pan and no volume beyond the region byte, and FF7's bank has no region byte at all), so
// everything melodic is baked as the commands the driver does understand. Its DRUMS are different: the
// `0xEC DrumOn` kit is a real per-key instrument record carrying attenuation and pan - the user's point
// that FF7 drums are treated like instruments - so those two effects have a SEQUENCE-INSTRUMENT home.
// The kit has no reverb bit, so reverb is baked track-wide there (a documented scope loss when one kit
// mixes dry and wet pieces, docs/79 section 79.7.3).
constexpr DriverInstrumentProfile kFf7 = makeProfile(
    "ff7", true,
    //                                 volume                 pan                 reverb
    Methods{baked("0xA3 Volume"), baked("0xAA Pan"), baked("0xC2/C3 ReverbOn/Off"),
            //                           attack               sustain rate          sustain mode
            baked("0xAD AttackRate"), baked("0xB1 SustainRate"), baked("0xBB SustainMode"),
            //                           release              key split
            baked("0xB2 ReleaseRate"), baked("0xA1 ProgramChange per region")},
    Methods{bakedOverSequenceInstrument("0xA3 Volume", "0xEC kit +2..+3 attenuation (u16)"),
            bakedOverSequenceInstrument("0xAA Pan", "0xEC kit +4 pan"),
            baked("0xC2/C3 ReverbOn/Off"), baked("0xAD AttackRate"), baked("0xB1 SustainRate"),
            baked("0xBB SustainMode"), baked("0xB2 ReleaseRate"),
            sequenceInstrument("0xEC DrumOn 12-record kit (keys 24..35)")});

// ---- AKAO VERSION_3_1 / VERSION_3_2 (FF8 / FF9): the standard this model exists for ------------------
//
// Melodic: the region record has volume and the four envelope fields; pan and reverb are NOT in a melodic
// instrument (docs/79 section 79.5), so those two are baked even on a native FF8/FF9 output. Drum: the
// record carries all four effects plus the played pitch, which is why the kit is exact natively.
constexpr Methods kMelodicV3 = {
    nativeData("region +7 volume"), baked("0xAA Pan"), baked("0xC2/C3 ReverbOn/Off"),
    nativeData("region +3..+6 envelope"), nativeData("region +3..+6 envelope"),
    nativeData("region +3..+6 envelope"), nativeData("region +3..+6 envelope"),
    nativeData("instrument slot region list")};

constexpr Methods kDrumV3 = {
    nativeData("drum record +6 attenuation"), nativeData("drum record +7 low 7 bits"),
    nativeData("drum record +7 bit 7 reverb-on"), nativeData("drum record +2..+5 envelope"),
    nativeData("drum record +2..+5 envelope"), nativeData("drum record +2..+5 envelope"),
    nativeData("drum record +2..+5 envelope"), nativeData("key-indexed drum table")};

constexpr DriverInstrumentProfile kFf8 = makeProfile("ff8", false, kMelodicV3, kDrumV3);
constexpr DriverInstrumentProfile kFf9 = makeProfile("ff9", false, kMelodicV3, kDrumV3);

// ---- SUPER FAMICOM: AKAO V1 (FF4), V3 (FF5), V4 (FF6) ------------------------------------------------
//
// Their sequences have per-track volume/pan/echo commands and (FF5/FF6) ADSR commands, but the instrument
// data has no place for any of them: what their instruments carry is the sample, its loop and its tuning,
// with the envelope coming from a per-game table that is not per-instrument in FF4's case (docs/79 section
// 79.12). So the SNES rows are BAKED, and the commands are each format's own - not FF7's - because that is
// what a SNES output driver would write.
//
// FF4'S ENVELOPES ARE NOT ADSR AT ALL, and the report says so rather than a bare '—'. docs/45 measured it:
// notes key on through an instantaneous ADSR attack to full scale, the driver then disables ADSR and hands
// volume control to the S-DSP's hardware GAIN exponential decay, with per-note shaping done by the driver's
// SOFTWARE volume programs (`$DC`, one level step per tick folded into the DSP volume). The only envelope
// command is `$DD GainRelease`, which switches a releasing voice to GAIN decay rate 17. That is why the
// attack/sustain rows are `Unsupported` (no command exists) yet carry the GAIN/software explanation - the
// user's point that "it's good to educate that FF4 uses the GAIN envelope for it".
constexpr DriverInstrumentProfile kFf4 = makeProfile(
    "ff4", false,
    Methods{baked("$F2 VolumeFade (length 0 = set)"), baked("$F3 PanFade (length 0 = set)"),
            baked("$EA/$EB EchoOn/Off"),
            unsupportedWith("no ADSR: GAIN decay + $DC software volume programs"),
            unsupportedWith("no ADSR: hardware GAIN decay (per-instrument)"),
            unsupportedWith("no ADSR: GAIN decay is exponential"),
            baked("$DD GainRelease (switches the voice to GAIN decay)"),
            baked("$DB ProgramChange per region")},
    Methods{baked("$F2 VolumeFade (length 0 = set)"), baked("$F3 PanFade (length 0 = set)"),
            baked("$EA/$EB EchoOn/Off"),
            unsupportedWith("no ADSR: GAIN decay + $DC software volume programs"),
            unsupportedWith("no ADSR: hardware GAIN decay (per-instrument)"),
            unsupportedWith("no ADSR: GAIN decay is exponential"),
            baked("$DD GainRelease (switches the voice to GAIN decay)"),
            baked("$DB ProgramChange per key record")});

constexpr DriverInstrumentProfile kFf5 = makeProfile(
    "ff5", false,
    Methods{baked("$D2 Volume"), baked("$D4 Pan"), baked("$E2/$E3 EchoOn/Off"),
            baked("$EB AttackRate"), baked("$ED SustainRate"), unsupported(),
            baked("$EE ReleaseRate"), baked("$EA ProgramChange per region")},
    Methods{baked("$D2 Volume"), baked("$D4 Pan"), baked("$E2/$E3 EchoOn/Off"),
            baked("$EB AttackRate"), baked("$ED SustainRate"), unsupported(),
            baked("$EE ReleaseRate"), baked("$EA ProgramChange per key record")});

constexpr DriverInstrumentProfile kFf6 = makeProfile(
    "ff6", false,
    Methods{baked("$C4 Volume"), baked("$C6 Pan"), baked("$D4/$D5 EchoOn/Off"),
            baked("$DD AdsrAR"), baked("$DF AdsrSR"), unsupported(), unsupported(),
            baked("$DC ProgramChange per region")},
    Methods{baked("$C4 Volume"), baked("$C6 Pan"), baked("$D4/$D5 EchoOn/Off"),
            baked("$DD AdsrAR"), baked("$DF AdsrSR"), unsupported(), unsupported(),
            baked("$DC ProgramChange per key record")});

// ---- AKAO V4-CT: CHRONO TRIGGER'S REARRANGED V4 (docs/94) -------------------------------------------
//
// THE SAME S-DSP HARDWARE AND THE SAME COMMAND FAMILY AS FF6, so most rows are FF6's -- but the names here
// are CT's own measured commands, and the two envelope commands that carry the audible shape are `$DD`
// (attack rate) and `$E0` (sustain RATE; the driver's byte code masks five bits there, and this tree
// corrected docs/49's swapped `$DF`/`$E0` reading after the user's register measurement).
//
// THE DRUM KeySplit ROW NAMES CT'S OWN KIT. `$FB`/`$FC` switch a track into the twelve-entry
// `[SRCN, key, pan]` kit at ARAM `$F120`, and the driver applies each entry's sample, key bias and pan
// itself (docs/94 section 6B, measured against the cartridge's 82 records). It reads as BAKED here because
// only FF8/FF9 instrument records may claim NativeInstrumentData (see the assert below), while the CT
// writer emits the kit as driver data rather than a per-note program change.
constexpr DriverInstrumentProfile kCt = makeProfile(
    "ct", false,
    Methods{baked("$C4 Volume"), baked("$C6 Pan"), baked("$D4/$D5 EchoOn/Off"),
            baked("$DD AdsrAttackRate"), baked("$E0 AdsrSustainRate"), unsupported(), unsupported(),
            baked("$DC ProgramChange per region")},
    Methods{baked("$C4 Volume"), baked("$C6 Pan"), baked("$D4/$D5 EchoOn/Off"),
            baked("$DD AdsrAttackRate"), baked("$E0 AdsrSustainRate"), unsupported(), unsupported(),
            baked("$FB/$FC kit + $F120 12-entry [SRCN,key,pan] table")});

// ---- AKAO V4-BSGAME: RADICAL DREAMERS AND THE SATELLAVIEW FAMILY (2026-10-24, docs/137) ---------------
//
// The same S-DSP hardware and the same V4 command family as FF6/CT, but the BSGAME minor's event map
// replaces the top of the command space: `$F4` is Volume (Alternate) rather than FF6's MasterVolume,
// `$F7`/`$F8` are ECHO FEEDBACK / ECHO FIR with ONE operand each (FF6's are two-byte fade forms),
// `$F9`/`$FA` are CPU-controlled and therefore report-only, and `$FB`/`$FC` switch the driver's
// percussion mode on and off (the CT mechanism; the kit itself is the driver's instrument definition the
// user said they would write later). The per-region instrument commands are the V4-common set --
// `$C4` Volume, `$C6` Pan, `$D4`/`$D5` EchoOn/Off, `$DD` AdsrAR, `$E0` AdsrSR, `$DC` ProgramChange --
// measured across all 24 RD snapshots (docs/137 section 3) and identical in meaning to FF6's for the
// $C4-$E3 range. Like the other SNES rows every effect is BAKED: the instrument data has no place for it.
constexpr DriverInstrumentProfile kRd = makeProfile(
    "rd", false,
    Methods{baked("$C4 Volume"), baked("$C6 Pan"), baked("$D4/$D5 EchoOn/Off"),
            baked("$DD AdsrAR"), baked("$E0 AdsrSR"), unsupported(), unsupported(),
            baked("$DC ProgramChange per region")},
    Methods{baked("$C4 Volume"), baked("$C6 Pan"), baked("$D4/$D5 EchoOn/Off"),
            baked("$DD AdsrAR"), baked("$E0 AdsrSR"), unsupported(), unsupported(),
            baked("$FB/$FC percussion mode + $DC ProgramChange per key record")});

// ---- THE 2A03 LINE (FF1/FF2/FF3) --------------------------------------------------------------------
//
// Two squares, a triangle, a noise channel (and DPCM): no pan register and no echo unit anywhere in the
// hardware, so Pan and Reverb are Unsupported rather than approximate. Volume exists as a per-channel
// level/envelope command, but it is a channel gain, not an instrument field (docs/77 section 1).
constexpr DriverInstrumentProfile kFf1 = makeProfile(
    "ff1", false,
    Methods{baked("$E0-$EF volume envelope pattern"), unsupported(), unsupported(), unsupported(),
            unsupported(), unsupported(), unsupported(), unsupported()},
    Methods{baked("$E0-$EF volume envelope pattern"), unsupported(), unsupported(), unsupported(),
            unsupported(), unsupported(), unsupported(), unsupported()});

constexpr DriverInstrumentProfile kFf2 = makeProfile(
    "ff2", false,
    Methods{baked("$E1-$EF fixed level"), unsupported(), unsupported(), unsupported(), unsupported(),
            unsupported(), unsupported(), unsupported()},
    Methods{baked("$E1-$EF fixed level"), unsupported(), unsupported(), unsupported(), unsupported(),
            unsupported(), unsupported(), unsupported()});

constexpr DriverInstrumentProfile kFf3 = makeProfile(
    "ff3", false,
    Methods{baked("$E1-$EE fixed level"), unsupported(), unsupported(), unsupported(), unsupported(),
            unsupported(), unsupported(), unsupported()},
    Methods{baked("$E1-$EE fixed level"), unsupported(), unsupported(), unsupported(), unsupported(),
            unsupported(), unsupported(), unsupported()});

// ---- PLAYSTATION NON-AKAO SOURCES: SONY SEQ+VAB, TOSE "SNTp" (2026-10-20, docs/100-105) --------------
//
// These are INPUT formats: this build imports them into the FF7-shaped model and converts to the FF9
// writer by default, so the instrument-standard row describes what the CONVERSION does. Both source
// families do have their own instrument-level data (a VAB tone carries volume/pan/ADSR and a program has
// key-split tones; an SNTp record carries sample/volume/pan/ADSR/reverb-send, one sample per record), but
// there is no writer for either format in this build — so, exactly like the SNES rows, every effect is
// BAKED into the sequence as the model's own command and `streamWritable` is false.
//
// Key splits are baked as one `0xA1 ProgramChange` per region rather than claimed as native instrument
// data: that is what the importer does (one bank articulation per used VAB tone / SNTp record), and the
// registry's `multisample` flag stays false for both systems, which `keySplitAgreesWithMultisampleFlag`
// checks mechanically.
constexpr DriverInstrumentProfile kFf5Psx = makeProfile(
    "ff5psx", false,
    Methods{baked("0xA3 Volume baked from VAB tone +3"), baked("0xAA Pan baked from VAB tone +4"),
            baked("0xC2/C3 ReverbOn/Off baked from VAB tone mode bit 2"),
            baked("0xAD AttackRate baked from VAB tone ADSR1"),
            baked("0xB1 SustainRate baked from VAB tone ADSR2"),
            baked("0xBB SustainMode baked from VAB tone ADSR2"),
            baked("0xB2 ReleaseRate baked from VAB tone ADSR2"),
            baked("0xA1 ProgramChange per key-split tone")},
    Methods{baked("0xA3 Volume baked from VAB tone +3"), baked("0xAA Pan baked from VAB tone +4"),
            baked("0xC2/C3 ReverbOn/Off baked from VAB tone mode bit 2"),
            baked("0xAD AttackRate baked from VAB tone ADSR1"),
            baked("0xB1 SustainRate baked from VAB tone ADSR2"),
            baked("0xBB SustainMode baked from VAB tone ADSR2"),
            baked("0xB2 ReleaseRate baked from VAB tone ADSR2"),
            baked("0xA1 ProgramChange per key-split tone")});

constexpr DriverInstrumentProfile kFf1Psx = makeProfile(
    "ff1psx", false,
    Methods{baked("0xA3 Volume baked from VAB tone +3"), baked("0xAA Pan baked from VAB tone +4"),
            baked("0xC2/C3 ReverbOn/Off baked from VAB tone mode bit 2"),
            baked("0xAD AttackRate baked from VAB tone ADSR1"),
            baked("0xB1 SustainRate baked from VAB tone ADSR2"),
            baked("0xBB SustainMode baked from VAB tone ADSR2"),
            baked("0xB2 ReleaseRate baked from VAB tone ADSR2"),
            baked("0xA1 ProgramChange per key-split tone")},
    Methods{baked("0xA3 Volume baked from VAB tone +3"), baked("0xAA Pan baked from VAB tone +4"),
            baked("0xC2/C3 ReverbOn/Off baked from VAB tone mode bit 2"),
            baked("0xAD AttackRate baked from VAB tone ADSR1"),
            baked("0xB1 SustainRate baked from VAB tone ADSR2"),
            baked("0xBB SustainMode baked from VAB tone ADSR2"),
            baked("0xB2 ReleaseRate baked from VAB tone ADSR2"),
            baked("0xA1 ProgramChange per key-split tone")});

constexpr DriverInstrumentProfile kFf6Psx = makeProfile(
    "ff6psx", false,
    Methods{baked("0xA3 Volume baked from SNTp record +2"), baked("0xAA Pan baked from SNTp record +3"),
            baked("0xC2/C3 ReverbOn/Off baked from SNTp record +0xE bit 2"),
            baked("0xAD AttackRate baked from SNTp record +8 ADSR1"),
            baked("0xB1 SustainRate baked from SNTp record +0x0A ADSR2"),
            baked("0xBB SustainMode baked from SNTp record +0x0A ADSR2"),
            baked("0xB2 ReleaseRate baked from SNTp record +0x0A ADSR2"),
            baked("0xA1 ProgramChange per SNTp record")},
    Methods{baked("0xA3 Volume baked from SNTp record +2"), baked("0xAA Pan baked from SNTp record +3"),
            baked("0xC2/C3 ReverbOn/Off baked from SNTp record +0xE bit 2"),
            baked("0xAD AttackRate baked from SNTp record +8 ADSR1"),
            baked("0xB1 SustainRate baked from SNTp record +0x0A ADSR2"),
            baked("0xBB SustainMode baked from SNTp record +0x0A ADSR2"),
            baked("0xB2 ReleaseRate baked from SNTp record +0x0A ADSR2"),
            baked("0xA1 ProgramChange per SNTp record")});

constexpr DriverInstrumentProfile kCtPsx = makeProfile(
    "ctpsx", false,
    Methods{baked("0xA3 Volume baked from SNTp record +2"), baked("0xAA Pan baked from SNTp record +3"),
            baked("0xC2/C3 ReverbOn/Off baked from SNTp record +0xE bit 2"),
            baked("0xAD AttackRate baked from SNTp record +8 ADSR1"),
            baked("0xB1 SustainRate baked from SNTp record +0x0A ADSR2"),
            baked("0xBB SustainMode baked from SNTp record +0x0A ADSR2"),
            baked("0xB2 ReleaseRate baked from SNTp record +0x0A ADSR2"),
            baked("0xA1 ProgramChange per SNTp record")},
    Methods{baked("0xA3 Volume baked from SNTp record +2"), baked("0xAA Pan baked from SNTp record +3"),
            baked("0xC2/C3 ReverbOn/Off baked from SNTp record +0xE bit 2"),
            baked("0xAD AttackRate baked from SNTp record +8 ADSR1"),
            baked("0xB1 SustainRate baked from SNTp record +0x0A ADSR2"),
            baked("0xBB SustainMode baked from SNTp record +0x0A ADSR2"),
            baked("0xB2 ReleaseRate baked from SNTp record +0x0A ADSR2"),
            baked("0xA1 ProgramChange per SNTp record")});

// SQUARE SMD/WDS (XENOGEARS, docs/118). Every field this engine has is SEQUENCE-side: the source WDS
// records carry the envelope and the sample identity, but volume/pan/reverb are 0xE0/0xE8/0xBA commands
// and a program change is (bank, program), so the import bakes them into the model's stream exactly the
// way the SNTp/Sony rows do. The envelope fields are the WDS record's own ADSR1/ADSR2 words, re-encoded
// as the model's 0xAD..0xB3 field commands when the sequence overrides them.
constexpr DriverInstrumentProfile kXgPsx = makeProfile(
    "xgpsx", false,
    Methods{baked("0xA3 Volume baked from source 0xE0/0xE1 channel volume"),
            baked("0xAA Pan baked from source 0xE8/0xE9 pan"),
            baked("0xC2/C3 ReverbOn/Off baked from source 0xBA/0xBB per-track send"),
            baked("0xAD AttackRate baked from WDS record ADSR1"),
            baked("0xB1 SustainRate baked from WDS record ADSR2"),
            baked("0xBB SustainMode baked from WDS record ADSR2 mode"),
            baked("0xB2 ReleaseRate baked from WDS record ADSR2"),
            baked("0xA1 ProgramChange per (bank, program) pair")},
    Methods{baked("0xA3 Volume baked from source 0xE0/0xE1 channel volume"),
            baked("0xAA Pan baked from source 0xE8/0xE9 pan"),
            baked("0xC2/C3 ReverbOn/Off baked from source 0xBA/0xBB per-track send"),
            baked("0xAD AttackRate baked from WDS record ADSR1"),
            baked("0xB1 SustainRate baked from WDS record ADSR2"),
            baked("0xBB SustainMode baked from WDS record ADSR2 mode"),
            baked("0xB2 ReleaseRate baked from WDS record ADSR2"),
            baked("0xA1 ProgramChange per (bank, program) pair")});

// FINAL FANTASY TACTICS — the same SMD/WDS engine with FFT's `dwds` bank variant (2026-11-30). Same
// sequence-side effects; the envelope comes from the bank variant's six individual ADSR bytes instead of
// Xenogears' packed words, and the import re-encodes them the same way.
constexpr DriverInstrumentProfile kFftPsx = makeProfile(
    "fftpsx", false,
    Methods{baked("0xA3 Volume baked from source 0xE0/0xE1 channel volume"),
            baked("0xAA Pan baked from source 0xE8/0xE9 pan"),
            baked("0xC2/C3 ReverbOn/Off baked from source 0xBA/0xBB per-track send"),
            baked("0xAD AttackRate baked from dwds record Ar/Am"),
            baked("0xB1 SustainRate baked from dwds record Sr"),
            baked("0xBB SustainMode baked from dwds record Am"),
            baked("0xB2 ReleaseRate baked from dwds record Rr"),
            baked("0xA1 ProgramChange per dwds instrument index")},
    Methods{baked("0xA3 Volume baked from source 0xE0/0xE1 channel volume"),
            baked("0xAA Pan baked from source 0xE8/0xE9 pan"),
            baked("0xC2/C3 ReverbOn/Off baked from source 0xBA/0xBB per-track send"),
            baked("0xAD AttackRate baked from dwds record Ar/Am"),
            baked("0xB1 SustainRate baked from dwds record Sr"),
            baked("0xBB SustainMode baked from dwds record Am"),
            baked("0xB2 ReleaseRate baked from dwds record Rr"),
            baked("0xA1 ProgramChange per dwds instrument index")});

// PARASITE EVE — AKAO VERSION_2 (docs/235). Source-only PlayStation input system; its imported
// sequences use the FF7-shaped model and route by default to FF9 (`kSourceOutputTargets`).
constexpr DriverInstrumentProfile kPe = makeProfile(
    "pe", false,
    Methods{baked("0xA3 Volume baked from VERSION_2 0xA3 volume and 0xFC 0x12 fade"),
            baked("0xAA Pan baked from VERSION_2 0xAA pan"),
            baked("0xC2/C3 ReverbOn/Off baked from VERSION_2 0xC2/0xC3 send"),
            baked("0xAD AttackRate baked from VERSION_2 sample collection ADSR"),
            baked("0xB1 SustainRate baked from VERSION_2 sample collection ADSR"),
            baked("0xBB SustainMode baked from VERSION_2 sample collection ADSR"),
            baked("0xB2 ReleaseRate baked from VERSION_2 sample collection ADSR"),
            baked("0xA1 ProgramChange resolved per articulation and key-split region")},
    Methods{baked("0xA3 Volume baked from VERSION_2 drum kit attenuation and channel volume"),
            baked("0xAA Pan baked from VERSION_2 drum kit pan and channel pan"),
            baked("0xC2/C3 ReverbOn/Off baked from VERSION_2 0xC2/0xC3 send"),
            baked("0xAD AttackRate baked from VERSION_2 sample collection ADSR"),
            baked("0xB1 SustainRate baked from VERSION_2 sample collection ADSR"),
            baked("0xBB SustainMode baked from VERSION_2 sample collection ADSR"),
            baked("0xB2 ReleaseRate baked from VERSION_2 sample collection ADSR"),
            baked("0xEC six-byte VERSION_2 drum kit map (program, pan, attenuation)")});

// NINTENDO DS — NITRO 2SF / SDAT (2026-10-21, docs/120). Three source rows for one decoder, like the
// Sony/TOSE pair. A DS SBNK *does* carry per-instrument envelope fields and a drum/key-split organisation,
// but there is no DS writer in this build: the imported song is the FF7-shaped model, played by the PSX
// engine and exported to FF9. So every effect is BAKED into the sequence as the model's own command and
// `streamWritable` is false — exactly the SNTp/Sony/XG shape above.
//
// TWO DS-SPECIFIC FACTS THE CARRIER TEXT CARRIES, because they are the opposite of the PlayStation's:
//   * THE ENVELOPE IS INVERTED. A DS `0xD0`..`0xD3` rate is 127 = FASTEST, while the PS1 fields the model
//     writes are 0 = fastest; a raw copy would invert every envelope (the same class of defect docs/88
//     records for FF5). The import inverts and quantises (decay/sustain 127 -> 4-bit, release -> 5-bit).
//   * THERE IS NO HARDWARE REVERB. The DS has no echo/reverb unit at all, so the import emits no send and
//     the song is dry; the model's reverb switch is the user's later avenue (Song Info's Reverb card) and
//     the FF9 writer substitutes its header template while still writing no `0xC2` (docs/120 §4.6).
// The DS "modulation" (0xCA..0xCD) is a driver-software LFO, not a chip LFO; it is carried as the model's
// B4/B8/BC family, which is also software, so no instrument-standard row is needed for it.
constexpr DriverInstrumentProfile kCtDs = makeProfile(
    "ctds", false,
    Methods{baked("0xA3 Volume baked from SSEQ 0xC1/0xD5 + note velocity"),
            baked("0xAA Pan baked from SSEQ 0xC0"),
            unsupportedWith("DS has no hardware reverb/echo: the import is dry (no 0xC2 send)"),
            baked("0xAD AttackRate baked from SSEQ 0xD0 (inverted: DS 127=fast)"),
            baked("0xB1 SustainRate baked from the SBNK record"),
            baked("0xBB SustainMode baked from the SBNK record"),
            baked("0xB2 ReleaseRate baked from SSEQ 0xD3 (inverted, 5-bit)"),
            baked("0xA1 ProgramChange per SBNK key-split region")},
    Methods{baked("0xA3 Volume baked from SSEQ 0xC1/0xD5 + note velocity"),
            baked("0xAA Pan baked from SSEQ 0xC0 and the drum record"),
            unsupportedWith("DS has no hardware reverb/echo: the import is dry (no 0xC2 send)"),
            baked("0xAD AttackRate baked from SSEQ 0xD0 (inverted: DS 127=fast)"),
            baked("0xB1 SustainRate baked from the SBNK drum record"),
            baked("0xBB SustainMode baked from the SBNK drum record"),
            baked("0xB2 ReleaseRate baked from SSEQ 0xD3 (inverted, 5-bit)"),
            baked("0xA1 ProgramChange per SBNK drum-kit key")});

constexpr DriverInstrumentProfile kFf3Ds = makeProfile("ff3ds", false, kCtDs.melodic, kCtDs.drum);
constexpr DriverInstrumentProfile kFf4Ds = makeProfile("ff4ds", false, kCtDs.melodic, kCtDs.drum);
// The general Nitro row: same format and same transcode, only the game is unidentified.
constexpr DriverInstrumentProfile kNds = makeProfile("nds", false, kCtDs.melodic, kCtDs.drum);

// FINAL FANTASY X — SQUARE PS2 / SPU2 (2026-10-21, docs/122/123). The WD REGION records carry the
// envelope as the hardware ADSR1/ADSR2 words (exactly like the Sony/TOSE/XG records above), so the
// four envelope effects are baked from the WD side; volume/pan/expression are BGM-stream commands the
// import bakes into the model (0x22 -> 0xA3, 0x26 -> 0xAA; expression rides 0xA8); key splits are WD
// regions resolved to a per-note program pick at import (the XG/sony nearest-region rule), which is
// what the KeySplit slot's text promises. The stream has NO reverb-send command at all — no reverb
// opcode appears anywhere in the 92-song corpus (docs/123 §123.3), so Reverb is unsupported by
// measurement, not by omission. The sequence-level ADSR overrides 0x31/0x34/0x35 are consumed and
// reported as import diagnostics rather than mapped (P3's effect work, docs/123 §123.8 item 5).
constexpr DriverInstrumentProfile kFfx = makeProfile(
    "ffx", false,
    Methods{baked("0xA3 Volume baked from SquarePS2 0x22 channel volume"),
            baked("0xAA Pan baked from SquarePS2 0x26 signed pan"),
            baked("0xC2 send defaulted ON for every track (no reverb opcode exists; the oracle "
                  "shows the driver managing EON broadly)"),
            baked("0xAD AttackRate baked from WD region ADSR1"),
            baked("0xB1 SustainRate baked from WD region ADSR2"),
            baked("0xBB SustainMode baked from WD region ADSR2 mode"),
            baked("0xB2 ReleaseRate baked from WD region ADSR2"),
            baked("0xA1 ProgramChange per WD instrument (regions flattened per key at import)")},
    Methods{baked("0xA3 Volume baked from SquarePS2 0x22 channel volume"),
            baked("0xAA Pan baked from SquarePS2 0x26 signed pan"),
            baked("0xC2 send defaulted ON for every track (no reverb opcode exists; the oracle "
                  "shows the driver managing EON broadly)"),
            baked("0xAD AttackRate baked from WD region ADSR1"),
            baked("0xB1 SustainRate baked from WD region ADSR2"),
            baked("0xBB SustainMode baked from WD region ADSR2 mode"),
            baked("0xB2 ReleaseRate baked from WD region ADSR2"),
            baked("0xA1 ProgramChange per WD drum key (regions flattened per key at import)")});

// ---- N-SPC (Nintendo SPC700): ActRaiser / ActRaiser 2 / Super Mario World (docs/132) -----------
//
// The instrument table's six-byte slot CARRIES the envelope (ADSR1/ADSR2, or a GAIN byte when
// ADSR1's mode bit is clear) beside the SRCN and the two pitch bytes — so the four envelope rows
// are native per-instrument data, the one place the family differs from the AKAO SNES rows. What
// the table does NOT carry is any mix field: volume, pan and echo are sequence commands ($ED/$EE,
// $E1/$E2, $F5/$F6), so those stay baked. Key split IS the program resolver: a melodic `$E0` byte
// names a logical program (BGM base / `$0FE0` lookup), a percussion status byte names a slot.
constexpr Methods kMelodicNinSpc = {
    baked("$ED/$EE Volume/Fade"), baked("$E1/$E2 Pan/Fade"), baked("$F5/$F6 EchoOn/Off"),
    baked("slot +1 ADSR1 attack"), baked("slot +2 ADSR2 sustain rate"),
    baked("slot +2 ADSR2 sustain level"), baked("slot +2 ADSR2 release"),
    baked("$E0 ProgramChange per resolved slot")};
constexpr DriverInstrumentProfile kActraiser = makeProfile("actraiser", false, kMelodicNinSpc, kMelodicNinSpc);
constexpr DriverInstrumentProfile kActraiser2 =
    makeProfile("actraiser2", false, kMelodicNinSpc, kMelodicNinSpc);
constexpr DriverInstrumentProfile kSmw = makeProfile("smw", false, kMelodicNinSpc, kMelodicNinSpc);
// SUPER MARIO ALL-STARS (2026-10-25 audit round): the same Earlier dialect and the same instrument
// table layout as Super Mario World, so the same methods row; the row exists because every
// catalogue driver must have a profile and an All-Stars session is its own driver id.
constexpr DriverInstrumentProfile kSmas = makeProfile("smas", false, kMelodicNinSpc, kMelodicNinSpc);
// SUPER METROID (the RD1 profile): the same six-byte instrument slot as the rest of the N-SPC family
// (SRCN, ADSR1, ADSR2, GAIN, two pitch bytes) and the same sequence commands for volume, pan and
// echo, so the same methods row. Its own row because a Super Metroid session is its own driver id.
constexpr DriverInstrumentProfile kSuperMetroid =
    makeProfile("supermetroid", false, kMelodicNinSpc, kMelodicNinSpc);

// ---- SD2: AKAO SNES V3-SD2 (docs/133) -----------------------------------------------------------------
//
// The same V3 command family as FF5, so the same rows — `$D2`/`$D4`/`$E2`-`$E3`/`$EB`-`$EE`/`$EA`
// all exist with the same meanings. The SD2-only differences ($F5-$F7 no-ops, $FC/$FD split) are
// sequence-level control commands, not instrument fields, so nothing here changes.
constexpr DriverInstrumentProfile kSd2 = makeProfile(
    "sd2", false,
    Methods{baked("$D2 Volume"), baked("$D4 Pan"), baked("$E2/$E3 EchoOn/Off"),
            baked("$EB AttackRate"), baked("$ED SustainRate"), unsupported(),
            baked("$EE ReleaseRate"), baked("$EA ProgramChange per region")},
    Methods{baked("$D2 Volume"), baked("$D4 Pan"), baked("$E2/$E3 EchoOn/Off"),
            baked("$EB AttackRate"), baked("$ED SustainRate"), unsupported(),
            baked("$EE ReleaseRate"), baked("$EA ProgramChange per key record")});

// ---- SUZUKI SNES: SD3 / SMRPG (docs/134) ----------------------------------------------------------------
//
// Input-only like the N-SPC rows above: no writer of its own yet, so every field the driver reads
// is baked into the model by the importer. Volume/pan/echo are sequence commands ($E2/$E7/$FA-$FB),
// the envelope is the per-SRCN ADSR table (read at import), and $DE names the SRCN-table program.
constexpr Methods kMelodicSuzukiSnes = {
    baked("$E2 Volume"), baked("$E7 Pan"), baked("$FA/$FB EchoOn/Off"),
    baked("SRCN table ADSR1 attack"), baked("SRCN table ADSR2 sustain rate"),
    baked("SRCN table ADSR2 sustain level"), baked("KOFF release"),
    baked("$DE ProgramChange per SRCN-table program")};
constexpr DriverInstrumentProfile kSd3 = makeProfile("sd3", false, kMelodicSuzukiSnes, kMelodicSuzukiSnes);
constexpr DriverInstrumentProfile kSmrpg =
    makeProfile("smrpg", false, kMelodicSuzukiSnes, kMelodicSuzukiSnes);
constexpr DriverInstrumentProfile kLufia1 =
    makeProfile("lufia1", false, kMelodicSuzukiSnes, kMelodicSuzukiSnes);
constexpr DriverInstrumentProfile kLufia2 =
    makeProfile("lufia2", false, kMelodicSuzukiSnes, kMelodicSuzukiSnes);

// ---- MMX2: CAPCOM SNES "V3" (docs/237) ----------------------------------------------------------------
//
// The instrument effects live in the BANK ROWS (the 6-byte instrument table: raw S-DSP
// ADSR1/ADSR2/GAIN), applied by the bridge's controls; the stream commands are the driver's
// own `$07`/`$18`/`$1A`/`$1B`/`$1C` bytes. The rows name what the import bakes.
constexpr DriverInstrumentProfile kMmx2 = makeProfile(
    "mmx2", false,
    Methods{baked("0xA3 Volume through the driver's 17-point curve (byte-verbatim at $0C6C)"),
            baked("0xAA Pan through the biased-byte linear map, centre preserved"),
            baked("0xC2/0xC1 echo on/off; EDL/EFB/FIR presets [?]: the boot regs ride the model"),
            baked("0xAD AttackRate from the instrument row's raw S-DSP ADSR1"),
            baked("0xB1 SustainRate from the instrument row's raw S-DSP ADSR2"),
            baked("0xBB SustainMode from the instrument row's raw S-DSP ADSR2"),
            baked("0xB2 ReleaseRate from the instrument row's raw S-DSP ADSR2 (GAIN override [?])"),
            baked("0xA1 ProgramChange per bank row (program -> row map)")},
    Methods{baked("0xA3 Volume through the driver's 17-point curve"),
            baked("0xAA Pan through the biased-byte linear map"),
            baked("0xC2/0xC1 echo on/off"),
            baked("0xAD AttackRate from the instrument row's raw S-DSP ADSR1"),
            baked("0xB1 SustainRate from the instrument row's raw S-DSP ADSR2"),
            baked("0xBB SustainMode from the instrument row's raw S-DSP ADSR2"),
            baked("0xB2 ReleaseRate from the instrument row's raw S-DSP ADSR2"),
            baked("0xA1 ProgramChange per bank row (no drum kit: the driver has none)")});

constexpr DriverInstrumentProfile kMmx1 = makeProfile(
    "mmx1", false,
    Methods{baked("0xA3 Volume through the driver's 17-point curve (byte-verbatim at $0C51)"),
            baked("0xAA Pan through the biased-byte linear map, centre preserved"),
            baked("0xC2/0xC1 echo on/off; EDL/EFB/FIR presets [?]: the boot regs ride the model"),
            baked("0xAD AttackRate from the instrument row's raw S-DSP ADSR1"),
            baked("0xB1 SustainRate from the instrument row's raw S-DSP ADSR2"),
            baked("0xBB SustainMode from the instrument row's raw S-DSP ADSR2"),
            baked("0xB2 ReleaseRate from the instrument row's raw S-DSP ADSR2 (GAIN override [?])"),
            baked("0xA1 ProgramChange per bank row (program -> row map)")},
    Methods{baked("0xA3 Volume through the driver's 17-point curve"),
            baked("0xAA Pan through the biased-byte linear map"),
            baked("0xC2/0xC1 echo on/off"),
            baked("0xAD AttackRate from the instrument row's raw S-DSP ADSR1"),
            baked("0xB1 SustainRate from the instrument row's raw S-DSP ADSR2"),
            baked("0xBB SustainMode from the instrument row's raw S-DSP ADSR2"),
            baked("0xB2 ReleaseRate from the instrument row's raw S-DSP ADSR2"),
            baked("0xA1 ProgramChange per bank row (no drum kit: the driver has none)")});

constexpr DriverInstrumentProfile kCapcomV3 = makeProfile(
    "capcomv3", false,
    Methods{baked("0xA3 Volume through the driver's 17-point curve (byte-verbatim at $0C51)"),
            baked("0xAA Pan through the biased-byte linear map, centre preserved"),
            baked("0xC2/0xC1 echo on/off; EDL/EFB/FIR presets [?]: the boot regs ride the model"),
            baked("0xAD AttackRate from the instrument row's raw S-DSP ADSR1"),
            baked("0xB1 SustainRate from the instrument row's raw S-DSP ADSR2"),
            baked("0xBB SustainMode from the instrument row's raw S-DSP ADSR2"),
            baked("0xB2 ReleaseRate from the instrument row's raw S-DSP ADSR2 (GAIN override [?])"),
            baked("0xA1 ProgramChange per bank row (program -> row map)")},
    Methods{baked("0xA3 Volume through the driver's 17-point curve"),
            baked("0xAA Pan through the biased-byte linear map"),
            baked("0xC2/0xC1 echo on/off"),
            baked("0xAD AttackRate from the instrument row's raw S-DSP ADSR1"),
            baked("0xB1 SustainRate from the instrument row's raw S-DSP ADSR2"),
            baked("0xBB SustainMode from the instrument row's raw S-DSP ADSR2"),
            baked("0xB2 ReleaseRate from the instrument row's raw S-DSP ADSR2"),
            baked("0xA1 ProgramChange per bank row (no drum kit: the driver has none)")});

// ---- IMPULSE TRACKER: THE PC TRACKER (2026-10-24, docs/138) ---------------------------------------
//
// IT is the first row in this table that is NOT a console music system: a software mixer on a PC. Its
// instrument data is rich — a 120-key map to samples, a global/default volume and pan, and three
// multi-point envelopes — but this build does not PLAY an IT instrument directly: the import bakes every
// one of those fields into the canonical sequence (docs/140), and the `.it` writer re-expresses the baked
// model (docs/141). So every row is `SequenceEvent` (a declaration of what the import bakes), the
// envelope fields name the volume envelope's segments, KeySplit is the per-note 0xA1 program that selects
// the key map's sample, and `streamWritable` stays false: the writer produces a MODULE from the canonical
// model, not a native instrument stream the bake could write into. Reverb is `Unsupported` for the user's
// own reason — "No reverb is used in Impulse Tracker" — and the import emits no send, so a session reads
// dry rather than showing a leftover preset.
//
// The melodic and drum rows are identical because IT draws no distinction at the instrument level: a
// percussion instrument is just an instrument whose key map happens to be a kit, and the same baked
// volume/pan/envelope/program law applies to it.
constexpr DriverInstrumentProfile kIt = makeProfile(
    "it", false,
    Methods{baked("0xA3/0xA8 Volume baked from the volume column + envelope + channel/global volume"),
            baked("0xAA/0xAB Pan baked from the pan envelope + Xxx / Pxy effect"),
            unsupportedWith("Impulse Tracker has no reverb unit: the import is dry (no 0xC2 send)"),
            baked("0xAD AttackRate baked from the volume envelope's attack segment"),
            baked("0xB1 SustainRate baked from the volume envelope's sustain segment"),
            baked("0xBB SustainMode baked from the envelope's sustain flag"),
            baked("0xB2 ReleaseRate baked from the volume envelope's release segment"),
            baked("0xA1 ProgramChange per key-map region / octave copy")},
    Methods{baked("0xA3/0xA8 Volume baked from the volume column + envelope + channel/global volume"),
            baked("0xAA/0xAB Pan baked from the pan envelope + Xxx / Pxy effect"),
            unsupportedWith("Impulse Tracker has no reverb unit: the import is dry (no 0xC2 send)"),
            baked("0xAD AttackRate baked from the volume envelope's attack segment"),
            baked("0xB1 SustainRate baked from the volume envelope's sustain segment"),
            baked("0xBB SustainMode baked from the envelope's sustain flag"),
            baked("0xB2 ReleaseRate baked from the volume envelope's release segment"),
            baked("0xA1 ProgramChange per key-map region / octave copy")});

// ---- NINTENDO 64: EAD AUDIOSEQ / MUSIC MACRO LANGUAGE (2026-11-08, docs/165-170) --------------------
//
// Source-only playback through this build's PlayStation SPU model, exactly like the NDS rows: every field
// the driver reads is baked into the model by the importer. Volume/pan/reverb are MML channel commands;
// the envelope is the source's own script + release law measured at import into the PSX ADSR fields
// (docs/167 section 167.5.2); the instrument selector is resolved through the ABI's operand ranges
// (instrument / percussion / synthetic wave / font SFX list) and baked as one 0xA1 program per resolved
// (font, operand, key). The family is also an OUTPUT target, but its writer emits a sequence stream, not
// an instrument stream, so these rows describe what the import bakes — `streamWritable` stays false.
constexpr DriverInstrumentProfile kN64 = makeProfile(
    "n64", false,
    Methods{baked("0xA3 Volume baked from the MML channel volume (+ UQ4.4 gain)"),
            baked("0xAA Pan baked from the MML channel/layer pan"),
            baked("0xC2 send baked from the MML reverb command; the character is the target's preset"),
            baked("0xAD AttackRate baked from the measured envelope script (PSX field choice)"),
            baked("0xB1 SustainRate baked from the measured envelope script"),
            baked("0xBB SustainMode baked from the measured envelope script"),
            baked("0xB2 ReleaseRate baked from the measured envelope script / release-rate law"),
            baked("0xA1 ProgramChange per resolved instrument/percussion/wave/SFX operand and key")},
    Methods{baked("0xA3 Volume baked from the MML channel volume (+ UQ4.4 gain)"),
            baked("0xAA Pan baked from the MML channel/layer pan"),
            baked("0xC2 send baked from the MML reverb command; the character is the target's preset"),
            baked("0xAD AttackRate baked from the measured envelope script (PSX field choice)"),
            baked("0xB1 SustainRate baked from the measured envelope script"),
            baked("0xBB SustainMode baked from the measured envelope script"),
            baked("0xB2 ReleaseRate baked from the measured envelope script / release-rate law"),
            baked("0xA1 ProgramChange per drum-kit key (drum rows baked at kPercussionProgramBase)")});

// The table, in the registry's own order (ff7, ff8, ff9, ff1..ff6, then the two PlayStation non-AKAO
// systems and their per-game rows). Order is data so a caller that lists drivers and their profiles
// cannot put them in two different orders.
constexpr DriverInstrumentProfile kGc = makeProfile(
    "gc", false,
    Methods{baked("0xA3 Volume from the bank velocity-region volume (first layer only)"),
            unsupportedWith("GC pan/expression laws are unmeasured: the import is centred"),
            unsupportedWith("GC reverb/room table is unmeasured: the import is dry"),
            unsupported(),
            unsupported(),
            unsupported(),
            unsupported(),
            baked("0xA1 ProgramChange per IBNK instrument/region")},
    Methods{baked("0xA3 Volume from the bank velocity-region volume (first layer only)"),
            unsupportedWith("GC pan/expression laws are unmeasured: the import is centred"),
            unsupportedWith("GC reverb/room table is unmeasured: the import is dry"),
            unsupported(),
            unsupported(),
            unsupported(),
            unsupported(),
            baked("0xA1 ProgramChange per IBNK instrument/region")});

constexpr DriverInstrumentProfile kProfiles[] = {kFf7,    kFf8,     kFf9,    kFf1,    kFf2,
                                                 kFf3,    kFf4,     kFf5,    kFf6,    kMmx2,    kMmx1,    kCapcomV3,
                                                 kCt,
                                                 kRd,     kFf5Psx,  kFf1Psx, kFf6Psx, kCtPsx,
                                                 kXgPsx,  kFftPsx, kPe,     kFfx,    kCtDs,   kFf3Ds,  kFf4Ds,
                                                 kNds,    kN64,     kActraiser, kActraiser2, kSmw,
                                                 kSmas,   kSuperMetroid, kSd2, kSd3,    kSmrpg,  kLufia1, kLufia2, kIt,
                                                 kGc};

constexpr const DriverInstrumentProfile* findProfile(std::string_view id) noexcept {
  for (const DriverInstrumentProfile& profile : kProfiles) {
    if (profile.driverId == id) return &profile;
  }
  return nullptr;
}

// ---------------------------------------------------------------------------------------------------
// The compile-time checks that keep the table honest.
// ---------------------------------------------------------------------------------------------------
//
// They exist because a capability table is exactly the kind of data that is edited once and never re-read:
// a wrong row would make the instrument tab promise a field the driver does not have, or make the bake
// skip an effect the stream could have carried. Each check is written against the FORMAT's generation
// (config::driver.h's AkaoVersion), not against the ids, so a renamed id cannot quietly pass it.

[[nodiscard]] constexpr const MusicSystemDriver* driverRowFor(std::string_view id) noexcept {
  for (const MusicSystemDriver& driver : drivers()) {
    if (driver.id == id) return &driver;
  }
  return nullptr;
}

// Every registry row has a profile, and every profile names a registry row. A driver added without an
// answer is a build error, not a UI column that silently reads "unknown".
[[nodiscard]] constexpr bool profilesCoverTheRegistry() noexcept {
  for (const MusicSystemDriver& driver : drivers()) {
    if (findProfile(driver.id) == nullptr) return false;
  }
  for (const DriverInstrumentProfile& profile : kProfiles) {
    if (driverRowFor(profile.driverId) == nullptr) return false;
  }
  return true;
}

// A NATIVE INSTRUMENT-DATA CLAIM IS FF8/FF9'S ALONE. VERSION_3_0 and above is where instruments become
// multisample and drum records carry the three defaults (docs/79 sections 79.2-79.5); below that boundary
// the bank is one record per sample with no volume/pan/reverb fields. A row that claims otherwise would
// make the tab show a NATIVE badge for a field no driver can read.
[[nodiscard]] constexpr bool nativeDataClaimsAreHonest() noexcept {
  for (const DriverInstrumentProfile& profile : kProfiles) {
    const MusicSystemDriver* driver = driverRowFor(profile.driverId);
    if (driver == nullptr) continue;
    const bool isV3 = akaoVersionFamily(driver->akaoVersion) == AkaoVersionFamily::Ps1 &&
                      driver->akaoVersion >= AkaoVersion::V3_0;
    for (const Methods* methods : {&profile.melodic, &profile.drum}) {
      for (const EffectMethod& method : *methods) {
        if (method.storage == EffectStorage::NativeInstrumentData && !isV3) return false;
        if (method.nativeStorage == EffectStorage::NativeInstrumentData && !isV3) return false;
      }
    }
  }
  return true;
}

// A SEQUENCE-INSTRUMENT CLAIM IS FF7'S ALONE: the `0xEC` kit is VERSION_1_0's mechanism (docs/12 section
// 8), and FF8/FF9 move drum mode out of the sequence into `FE 04` with the kit outside it (docs/77).
[[nodiscard]] constexpr bool sequenceInstrumentClaimsAreHonest() noexcept {
  for (const DriverInstrumentProfile& profile : kProfiles) {
    const MusicSystemDriver* driver = driverRowFor(profile.driverId);
    if (driver == nullptr) continue;
    const bool isV1 = akaoVersionFamily(driver->akaoVersion) == AkaoVersionFamily::Ps1 &&
                      driver->akaoVersion < AkaoVersion::V3_0;
    for (const Methods* methods : {&profile.melodic, &profile.drum}) {
      for (const EffectMethod& method : *methods) {
        if (method.storage == EffectStorage::SequenceInstrument && !isV1) return false;
        if (method.nativeStorage == EffectStorage::SequenceInstrument && !isV1) return false;
      }
    }
  }
  return true;
}

// THE ONLY WRITABLE STREAM IS THE ONE THE BUILD PLAYS. If a driver claims a writable sequence stream while
// the build has no encoder for it, the instrument tab would offer a bake that cannot be written.
[[nodiscard]] constexpr bool writableStreamsAreImplemented() noexcept {
  for (const DriverInstrumentProfile& profile : kProfiles) {
    if (!profile.streamWritable) continue;
    if (profile.driverId != kDefaultDriverId) return false;
  }
  return true;
}

// FF8/FF9 MELODIC REGIONS HAVE NO PAN OR REVERB FIELD, and the table must not imply they do: docs/79
// section 79.5 measured the melodic voice setup's complete store list and neither appears. The row's
// nativeStorage must be Unsupported for those two effects, and the build's storage must be baked. This is
// the one row a careless edit is most likely to "improve" wrongly.
[[nodiscard]] constexpr bool v3MelodicPanReverbAreBaked() noexcept {
  for (const DriverInstrumentProfile& profile : {kFf8, kFf9}) {
    for (const InstrumentEffect effect : {InstrumentEffect::Pan, InstrumentEffect::Reverb}) {
      const EffectMethod& method = profile.melodic[static_cast<std::size_t>(effect)];
      if (method.nativeStorage != EffectStorage::Unsupported) return false;
      if (method.storage != EffectStorage::SequenceEvent) return false;
    }
  }
  return true;
}

// THE KEY-SPLIT ROW IS THE MULTISAMPLE CAPABILITY, and it must agree with the registry's own `multisample`
// flag: the two descriptions of the same fact are checked against each other rather than trusted.
[[nodiscard]] constexpr bool keySplitAgreesWithMultisampleFlag() noexcept {
  for (const DriverInstrumentProfile& profile : kProfiles) {
    const MusicSystemDriver* driver = driverRowFor(profile.driverId);
    if (driver == nullptr) continue;
    const bool native =
        profile.melodic[static_cast<std::size_t>(InstrumentEffect::KeySplit)].storage ==
        EffectStorage::NativeInstrumentData;
    if (native != driver->multisample) return false;
  }
  return true;
}

static_assert(profilesCoverTheRegistry(),
              "a driver in config::drivers() has no DriverInstrumentProfile (or a profile names no "
              "driver): every music system must answer where its instrument effects live");
static_assert(nativeDataClaimsAreHonest(),
              "a driver claims NativeInstrumentData outside AKAO VERSION_3_0+: only FF8/FF9 instrument "
              "records carry volume, pan, reverb and per-region envelope fields (docs/79 sections 79.2-79.5)");
static_assert(sequenceInstrumentClaimsAreHonest(),
              "a driver claims a sequence-resident instrument record outside AKAO VERSION_1_0: the 0xEC "
              "drum kit is FF7's mechanism only (docs/12 section 8, docs/77 section 2)");
static_assert(writableStreamsAreImplemented(),
              "a driver claims a writable sequence stream but this build only encodes AKAO VERSION_1_0 "
              "(the FF7 driver); add the encoder in the same change as the claim");
static_assert(v3MelodicPanReverbAreBaked(),
              "FF8/FF9 melodic regions carry no pan and no reverb (docs/79 section 79.5): those rows must "
              "stay Unsupported-natively and baked, and a row claiming otherwise makes the tab promise a "
              "field the driver's voice setup never reads");
static_assert(keySplitAgreesWithMultisampleFlag(),
              "the key-split storage row and MusicSystemDriver::multisample describe the same capability "
              "and disagree: fix one of them rather than leaving two sources of truth");

}  // namespace

double instrumentVolumeGain(int raw) noexcept {
  // The driver's two-way law (docs/79 section 79.3.1): 0 is the "no scaling" branch, everything else is
  // raw/128. Clamped, because a malformed record must not become louder than unity.
  if (raw <= 0) return 1.0;
  const int clamped = raw > kInstrumentVolumeMax ? kInstrumentVolumeMax : raw;
  return static_cast<double>(clamped) / 128.0;
}

const DriverInstrumentProfile* instrumentProfileForDriver(std::string_view driverId) noexcept {
  return findProfile(driverId);
}

const DriverInstrumentProfile& instrumentProfileFor(const MusicSystemDriver& driver) noexcept {
  const DriverInstrumentProfile* profile = findProfile(driver.id);
  // The static_assert above proves this cannot be null, but the fallback keeps the reference contract
  // even if a future edit broke the check while compiling an old translation unit.
  return profile != nullptr ? *profile : kProfiles[0];
}

const DriverInstrumentProfile& defaultInstrumentProfile() noexcept {
  const MusicSystemDriver& driver = defaultDriver();
  return instrumentProfileFor(driver);
}

std::array<InstrumentEffectPlan, kInstrumentEffectCount> planInstrumentEffects(
    const DriverInstrumentProfile& profile, InstrumentKind kind) noexcept {
  std::array<InstrumentEffectPlan, kInstrumentEffectCount> plan{};
  for (int i = 0; i < kInstrumentEffectCount; ++i) {
    const auto effect = static_cast<InstrumentEffect>(i);
    plan[static_cast<std::size_t>(i)] = InstrumentEffectPlan{effect, kind, profile.method(effect, kind)};
  }
  return plan;
}

const char* instrumentEffectNameKey(InstrumentEffect effect) noexcept {
  switch (effect) {
    case InstrumentEffect::Volume: return "instrument.effect.volume";
    case InstrumentEffect::Pan: return "instrument.effect.pan";
    case InstrumentEffect::Reverb: return "instrument.effect.reverb";
    case InstrumentEffect::AttackRate: return "instrument.effect.attack";
    case InstrumentEffect::SustainRate: return "instrument.effect.sustainrate";
    case InstrumentEffect::SustainMode: return "instrument.effect.sustainmode";
    case InstrumentEffect::ReleaseRate: return "instrument.effect.release";
    case InstrumentEffect::KeySplit: return "instrument.effect.keysplit";
  }
  return "instrument.effect.volume";
}

const char* effectStorageNameKey(EffectStorage storage) noexcept {
  switch (storage) {
    case EffectStorage::NativeInstrumentData: return "instrument.storage.native";
    case EffectStorage::SequenceInstrument: return "instrument.storage.kit";
    case EffectStorage::SequenceEvent: return "instrument.storage.baked";
    case EffectStorage::Unsupported: return "instrument.storage.unsupported";
  }
  return "instrument.storage.unsupported";
}

bool regionCoversKey(const InstrumentRegion& region, int key) noexcept {
  const int low = region.lowKey <= region.highKey ? region.lowKey : region.highKey;
  const int high = region.lowKey <= region.highKey ? region.highKey : region.lowKey;
  return key >= low && key <= high;
}

const InstrumentRegion* firstRegionForKey(const InstrumentRegion* regions, std::size_t count,
                                          int key) noexcept {
  if (regions == nullptr) return nullptr;
  for (std::size_t i = 0; i < count; ++i) {
    if (regionCoversKey(regions[i], key)) return &regions[i];
  }
  return nullptr;
}

const InstrumentDrumRecord* drumRecordForKey(const InstrumentDrumRecord* records, std::size_t count,
                                             int key) noexcept {
  if (records == nullptr) return nullptr;
  for (std::size_t i = 0; i < count; ++i) {
    if (records[i].key == key) return &records[i];
  }
  // FF7's kit is twelve records read as `record[note % 12]` (keys 24..35, docs/12 section 8); a caller
  // handing this function the absolute key the driver wrote must land on the same record the driver does.
  if (count == 12) {
    const int wrapped = 24 + (((key % 12) + 12) % 12);
    for (std::size_t i = 0; i < count; ++i) {
      if (records[i].key == wrapped) return &records[i];
    }
  }
  return nullptr;
}

InstrumentEffectValues effectValuesFromRegion(const InstrumentRegion& region) noexcept {
  InstrumentEffectValues values;
  values.volume = region.volume;
  values.pan = region.pan;
  values.reverb = region.reverb;
  values.envelope = region.envelope;
  values.hasEnvelope = true;
  return values;
}

InstrumentEffectValues effectValuesFromDrumRecord(const InstrumentDrumRecord& record) noexcept {
  InstrumentEffectValues values;
  values.volume = record.volume;
  values.pan = record.pan;
  values.reverb = record.reverb;
  values.envelope = record.envelope;
  values.hasEnvelope = true;
  return values;
}

std::array<std::uint8_t, 8> composeInstrumentEnvelope(
    const std::array<std::uint8_t, 8>& articulation, const InstrumentEnvelope& envelope) noexcept {
  std::array<std::uint8_t, 8> fields = articulation;
  // ATTACK: the low seven bits are the rate; bit 7 is the exponential-attack flag, which is ADSR1 bit 15
  // and therefore field 5's bit 2 in this encoding (`adsrFromFields`). The articulation's own mode is
  // REPLACED, not kept - the driver's composition masks ADSR1 with 0x80FF and ORs the region's whole byte
  // back in, so a region attack of 0x00 really does mean linear.
  fields[0] = static_cast<std::uint8_t>(envelope.attack & 0x7F);
  fields[5] = static_cast<std::uint8_t>((envelope.attack & 0x80) != 0 ? 4 : 0);
  // SUSTAIN RATE, SUSTAIN MODE and RELEASE RATE come from the record; the decay rate, the sustain LEVEL and
  // the release MODE stay the articulation's own (the two `& 0x20`/`& 0x80FF` masks in the driver).
  fields[3] = static_cast<std::uint8_t>(envelope.sustainRate & 0x7F);
  // The model stores the driver's mode NUMBERS (0/3/5/7); ADSR2's two bits are selected by mode & 6
  // (3 -> bit 14, 5 -> bit 15, 7 -> both), which is the same mapping `sustainModeBits` performs.
  fields[6] = static_cast<std::uint8_t>(envelope.sustainMode & 0x06);
  fields[4] = static_cast<std::uint8_t>(envelope.releaseRate & 0x1F);
  return fields;
}

bool supportsPerInstrumentSampleTuning(std::string_view driverId) noexcept {
  const MusicSystemDriver* driver = driverById(driverId);
  if (driver == nullptr) return false;
  switch (driver->akaoVersion) {
    case AkaoVersion::V3_1:
    case AkaoVersion::V3_2:
    case AkaoVersion::Nes2A03:
      return false;
    default:
      return true;
  }
}

}  // namespace akseq::config
