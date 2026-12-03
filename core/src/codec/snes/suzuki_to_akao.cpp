// Akao Sequencer — the SuzukiSnes playback bridge implementation. See the header for the
// contract; docs/134 §6 has the mapping table with each row's evidence.
//
// The Build helpers (pushNote / pushTie / pushRest / ensureOctave / emitTempo) are CLONES of
// ninspc_to_akao.cpp's — the length splitter, the gate-gap rest and the octave marker must be
// byte-identical between the two bridges or the same landed span would play differently
// depending on which family it came from.

#include "akseq/codec/snes/suzuki_to_akao.h"

#include "akseq/chip/psx_reverb.h"  // psxReverbFromEchoDelay: the export-side preset law
#include "akseq/codec/snes/akao_snes_v1.h"           // kBpmPerPeriod
#include "akseq/codec/snes/akao_snes_v3_convert.h"   // kFf5*RateToFf7: the S-DSP->SPU field laws
#include "akseq/codec/snes/akao_snes_v4_convert.h"  // ff6SplitNoteLength / ff6Ff7NoteOpcode

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// FF7's note-byte laws (akao_seq.cpp): a note is `key%12 * 11 + lengthIndex`, a tie is
// `0x84 + lengthIndex`, a rest is `13*11 + lengthIndex`.
[[nodiscard]] constexpr std::uint8_t tieOpcode(int lengthIndex) noexcept {
    return static_cast<std::uint8_t>(0x84 + lengthIndex);
}
[[nodiscard]] constexpr std::uint8_t restOpcode(int lengthIndex) noexcept {
    return static_cast<std::uint8_t>(13 * 11 + lengthIndex);
}

[[nodiscard]] std::string hex2(std::uint8_t value) {
    char buffer[8];
    std::snprintf(buffer, sizeof buffer, "%02X", value);
    return buffer;
}

// One track under construction — the ninspc bridge's `Build`, byte-for-byte where the two
// bridges share behaviour (see the file header).
struct Build {
    Track* out = nullptr;
    std::int32_t tick = 0;
    int octave = -1;
    int program = -1;          // the mapped value the last 0xA1 carried
    int lastNoteKey = -1;      // the previous landed note's key (the slur law's comparison)
    // The landed model event this converted note came from, 1-based (0 = none). The player timeline is a
    // re-timed conversion, so the note tools bind through this field (docs/158 §158.8).
    std::uint32_t sourceBinding = 0;

    void pushRaw(std::uint8_t opcode, Category cat, const char* mnemonic,
                 std::initializer_list<std::uint8_t> raw) {
        Event e;
        e.opcode = opcode;
        e.category = cat;
        e.mnemonic = mnemonic;
        e.tick = tick;
        e.operandBytes = static_cast<std::uint8_t>(raw.size());
        std::size_t i = 0;
        for (std::uint8_t v : raw) {
            if (i < e.raw.size()) e.raw[static_cast<std::size_t>(i++)] = v;
        }
        if (e.operandBytes == 1) {
            e.operand = e.raw[0];
            e.signedOperand = static_cast<std::int8_t>(e.raw[0]);
        } else if (e.operandBytes == 2) {
            e.operand = e.raw[0] | (e.raw[1] << 8);
        }
        out->events.push_back(e);
    }

    void pushEvent(const Event& e) {
        out->events.push_back(e);
        tick += e.deltaTime;
    }

    // A note whose span and sounded length are the LANDED model's already-measured pair; the
    // length splitter keeps every emitted opcode consistent with its delta.
    void pushNote(int key, std::int32_t span, std::int32_t sounded, std::size_t* gapCount) {
        sounded = std::clamp(sounded, 1, std::max(1, span));
        const auto split = ff6SplitNoteLength(sounded);
        const int parts = split.parts > 0 ? split.parts : 1;
        std::int32_t used = 0;
        for (int part = 0; part < parts; ++part) {
            const int index = split.parts > 0 ? split.index[part] : 0;
            const int ticks = split.parts > 0 ? split.ticks[part] : std::max(1, sounded);
            ensureOctave(key);
            Event e;
            e.opcode = ff6Ff7NoteOpcode(key, index);
            e.category = part == 0 ? Category::Note : Category::Tie;
            e.mnemonic = part == 0 ? "Note" : "Tie";
            e.tick = tick;
            e.deltaTime = ticks;
            e.duration = std::max(ticks - 2, 0);
            e.key = key;
            if (part == 0) e.target = sourceBinding;
            pushEvent(e);
            used += ticks;
        }
        const std::int32_t gap = span - used;
        if (gap > 0) {
            // The gate-time gap: the target model cuts at delta-2, so the remainder is a REST —
            // the timeline stays exact, and the cut is counted rather than hidden.
            const auto restSplit = ff6SplitNoteLength(gap);
            const int restParts = restSplit.parts > 0 ? restSplit.parts : 1;
            for (int part = 0; part < restParts; ++part) {
                const int index = restSplit.parts > 0 ? restSplit.index[part] : 0;
                const int ticks = restSplit.parts > 0 ? restSplit.ticks[part] : gap;
                Event e;
                e.opcode = restOpcode(index);
                e.category = Category::Rest;
                e.mnemonic = "Rest";
                e.tick = tick;
                e.deltaTime = ticks;
                e.key = -1;
                pushEvent(e);
            }
            if (gapCount != nullptr) ++*gapCount;
        }
    }

    void pushTie(std::int32_t span) {
        const auto split = ff6SplitNoteLength(std::max(1, span));
        const int parts = split.parts > 0 ? split.parts : 1;
        for (int part = 0; part < parts; ++part) {
            const int index = split.parts > 0 ? split.index[part] : 0;
            const int ticks = split.parts > 0 ? split.ticks[part] : std::max(1, span);
            Event e;
            e.opcode = tieOpcode(index);
            e.category = Category::Tie;
            e.mnemonic = "Tie";
            e.tick = tick;
            e.deltaTime = ticks;
            e.duration = std::max(ticks - 2, 0);
            pushEvent(e);
        }
    }

    void pushRest(std::int32_t span) {
        const auto split = ff6SplitNoteLength(std::max(1, span));
        const int parts = split.parts > 0 ? split.parts : 1;
        for (int part = 0; part < parts; ++part) {
            const int index = split.parts > 0 ? split.index[part] : 0;
            const int ticks = split.parts > 0 ? split.ticks[part] : std::max(1, span);
            Event e;
            e.opcode = restOpcode(index);
            e.category = Category::Rest;
            e.mnemonic = "Rest";
            e.tick = tick;
            e.deltaTime = ticks;
            e.key = -1;
            pushEvent(e);
        }
    }

    void ensureOctave(int key) {
        const int oct = key / 12;
        if (octave == oct) return;
        pushRaw(0xA5, Category::Control, "Octave", {static_cast<std::uint8_t>(oct & 0xFF)});
        octave = oct;
    }

    void emitTempo(std::uint16_t period, std::int32_t at) {
        Event e;
        e.opcode = 0xE8;
        e.category = Category::Tempo;
        e.mnemonic = "Tempo";
        e.tick = at;
        e.operandBytes = 2;
        e.raw = {static_cast<std::uint8_t>(period & 0xff), static_cast<std::uint8_t>(period >> 8)};
        e.operand = period;
        out->events.push_back(e);
    }
};

}  // namespace

std::uint16_t suzukiTempoPeriodFor(std::uint8_t tempo) noexcept {
    if (tempo == 0) return 0;  // BPM = 10000 / tempo — 0 is invalid (docs/134 §5)
    const double bpm = 10000.0 / static_cast<double>(tempo);
    const double period = bpm / kBpmPerPeriod;
    if (!(period > 0.0) || period > 65535.0) return 0;
    return static_cast<std::uint16_t>(std::llround(period));
}

SuzukiTargetSong suzukiToAkao(const Sequence& landed, const SuzukiTargetOptions& options) {
    SuzukiTargetSong result;
    if (landed.driver != akao::SourceDriver::SuzukiSnes) {
        result.tally.push_back("REFUSED: the sequence is not a SuzukiSnes landing (driver id " +
                               std::to_string(static_cast<int>(landed.driver)) + ")");
        return result;
    }

    Sequence& out = result.sequence;
    out.driver = akao::SourceDriver::Akao;
    out.ppqn = landed.ppqn;
    out.snesEcho = landed.snesEcho;
    out.tracks.assign(landed.tracks.size(), Track{});

    // The echo state, applied in stream order to the snapshot's captured registers — the same
    // seam the N-SPC bridge uses (docs/132 §2.7). Suzuki's $FA/$FB carry no operands, so only
    // the enable flag moves; the captured EON/EDL/EVOL/FIR stay.
    akao::SnesEchoState echo = landed.snesEcho;
    bool echoTouched = false;

    // VGMTrans resetVars: spcTempo 0x81 (SEQUENCE-shared), spcVolume 100 (per track).
    std::uint8_t spcTempo = 0x81;
    std::size_t drumsEmitted = 0;
    std::size_t gateGaps = 0;
    std::size_t loopMarkers = 0;
    std::size_t kitMisses = 0;
    std::size_t tempoInvalid = 0;
    std::size_t slurTies = 0;
    std::size_t echoCfg = 0;
    std::size_t slides = 0;

    for (std::size_t t = 0; t < landed.tracks.size(); ++t) {
        Build build;
        build.out = &out.tracks[t];
        std::size_t trackDrums = 0;
        std::size_t trackKitMisses = 0;
        int spcVolume = 100;
        // The driver's per-track state the bridge now carries because the target's own events
        // have to be COMPUTED from it (each law measured in the driver's handlers, docs/134
        // follow-up): the instrument-table volume the program change loads, the DD duration
        // rate the gate time scales by, the slur mode, and the pan-LFO operands for restart.
        int instVolume = -1;
        int durationRate = 0;   // $DD: 0 = the full length sounds (the driver's own reading)
        int slidePrevLength = -1;  // $F6: the length operand of the pending slide-from-previous-key
        bool slur = false;
        int panLfoRate = 0;
        int panLfoDepth = 0;

        if (t == 0) {
            // The recognition prologue the AKAO readers look for (the v4 converter's rule).
            build.pushRaw(0xFD, Category::Meter, "TimeSignature", {48, 4});
            build.pushRaw(0xFE, Category::Meter, "Measure", {1, 0});
            if (options.headTempoPeriod > 0) {
                build.emitTempo(options.headTempoPeriod, build.tick);
            }
            if (landed.snesEcho.present && landed.snesEcho.enabled) {
                build.pushRaw(0xC2, Category::Control, "ReverbOn", {});
            }
        }

        for (std::size_t sourceIndex = 0; sourceIndex < landed.tracks[t].events.size(); ++sourceIndex) {
            const Event& e = landed.tracks[t].events[sourceIndex];
            build.sourceBinding = static_cast<std::uint32_t>(sourceIndex) + 1;
            switch (e.category) {
                case Category::Note: {
                    // THE GATE TIME the driver sounds (its main loop, $0EB9-$0ED1): the DD
                    // duration rate scales the span — rate 0 means the FULL length (no gate
                    // cut), 15 sounds span-1, and 1..14 sound span*rate/16 + 1.
                    const auto gateSounded = [&](std::int32_t duration) -> std::int32_t {
                        if (durationRate <= 0) return duration;
                        if (durationRate >= 15) return std::max<std::int32_t>(1, duration - 1);
                        return std::max<std::int32_t>(1, duration * durationRate / 16 + 1);
                    };
                    if (e.mnemonic != nullptr && std::string_view(e.mnemonic) == "Percussion") {
                        // key = 60 + noteIndex (the decode's KEY_BIAS law) -> the kit entry.
                        const int noteIndex = e.key - 60;
                        const auto kitAt = [&](const std::vector<std::int32_t>* map) -> int {
                            return map != nullptr && noteIndex >= 0 &&
                                           noteIndex < static_cast<int>(map->size())
                                       ? (*map)[static_cast<std::size_t>(noteIndex)]
                                       : -1;
                        };
                        const std::int32_t row = kitAt(options.kitRow);
                        if (row >= 0 && row <= 0x7f) {
                            if (build.program != row) {
                                build.pushRaw(0xA1, Category::Control, "ProgramChange",
                                              {static_cast<std::uint8_t>(row)});
                                build.program = row;
                            }
                            // THE KIT ENTRY'S OWN VOLUME: the driver's percussion handler
                            // loads it with the hit exactly as $DE loads an instrument's.
                            const int kitVolume = kitAt(options.kitVolume);
                            if (kitVolume >= 0) {
                                build.pushRaw(0xA8, Category::Control, "Expression",
                                              {static_cast<std::uint8_t>(
                                                  std::clamp(kitVolume, 0, 0x7f))});
                            }
                            // THE KIT ENTRY'S PAN (already >>1 into model units): the driver
                            // writes it over the track's pan and it STAYS until the next pan
                            // event — the model's 0xAA is the same sticky write.
                            const int kitPan = kitAt(options.kitPan);
                            if (kitPan >= 0) {
                                build.pushRaw(0xAA, Category::Control, "Pan",
                                              {static_cast<std::uint8_t>(kitPan & 0x7f)});
                            }
                            // THE PITCH KEY the entry carries (measured: SD3's kits sound at
                            // key $45 regardless of noteIndex); the 60+noteIndex fallback is
                            // the pre-measurement behaviour.
                            const int kitKey = kitAt(options.kitKey);
                            const int drumKey = kitKey >= 0 ? kitKey : e.key;
                            ++trackDrums;
                            build.pushNote(drumKey, e.deltaTime, gateSounded(e.duration),
                                           &gateGaps);
                        } else {
                            ++trackKitMisses;  // counted once per note, reported once per song
                            build.pushNote(e.key, e.deltaTime, gateSounded(e.duration),
                                           &gateGaps);
                        }
                    } else {
                        // NO MELODIC PROGRAM RESTORE: the driver's percussion hit leaves the
                        // kit entry's program loaded (the same variable $DE writes), and a
                        // song that wants the old sound back writes its own $DE.
                        if (slur && e.key == build.lastNoteKey) {
                            // THE SLUR LAW: notes under $F8 do not re-attack. The model has
                            // no legato, so a slur note at the PREVIOUS key becomes a tie
                            // (the envelope keeps running — exactly the driver's effect); a
                            // slur note at a new key still re-attacks, counted.
                            build.pushTie(e.deltaTime);
                            ++slurTies;
                        } else {
                            build.pushNote(e.key, e.deltaTime, gateSounded(e.duration),
                                           &gateGaps);
                        }
                        // THE $F6 SLIDE (the note path $0E15): the note STARTS at the previous
                        // key and ramps to its own key over the $F6 operand's ticks. The
                        // model's 0xA4 is an OFFSET FROM THE NOTE'S OWN KEY cleared at note-on,
                        // so a negative semitone operand of (previous - own) starts the ramp at
                        // the previous key and lands on the true one — the driver's trajectory.
                        if (slidePrevLength >= 0) {
                            if (build.lastNoteKey >= 0 && build.lastNoteKey != e.key) {
                                const int delta = build.lastNoteKey - e.key;
                                build.pushRaw(0xA4, Category::Control, "PitchSlide",
                                              {static_cast<std::uint8_t>(slidePrevLength & 0xff),
                                               static_cast<std::uint8_t>(static_cast<std::int8_t>(
                                                   std::clamp(delta, -128, 127)))});
                                ++slides;
                            }
                            slidePrevLength = -1;
                        }
                    }
                    build.lastNoteKey = e.key;
                    break;
                }
                case Category::Tie:
                    build.pushTie(e.deltaTime);
                    break;
                case Category::Rest:
                    build.pushRest(e.deltaTime);
                    break;
                case Category::Loop: {
                    // D2/D3/D4/D5/D6/D7: counted loops were UNROLLED at decode and the D7
                    // infinite pair travels as the options' ticks, so the markers themselves
                    // carry no bridge event (reported once per conversion below).
                    ++loopMarkers;
                    break;
                }
                case Category::End:
                    // A RAW END IS NOT NECESSARILY THE TRACK'S END (a pattern return or section
                    // boundary mid-stream), and an 0xA0 terminates an AKAO byte stream — writing one
                    // here cut the exported track off at the first boundary. One terminator goes at
                    // the walk's end instead (the fallback below), like the N-SPC bridge's fix.
                    break;
                case Category::Tempo: {
                    std::uint16_t period = 0;
                    if (e.mnemonic != nullptr && std::string_view(e.mnemonic) == "Tempo") {
                        spcTempo = e.raw[0];
                        period = suzukiTempoPeriodFor(spcTempo);
                    } else {  // TempoRel: += int8 (uint8 wrap, VGMTrans SuzukiSnesSeq.cpp:447-455)
                        spcTempo = static_cast<std::uint8_t>(
                            spcTempo + static_cast<std::int8_t>(e.raw[0]));
                        period = suzukiTempoPeriodFor(spcTempo);
                    }
                    if (period > 0) {
                        build.emitTempo(period, build.tick);
                    } else {
                        ++tempoInvalid;
                    }
                    break;
                }
                case Category::Control: {
                    switch (e.opcode) {
                        case 0xc4:  // octave up / down / set, transpose, percussion mode and NOP
                        case 0xc5:  // are FOLDED INTO THE LANDED NOTE KEYS at decode — the state
                        case 0xc6:  // change already happened there, so no bridge event exists
                        case 0xc7:  // to emit (the standing tally line below names them).
                        case 0xec:
                        case 0xed:
                        case 0xee:
                        case 0xef:
                            break;
                        case 0xcf: {
                            // Tuning: source units are int8 * 6.25 cents (SuzukiSnesSeq.cpp:421-425);
                            // the player's 0xD8 is a signed byte over ±11.9 semitones
                            // (player.cpp:947-967, 9.375 cents per unit).
                            const int sourceUnits = static_cast<std::int8_t>(e.raw[0]);
                            const double cents = sourceUnits * 100.0 / 16.0;
                            const int modelUnits = static_cast<int>(
                                std::lround(cents * 128.0 / 1200.0));
                            const int clamped = std::clamp(modelUnits, -128, 127);
                            build.pushRaw(0xD8, Category::Control, "Tuning",
                                          {static_cast<std::uint8_t>(
                                              static_cast<std::int8_t>(clamped))});
                            result.tally.push_back(
                                "a Suzuki tuning of " + std::to_string(static_cast<int>(std::lround(cents))) +
                                " cents was quantised onto the model's 0xD8 grid (9.375 cents "
                                "per unit, rounding within 4.7 cents)");
                            break;
                        }
                        case 0xde: {  // program change
                            int mapped = -1;
                            if (options.programMap != nullptr &&
                                static_cast<std::size_t>(e.raw[0]) < options.programMap->size()) {
                                mapped = (*options.programMap)[e.raw[0]];
                            }
                            if (mapped >= 0 && mapped <= 0x7f) {
                                const auto program = static_cast<std::uint8_t>(mapped);
                                if (build.program != program) {
                                    build.pushRaw(0xA1, Category::Control, "ProgramChange",
                                                  {program});
                                    build.program = program;
                                }
                                // THE INSTRUMENT'S OWN VOLUME, as the model's expression: the
                                // driver's $DE handler loads the volume-table byte with the
                                // program and its DSP write multiplies instrument * track
                                // volume — the model's volume*expression product is the same
                                // shape, so the two-volume law survives intact.
                                int volume = 0x7f;
                                if (options.programVolume != nullptr &&
                                    static_cast<std::size_t>(e.raw[0]) <
                                        options.programVolume->size() &&
                                    (*options.programVolume)[e.raw[0]] >= 0) {
                                    volume = std::clamp(
                                        (*options.programVolume)[e.raw[0]], 0, 0x7f);
                                }
                                instVolume = volume;
                                build.pushRaw(0xA8, Category::Control, "Expression",
                                              {static_cast<std::uint8_t>(volume)});
                            } else if (mapped > 0x7f) {
                                result.tally.push_back(
                                    "a bank with more than 128 melodic rows cannot be addressed "
                                    "by AKAO's one-byte program operand");
                            } else {
                                result.tally.push_back(
                                    "a program change (program " + std::to_string(e.raw[0]) +
                                    ") has no bank row; it keeps the previous program");
                            }
                            break;
                        }
                        case 0xd8:
                            // MEASURED (SMRPG $11C2 / SD3 $11BB): reload the CURRENT program's
                            // ADSR from the tables — exactly the model's 0xB3 Reset ADSR.
                            build.pushRaw(0xB3, Category::Control, "AdsrReset", {});
                            break;
                        case 0xd9:  // MEASURED: the operand is the S-DSP attack-rate nibble
                            build.pushRaw(0xAD, Category::Control, "AdsrAttack",
                                          {kFf5AttackRateToFf7Exp[static_cast<std::size_t>(
                                              e.raw[0] & 0x0f)]});
                            build.pushRaw(0xB7, Category::Control, "AdsrAttackMode",
                                          {(e.raw[0] & 0x0f) == 15 ? kFf5AttackModeLinear
                                                                   : kFf5AttackModeExponential});
                            break;
                        case 0xda:  // MEASURED: the S-DSP decay-rate nibble (bits 6-4 of ADSR1)
                            build.pushRaw(0xAE, Category::Control, "AdsrDecay",
                                          {kFf5DecayRateToFf7[static_cast<std::size_t>(
                                              (e.raw[0] >> 4) & 0x07)]});
                            break;
                        case 0xdb:  // MEASURED: the S-DSP sustain level (ADSR2 top 3 bits)
                        case 0xe0:  // SMR "SustainLevel" lands with the same shape (its handler
                                    // ORs the operand into ADSR2 under mask $E0); SD3's $E0 is
                                    // "Volume" and takes the volume path below
                        {
                            const bool isSl =
                                e.opcode == 0xdb ||
                                (e.mnemonic != nullptr &&
                                 std::string_view(e.mnemonic) == "SustainLevel");
                            if (isSl) {
                                const std::uint8_t sl = (e.raw[0] >> 5) & 0x07;
                                build.pushRaw(0xAF, Category::Control, "AdsrSustainLevel",
                                              {static_cast<std::uint8_t>(sl * 2 + 1)});
                                build.pushRaw(0xBB, Category::Control, "AdsrSustainMode",
                                              {kFf5SustainModeHold});
                                // THE OPERAND IS ORed INTO ADSR2 UNDER MASK $E0, which also
                                // CLEARS the sustain rate (SMRPG $128C: AND #$E0 first). A
                                // level-only write left the row's sustain rate running, so
                                // sustained passages decayed while the driver held them —
                                // the wandering loudness the Sword Descends A/B measured.
                                build.pushRaw(0xB1, Category::Control, "AdsrSustainRate",
                                              {kFf5SustainRateToFf7[0]});
                            } else {
                                spcVolume = e.raw[0] & 0x7f;
                                build.pushRaw(0xA3, Category::Control, "Volume",
                                              {static_cast<std::uint8_t>(spcVolume)});
                            }
                            break;
                        }
                        case 0xdc: {  // MEASURED: the S-DSP sustain rate (ADSR2 low 5 bits)
                            const std::uint8_t sr = static_cast<std::uint8_t>(e.raw[0] & 0x1f);
                            build.pushRaw(0xBB, Category::Control, "AdsrSustainMode",
                                          {sr == 0 ? kFf5SustainModeHold : kFf5SustainModeDecrease});
                            build.pushRaw(0xB1, Category::Control, "AdsrSustainRate",
                                          {kFf5SustainRateToFf7[static_cast<std::size_t>(sr)]});
                            break;
                        }
                        case 0xe2:  // volume: the driver's track volume, 0..127 — the old /2
                                    // halved every track for no measured reason
                            spcVolume = e.raw[0] & 0x7f;
                            build.pushRaw(0xA3, Category::Control, "Volume",
                                          {static_cast<std::uint8_t>(spcVolume)});
                            break;
                        case 0xe3:  // volume relative
                            spcVolume = (spcVolume + static_cast<std::int8_t>(e.raw[0])) & 0x7f;
                            build.pushRaw(0xA3, Category::Control, "Volume",
                                          {static_cast<std::uint8_t>(spcVolume)});
                            break;
                        case 0xe4: {
                            // MEASURED ($12C0): a linear track-volume fade to raw[1] over
                            // raw[0] ticks. The model's 0xA9 fades the EXPRESSION, so the
                            // target is pre-multiplied by the instrument volume in force —
                            // under the volume*expression product that lands the identical
                            // audible curve, and the next program change restores the plain
                            // instrument volume.
                            const int target =
                                std::clamp(e.raw[1] & 0x7f, 0, 0x7f) *
                                (instVolume >= 0 ? instVolume : 0x7f) / 0x7f;
                            build.pushRaw(0xA9, Category::Control, "ExpressionFade",
                                          {e.raw[0], static_cast<std::uint8_t>(target)});
                            spcVolume = e.raw[1] & 0x7f;
                            break;
                        }
                        case 0xe7:
                            // MEASURED ($153A): a full 0..255 byte, $80 = center, the
                            // attenuated side linear in pan/128 — the model's 0..127 pan with
                            // 64 = center is exactly pan >> 1. The old `& 0x7f` mapped the
                            // CENTER to hard left.
                            build.pushRaw(0xAA, Category::Control, "Pan",
                                          {static_cast<std::uint8_t>((e.raw[0] >> 1) & 0x7f)});
                            break;
                        case 0xe8:  // pan fade: the model's own fade, target converted
                            build.pushRaw(0xAB, Category::Control, "PanFade",
                                          {e.raw[0],
                                           static_cast<std::uint8_t>((e.raw[1] >> 1) & 0x7f)});
                            break;
                        case 0xe9:
                            // MEASURED (SD3 $13AB): depth, rate — the model's 0xBC carries rate
                            // and shape, the depth lives in 0xBD.
                            panLfoDepth = e.raw[0];
                            panLfoRate = e.raw[1];
                            build.pushRaw(0xBC, Category::Control, "PanLfo", {e.raw[1], 0});
                            build.pushRaw(0xBD, Category::Control, "PanLfoDepth",
                                          {static_cast<std::uint8_t>(e.raw[0] & 0x7f)});
                            break;
                        case 0xea: {  // MEASURED (SD3 $13D1): restart the pan LFO
                            build.pushRaw(0xBC, Category::Control, "PanLfo",
                                          {static_cast<std::uint8_t>(panLfoRate & 0x7f), 0});
                            build.pushRaw(0xBD, Category::Control, "PanLfoDepth",
                                          {static_cast<std::uint8_t>(panLfoDepth & 0x7f)});
                            break;
                        }
                        case 0xeb:  // pan LFO off (SD3; SMR's EB is an octave-up, folded)
                            build.pushRaw(0xBE, Category::Control, "PanLfoOff", {});
                            break;
                        case 0xf0:  // vibrato on (depth, rate) — MEASURED operand order
                        case 0xf1:  // vibrato on with delay (depth, rate, delay-in-ticks)
                            build.pushRaw(0xB4, Category::Control, "Vibrato",
                                          {e.opcode == 0xf1 ? e.raw[2] : std::uint8_t{0},
                                           e.raw[1], 0});
                            build.pushRaw(0xB5, Category::Control, "VibratoDepth",
                                          {static_cast<std::uint8_t>(e.raw[0] & 0x7f)});
                            result.tally.push_back(
                                "vibrato rate/depth carried by identity; the Suzuki driver's LFO "
                                "law is not yet measured (docs/134 §6)");
                            break;
                        case 0xf3:  // vibrato off
                            build.pushRaw(0xB6, Category::Control, "VibratoOff", {});
                            break;
                        case 0xf4:  // tremolo on (depth, rate)
                        case 0xf5:  // tremolo on with delay (depth, rate, delay-in-ticks)
                            build.pushRaw(0xB8, Category::Control, "Tremolo",
                                          {e.opcode == 0xf5 ? e.raw[2] : std::uint8_t{0},
                                           e.raw[1], 0});
                            build.pushRaw(0xB9, Category::Control, "TremoloDepth",
                                          {static_cast<std::uint8_t>(e.raw[0] & 0x7f)});
                            break;
                        case 0xf7:  // tremolo off
                            build.pushRaw(0xBA, Category::Control, "TremoloOff", {});
                            break;
                        case 0xf8:  // slur on: subsequent notes do not re-attack
                            slur = true;
                            break;
                        case 0xf9:  // slur off
                            slur = false;
                            break;
                        case 0xdd:  // MEASURED ($0EB9): the gate-time rate — 0 = full length
                            durationRate = e.raw[0];
                            break;
                        case 0xf6:  // SMR SlidePrev: arm the slide; it runs on the next note
                            slidePrevLength = e.raw[0];
                            break;
                        case 0xe5:  // MEASURED ($12FB): a linear pitch slide of raw[1] signed
                                    // semitones over raw[0] ticks, applied to the SOUNDING
                                    // voice from this tick — the model's own 0xA4 shape.
                            build.pushRaw(0xA4, Category::Control, "PitchSlide",
                                          {e.raw[0], e.raw[1]});
                            break;
                        case 0xfc:  // SMR EchoConfig (MEASURED $14F0): EDL, EFB, EVOL source —
                                    // the song reconfigures the S-DSP echo mid-stream
                            echo.present = true;
                            echo.delay = e.raw[0] & 0x0f;
                            echo.feedback = e.raw[1] & 0x7f;
                            echo.volume =
                                static_cast<std::uint8_t>(std::clamp<int>(e.raw[2], 0, 0x7f));
                            echoTouched = true;
                            ++echoCfg;
                            break;
                        case 0xfa:  // echo on: enable the snapshot's captured state
                            echo.present = true;
                            echo.enabled = true;
                            echoTouched = true;
                            build.pushRaw(0xC2, Category::Control, "ReverbOn", {});
                            break;
                        case 0xfb:  // echo off
                            echo.present = true;
                            echo.enabled = false;
                            echoTouched = true;
                            build.pushRaw(0xC3, Category::Control, "ReverbOff", {});
                            break;
                        default: {
                            // Noise, ADSR fields, duration rate, portamento, pan LFOs, slur,
                            // timer frequency, Nop-class leftovers: dropped, NAMED, never silent.
                            const char* mnemonic =
                                e.mnemonic != nullptr ? e.mnemonic : "?";
                            result.tally.push_back(
                                std::string("unmapped source command ") + mnemonic + " ($" +
                                hex2(e.opcode) + ") dropped");
                            break;
                        }
                    }
                    break;
                }
                default: {
                    // Unknown-category landings: the $E1 stop, EVENT_UNKNOWN0/1/3 bytes, and the
                    // SFX calls — all absent from the target vocabulary, all named.
                    const char* mnemonic = e.mnemonic != nullptr ? e.mnemonic : "?";
                    result.tally.push_back(std::string("unmapped source command ") + mnemonic +
                                           " ($" + hex2(e.opcode) + ") dropped");
                    break;
                }
            }
        }

        // A track the walk stopped without a D0 (an SFX call or the $E1 stop) still needs the
        // target's own End so the Player closes the voice; inactive tracks stay empty.
        if (!landed.tracks[t].events.empty()) {
            build.pushRaw(0xA0, Category::End, "End", {});
        }

        // The D7 infinite loop, as the model's own pair, once per track — inserted BEFORE any
        // same-tick event (lower_bound), so the C9 beats the track's End at the loop tick.
        //
        // THE LOOP FIELDS THE PLAYER PAIRS THROUGH, and ONE counted pass — the same contract the
        // N-SPC bridge carries (see its block) and the NES bridge solved first: `0xC9` operand 0
        // is AKAO's "256 passes" to the timeline unroller, which made every Suzuki song's
        // expanded timeline 256 bodies long, and `Track::loopPoint`/`loopEnd` were never set, so
        // the loop region resolved to 0..0 and playback never wrapped. Empty tracks take no pair
        // (an empty track's body-first-event probe would anchor the song's loop at its own end).
        auto& track = out.tracks[t];
        if (options.loopStartTick >= 0 && options.loopEndTick > options.loopStartTick &&
            !out.tracks[t].events.empty()) {
            auto insertAt = [&events = out.tracks[t].events](Event e) {
                auto at = std::lower_bound(events.begin(), events.end(), e.tick,
                                           [](const Event& a, std::int32_t tick) {
                                               return a.tick < tick;
                                           });
                events.insert(at, e);
            };
            Event loopStart;
            loopStart.opcode = 0xC8;
            loopStart.category = Category::Loop;
            loopStart.mnemonic = "LoopStart";
            loopStart.tick = options.loopStartTick;
            insertAt(loopStart);
            Event loopEnd;
            loopEnd.opcode = 0xC9;
            loopEnd.category = Category::Loop;
            loopEnd.mnemonic = "LoopUntil";
            loopEnd.tick = options.loopEndTick;
            loopEnd.operandBytes = 1;
            loopEnd.raw = {1};  // ONE pass in the expanded timeline; the loop REGION repeats it
            loopEnd.operand = 1;
            insertAt(loopEnd);
            // THE BRIDGED STREAM'S OFFSETS ARE EVENT INDICES (the Player pairs through them);
            // the pair is the only 0xC8/0xC9 in the stream, re-found by tick+opcode.
            for (std::size_t i = 0; i < track.events.size(); ++i) {
                track.events[static_cast<std::size_t>(i)].offset = static_cast<std::uint32_t>(i);
            }
            for (std::size_t i = 0; i < track.events.size(); ++i) {
                const Event& e = track.events[static_cast<std::size_t>(i)];
                // THE BODY'S FIRST EVENT, NOT THE LoopStart ITSELF (the expansion consumes the
                // 0xC8; pointing at it dropped the loop start to tick 0).
                if (e.opcode == 0xC8) track.loopPoint = static_cast<std::uint32_t>(i + 1);
                if (e.opcode == 0xC9) track.loopEnd = static_cast<std::uint32_t>(i);
            }
            track.loops = true;
        }

        track.endTick = build.tick;
        track.reachedEnd = true;
        track.voiceKind = landed.tracks[t].voiceKind;
        drumsEmitted += trackDrums;
        kitMisses += trackKitMisses;
    }

    // THE SONG'S ECHO, as its own commands left it.
    if (echoTouched) {
        echo.source =
            "the song's Suzuki echo commands ($FA/$FB) applied to the snapshot's captured DSP "
            "state";
        out.snesEcho = echo;
        char line[240];
        std::snprintf(line, sizeof line,
                      "echo: enabled=%d EON=$%02X EDL=%d (%d ms) EFB=%d EVOL=%d FIR kept from "
                      "the snapshot",
                      echo.enabled ? 1 : 0, echo.routingMask, echo.delay, echo.delay * 16,
                      echo.feedback, echo.volume);
        result.tally.push_back(line);
    }

    // THE PSX TARGET'S REVERB PRESET, from the snapshot's echo delay — the N-SPC bridge's law (the
    // FF4/FF5 conversions' `psxReverbFromEchoDelay`, the user's Hall default). The 0xC2/0xEA events
    // carry on/off and depth; the header's reverbType stands the PSX reverb NETWORK up, and it
    // stayed 0 for every Suzuki conversion — exported PSFs and PSX-target sessions played dry while
    // the source's echo was on. Disabled/EDL-0 songs stay 0 (an honest dry export). Inert under an
    // S-DSP target, where the Player's snesEcho path replaces the PSX reverb.
    if (echo.present && echo.enabled && echo.delay > 0) {
        const chip::PsxReverbChoice choice =
            chip::psxReverbFromEchoDelay(0, static_cast<double>(echo.delay) * 16.0);
        out.reverbType = static_cast<std::uint16_t>(choice.reverbType);
        char line[240];
        std::snprintf(line, sizeof line,
                      "reverb header: type %u '%s' chosen from the snapshot's echo delay "
                      "(EDL %d = %d ms; longest path %.1f ms)",
                      choice.reverbType, choice.presetName, echo.delay, echo.delay * 16,
                      choice.presetLongestPathMs);
        result.tally.push_back(line);
    }

    result.sequence.noteCount = 0;
    for (const auto& track : result.sequence.tracks) {
        for (const auto& e : track.events) {
            if (e.category == Category::Note) ++result.sequence.noteCount;
        }
    }
    result.tally.push_back(
        "source state commands (octave, transpose, percussion mode) are folded into the landed "
        "note keys at decode — no bridge events exist for them");
    if (loopMarkers > 0) {
        result.tally.push_back(
            std::to_string(loopMarkers) +
            " counted-loop marker(s) (D2-D7) were unrolled into the landed timeline; the D7 "
            "infinite pair travels as loop ticks instead");
    }
    if (tempoInvalid > 0) {
        result.tally.push_back(std::to_string(tempoInvalid) +
                               " tempo event(s) resolved to an invalid operand (tempo 0) and "
                               "were dropped");
    }
    if (kitMisses > 0) {
        result.tally.push_back(
            std::to_string(kitMisses) +
            " percussion note(s) had no kit row and kept the previous program");
    }
    if (slurTies > 0) {
        result.tally.push_back(
            std::to_string(slurTies) +
            " slur note(s) at the previous key landed as ties (the driver's legato); slur notes "
            "at a new key still re-attack");
    }
    if (slides > 0) {
        result.tally.push_back(
            std::to_string(slides) +
            " $F6 slide(s) from the previous key landed as the model's 0xA4 (the note starts at "
            "the previous key and ramps to its own)");
    }
    if (echoCfg > 0) {
        result.tally.push_back(
            std::to_string(echoCfg) +
            " $FC echo configuration(s) (EDL, EFB, EVOL source) applied to the song's echo "
            "state; the driver scales the volume operand by a global this bridge reads as 1");
    }
    result.tally.push_back("bridge: " + std::to_string(drumsEmitted) +
                           " percussion note(s) mapped to kit rows; " +
                           std::to_string(gateGaps) +
                           " note(s) whose gate time is shorter than its span became note+rest");
    return result;
}

}  // namespace akseq::codec::snes
