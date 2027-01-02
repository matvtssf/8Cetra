// Akao Sequencer — the N-SPC playback bridge implementation. See the header for the contract;
// docs/132 §4 has the mapping table with each row's evidence.

#include "akseq/codec/snes/ninspc_to_akao.h"

#include "akseq/chip/psx_reverb.h"  // psxReverbFromEchoDelay: the export-side preset law
#include "akseq/codec/snes/akao_snes_v1.h"          // kBpmPerPeriod
#include "akseq/codec/snes/akao_snes_v4_convert.h"  // ff6SplitNoteLength / ff6Ff7NoteOpcode
// `ninSpcRd1NoteCurve256`: the driver's own per-note pitch curve, for a document that carries it
// (`Sequence::ninspcNoteCurve`). It lives with the profile's other laws in the reader's header so
// this bridge and the hub projection read the same function.
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/play/lfo_forms.h"  // kSdspSoftwareLfoShape: tell the Player this is the driver's own LFO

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
    // THE MODEL EVENT THIS CONVERTED EVENT CAME FROM, as a 1-based binding (0 = not a note). The player
    // timeline is a re-timed conversion, so its ticks are not the model's; the note tools need the source
    // event to edit, and the binding travels in the converted event's unused `target` field so the
    // expanded timeline (which copies events) keeps it through loop repetition.
    std::uint32_t sourceBinding = 0;

    // A NOTE WHOSE BEND STARTS LATER THAN ITS COMMAND. The N-SPC `$F9` (pitch slide) and `$F1`/
    // `$F2` (pitch envelope) carry a DELAY as operand 0; the model's `0xA4` has no delay field, so
    // the event is placed at `commandTick + delay` and inserted into the track's stream in tick
    // order once the track has been walked (a bend placed ahead of an event still to come cannot be
    // appended in stream order). MEASURED, ActRaiser "Opening" track 5: `$F9 1E 12 BA` at t6912
    // with its note at the SAME tick — emitting the `0xA4` at t6912 (the old form) put it where the
    // note-on clears the wheel, so the app played NO bend at all (the user's "no pitch bends").
    struct DeferredBend {
        std::int32_t commandTick = 0;
        int delay = 0;
        int length = 0;
        int semitones = 0;      // $F1/$F2: a signed offset from the note
        int targetKey = -1;     // $F9: an ABSOLUTE note byte (operand - $80), -1 = not a target
    };
    std::vector<DeferredBend> bends;
    int lastKey = -1;  // the key of the most recent note, for a $F9 that names an absolute target

    // A VOLUME FADE, DEFERRED LIKE THE BENDS (2026-10-25 follow-up, the user's ActRaiser 2 report:
    // "loud to quiet when it should be quiet to loud — you got your volume fade ins backward").
    //
    // N-SPC's `$E6` (master volume fade) and `$EE` (channel volume fade) ramp the MASTER/CHANNEL
    // volume from its value when the command runs to the operand's target over the operand's length.
    // The bridge used to write the TARGET into the expression cell at the command tick, and the
    // Player ramps an expression fade from the expression's CURRENT value (127) to that target: for
    // ActRaiser 2 "02 Overworld" track 1 (`$ED 32`, then `$EE FF 8C` = length 255, target $8C/2 = 70)
    // the model faded 127 -> 30, i.e. LOUD -> quiet, while the hardware fades the channel volume
    // 50 -> 70, quiet -> loud. The ramp belongs on the model's VOLUME cell, in steps, computed from
    // the driver's own product law, and inserted in tick order once the track is walked.
    struct DeferredVolumeFade {
        std::int32_t commandTick = 0;
        int length = 0;
        int target = 0;   // raw driver byte 0..255
        bool master = false;  // $E6 (master) vs $EE (channel)
        int masterAt = 0;
        int trackAt = 0;
    };
    std::vector<DeferredVolumeFade> volumeFades;

    // The volume cell is the driver's master x channel product folded into the model's 0..127 cell
    // (the same law Build::emitVolume uses; 0xFF x 0xFF -> 127).
    [[nodiscard]] static std::uint8_t foldVolume(int master, int track) noexcept {
        const int product = (std::clamp(master, 0, 0xFF) * std::clamp(track, 0, 0xFF) + 0x100) >> 9;
        return static_cast<std::uint8_t>(std::clamp(product, 0, 0x7F));
    }

    void flushVolumeFades() {
        auto& events = out->events;
        for (const DeferredVolumeFade& fade : volumeFades) {
            const int steps = std::clamp(fade.length, 1, 64);
            const int start = fade.master ? fade.masterAt : fade.trackAt;
            const int target = std::clamp(fade.target, 0, 0xFF);
            for (int s = 1; s <= steps; ++s) {
                const int value = start + (target - start) * s / steps;
                const int masterValue = fade.master ? value : fade.masterAt;
                const int trackValue = fade.master ? fade.trackAt : value;
                Event step;
                step.opcode = 0xA3;
                step.category = Category::Control;
                step.mnemonic = "Volume";
                step.tick = fade.commandTick + (fade.length * s) / steps;
                step.operandBytes = 1;
                step.raw[0] = foldVolume(masterValue, trackValue);
                step.operand = step.raw[0];
                const auto where = std::upper_bound(
                    events.begin(), events.end(), step.tick,
                    [](std::int32_t tick, const Event& a) { return tick < a.tick; });
                events.insert(where, step);
            }
        }
        volumeFades.clear();
    }

    void flushBends() {
        auto& events = out->events;
        for (const DeferredBend& bend : bends) {
            const std::int32_t at = bend.commandTick + bend.delay;
            int deltaSemitones = bend.semitones;
            if (bend.targetKey >= 0) {
                // THE TARGET IS A NOTE, NOT A DELTA. `$F9`'s third operand is a NOTE byte ($80+n),
                // so the bend it asks for is (target - the note sounding when the bend starts);
                // reading it as a raw delta made Opening's drift +58 semitones (four octaves up).
                int baseKey = -1;
                for (const Event& e : events) {
                    if (e.tick > at) break;
                    if (e.category == Category::Note) baseKey = e.key;
                }
                if (baseKey < 0) {
                    tally.push_back("a $F9 pitch slide names an absolute target but no note was "
                                    "sounding after its delay; dropped and counted");
                    continue;
                }
                deltaSemitones = bend.targetKey - baseKey;
            }
            deltaSemitones = std::clamp(deltaSemitones, -128, 127);
            Event e;
            e.opcode = 0xA4;
            e.category = Category::Control;
            e.mnemonic = "PitchSlide";
            e.tick = at;
            e.operandBytes = 2;
            e.raw = {static_cast<std::uint8_t>(std::clamp(bend.length, 0, 255)),
                     static_cast<std::uint8_t>(static_cast<std::int8_t>(deltaSemitones))};
            const auto where = std::lower_bound(
                events.begin(), events.end(), e.tick,
                [](const Event& a, std::int32_t tick) { return a.tick < tick; });
            events.insert(where, e);
        }
        bends.clear();
    }

    [[nodiscard]] static std::int32_t commandTickOf(const DeferredBend& bend) noexcept {
        return bend.commandTick + bend.delay;
    }

    // The conversion's diagnostics (the tally channel is the caller's; this is the same vector).
    std::vector<std::string> tally;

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
    // THE LENGTH CODE IS THE GATE; THE 0xA2 CUE IS THE SPACING. FF7's byte law makes ONE table value
    // serve both the delta to the next event and (minus the two-tick release margin) the gate, but
    // the N-SPC decode carries the two INDEPENDENTLY: the event's deltaTime is the spacing to the
    // next event and `duration` is the hardware key-off the decode measured. The old shape re-split
    // the SOUNDED length and wrote those parts as deltas — Opening's 24-tick arpeggio spacing became
    // 8+3, a 1-tick gap rest encoded as an out-of-range index decoded as a 192-tick rest, and the
    // timeline wandered (measured 2026-11-06: the ff7 export's track 1 carried a rest of 192 ticks
    // the model never had, and notes at ticks 48/72 vanished behind it). The law now:
    //
    //   * one event per source event, `deltaTime` = the model's own span (the true spacing);
    //   * the byte's length index = nearest table value to the GATE it must produce on a re-decode
    //     (sounded + 2 for a note — the V1 decode's release margin — and the span itself for a tie
    //     or rest, which have no gate);
    //   * a `0xA2 NextNoteLength` cue with the exact span whenever the byte's own table value
    //     differs from it (one operand, consumed once by the next note-like byte — exact spacing
    //     for every span up to 255, and the export's layout re-grid re-times from model ticks past
    //     that).
    static constexpr std::array<std::uint16_t, 11> kV1DeltaTimeTable{192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};

    void pushCueIfSpacingNeedsIt(std::int32_t span, int byteIndex) {
        const int tableDelta = kV1DeltaTimeTable[static_cast<std::size_t>(byteIndex % 11)];
        if (span <= 255 && tableDelta != span) {
            pushRaw(0xA2, Category::Control, "NextNoteLength",
                    {static_cast<std::uint8_t>(std::clamp(span, 1, 255))});
        }
    }

    [[nodiscard]] static int nearestDeltaIndex(int ticks) noexcept {
        static constexpr std::array<std::uint16_t, 11> kV1Delta{192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};
        int best = 0;
        int bestErr = 1 << 30;
        for (int i = 0; i < 11; ++i) {
            const int err = std::abs(kV1Delta[static_cast<std::size_t>(i)] - ticks);
            if (err < bestErr) {
                bestErr = err;
                best = i;
            }
        }
        return best;
    }

    void pushNote(int key, std::int32_t span, std::int32_t sounded, std::size_t* gapCount) {
        sounded = std::clamp(sounded, 1, std::max(1, span));
        span = std::max(span, sounded);
        ensureOctave(key);
        // THE NOTE HOLDS FOR ITS WHOLE SOUNDED LENGTH. The Player's note gate IS
        // `Event::duration` (note-off at tick + duration), and N-SPC's hardware key-off lands
        // on the sounded tick the decode already measured (`sounded`, docs/132 §2.3) — NOT two
        // ticks earlier. The old `ticks - 2` was the AKAO/FF7 convention imposed on a driver
        // that does not use it: MEASURED against headless Mesen on ActRaiser "01 Opening"
        // (734 matched notes, RMS-aligned), the app's audible note was 0.99x the hardware's
        // with `-2` and 1.02x without it. It is also the user's "ALL NOTES ARE TOO STACCATO …
        // they stop short".
        const int byteIndex = nearestDeltaIndex(sounded + 2);
        pushCueIfSpacingNeedsIt(span, byteIndex);
        Event e;
        e.opcode = ff6Ff7NoteOpcode(key, byteIndex);
        e.category = Category::Note;
        e.mnemonic = "Note";
        e.tick = tick;
        e.deltaTime = span;
        e.duration = sounded;
        e.key = key;
        e.target = sourceBinding;
        pushEvent(e);
        if (sounded < span && gapCount != nullptr) ++*gapCount;
    }

    void pushTie(std::int32_t span) {
        const int byteIndex = nearestDeltaIndex(span);
        pushCueIfSpacingNeedsIt(span, byteIndex);
        Event e;
        e.opcode = tieOpcode(byteIndex);
        e.category = Category::Tie;
        e.mnemonic = "Tie";
        e.tick = tick;
        e.deltaTime = span;
        e.duration = span;
        pushEvent(e);
    }

    void pushRest(std::int32_t span, std::int32_t splitTick = -1) {
        if (span <= 0) return;
        if (splitTick > tick && splitTick < tick + span) {
            const std::int32_t first = splitTick - tick;
            pushRest(first, -1);
            pushRest(span - first, -1);
            return;
        }
        while (span > 192) {
            Event e;
            e.opcode = restOpcode(0);
            e.category = Category::Rest;
            e.mnemonic = "Rest";
            e.tick = tick;
            e.deltaTime = 192;
            e.key = -1;
            pushEvent(e);
            span -= 192;
        }
        const int byteIndex = nearestDeltaIndex(span);
        pushCueIfSpacingNeedsIt(span, byteIndex);
        Event e;
        e.opcode = restOpcode(byteIndex);
        e.category = Category::Rest;
        e.mnemonic = "Rest";
        e.tick = tick;
        e.deltaTime = span;
        e.key = -1;
        pushEvent(e);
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

// ONE GLOBAL ECHO COMMAND, in the order the bridge applies it. EON ($4D), FLG ($6C), EDL ($7D) and
// EFB ($0D) are GLOBAL S-DSP registers: `$F5`'s operand 0 is a mask over VOICES, so a command
// carried by ONE track changes the echo route of EVERY track. MEASURED (headless Mesen, ActRaiser
// "01 Opening" 4507 frames): EON=$7F, EVOL 48/48, EDL=2, EFB=$A6, FLG=0, FIR flat for the whole
// playback — the song's single `$F7 2 166 0` / `$F5 127 48 48` prologue on track 0. The bridge used
// to emit the Player's per-track `0xC2`/`0xC3` ONLY on the track whose stream carried `$F5`, so only
// voice 0 fed the echo though the mask says voices 0-6 do — the user's "no echo being used".
struct EchoTimelineEntry {
    std::int32_t tick = 0;
    std::uint8_t mask = 0;     // EON at this point
    bool enabled = false;      // FLG echo-writes-enabled
    std::uint8_t volume = 0;   // EVOL as the model carries it (the L operand; the drivers write L==R)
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
    std::vector<EchoTimelineEntry> echoTimeline;
    bool echoTouched = false;
    int firSubstitutions = 0;
    // THE CAPTURED STATE IS THE INITIAL ROUTE: a song that never issues $F5 still hears the echo it
    // was captured with. The entry is pushed in the same list the song's own commands extend, so the
    // Player's per-track sends describe one timeline (the song's own commands override it).
    if (landed.snesEcho.present) {
        echoTimeline.push_back(EchoTimelineEntry{0, landed.snesEcho.routingMask,
                                                 landed.snesEcho.enabled, landed.snesEcho.volume});
    }

    std::size_t drumsEmitted = 0;
    std::size_t gateGaps = 0;
    std::size_t patternCalls = 0;
    std::size_t suppressedSfxTempo = 0;

    for (std::size_t t = 0; t < landed.tracks.size(); ++t) {
        Build build;
        build.out = &out.tracks[t];
        int currentVelIndex = -1;
        std::size_t trackDrums = 0;
        // THE DRIVER'S OWN FINE PITCH, when it has one (Super Metroid): its `$F4` subtranspose in
        // 1/256 semitones PLUS the per-note `playNote` curve. The model's 0xD8 tuning register is
        // ABSOLUTE, so the two are summed and written once per change, immediately before the note
        // they apply to - which is exactly how the driver computes the pitch (per note, from the
        // note value and the track's subtranspose cell).
        const bool noteCurve = landed.ninspcNoteCurve != 0;
        int tuningRaw = 0;          // the track's `$F4` operand, 1/256 semitones
        int emittedTuningRaw = 0;   // what the model's tuning register currently holds
        int lastEffectiveTranspose = 0;
        std::size_t curveTunings = 0;
        const auto emitNoteTuning = [&](int key) {
            if (!noteCurve) return;
            const int combined = tuningRaw + ninSpcRd1NoteCurve256(key - 24);
            if (combined == emittedTuningRaw) return;
            const double cents = static_cast<double>(combined) * 100.0 / 256.0;
            const long units = std::clamp(std::lround(cents / 9.375), -128L, 127L);
            build.pushRaw(0xD8, Category::Control, "Tuning",
                          {static_cast<std::uint8_t>(static_cast<std::int8_t>(units))});
            emittedTuningRaw = combined;
            ++curveTunings;
        };

        if (t == 0) {
            // The recognition prologue the AKAO readers look for (the v4 converter's rule).
            build.pushRaw(0xFD, Category::Meter, "TimeSignature", {48, 4});
            build.pushRaw(0xFE, Category::Meter, "Measure", {1, 0});
            // THE EFFECT ROUTE'S FIXED RATE, when the caller set it: an ActRaiser effect's `$E7` is
            // SFX-gated on the hardware (the handler returns without writing the tempo cell), and
            // the driver's own SFX tick (MEASURED live-gameplay median 7.96 ms/unit, ~157.04 BPM). The option
            // therefore replaces the whole tempo stream with ONE head period (source Tempo events
            // are suppressed and counted below).
            //
            // THE DOCUMENT'S OWN HEAD TEMPO IS THE LAST RESORT, and it is what a profile whose engine
            // starts at a tempo of its own needs: Super Metroid's track initialisation writes
            // `musicTempo = $2000`, and two of the 36 snapshots carry no `$E7` at all, so without
            // this they would play at the transport's default rate. A caller that computed a head
            // tempo from the stream (the shell does) still wins, so no existing route changes.
            const std::uint16_t headPeriod =
                options.fixedTempoPeriod > 0 ? options.fixedTempoPeriod
                : (options.headTempoPeriod > 0 ? options.headTempoPeriod
                                               : landed.headTempoPeriod.value_or(0));
            if (headPeriod > 0) {
                build.emitTempo(headPeriod, build.tick);
            }
            // NO TRACK-0-ONLY ECHO SEND HERE: the sends are GLOBAL (the EON mask) and are inserted
            // for every track from `echoTimeline` after the walk (see the loop below). The old line
            // emitted one `0xC2` on track 0 only, which on ActRaiser routed voice 0 alone and left
            // voices 1-6 dry whatever the mask said.
        }

        for (std::size_t sourceIndex = 0; sourceIndex < landed.tracks[t].events.size(); ++sourceIndex) {
            const Event& e = landed.tracks[t].events[sourceIndex];
            if (e.tick > build.tick) {
                build.pushRest(e.tick - build.tick, options.loopStartTick);
            }
            build.sourceBinding = static_cast<std::uint32_t>(sourceIndex) + 1;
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
                        emitNoteTuning(e.key);
                        build.pushNote(e.key, e.deltaTime, e.duration, &gateGaps);
                    } else {
                        if (e.opcode >= 0x80 && e.opcode <= 0xC7) {
                            lastEffectiveTranspose = e.key - (24 + (static_cast<int>(e.opcode) - 0x80));
                        }
                        if (build.lastWasPercussion && build.melodicProgram >= 0 &&
                            build.program != build.melodicProgram) {
                            build.pushRaw(0xA1, Category::Control, "ProgramChange",
                                          {static_cast<std::uint8_t>(build.melodicProgram & 0x7f)});
                            build.program = build.melodicProgram;
                        }
                        build.lastWasPercussion = false;
                        emitNoteTuning(e.key);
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
                    // THE RAW ENDS ARE PATTERN RETURNS, NOT TRACK ENDS. The decode unrolls each
                    // pattern call and marks the pattern's last pass with an End — mid-song, because
                    // the track continues at the call site. An 0xA0 terminates an AKAO byte stream,
                    // so writing one here cut every EXPORTED track off at its first pattern return:
                    // the ff7 export of ActRaiser 1 "01 Opening" decoded to 77 events / 6 notes
                    // (the intro only) while the same model played 4,000+ events live — the user's
                    // "conversions to the FF7 output driver are quiet". One terminator is written
                    // after the walk instead; `layoutImageLessSequence` appends one to any track
                    // that still lacks it.
                    break;
                case Category::Tempo: {
                    if (options.fixedTempoPeriod > 0) {
                        // SFX CONTEXT: the driver's `$E7` never reaches the music tempo cell
                        // (SFX-gated handler), so honouring the stream would play the effect at
                        // the composer's default instead of the driver's fixed timer rate — the
                        // user's "sound effects tempo seems slow". The fixed head period above is
                        // the whole tempo; count what was suppressed.
                        ++suppressedSfxTempo;
                        break;
                    }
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
                        // THE S-DSP DRIVER'S OWN LFO, NOT FF7's (measured 2026-10-25; docs/82
                        // section 3, docs/132 section 4, scratch/nspc_audit2/vibrato):
                        // $E3's operands are (delay in ticks, rate in 1/256 of a phase cycle per
                        // driver tick, depth in S-DSP pitch-register units) - NOT FF7's (delay,
                        // rate code, shape) plus a separate 0xB5 depth. Carrying rate/depth by
                        // identity through lfoRateHzForCode rendered rate 30 at ~0.7 Hz against
                        // the hardware's ~5.6 Hz, the delay was this bridge's hardcoded 9 ticks
                        // instead of the song's operand, and shape 0 is FF7's depth-fade-in
                        // square, not the driver's symmetric triangle. `kSdspSoftwareLfoShape`
                        // asks the Player for the source driver's law; the operands travel
                        // unmodified (no masking - depth is a full byte).
                        build.pushRaw(0xB4, Category::Control, "Vibrato",
                                      {e.raw[0], e.raw[1],
                                       static_cast<std::uint8_t>(play::kSdspSoftwareLfoShape)});
                        build.pushRaw(0xB5, Category::Control, "VibratoDepth", {e.raw[2]});
                    } else if (mn == "VibratoOff") {
                        build.pushRaw(0xB6, Category::Control, "VibratoOff", {});
                    } else if (mn == "VibratoFade") {
                        // $F0 IS A PER-NOTE FADE-IN, measured against Mesen (ActRaiser 13 Satan:
                        // depth 120 fade 60 -> the p-p grows 0 -> full over ~60 driver ticks after
                        // the vibrato starts, then holds; the set depth is reached exactly at
                        // fadeLen). The model carries it as 0xDD {length} and the Player's S-DSP
                        // law reads that length as the driver's fade. The target operand is unused
                        // by that branch; 0 is written so the event means the same thing to a
                        // reader as to the renderer. It used to vanish silently.
                        build.pushRaw(0xDD, Category::Control, "VibratoFade", {e.raw[0], 0});
                        result.tally.push_back(
                            "a vibrato fade becomes the Player's S-DSP per-note fade-in (0xDD "
                            "length)");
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
                        // $E6 (length, target): a RAMP of the master volume, not a step to the target.
                        Build::DeferredVolumeFade fade;
                        fade.commandTick = build.tick;
                        fade.length = e.raw[0];
                        fade.target = e.raw[1];
                        fade.master = true;
                        fade.masterAt = build.masterVol;
                        fade.trackAt = build.trackVol;
                        build.volumeFades.push_back(fade);
                        build.masterVol = std::clamp(static_cast<int>(e.raw[1]), 0, 0xFF);
                        result.tally.push_back(
                            "a master volume fade ramps the volume cell from the current master to "
                            "its target over its length (was a step to the target)");
                    } else if (mn == "TremoloOn") {
                        // Same source-driver law as the vibrato above: $EB is (delay, rate, depth)
                        // on the S-DSP driver's own triangle/phase machinery, so the shape code and
                        // the unmasked operands are what the Player needs. The AMPLITUDE law is
                        // still approximated (one ACT $EB site, eight SMW $E5 sites; named in the
                        // audit's report) - the rate and waveform are the driver's.
                        build.pushRaw(0xB8, Category::Control, "Tremolo",
                                      {e.raw[0], e.raw[1],
                                       static_cast<std::uint8_t>(play::kSdspSoftwareLfoShape)});
                        build.pushRaw(0xB9, Category::Control, "TremoloDepth", {e.raw[2]});
                    } else if (mn == "TremoloOff") {
                        build.pushRaw(0xBA, Category::Control, "TremoloOff", {});
                    } else if (mn == "Volume") {
                        build.setTrackVol(e.raw[0]);
                    } else if (mn == "VolumeFade") {
                        // $EE (length, target): the CHANNEL volume ramps from its own value to the
                        // target — the user's ActRaiser 2 "loud to quiet, should be quiet to loud"
                        // (see DeferredVolumeFade). It used to ride the EXPRESSION cell, whose start
                        // is 127, so a fade-in from a quiet channel volume started loud.
                        Build::DeferredVolumeFade fade;
                        fade.commandTick = build.tick;
                        fade.length = e.raw[0];
                        fade.target = e.raw[1];
                        fade.master = false;
                        fade.masterAt = build.masterVol;
                        fade.trackAt = build.trackVol;
                        build.volumeFades.push_back(fade);
                        build.trackVol = std::clamp(static_cast<int>(e.raw[1]), 0, 0xFF);
                        result.tally.push_back(
                            "a volume fade ramps the track's volume cell from its current value to "
                            "the target over its length (the expression cell is the velocity's)");
                    } else if (mn == "PitchEnvelopeTo" || mn == "PitchEnvelopeFrom") {
                        // (delay, length, signed semitones). THE DELAY IS OPERAND 0 AND IT IS KEPT:
                        // the ramp is scheduled at commandTick + delay (the bend's own start), not
                        // at the command, because the driver starts the envelope after that delay.
                        Build::DeferredBend bend;
                        bend.commandTick = e.tick;
                        bend.delay = static_cast<int>(e.raw[0]);
                        bend.length = static_cast<int>(e.raw[1]);
                        bend.semitones = static_cast<int>(static_cast<std::int8_t>(e.raw[2]));
                        build.bends.push_back(bend);
                        result.tally.push_back(
                            "a pitch envelope became the model's one-shot pitch ramp at "
                            "command tick + its delay (the ramp length is the driver's)");
                    } else if (mn == "PitchEnvelopeOff") {
                        result.tally.push_back("a pitch-envelope-off needs no target event");
                    } else if (mn == "Tuning") {
                        // THE N-SPC TUNING UNIT IS 1/256 SEMITONE (2026-10-25 audit round; the user's
                        // "detune in Sky Palast is far too deep"). The source operand 0..255 is
                        // newTuning/256*100 CENTS upward (VGMTrans NinSnesSeq.cpp EVENT_TUNING
                        // `addFineTuning(..., (newTuning / 256.0) * 100.0)`), i.e. up to +99.6 cents.
                        // The AKAO 0xD8 that carries it into the model is FF7's tuning command, whose
                        // unit is 1/128 OCTAVE = 9.375 cents (player.cpp's documented law: raw/128 of
                        // an octave, carried in sixteenths). Passing the source byte through RAW — what
                        // this line used to do — played it 24x too deep: Sky Palast's $F4 0A is +3.9
                        // cents on hardware and was +93.75 cents in the app. Rescale to the nearest
                        // 0xD8 step (<= 4.7 cents error, below the tuning the song itself asks for).
                        const double cents = static_cast<double>(e.raw[0]) * 100.0 / 256.0;
                        long units = std::lround(cents / 9.375);
                        units = std::clamp(units, -128L, 127L);
                        tuningRaw = static_cast<int>(e.raw[0]);
                        if (!noteCurve) {
                            build.pushRaw(0xD8, Category::Control, "Tuning",
                                          {static_cast<std::uint8_t>(static_cast<std::int8_t>(units))});
                            result.tally.push_back(
                                "an N-SPC tuning byte was rescaled from 1/256 semitone to the model's "
                                "1/128-octave step (hardware +" +
                                std::to_string(cents) + " cents, model step " + std::to_string(units) + ")");
                        }
                        // WITH THE DRIVER'S PER-NOTE CURVE the register is written per note
                        // (`emitNoteTuning`) instead: the driver's pitch is the subtranspose PLUS the
                        // curve for that note, and the model's 0xD8 is absolute, so writing the
                        // subtranspose alone here would name a tuning the driver never plays.
                    } else if (mn == "EchoOn") {
                        // $F5: EON mask, EVOL L, EVOL R. THE MASK IS GLOBAL (see EchoTimelineEntry):
                        // the per-track sends are inserted from the timeline after the walk.
                        echo.present = true;
                        echo.enabled = true;
                        echo.routingMask = e.raw[0];
                        echo.volume = static_cast<std::uint8_t>(e.raw[1] & 0x7f);
                        echoTouched = true;
                        echoTimeline.push_back(EchoTimelineEntry{e.tick, echo.routingMask, true,
                                                                 echo.volume});
                    } else if (mn == "EchoOff") {
                        // $F6 clears the echo-write enable; EON is left as the driver left it, but a
                        // disabled unit hears nothing, so the timeline's route is "no send".
                        echo.present = true;
                        echo.enabled = false;
                        echo.routingMask = 0;
                        echoTouched = true;
                        echoTimeline.push_back(EchoTimelineEntry{e.tick, 0, false, echo.volume});
                    } else if (mn == "EchoParam") {
                        echo.present = true;
                        echo.delay = static_cast<std::uint8_t>(e.raw[0] & 0x0f);
                        // EFB IS A SIGNED 8-BIT COEFFICIENT. MEASURED (Mesen, ActRaiser Opening):
                        // the song writes EFB=$A6 = -90 and the hardware register holds $A6. The old
                        // `& 0x7f` turned it into +38, i.e. a growing echo instead of a decaying one.
                        echo.feedback = e.raw[1];
                        if (e.raw[2] != 0) ++firSubstitutions;
                        echoTouched = true;
                    } else if (mn == "EchoVolumeFade") {
                        // $F8: a fade to its target EVOL. It does NOT touch the echo-write enable
                        // (only FLG/$F5/$F6 do); the fade itself has no lane in the model.
                        echo.present = true;
                        echo.volume = static_cast<std::uint8_t>(e.raw[1] & 0x7f);
                        echoTouched = true;
                        echoTimeline.push_back(EchoTimelineEntry{e.tick, echo.routingMask,
                                                                 echo.enabled, echo.volume});
                        result.tally.push_back(
                            "an echo volume fade is applied at its target EVOL (the Player's "
                            "echo has no fade lane)");
                    } else if (mn == "PitchSlide") {
                        // (delay, length, ABSOLUTE target note byte). The target operand is a note
                        // ($80+n, the driver's note convention), not a delta: reading the raw byte
                        // as semitones made Opening's drift +58 semitones. The delta is resolved
                        // against the note sounding when the bend STARTS (tick + delay).
                        Build::DeferredBend bend;
                        bend.commandTick = e.tick;
                        bend.delay = static_cast<int>(e.raw[0]);
                        bend.length = static_cast<int>(e.raw[1]);
                        bend.targetKey = std::clamp(
                            24 + (static_cast<int>(e.raw[2]) - 0x80) + lastEffectiveTranspose, 0,
                            191);
                        build.bends.push_back(bend);
                        result.tally.push_back(
                            "a pitch slide is scheduled at command tick + its delay, to the delta "
                            "between its absolute target note and the note it starts from");
                    } else if (mn == "PercussionBase") {
                        result.tally.push_back(
                            "the percussion patch base is a decode-time resolution (base " +
                            std::to_string(e.raw[0]) + ")");
                    } else if (mn == "GlobalTranspose" || mn == "Transpose") {
                        // Both are folded into note keys by the decode; nothing to emit.
                    } else if (mn == "KonamiAdsrAndGain") {
                        result.tally.push_back(
                            "Konami N-SPC $FB ADSR/GAIN override noted (per-note hardware "
                            "register write)");
                    } else if (mn == "KonamiUnknownE4" || mn == "KonamiUnknown" ||
                               mn == "KonamiNop") {
                        // Skip cleanly without leaking into AKAO stream.
                    }
                    break;
                }
                default:
                    break;
            }
        }

        // The bends and volume fades whose deferred ticks pushed them past the event that opened
        // them, placed in tick order once the whole track is known.
        build.flushBends();
        build.flushVolumeFades();
        for (const std::string& line : build.tally) result.tally.push_back(line);
        if (noteCurve && curveTunings > 0) {
            result.tally.push_back(
                "the driver's per-note pitch curve (playNote) and its $F4 subtranspose were carried "
                "as the model's tuning register, written before each note whose combined value "
                "changed (" + std::to_string(curveTunings) +
                " change(s) on this track; the model's tuning step is 9.375 cents)");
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
        // THE LOOP START HAS TO LIE IN THIS TRACK'S OWN MATERIAL. A section-playlist song's loop
        // position is a SONG tick; a track that is silent past an earlier point (Super Mario World
        // "02 Title": track 0's content ends at tick 7544 while the playlist's loop starts at
        // 23940) has no event the marker could sit on, and inserting the pair at the list's end
        // made `loopPoint` point past the last event — the Player then found no loop region and
        // the marker lane stayed empty (the user's "markers is showing but no markers in"). Such a
        // track takes no pair; the tracks whose material does span the loop still carry it.
        auto& track = out.tracks[t];
        const bool loopInTrack = options.loopStartTick >= 0 &&
                                 options.loopEndTick > options.loopStartTick &&
                                 build.tick >= options.loopStartTick &&
                                 !out.tracks[t].events.empty();
        if (loopInTrack) {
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
        // THE TRACK'S ONE TERMINATOR, placed AFTER any inserted 0xC9 LoopUntil so exported AKAO
        // streams do not terminate before closing the loop pair.
        if (!track.events.empty() && track.events.back().category != Category::End) {
            Event endEv;
            endEv.opcode = 0xA0;
            endEv.category = Category::End;
            endEv.mnemonic = "End";
            endEv.tick = loopInTrack ? std::max(build.tick, options.loopEndTick) : build.tick;
            if (loopInTrack) endEv.offset = static_cast<std::uint32_t>(track.events.size());
            track.events.push_back(endEv);
        }

        track.endTick = build.tick;
        track.reachedEnd = true;
        track.voiceKind = landed.tracks[t].voiceKind;
        if (trackDrums > 0) drumsEmitted += trackDrums;
    }

    // ---- THE ECHO SENDS, ONE GLOBAL TIMELINE APPLIED TO EVERY TRACK ------------------------------
    //
    // THE ROUTE IS THE SONG'S EON MASK, not the track that carried the command. The Player's
    // per-track `0xC2`/`0xC3` sets (or clears) that TRACK's voice send bit — the model of the S-DSP's
    // EON register — so a `$F5` heard on track 0 with mask $7F must set the send on tracks 0-6 and
    // clear it on track 7. The bridge used to emit a send only on the carrying track, and only when
    // that track's own mask bit was set; on ActRaiser "01 Opening" ($F5 127 48 48 on track 0) track
    // 0's bit is set so only voice 0 ever reached the echo — the user's "no echo being used".
    //
    // The depth cue (`0xEA`) is the song's EVOL on the Player's wet-depth scale, so a `$F5`/`$F8`
    // that changes the send level is heard: SnesEcho::setVolumeFromDepth inverts exactly the
    // EVOL*10240/127 scale the FF4/FF5/FF6 converters write.
    {
        std::size_t sendsInserted = 0;
        for (std::size_t t = 0; t < out.tracks.size(); ++t) {
            auto& events = out.tracks[t].events;
            for (const EchoTimelineEntry& entry : echoTimeline) {
                Event send;
                const bool sendThisVoice = entry.enabled && t < 8 && ((entry.mask >> t) & 1u) != 0;
                send.opcode = sendThisVoice ? 0xC2 : 0xC3;
                send.category = Category::Control;
                send.mnemonic = sendThisVoice ? "ReverbOn" : "ReverbOff";
                send.tick = entry.tick;
                const auto at = std::lower_bound(
                    events.begin(), events.end(), send.tick,
                    [](const Event& a, std::int32_t tick) { return a.tick < tick; });
                events.insert(at, send);
                ++sendsInserted;
            }
            // THE DEPTH CUE goes on track 0 only: it is a GLOBAL wet level, and the Player's 0xEA
            // handler applies it to the echo unit regardless of which track carried it.
            if (t == 0) {
                for (const EchoTimelineEntry& entry : echoTimeline) {
                    if (!entry.enabled || entry.volume == 0) continue;
                    const std::int32_t depth = static_cast<std::int32_t>(
                        (static_cast<std::int32_t>(entry.volume) * 10240 + 63) / 127);
                    Event cue;
                    cue.opcode = 0xEA;
                    cue.category = Category::Control;
                    cue.mnemonic = "ReverbDepth";
                    cue.tick = entry.tick;
                    cue.operandBytes = 2;
                    cue.raw = {static_cast<std::uint8_t>(depth & 0xFF),
                               static_cast<std::uint8_t>((depth >> 8) & 0xFF)};
                    cue.operand = depth;
                    const auto at = std::lower_bound(
                        events.begin(), events.end(), cue.tick,
                        [](const Event& a, std::int32_t tick) { return a.tick < tick; });
                    events.insert(at, cue);
                }
            }
        }
        if (sendsInserted > 0) {
            result.tally.push_back(
                "echo sends: " + std::to_string(echoTimeline.size()) +
                " route state(s) x every track (EON is one global mask; the old form sent only "
                "from the track carrying $F5)");
        }
        if (echo.feedback >= 0x80) {
            result.tally.push_back("echo: EFB is a signed coefficient; the full byte is kept (" +
                                   std::to_string(echo.feedback) + " = " +
                                   std::to_string(static_cast<int>(static_cast<std::int8_t>(
                                       echo.feedback))) +
                                   ")");
        }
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
                      static_cast<int>(static_cast<std::int8_t>(echo.feedback)), echo.volume,
                      firSubstitutions > 0 ? " (a $F7 FIR index cannot be resolved from a "
                                             "snapshot; counted)" : "");
        result.tally.push_back(line);
    }

    // THE PSX TARGET'S REVERB PRESET, from the snapshot's echo delay — the same law the FF4/FF5
    // conversions run at their encode (`psxReverbFromEchoDelay`, the user's Hall default with the
    // nearest-extent alternative reported). The bridge's 0xC2/0xEA events carry the on/off and the
    // depth, but the AKAO header's reverbType is what stands the PSX reverb NETWORK up, and it
    // stayed 0 for every N-SPC conversion: the exported PSF (and the live session under a PSX
    // target) played with the reverb unit dark while the source's echo was plainly on (measured
    // 2026-11-06 in the real FF7 player: the export carried ReverbOn + depth 3870 and a type-0
    // header; the driver's reverb registers never left their boot state). A song with the echo
    // disabled or an EDL of 0 stays 0 — an honest dry export. Inert under an S-DSP target, where
    // the Player's snesEcho path replaces the PSX reverb entirely.
    if (echo.present && echo.enabled && echo.delay > 0) {
        const chip::PsxReverbChoice choice =
            chip::psxReverbFromEchoDelay(0, static_cast<double>(echo.delay) * 16.0);
        result.sequence.reverbType = static_cast<std::uint16_t>(choice.reverbType);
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
    if (options.fixedTempoPeriod > 0) {
        const double bpm = static_cast<double>(options.fixedTempoPeriod) * 0.0046511628;
        result.tally.push_back(
            "sound-effect tempo: the driver's fixed SFX tick is used (period " +
            std::to_string(options.fixedTempoPeriod) + " = " + std::to_string(bpm) +
            " BPM); the stream's " + std::to_string(suppressedSfxTempo) +
            " Tempo event(s) are the composer default and are SFX-gated on the hardware");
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
