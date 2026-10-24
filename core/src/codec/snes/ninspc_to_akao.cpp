// Akao Sequencer — the N-SPC playback bridge implementation. See the header for the contract;
// docs/132 §4 has the mapping table with each row's evidence.

#include "akseq/codec/snes/ninspc_to_akao.h"

#include "akseq/codec/snes/akao_snes_v1.h"          // kBpmPerPeriod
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
// `0x84 + lengthIndex` (0x84..0x8E), a rest is `13*11 + lengthIndex`.
[[nodiscard]] constexpr std::uint8_t tieOpcode(int lengthIndex) noexcept {
    return static_cast<std::uint8_t>(0x84 + lengthIndex);
}
[[nodiscard]] constexpr std::uint8_t restOpcode(int lengthIndex) noexcept {
    return static_cast<std::uint8_t>(13 * 11 + lengthIndex);
}

// One track under construction — the v4 converter's `Build`, trimmed to what this bridge needs.
struct Build {
    Track* out = nullptr;
    std::int32_t tick = 0;
    int octave = -1;
    int program = -1;          // the mapped value the last 0xA1 carried
    int melodicProgram = -1;   // to restore after a percussion run
    bool lastWasPercussion = false;
    // THE GAIN CHAIN, per factor (each 0..255, the driver's own scale). The model's volume cell
    // is one number, so the factors it stands for are MULTIPLIED into it — the hardware computes
    // the voice gain as the product of exactly these bytes, and letting any one of them overwrite
    // the cell alone (what the first version did with the master volume: it wrote the expression
    // cell the note velocity also lives in) makes the last writer win instead of the product.
    int masterVol = 0xFF;
    int trackVol = 0xFF;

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

    // The driver's `$E5`/`$ED` pair lands as ONE model volume: master x track, halved into the
    // 0..127 operand the way VGMTrans halves each byte (`addMasterVol(newVol / 2)`). Rounded so a
    // full-scale pair lands at 127, not 126.
    void emitVolume() {
        const int product = (masterVol * trackVol + 0x100) >> 9;
        pushRaw(0xA3, Category::Control, "Volume",
                {static_cast<std::uint8_t>(std::clamp(product, 0, 0x7F))});
    }

    void setMasterVol(int raw) {
        masterVol = std::clamp(raw, 0, 0xFF);
        emitVolume();
    }

    void setTrackVol(int raw) {
        trackVol = std::clamp(raw, 0, 0xFF);
        emitVolume();
    }

    // A fade target that rides the volume cell: the same product, at the fade's own target byte.
    [[nodiscard]] std::uint8_t foldedTarget(int rawTarget) const {
        const int product = (masterVol * std::clamp(rawTarget, 0, 0xFF) + 0x100) >> 9;
        return static_cast<std::uint8_t>(std::clamp(product, 0, 0x7F));
    }

    void pushEvent(const Event& e) {
        out->events.push_back(e);
        tick += e.deltaTime;
    }

    // A note whose span and sounded length are the LANDED model's already-measured pair; the
    // length splitter keeps every emitted opcode consistent with its delta, which is the contract
    // the encoder and the views read back.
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
            pushEvent(e);
            used += ticks;
        }
        const std::int32_t gap = span - used;
        if (gap > 0) {
            // The gate-time gap: N-SPC cuts the note before the next event, the model cuts at
            // delta-2, so the remainder is a REST — the timeline stays exact and the cut is the
            // nearest length boundary, counted rather than hidden.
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

    void setExpression(std::uint8_t value) {
        pushRaw(0xA8, Category::Control, "Expression", {value});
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
        // The model's per-track events must not move backwards in ticks; a fade that ends before
        // the current tick is parked at it (counted by the caller).
        out->events.push_back(e);
    }
};

// The pan table's balance as an FF7 pan, mirroring VGMTrans's read: the table is symmetric, the
// L reading at the index and the R reading at its mirror, and bits 7/6 of the operand swap them.
[[nodiscard]] int panValueFor(std::uint8_t operand,
                              const std::array<std::uint8_t, 21>& table) {
    const bool reverseL = (operand & 0x80) != 0;
    const bool reverseR = (operand & 0x40) != 0;
    const int max = static_cast<int>(table.size()) - 1;
    const int i = std::clamp<int>(operand & 0x1f, 0, max);
    int left = table[static_cast<std::size_t>(i)];
    int right = table[static_cast<std::size_t>(max - i)];
    if (reverseL != reverseR) std::swap(left, right);
    const int sum = left + right;
    if (sum <= 0) return 64;
    return static_cast<int>(std::llround(127.0 * right / sum));
}

}  // namespace

std::uint16_t ninSpcTempoPeriodFor(std::uint8_t tempoOperand) noexcept {
    const double bpm = 625.0 * tempoOperand / 256.0;
    const double period = bpm / kBpmPerPeriod;
    if (!(period > 0.0) || period > 65535.0) return 0;
    return static_cast<std::uint16_t>(std::llround(period));
}

NinSpcTargetSong ninspcToAkao(const Sequence& landed, const NinSpcTargetOptions& options) {
    NinSpcTargetSong result;
    if (landed.driver != akao::SourceDriver::NinSnes) {
        result.tally.push_back("REFUSED: the sequence is not an N-SPC landing (driver id " +
                               std::to_string(static_cast<int>(landed.driver)) + ")");
        return result;
    }

    std::array<std::uint8_t, 21> panTable{};
    panTable.fill(64);
    if (options.panTable.size() == panTable.size()) {
        std::copy(options.panTable.begin(), options.panTable.end(), panTable.begin());
    }

    Sequence& out = result.sequence;
    out.driver = akao::SourceDriver::Akao;
    out.ppqn = landed.ppqn;
    out.snesEcho = landed.snesEcho;
    out.tracks.assign(landed.tracks.size(), Track{});

    // ---- THE ECHO STATE, BUILT FROM THE SONG'S OWN COMMANDS (docs/132 section 2.7) --------------
    //
    // The snapshot's DSP registers are the state AT CAPTURE TIME, which for every ActRaiser rip
    // measured here is "echo engaged, ~240 ms delay, dry-ish send": FLG echo bit clear, EDL $EF,
    // EFB 0, EVOL L/R 0/2, EON $7F, FIR 7F 00.. (ActRaiser 1) or 0C 21 2B 2B 13 FE F3 F9
    // (ActRaiser 2). The song's own $F5 (EON + EVOL), $F6 (off), $F7 (EDL/EFB/FIR index) and $F8
    // (EVOL fade) are what actually set the values it is heard with, so the bridge APPLIES them
    // in stream order to that captured state and hands the Player/export the result. A FIR INDEX
    // cannot be resolved from the snapshot alone (the coefficient table is driver code); the
    // captured coefficients are kept and the substitution is counted rather than invented.
    akao::SnesEchoState echo = landed.snesEcho;
    bool echoTouched = false;
    int firSubstitutions = 0;

    std::size_t drumsEmitted = 0;
    std::size_t gateGaps = 0;
    std::size_t patternCalls = 0;

    for (std::size_t t = 0; t < landed.tracks.size(); ++t) {
        Build build;
        build.out = &out.tracks[t];
        int currentVelIndex = -1;
        std::size_t trackDrums = 0;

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

        for (const Event& e : landed.tracks[t].events) {
            // NOTE PARAMS first: they set the gate/velocity state the following notes read, and
            // the velocity rides the expression cell exactly as VGMTrans's volume/2 law does —
            // the expression cell is the velocity's ALONE now; the master volume multiplies into
            // the volume cell with $ED (see Build::emitVolume).
            if (e.category == Category::Control && e.mnemonic != nullptr &&
                std::string_view(e.mnemonic) == "NoteParam") {
                if (e.operandBytes >= 1 && options.volumeTable.size() == 16) {
                    const std::uint8_t velIndex = e.raw[0] & 15;
                    if (velIndex != currentVelIndex) {
                        currentVelIndex = velIndex;
                        build.setExpression(static_cast<std::uint8_t>(
                            (options.volumeTable[velIndex] / 2) & 0x7f));
                    }
                }
                continue;
            }

            switch (e.category) {
                case Category::Note: {
                    if (e.mnemonic != nullptr && std::string_view(e.mnemonic) == "Percussion") {
                        const int slot = e.opcode - options.percussionStatusMin;
                        if (options.slotToArticulation != nullptr && slot >= 0 &&
                            slot < static_cast<int>(options.slotToArticulation->size())) {
                            // The DRUM ROW's own articulation index is what the 0xA1 carries —
                            // the same program space the melodic notes use. (The CT converter's
                            // `kPercussionProgramBase + slot` shape needs a programMap to route
                            // it; this bridge's numbers ARE articulations, so no second mapping
                            // can collide with Quintet's BGM-base logical range.)
                            const int program = (*options.slotToArticulation)[static_cast<std::size_t>(slot)];
                            if (program >= 0 && program <= 0x7f) {
                                if (build.program != program) {
                                    build.pushRaw(0xA1, Category::Control, "ProgramChange",
                                                  {static_cast<std::uint8_t>(program)});
                                    build.program = program;
                                }
                                build.lastWasPercussion = true;
                                ++trackDrums;
                            }
                        }
                        build.pushNote(e.key, e.deltaTime, e.duration, &gateGaps);
                    } else {
                        if (build.lastWasPercussion && build.melodicProgram >= 0 &&
                            build.program != build.melodicProgram) {
                            build.pushRaw(0xA1, Category::Control, "ProgramChange",
                                          {static_cast<std::uint8_t>(build.melodicProgram & 0x7f)});
                            build.program = build.melodicProgram;
                        }
                        build.lastWasPercussion = false;
                        build.pushNote(e.key, e.deltaTime, e.duration, &gateGaps);
                    }
                    break;
                }
                case Category::Tie:
                    build.pushTie(e.deltaTime);
                    break;
                case Category::Rest:
                    build.pushRest(e.deltaTime);
                    break;
                case Category::Loop: {
                    // KEYED ON THE CANONICAL MNEMONIC, NOT THE OPCODE BYTE: the call vcmd is $EF
                    // in the Standard dialect and $E9 in Earlier.
                    if (e.mnemonic != nullptr && std::string_view(e.mnemonic) == "Call") {
                        // THE PATTERN CALL EMITS NOTHING. The decode UNROLLS the call — every pass
                        // of the pattern is already in this track as ordinary events — so a loop
                        // marker here would be a bare 0xC8 with no closing 0xC9: the Player pairs
                        // it with the playlist loop's 0xC9 and the song loops from the call site
                        // instead of its own loop point. Counted, not emitted.
                        ++patternCalls;
                    }
                    break;
                }
                case Category::End:
                    build.pushRaw(0xA0, Category::End, "End", {});
                    break;
                case Category::Tempo: {
                    if (e.mnemonic != nullptr && std::string_view(e.mnemonic) == "Tempo") {
                        const std::uint16_t period = ninSpcTempoPeriodFor(e.raw[0]);
                        if (period > 0) build.emitTempo(period, build.tick);
                    } else {  // TempoFade: one step to the target at the fade's end, counted
                        const std::uint16_t period = ninSpcTempoPeriodFor(e.raw[1]);
                        result.tally.push_back(
                            "a tempo fade is approximated by one step to its target tempo");
                        if (period > 0) build.emitTempo(period, build.tick);
                    }
                    break;
                }
                case Category::Control: {
                    // KEYED ON THE CANONICAL MNEMONICS, NOT STANDARD SLOTS. The decode names each
                    // event for what its OWN dialect says it is ("ProgramChange", "Tempo", ...);
                    // slot numbers are dialect-specific (Earlier's tempo is $E2 = Standard's
                    // pan-fade slot), and switching on slots made every Earlier playback play one
                    // instrument with mangled tempo - the user's "playing all the same sample".
                    const std::string_view mn =
                        e.mnemonic != nullptr ? std::string_view(e.mnemonic) : std::string_view();
                    if (mn == "ProgramChange") {
                        int mapped = -1;
                        if (options.programMap != nullptr &&
                            options.logicalForByte.size() == 256) {
                            const int logical = options.logicalForByte[e.raw[0]];
                            mapped = logical >= 0 &&
                                             logical < static_cast<int>(options.programMap->size())
                                         ? (*options.programMap)[static_cast<std::size_t>(logical)]
                                         : -1;
                        }
                        if (mapped >= 0 && mapped <= 0x7f) {
                            const auto program = static_cast<std::uint8_t>(mapped);
                            if (build.program != program) {
                                build.pushRaw(0xA1, Category::Control, "ProgramChange", {program});
                                build.program = program;
                                build.melodicProgram = program;
                            }
                        } else if (mapped > 0x7f) {
                            result.tally.push_back(
                                "a bank with more than 128 melodic rows cannot be addressed by "
                                "AKAO's one-byte program operand");
                        } else {
                            result.tally.push_back(
                                "a program change (instrument byte " + std::to_string(e.raw[0]) +
                                ") has no bank row; it keeps the previous program");
                        }
                    } else if (mn == "Pan") {
                        build.pushRaw(0xAA, Category::Control, "Pan",
                                      {static_cast<std::uint8_t>(panValueFor(e.raw[0], panTable))});
                    } else if (mn == "PanFade") {
                        result.tally.push_back("a pan fade is approximated by its target pan");
                        build.pushRaw(0xAB, Category::Control, "PanFade",
                                      {e.raw[0], static_cast<std::uint8_t>(
                                                     panValueFor(e.raw[1], panTable))});
                    } else if (mn == "VibratoOn") {
                        build.pushRaw(0xB4, Category::Control, "Vibrato", {9, e.raw[1], 0});
                        build.pushRaw(0xB5, Category::Control, "VibratoDepth",
                                      {static_cast<std::uint8_t>(e.raw[2] & 0x7f)});
                        result.tally.push_back(
                            "vibrato rate/depth carried by identity; the N-SPC driver's LFO law "
                            "is not yet measured (docs/132 section 4)");
                    } else if (mn == "VibratoOff") {
                        build.pushRaw(0xB6, Category::Control, "VibratoOff", {});
                    } else if (mn == "MasterVolume") {
                        // THE MASTER VOLUME MULTIPLIES INTO THE VOLUME CELL with $ED's track
                        // volume (Build::emitVolume) — the hardware computes the voice gain as
                        // their product. Writing the expression cell (the old form) let the next
                        // note velocity overwrite the master's level.
                        build.setMasterVol(e.raw[0]);
                        result.tally.push_back(
                            "a MASTER volume multiplies this track's volume cell with $ED's "
                            "track volume (the model has one volume cell per track, not a mix "
                            "bus)");
                    } else if (mn == "MasterVolumeFade") {
                        build.setMasterVol(e.raw[1]);
                        result.tally.push_back(
                            "a master volume fade is stepped to its target in the volume cell");
                    } else if (mn == "TremoloOn") {
                        build.pushRaw(0xB8, Category::Control, "Tremolo", {9, e.raw[1], 0});
                        build.pushRaw(0xB9, Category::Control, "TremoloDepth",
                                      {static_cast<std::uint8_t>(e.raw[2] & 0x7f)});
                    } else if (mn == "TremoloOff") {
                        build.pushRaw(0xBA, Category::Control, "TremoloOff", {});
                    } else if (mn == "Volume") {
                        build.setTrackVol(e.raw[0]);
                    } else if (mn == "VolumeFade") {
                        build.pushRaw(0xA9, Category::Control, "ExpressionFade",
                                      {e.raw[0], build.foldedTarget(e.raw[1])});
                        result.tally.push_back(
                            "a volume fade rides the expression cell at its master-scaled "
                            "target (the model's volume has no fade)");
                    } else if (mn == "PitchEnvelopeTo" || mn == "PitchEnvelopeFrom") {
                        build.pushRaw(0xA4, Category::Control, "PitchSlide", {e.raw[1], e.raw[2]});
                        result.tally.push_back(
                            "a pitch envelope became the model's one-shot pitch ramp (its delay "
                            "is dropped: 0xA4 starts at the event's tick)");
                    } else if (mn == "PitchEnvelopeOff") {
                        result.tally.push_back("a pitch-envelope-off needs no target event");
                    } else if (mn == "Tuning") {
                        build.pushRaw(0xD8, Category::Control, "Tuning", {e.raw[0]});
                    } else if (mn == "EchoOn") {
                        echo.present = true;
                        echo.enabled = true;
                        echo.routingMask = e.raw[0];
                        echo.volume = static_cast<std::uint8_t>(e.raw[1] & 0x7f);
                        echoTouched = true;
                        const bool thisTrack = t < 8 && (e.raw[0] & (1u << t)) != 0;
                        build.pushRaw(thisTrack ? 0xC2 : 0xC3, Category::Control,
                                      thisTrack ? "ReverbOn" : "ReverbOff", {});
                    } else if (mn == "EchoOff") {
                        echo.present = true;
                        echo.enabled = false;
                        echo.routingMask = 0;
                        echoTouched = true;
                        build.pushRaw(0xC3, Category::Control, "ReverbOff", {});
                    } else if (mn == "EchoParam") {
                        echo.present = true;
                        echo.delay = static_cast<std::uint8_t>(e.raw[0] & 0x0f);
                        echo.feedback = static_cast<std::uint8_t>(e.raw[1] & 0x7f);
                        if (e.raw[2] != 0) ++firSubstitutions;
                        echoTouched = true;
                        result.tally.push_back(
                            "echo parameters travel in snesEcho (EDL " + std::to_string(e.raw[0]) +
                            ", EFB " + std::to_string(e.raw[1]) + ", FIR " +
                            std::to_string(e.raw[2]) + ")");
                    } else if (mn == "EchoVolumeFade") {
                        echo.present = true;
                        echo.enabled = true;
                        echo.volume = static_cast<std::uint8_t>(e.raw[1] & 0x7f);
                        echoTouched = true;
                        result.tally.push_back(
                            "an echo volume fade is applied at its target EVOL (the Player's "
                            "echo has no fade lane)");
                    } else if (mn == "PitchSlide") {
                        // (delay, length, target note - $80) -> 0xA4 (LENGTH, semitones).
                        build.pushRaw(0xA4, Category::Control, "PitchSlide",
                                      {e.raw[1], static_cast<std::uint8_t>(e.raw[2] - 0x80)});
                        result.tally.push_back("a pitch slide became the model's pitch ramp");
                    } else if (mn == "PercussionBase") {
                        result.tally.push_back(
                            "the percussion patch base is a decode-time resolution (base " +
                            std::to_string(e.raw[0]) + ")");
                    } else if (mn == "GlobalTranspose" || mn == "Transpose") {
                        // Both are folded into note keys by the decode; nothing to emit.
                    }
                    break;
                }
                default:
                    break;
            }
        }

        // The playlist loop, as the model's own pair, once per track — and THE LOOP FIELDS THE
        // PLAYER PAIRS THROUGH. The Player's loop region reads `Track::loopPoint`/`loopEnd`
        // (player.cpp) — byte offsets into the track's own stream — and the AKAO decoders set
        // them; this bridge never did, so every N-SPC song's loop region resolved to 0..0 and
        // playback never wrapped to the loop point. Meanwhile the `0xC9` operand 0 the pair used
        // to carry is AKAO's "256 passes" to `timeline_expand`'s unroller (countOf), so the
        // expanded timeline became intro + the loop body 256 times — the user's "the sequence
        // repeats and the order of everything" (measured on SMW 02 Title: a ~20000-tick song
        // carried ~2M expanded ticks). THE NES BRIDGE SOLVED THIS SAME DEFECT FIRST
        // (nes_to_akao.cpp: the FF2 round's "157-minute transport"): one counted pass in the
        // stream, the forever handled by the loop REGION, and the fields re-found BY NAME after
        // insertion because the region pairing is index-based. Empty tracks take no pair — an
        // empty track's body-first-event probe would anchor the song's loop at its own end.
        auto& track = out.tracks[t];
        if (options.loopStartTick >= 0 && options.loopEndTick > options.loopStartTick &&
            !out.tracks[t].events.empty()) {
            auto insertAt = [&events = out.tracks[t].events](Event e) {
                auto at = std::lower_bound(events.begin(), events.end(), e.tick,
                                           [](const Event& a, std::int32_t tick) {
                                               return a.tick < tick;
                                           });
                return events.insert(at, e);
            };
            Event loopStart;
            loopStart.opcode = 0xC8;
            loopStart.category = Category::Loop;
            loopStart.mnemonic = "LoopStart";
            loopStart.tick = options.loopStartTick;
            const auto startAt = insertAt(loopStart);
            // THE SHARED LOOP POINT, ANCHORED PER TRACK. The Player derives the song's loop start
            // from the LATEST track's body-first event, and a track that is inactive (or mid-note)
            // across the first looped section's head would drag the wrap past that material every
            // pass. The N-SPC loop is ONE playlist position for all eight tracks, so the body's
            // first event sits AT the loop tick in every non-empty track: a restatement of the
            // volume cell the track already carries — inaudible, and it re-applies the level at
            // the wrap, which the cartridge's stream restart does anyway. Inserted AFTER the 0xC8
            // (a lower_bound would put it before the marker and outside the body).
            const int anchoredVolume =
                std::clamp((build.masterVol * build.trackVol + 0x100) >> 9, 0, 0x7F);
            Event anchor;
            anchor.opcode = 0xA3;
            anchor.category = Category::Control;
            anchor.mnemonic = "Volume";
            anchor.tick = options.loopStartTick;
            anchor.operandBytes = 1;
            anchor.raw = {static_cast<std::uint8_t>(anchoredVolume)};
            anchor.operand = anchoredVolume;
            out.tracks[t].events.insert(startAt + 1, anchor);
            Event loopEnd;
            loopEnd.opcode = 0xC9;
            loopEnd.category = Category::Loop;
            loopEnd.mnemonic = "LoopUntil";
            loopEnd.tick = options.loopEndTick;
            loopEnd.operandBytes = 1;
            loopEnd.raw = {1};  // ONE pass in the expanded timeline; the loop REGION repeats it
            loopEnd.operand = 1;
            insertAt(loopEnd);
            // THE BRIDGED STREAM'S OFFSETS ARE EVENT INDICES (the Player pairs through them),
            // re-found by tick+opcode: the pair this bridge inserts is the only 0xC8/0xC9 in the
            // stream (the decode's unrolled pattern calls emit no loop events — see the Call case).
            for (std::size_t i = 0; i < track.events.size(); ++i) {
                track.events[static_cast<std::size_t>(i)].offset = static_cast<std::uint32_t>(i);
            }
            for (std::size_t i = 0; i < track.events.size(); ++i) {
                const Event& e = track.events[static_cast<std::size_t>(i)];
                // THE BODY'S FIRST EVENT, NOT THE LoopStart ITSELF — the expansion consumes the
                // 0xC8, so pointing at it found nothing and the loop start fell to tick 0 (the
                // NES bridge's measured form of the same mistake).
                if (e.opcode == 0xC8) track.loopPoint = static_cast<std::uint32_t>(i + 1);
                if (e.opcode == 0xC9) track.loopEnd = static_cast<std::uint32_t>(i);
            }
            track.loops = true;
        }

        track.endTick = build.tick;
        track.reachedEnd = true;
        track.voiceKind = landed.tracks[t].voiceKind;
        if (trackDrums > 0) drumsEmitted += trackDrums;
    }

    // THE SONG'S ECHO, as its own commands left it.
    if (echoTouched) {
        echo.source = "the song's N-SPC echo commands ($F5/$F6/$F7/$F8) applied to the snapshot's "
                      "captured DSP state";
        out.snesEcho = echo;
        char line[240];
        std::snprintf(line, sizeof line,
                      "echo: enabled=%d EON=$%02X EDL=%d (%d ms) EFB=%d EVOL=%d FIR kept from the "
                      "snapshot%s",
                      echo.enabled ? 1 : 0, echo.routingMask, echo.delay, echo.delay * 16,
                      echo.feedback, echo.volume,
                      firSubstitutions > 0 ? " (a $F7 FIR index cannot be resolved from a "
                                             "snapshot; counted)" : "");
        result.tally.push_back(line);
    }

    result.sequence.noteCount = 0;
    for (const auto& track : result.sequence.tracks) {
        for (const auto& e : track.events) {
            if (e.category == Category::Note) ++result.sequence.noteCount;
        }
    }
    result.tally.push_back("bridge: " + std::to_string(drumsEmitted) +
                           " percussion note(s) mapped to kit programs; " +
                           std::to_string(gateGaps) +
                           " note(s) whose gate time is shorter than its span became note+rest; " +
                           std::to_string(patternCalls) +
                           " pattern call(s) play as their unrolled passes (the decode already "
                           "expanded them; no loop event is emitted, so the playlist loop stays "
                           "the song's only 0xC8/0xC9 pair)");
    return result;
}

}  // namespace akseq::codec::snes
