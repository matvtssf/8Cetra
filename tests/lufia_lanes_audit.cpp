// Akao Sequencer — the NEVERLAND (Lufia 1 / Lufia II) EFFECT-LANE / TAB audit gate.
//
// THE USER'S REPORT (2026-11-12): "There are FF7 tabs in this driver too, crossfade? Sample Offset? as far as I
// know the noise isn't used in these songs (or maybe it is) so there are some misfiring opcodes."
//
// THE MEASURED ROOT CAUSE, pinned here. `effectLanes()`/`effectRack()` used to read `Event::opcode` in the
// AKAO/FF7 vocabulary for EVERY document. A Lufia document is a `Sequence` whose `driver` is
// `SourceDriver::LufiaSnes` and whose opcode is the Neverland SPC700 driver's own stream byte
// (docs/179): short notes are stored as `0x80 | note`, so a short note $44 (0xC4) reads as FF7 NoiseOn, $C8
// reads as a loop marker, the driver's `$F2` pan reads as FF7 ProgramChangeNoAttack ("Sample Offset"), and
// its `$F4`/`$F5`/`$F6`/`$F7` command family (NOP/tempo/detune/program) reads as FF7's crossfade overlay
// commands ("Crossfade"). The fix is a DRIVER-AWARE derivation keyed on the decoder's own mnemonic
// (`lufia_spc.cpp`: "vol", "pan", "detune", "prog", "eon_on", ...), with the values the playback bridge
// (`lufia_to_akao.cpp`) actually hands the Player.
//
// This gate asserts, for every decoded fixture of BOTH games and for every track:
//   * the rack's row set is exactly the Neverland family's (four rows on Lufia 1, six on Lufia II), and
//     the in-use tabs and the lane set are exactly the commands the stream carries;
//   * the FF7-only kinds — Crossfade, SampleOffset, Slur, Legato, Sustaining, Sustain, Noise, Velocity —
//     never appear, and neither does Adsr (the driver has ADSR commands but the bridge emits none, so a
//     tab would be a fiction — see docs/182);
//   * each lane's points and values follow the bridge's own law: `$F1` volume with Lufia 1's 0x7F
//     overflow clamp, `$F2` pan (0x40 centre), the per-track EON send ($FF 03/04 plus the captured tick-0
//     routing), `$F6` detune (1200*log2(det/128) cents, drawn in semitones), and Lufia II's `$F0` / `$FF 16`
//     vibrato-depth and `$FF 15` tremolo-depth steps;
//   * the three synthetic pins the report names: a 0xC4 short-note byte yields NO Noise tab, a `$F4`
//     tempo yields NO Crossfade tab, and the same byte in an AKAO document still yields its FF7 tab (the
//     other drivers are untouched);
//   * the Lufia-visible consumers beside the lanes refuse the AKAO walks: `effectNodes`, the level/volume
//     lane and `effectEventOffsets` report nothing for a Neverland document instead of reading short-note
//     bytes as AKAO commands.
//
// FIXTURE-GATED: exits 3 (CTest SKIP) when Lufia1SNES/ or Lufia2SNES/ is absent. The fixture folders are
// READ-ONLY; the gate only reads `.spc` files.
//
// `lufia_lanes_audit report` prints the measured BEFORE/AFTER tab lists and lane contents for the fixtures
// docs/182 cites (it exits 0 without asserting).

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/lufia_spc.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/effect_nodes.h"
#include "akseq/edit/level_nodes.h"
#include "akseq/edit/loop_regions.h"
#include "akseq/edit/slur_spans.h"
#include "akseq/edit/volume_lane.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::VoiceKind;
using akseq::codec::snes::LufiaVersion;
using akseq::edit::EffectKind;
using akseq::edit::EffectLane;
using akseq::edit::EffectRackEntry;

namespace {

int failures = 0;
bool verbose = false;

void check(bool ok, const std::string& what) {
    if (ok) {
        if (verbose) std::printf("ok   %s\n", what.c_str());
        return;
    }
    ++failures;
    std::printf("FAIL %s\n", what.c_str());
}

// ---- naming / printing -------------------------------------------------------------------------

[[nodiscard]] std::string kindName(EffectKind kind) {
    return std::string(akseq::edit::effectKindName(kind));
}

[[nodiscard]] std::string kindsText(const std::vector<EffectKind>& kinds) {
    std::string out = "[";
    for (std::size_t i = 0; i < kinds.size(); ++i) {
        if (i != 0) out += " ";
        out += kindName(kinds[i]);
    }
    return out + "]";
}

[[nodiscard]] std::vector<EffectKind> laneKinds(const std::vector<EffectLane>& lanes) {
    std::vector<EffectKind> kinds;
    kinds.reserve(lanes.size());
    for (const EffectLane& lane : lanes) kinds.push_back(lane.kind);
    return kinds;
}

[[nodiscard]] std::vector<EffectKind> inUseKinds(const std::vector<EffectRackEntry>& rows) {
    std::vector<EffectKind> kinds;
    for (const EffectRackEntry& row : rows) {
        if (row.inUse) kinds.push_back(row.kind);
    }
    return kinds;
}

[[nodiscard]] std::vector<EffectKind> rowKinds(const std::vector<EffectRackEntry>& rows) {
    std::vector<EffectKind> kinds;
    kinds.reserve(rows.size());
    for (const EffectRackEntry& row : rows) kinds.push_back(row.kind);
    return kinds;
}

// THE FF7-ONLY KINDS a Neverland document may never offer. Adsr is on the list because the driver's ADSR
// commands are decoded but dropped by the playback bridge: no audio use, no honest tab (docs/182).
[[nodiscard]] bool isAkaoOnlyKind(EffectKind kind) noexcept {
    switch (kind) {
        case EffectKind::Crossfade:
        case EffectKind::SampleOffset:
        case EffectKind::Slur:
        case EffectKind::Legato:
        case EffectKind::Sustaining:
        case EffectKind::Sustain:
        case EffectKind::Noise:
        case EffectKind::Velocity:
        case EffectKind::Adsr:
            return true;
        default:
            return false;
    }
}

// The rack row sets the two Neverland command tables can express. Lufia 1 has no LFO at all, so its rack
// lists only the four effects its driver carries (docs/179 §3.3: no `$FF 15..18`); Lufia II adds the two
// LFO depths (§4.3).
std::vector<EffectKind> lufiaRackKinds(bool lufia2) {
    std::vector<EffectKind> kinds = {EffectKind::Volume, EffectKind::Pan};
    if (lufia2) {
        kinds.push_back(EffectKind::VibratoDepth);
        kinds.push_back(EffectKind::TremoloDepth);
    }
    kinds.push_back(EffectKind::ReverbDepth);
    kinds.push_back(EffectKind::PitchWheel);
    return kinds;
}

// ---- independent re-statement of the laws -------------------------------------------------------
//
// The expectation below is built from the DOCUMENT's own mnemonics and operands, independently of
// `effect_lanes.cpp`, so a derivation that stops matching the stream is caught rather than agreeing with
// itself. The laws are the bridge's (`lufia_to_akao.cpp`) and docs/179's measured tables.

constexpr std::uint16_t kLufia1HeaderBase = 0x2800;
constexpr std::uint16_t kLufia2HeaderBase = 0x4400;

// The Neverland command names the decoder emits (lufia_spc.cpp). LOWERCASE for the sequence commands,
// the `$FF` subop names as named there.
[[nodiscard]] std::string_view mnemonicOf(const Event& e) noexcept {
    return e.mnemonic != nullptr ? std::string_view(e.mnemonic) : std::string_view();
}

bool hasMnemonic(const Sequence& sequence, std::uint8_t track, std::string_view mnemonic) {
    for (const Event& e : sequence.tracks[track].events) {
        if (mnemonicOf(e) == mnemonic) return true;
    }
    return false;
}

// The bridge's `$F6` law, in sixteenths of a semitone (lufia_to_akao.cpp case 0xF6): 0x80 is unity,
// 0x00 is +12 semitones, and every other byte is the ratio 1200*log2(det/128) cents.
[[nodiscard]] int detuneSixteenths(std::uint8_t detune) {
    if (detune == 0x80) return 0;
    if (detune == 0x00) return 12 * 16;
    const int value = static_cast<int>(
        std::lround(16.0 * 12.0 * std::log2(static_cast<double>(detune) / 128.0)));
    return std::clamp(value, -127 * 16, 127 * 16);
}

// The lane's unit: semitones, rounded (the AKAO Pitch page's own integer unit).
[[nodiscard]] int detuneSemitones(std::uint8_t detune) {
    return static_cast<int>(std::lround(static_cast<double>(detuneSixteenths(detune)) / 16.0));
}

// The bridge's volume read: Lufia 1's 0x7F overflows the driver's DIV and is clamped to 0x7E; a model
// 0xA8 operand is masked to 7 bits by the Player.
[[nodiscard]] int volumeValue(bool lufia2, std::uint8_t volume) {
    if (!lufia2 && volume == 0x7F) return 0x7E;
    return static_cast<int>(volume) & 0x7F;
}

struct ExpectedTrack {
    bool volume = false;
    bool pan = false;
    bool vibrato = false;
    bool tremolo = false;
    bool echo = false;
    bool pitch = false;
    std::vector<std::pair<std::int32_t, int>> volumePoints;
    std::vector<std::pair<std::int32_t, int>> panPoints;
    std::vector<std::pair<std::int32_t, int>> vibratoPoints;
    std::vector<std::pair<std::int32_t, int>> tremoloPoints;
    std::vector<std::pair<std::int32_t, int>> echoPoints;
    std::vector<std::pair<std::int32_t, int>> pitchPoints;
};

ExpectedTrack expectedFor(const Sequence& sequence, bool lufia2, std::uint8_t track) {
    ExpectedTrack out;
    if (track >= sequence.tracks.size()) return out;
    const bool percussion = sequence.tracks[track].voiceKind == VoiceKind::Percussion;

    // ECHO: the tick-0 seed is the captured EON bit the bridge emits its opening 0xC2 from. The lane is a
    // STATE switch like the N-SPC one: a point exists where the send CHANGES (a repeated off is not a
    // change), and the tab exists if the send is on at tick 0 or the stream writes it.
    bool echoRouted = sequence.snesEcho.present && sequence.snesEcho.enabled && track < 8 &&
                      (sequence.snesEcho.routingMask & (static_cast<std::uint8_t>(1u << track))) != 0;
    bool echoLast = echoRouted;
    if (echoRouted) {
        out.echo = true;
        out.echoPoints.push_back({0, 1});
    }

    for (const Event& e : sequence.tracks[track].events) {
        const std::string_view mnemonic = mnemonicOf(e);
        if (mnemonic == "vol") {
            const int value = volumeValue(lufia2, e.raw[1]);
            if (out.volumePoints.empty() && e.tick > 0) out.volumePoints.push_back({0, 127});
            out.volumePoints.push_back({e.tick, value});
            out.volume = true;
        } else if (mnemonic == "pan") {
            out.panPoints.push_back({e.tick, static_cast<int>(e.raw[1]) & 0x7F});
            out.pan = true;
        } else if (mnemonic == "detune") {
            if (percussion) continue;  // the bridge drops $F6 for a percussion track
            if (out.pitchPoints.empty() && e.tick > 0) out.pitchPoints.push_back({0, 0});
            out.pitchPoints.push_back({e.tick, detuneSemitones(e.raw[1])});
            out.pitch = true;
        } else if (mnemonic == "lfo_depth" || mnemonic == "vib_depth") {
            out.vibratoPoints.push_back({e.tick, static_cast<int>(e.raw[1]) & 0x7F});
            out.vibrato = true;
        } else if (mnemonic == "trem_depth") {
            out.tremoloPoints.push_back({e.tick, static_cast<int>(e.raw[1]) & 0x7F});
            out.tremolo = true;
        } else if (mnemonic == "eon_on" || mnemonic == "eon_off") {
            const bool routed = mnemonic == "eon_on";
            if (routed != echoLast) {
                if (!out.echoPoints.empty() && out.echoPoints.back().first == e.tick) {
                    out.echoPoints.back().second = routed ? 1 : 0;
                } else {
                    out.echoPoints.push_back({e.tick, routed ? 1 : 0});
                }
                echoLast = routed;
            }
            out.echo = true;
        }
    }
    // Stable order by tick (the production walk sorts the same way after collecting).
    const auto byTick = [](const auto& a, const auto& b) { return a.first < b.first; };
    std::stable_sort(out.volumePoints.begin(), out.volumePoints.end(), byTick);
    std::stable_sort(out.panPoints.begin(), out.panPoints.end(), byTick);
    std::stable_sort(out.vibratoPoints.begin(), out.vibratoPoints.end(), byTick);
    std::stable_sort(out.tremoloPoints.begin(), out.tremoloPoints.end(), byTick);
    std::stable_sort(out.echoPoints.begin(), out.echoPoints.end(), byTick);
    std::stable_sort(out.pitchPoints.begin(), out.pitchPoints.end(), byTick);
    return out;
}

// ---- assertion helpers -------------------------------------------------------------------------

void checkPoints(const std::string& where, const EffectLane& lane,
                 const std::vector<std::pair<std::int32_t, int>>& expected) {
    check(lane.points.size() == expected.size(),
          where + ": " + kindName(lane.kind) + " lane has " + std::to_string(expected.size()) +
              " point(s), got " + std::to_string(lane.points.size()));
    const std::size_t shared = std::min(lane.points.size(), expected.size());
    for (std::size_t i = 0; i < shared; ++i) {
        check(lane.points[i].tick == expected[i].first,
              where + ": " + kindName(lane.kind) + " point " + std::to_string(i) + " tick " +
                  std::to_string(lane.points[i].tick) + " equals the command tick " +
                  std::to_string(expected[i].first));
        check(lane.points[i].value == expected[i].second,
              where + ": " + kindName(lane.kind) + " point " + std::to_string(i) + " value " +
                  std::to_string(lane.points[i].value) + " equals the bridge's " +
                  std::to_string(expected[i].second));
    }
}

void assertTrack(const std::string& label, const Sequence& sequence, bool lufia2, std::uint8_t track) {
    const ExpectedTrack expected = expectedFor(sequence, lufia2, track);
    const std::string where = label + " track " + std::to_string(static_cast<int>(track) + 1);
    const std::vector<EffectLane> lanes = akseq::edit::effectLanes(sequence, track);
    const std::vector<EffectRackEntry> rows = akseq::edit::effectRack(sequence, track);

    // 1. THE RACK IS THE NEVERLAND FAMILY'S SET, and nothing FF7-only can be a row or a lane.
    check(rowKinds(rows) == lufiaRackKinds(lufia2),
          where + ": rack rows are exactly the Neverland kinds (" +
              kindsText(lufiaRackKinds(lufia2)) + "), got " + kindsText(rowKinds(rows)));
    for (const EffectRackEntry& row : rows) {
        check(!isAkaoOnlyKind(row.kind),
              where + ": no FF7-only rack row, got " + kindName(row.kind));
    }
    for (const EffectLane& lane : lanes) {
        check(!isAkaoOnlyKind(lane.kind),
              where + ": no FF7-only lane, got " + kindName(lane.kind));
    }

    // 2. THE IN-USE SET IS EXACTLY WHAT THE STREAM CARRIES, and the lane set is the same set.
    std::vector<EffectKind> expectedInUse;
    if (expected.volume) expectedInUse.push_back(EffectKind::Volume);
    if (expected.pan) expectedInUse.push_back(EffectKind::Pan);
    if (expected.vibrato) expectedInUse.push_back(EffectKind::VibratoDepth);
    if (expected.tremolo) expectedInUse.push_back(EffectKind::TremoloDepth);
    if (expected.echo) expectedInUse.push_back(EffectKind::ReverbDepth);
    if (expected.pitch) expectedInUse.push_back(EffectKind::PitchWheel);
    check(kindsText(inUseKinds(rows)) == kindsText(expectedInUse),
          where + ": in-use tabs are exactly the commands the stream carries, got " +
              kindsText(inUseKinds(rows)) + " expected " + kindsText(expectedInUse));
    check(kindsText(laneKinds(lanes)) == kindsText(expectedInUse),
          where + ": lanes are the same set as the tabs, got " + kindsText(laneKinds(lanes)) +
              " expected " + kindsText(expectedInUse));

    // 3. EVERY LANE'S POINTS ARE THE BRIDGE'S VALUES.
    for (const EffectLane& lane : lanes) {
        switch (lane.kind) {
            case EffectKind::Volume:
                checkPoints(where, lane, expected.volumePoints);
                for (const auto& point : lane.points) {
                    check(point.value >= 0 && point.value <= 127,
                          where + ": a Volume lane value is in 0..127, got " +
                              std::to_string(point.value));
                }
                break;
            case EffectKind::Pan:
                checkPoints(where, lane, expected.panPoints);
                for (const auto& point : lane.points) {
                    check(point.value >= 0 && point.value <= 127,
                          where + ": a Pan lane value is in 0..127, got " +
                              std::to_string(point.value));
                }
                break;
            case EffectKind::VibratoDepth:
                checkPoints(where, lane, expected.vibratoPoints);
                check(!expected.vibratoPoints.empty(),
                      where + ": a Vibrato lane exists only where the LFO commands do");
                break;
            case EffectKind::TremoloDepth:
                checkPoints(where, lane, expected.tremoloPoints);
                check(!expected.tremoloPoints.empty(),
                      where + ": a Tremolo lane exists only where the LFO commands do");
                break;
            case EffectKind::ReverbDepth:
                checkPoints(where, lane, expected.echoPoints);
                break;
            case EffectKind::PitchWheel:
                checkPoints(where, lane, expected.pitchPoints);
                check(sequence.tracks[track].voiceKind != VoiceKind::Percussion,
                      where + ": a Pitch lane never appears on a percussion track (the bridge drops $F6)");
                break;
            default:
                check(false, where + ": unexpected lane kind " + kindName(lane.kind));
                break;
        }
    }

    // 4. THE DOCUMENTS STILL REPORT THE TABS THEIR COMMANDS DEMAND (the other half of the report: the
    // fix must not be "hide everything"). The point-for-point assertions above are that check; the
    // corpus-wide counts at the end of main() prove each family is actually exercised by the fixtures.
}

// ---- the synthetic pins --------------------------------------------------------------------------

[[nodiscard]] Event makeEvent(std::uint8_t opcode, Category category, const char* mnemonic,
                              std::int32_t tick, std::uint8_t a = 0, std::uint8_t b = 0,
                              std::uint8_t c = 0, std::uint8_t count = 1) {
    Event e;
    e.opcode = opcode;
    e.category = category;
    e.mnemonic = mnemonic;
    e.tick = tick;
    e.operandBytes = count;
    e.raw = {a, b, c};
    e.operand = a;
    return e;
}

// (2) A Lufia SHORT NOTE whose note is $44 stores opcode 0xC4 — FF7's NoiseOn. No Noise tab, no Noise lane.
void assertShortNoteIsNotNoise() {
    Sequence sequence;
    sequence.driver = SourceDriver::LufiaSnes;
    sequence.ppqn = 48;
    sequence.tracks.resize(1);
    auto& events = sequence.tracks[0].events;
    events.push_back(makeEvent(0xC4, Category::Note, "short_note", 0, 0, 0, 0, 0));
    events.push_back(makeEvent(0xC5, Category::Note, "short_note", 24, 0, 0, 0, 0));
    events.push_back(makeEvent(0x45, Category::Note, "short_note", 48, 0, 0, 0, 0));

    const auto lanes = akseq::edit::effectLanes(sequence, 0);
    for (const EffectLane& lane : lanes) {
        check(lane.kind != EffectKind::Noise,
              "synthetic 0xC4 short note: NO Noise lane (0xC4 is a Neverland short note, not FF7 NoiseOn)");
    }
    const auto rows = akseq::edit::effectRack(sequence, 0);
    for (const EffectRackEntry& row : rows) {
        check(row.kind != EffectKind::Noise,
              "synthetic 0xC4 short note: NO Noise rack row");
        check(!row.inUse || row.kind == EffectKind::Volume || row.kind == EffectKind::Pan ||
                  row.kind == EffectKind::ReverbDepth || row.kind == EffectKind::PitchWheel,
              "synthetic 0xC4 short note: no FF7-only row can be in use, got " + kindName(row.kind));
    }
    // And the model's byte-level effect readers refuse the AKAO walks for this document. The short-note
    // opcodes below are the collisions themselves: 0xA3/0xA8/0xA9 (volume), 0xAA/0xAB (pan), 0xC4 (noise),
    // 0xC8/0xC9 (loops) and 0xCC/0xCD (slurs). Keys and durations make `slurSpans` able to produce a span
    // if it read them as notes rather than refusing.
    {
        Sequence withShortNotes;
        withShortNotes.driver = SourceDriver::LufiaSnes;
        withShortNotes.ppqn = 48;
        withShortNotes.tracks.resize(1);
        auto& shorts = withShortNotes.tracks[0].events;
        std::int32_t tick = 0;
        // Two real short notes (0x40/0x41) sit INSIDE the 0xCC..0xCD pair, so a pre-fix `slurSpans`
        // would find an actual window to draw a span in rather than merely having a stray byte.
        for (const std::uint8_t op : {std::uint8_t{0xA3}, std::uint8_t{0xA8}, std::uint8_t{0xA9},
                                      std::uint8_t{0xAA}, std::uint8_t{0xAB}, std::uint8_t{0xC4},
                                      std::uint8_t{0xC8}, std::uint8_t{0xC9}, std::uint8_t{0xCC},
                                      std::uint8_t{0x40}, std::uint8_t{0x41}, std::uint8_t{0xCD}}) {
            Event note = makeEvent(op, Category::Note, "short_note", tick, 0, 0, 0, 0);
            note.key = 60 + (tick / 10) % 12;
            note.duration = 10;
            shorts.push_back(note);
            tick += 10;
        }
        check(akseq::edit::effectNodes(withShortNotes, 0, EffectKind::Pan).empty(),
              "synthetic short notes: effectNodes refuses the AKAO pan extractor on a Lufia document");
        check(akseq::edit::effectNodes(withShortNotes, 0, EffectKind::Noise).empty(),
              "synthetic short notes: effectNodes offers no Noise nodes");
        check(akseq::edit::effectEventOffsets(withShortNotes, 0, EffectKind::Noise).empty(),
              "synthetic short notes: effectEventOffsets refuses to map FF7 Noise bytes onto a Lufia document");
        check(akseq::edit::effectEventOffsets(withShortNotes, 0, EffectKind::Volume).empty(),
              "synthetic short notes: effectEventOffsets refuses to map FF7 volume bytes onto a Lufia document");
        check(akseq::edit::volumeLane(withShortNotes, 0).size() == 1,
              "synthetic short notes: volumeLane reports only the driver's default level, no AKAO walk");
        check(akseq::edit::levelNodes(withShortNotes, 0).empty(),
              "synthetic short notes: levelNodes offers no AKAO level nodes on a Lufia document");
        check(akseq::edit::slurSpans(withShortNotes).empty(),
              "synthetic short notes: slurSpans never reads 0xCC/0xCD short notes as slur windows");
        check(akseq::edit::loopRegions(withShortNotes).empty(),
              "synthetic short notes: loopRegions never reads 0xC8/0xC9 short notes as loops");
    }
}

// (3) A Lufia II `$F4` TEMPO is FF7's OverlayVoiceOn by byte. No Crossfade tab, no Crossfade lane.
void assertTempoIsNotCrossfade() {
    Sequence sequence;
    sequence.driver = SourceDriver::LufiaSnes;
    sequence.ppqn = 48;
    sequence.offset = kLufia2HeaderBase;
    sequence.tracks.resize(1);
    auto& events = sequence.tracks[0].events;
    // Lufia II $F4: (dur, timer0 reload), decoded as Category::Tempo and named "tempo" (lufia_spc.cpp).
    events.push_back(makeEvent(0xF4, Category::Tempo, "tempo", 0, 0x18, 0x48, 0, 2));
    events.push_back(makeEvent(0xF5, Category::Control, "nop", 24));
    events.push_back(makeEvent(0x3C, Category::Note, "note", 48, 0x18, 0x18, 0x7F, 3));

    for (const EffectLane& lane : akseq::edit::effectLanes(sequence, 0)) {
        check(lane.kind != EffectKind::Crossfade,
              "synthetic Lufia II $F4 tempo: NO Crossfade lane");
    }
    for (const EffectRackEntry& row : akseq::edit::effectRack(sequence, 0)) {
        check(row.kind != EffectKind::Crossfade, "synthetic Lufia II $F4 tempo: NO Crossfade rack row");
    }
    // The L2 document gets the six-row LFO-capable rack (the version is read from the `tempo` mnemonic).
    check(kindsText(rowKinds(akseq::edit::effectRack(sequence, 0))) == kindsText(lufiaRackKinds(true)),
          "synthetic Lufia II tempo: rack rows are the six Lufia II kinds, got " +
              kindsText(rowKinds(akseq::edit::effectRack(sequence, 0))));
}

// The volume law pin: L1 clamps 0x7F to 0x7E, L2 does not. The version is read from the document's own
// mnemonics, with the decode's header base as the fallback for a stream with no discriminating command.
void assertVolumeLaw() {
    const auto runVolume = [](bool l1Marker, bool l2Marker, std::uint16_t base) {
        Sequence sequence;
        sequence.driver = SourceDriver::LufiaSnes;
        sequence.ppqn = 48;
        sequence.offset = base;
        sequence.tracks.resize(1);
        auto& events = sequence.tracks[0].events;
        if (l1Marker) events.push_back(makeEvent(0xF0, Category::Rest, "delay", 0, 1, 0, 0, 2));
        if (l2Marker) events.push_back(makeEvent(0xF4, Category::Tempo, "tempo", 0, 1, 0x48, 0, 2));
        events.push_back(makeEvent(0xF1, Category::Control, "vol", 1, 1, 0x7F, 0, 2));
        const auto lanes = akseq::edit::effectLanes(sequence, 0);
        for (const EffectLane& lane : lanes) {
            if (lane.kind == EffectKind::Volume && !lane.points.empty()) {
                return lane.points.back().value;
            }
        }
        return -1;
    };
    check(runVolume(true, false, kLufia1HeaderBase) == 0x7E,
          "volume law: a Lufia 1 document clamps the driver's 0x7F overflow to 0x7E (got " +
              std::to_string(runVolume(true, false, kLufia1HeaderBase)) + ")");
    check(runVolume(false, true, kLufia2HeaderBase) == 0x7F,
          "volume law: a Lufia II document keeps the written 0x7F (got " +
              std::to_string(runVolume(false, true, kLufia2HeaderBase)) + ")");
    // THE FALLBACK: no discriminating mnemonic -> the decode's own header base decides.
    check(runVolume(false, false, kLufia2HeaderBase) == 0x7F,
          "volume law: an undiscriminated stream with the $4400 header base is Lufia II");
    check(runVolume(false, false, kLufia1HeaderBase) == 0x7E,
          "volume law: an undiscriminated stream with the $2800 header base is Lufia 1");
}

// The AKAO path is untouched: the same bytes in an AKAO document still speak FF7.
void assertAkaoPathUnchanged() {
    Sequence akao;
    akao.driver = SourceDriver::Akao;
    akao.ppqn = 48;
    akao.tracks.resize(1);
    auto& events = akao.tracks[0].events;
    events.push_back(makeEvent(0xC4, Category::Control, "NoiseOn", 0));
    events.push_back(makeEvent(0xF4, Category::Control, "OverlayVoiceOn", 12, 3, 4, 0, 2));
    events.push_back(makeEvent(0xF2, Category::Control, "ProgramChangeNoAttack", 24, 3, 0, 0, 1));
    const auto lanes = akseq::edit::effectLanes(akao, 0);
    bool noise = false;
    bool crossfade = false;
    bool sampleOffset = false;
    for (const EffectLane& lane : lanes) {
        if (lane.kind == EffectKind::Noise) noise = true;
        if (lane.kind == EffectKind::Crossfade) crossfade = true;
        if (lane.kind == EffectKind::SampleOffset) sampleOffset = true;
    }
    check(noise, "AKAO regression: 0xC4 NoiseOn still yields the Noise lane for an AKAO document");
    check(crossfade, "AKAO regression: 0xF4 OverlayVoiceOn still yields the Crossfade lane");
    check(sampleOffset, "AKAO regression: 0xF2 still yields the Sample Offset lane");
    check(akseq::edit::effectRack(akao, 0).size() == 16,
          "AKAO regression: the rack still lists all sixteen AKAO rows");
}

// The same byte, two drivers: the pin the user's report is about.
void assertSameByteTwoDrivers() {
    Sequence akakoByte;
    akakoByte.driver = SourceDriver::Akao;
    akakoByte.ppqn = 48;
    akakoByte.tracks.resize(1);
    akakoByte.tracks[0].events.push_back(makeEvent(0xC4, Category::Control, "NoiseOn", 0));

    Sequence lufiaByte = akakoByte;
    lufiaByte.driver = SourceDriver::LufiaSnes;
    lufiaByte.tracks[0].events[0].category = Category::Note;
    lufiaByte.tracks[0].events[0].mnemonic = "short_note";

    const auto audioLanes = akseq::edit::effectLanes(akakoByte, 0);
    const auto lufiaLanes = akseq::edit::effectLanes(lufiaByte, 0);
    bool audioNoise = false;
    bool lufiaNoise = false;
    for (const EffectLane& lane : audioLanes) {
        if (lane.kind == EffectKind::Noise) audioNoise = true;
    }
    for (const EffectLane& lane : lufiaLanes) {
        if (lane.kind == EffectKind::Noise) lufiaNoise = true;
    }
    check(audioNoise && !lufiaNoise,
          "the same byte 0xC4: NoiseOn for AKAO, a short note (no Noise tab) for Lufia");
}

// ---- fixtures ------------------------------------------------------------------------------------

std::vector<std::uint8_t> readFileBytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

struct Fixture {
    std::string label;
    LufiaVersion version = LufiaVersion::Unknown;
    Sequence sequence;
};

std::vector<Fixture> loadFixtures(const fs::path& root, LufiaVersion expectedVersion) {
    std::vector<Fixture> out;
    std::error_code error;
    if (root.empty() || !fs::exists(root, error)) return out;
    for (const fs::directory_entry& entry : fs::directory_iterator(root, error)) {
        if (error) break;
        if (!entry.is_regular_file() || entry.path().extension() != ".spc") continue;
        const auto bytes = readFileBytes(entry.path());
        if (bytes.empty()) continue;
        auto decoded = akseq::codec::snes::decodeLufiaSpc(bytes);
        if (!decoded.ok()) {
            check(false, "decode failed: " + entry.path().filename().string() + " (" +
                             decoded.error.detail + ")");
            continue;
        }
        if (decoded.value.version != expectedVersion) {
            check(false, "fixture has the wrong driver version: " + entry.path().filename().string());
            continue;
        }
        out.push_back({entry.path().filename().string(), decoded.value.version,
                       std::move(decoded.value.sequence)});
    }
    std::sort(out.begin(), out.end(),
              [](const Fixture& a, const Fixture& b) { return a.label < b.label; });
    return out;
}

// ---- the report (evidence for docs/182) ----------------------------------------------------------

bool isReportedFixture(const std::string& label) {
    return label == "01 Departure.spc" || label == "12 Battle #1.spc" || label == "18 Battle #2.spc" ||
           label == "27 Underground Market.spc" || label == "102 Rumbling.spc" ||
           label == "103 Start of the Journey.spc" || label == "108 Battle #1.spc" ||
           label == "113 Battle #2.spc";
}

void printLane(const std::string& prefix, const EffectLane& lane) {
    std::printf("    %s%-14s %2zu pts:", prefix.c_str(), kindName(lane.kind).c_str(), lane.points.size());
    for (std::size_t i = 0; i < lane.points.size() && i < 10; ++i) {
        std::printf(" t%d=%d", lane.points[i].tick, lane.points[i].value);
    }
    if (lane.points.size() > 10) std::printf(" ...");
    std::printf("\n");
}

// The source commands on one track, so every lane above is attributable to a stream byte.
void reportSources(const Fixture& fixture, std::uint8_t track) {
    std::printf("  track %u commands:\n", static_cast<unsigned>(track) + 1);
    for (const Event& e : fixture.sequence.tracks[track].events) {
        const std::string_view mnemonic = mnemonicOf(e);
        if (e.category == Category::Note || e.category == Category::Tie ||
            e.category == Category::Rest || e.category == Category::End) {
            continue;
        }
        std::printf("    t%-6d op=%02X %-14s raw=%02X %02X %02X\n", e.tick, e.opcode,
                    std::string(mnemonic).c_str(), e.raw[0], e.raw[1], e.raw[2]);
    }
}

void reportFixture(const Fixture& fixture) {
    const bool lufia2 = fixture.version == LufiaVersion::Lufia2;
    std::printf("== %s  version=%s tracks=%zu echo(present=%d enabled=%d eon=%02X)\n",
                fixture.label.c_str(), lufia2 ? "Lufia2" : "Lufia1", fixture.sequence.tracks.size(),
                fixture.sequence.snesEcho.present ? 1 : 0, fixture.sequence.snesEcho.enabled ? 1 : 0,
                fixture.sequence.snesEcho.routingMask);
    // BEFORE: the same bytes read with the old, driver-blind AKAO walk (the driver forced to Akao).
    Sequence before = fixture.sequence;
    before.driver = SourceDriver::Akao;
    for (std::size_t t = 0; t < fixture.sequence.tracks.size(); ++t) {
        const auto track = static_cast<std::uint8_t>(t);
        if (fixture.sequence.tracks[t].events.empty()) continue;
        const auto beforeRows = akseq::edit::effectRack(before, track);
        const auto afterRows = akseq::edit::effectRack(fixture.sequence, track);
        const auto lanes = akseq::edit::effectLanes(fixture.sequence, track);
        std::printf("  track %zu BEFORE tabs %s\n", t + 1, kindsText(inUseKinds(beforeRows)).c_str());
        std::printf("  track %zu AFTER  tabs %s\n", t + 1, kindsText(inUseKinds(afterRows)).c_str());
        for (const EffectLane& lane : lanes) printLane("lane: ", lane);
        reportSources(fixture, track);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const bool reportOnly = argc > 1 && std::strcmp(argv[1], "report") == 0;
#ifdef AKSEQ_LUFIA1_DIR
    const fs::path l1Root = AKSEQ_LUFIA1_DIR;
#else
    const fs::path l1Root;
#endif
#ifdef AKSEQ_LUFIA2_DIR
    const fs::path l2Root = AKSEQ_LUFIA2_DIR;
#else
    const fs::path l2Root;
#endif
    if (l1Root.empty() || l2Root.empty()) {
        std::fprintf(stderr, "skip: the Lufia1SNES/ and Lufia2SNES/ fixture paths are not configured\n");
        return 3;
    }
    std::error_code error;
    const bool haveL1 = !l1Root.empty() && fs::exists(l1Root, error);
    const bool haveL2 = !l2Root.empty() && fs::exists(l2Root, error);
    if (!haveL1 || !haveL2) {
        std::fprintf(stderr, "skip: Lufia1SNES/ or Lufia2SNES/ fixtures absent (docs/179 section 9)\n");
        return 3;
    }

    std::vector<Fixture> l1 = loadFixtures(l1Root, LufiaVersion::Lufia1);
    std::vector<Fixture> l2 = loadFixtures(l2Root, LufiaVersion::Lufia2);
    if (l1.empty() || l2.empty()) {
        std::fprintf(stderr, "skip: no .spc fixtures decoded\n");
        return 3;
    }

    if (reportOnly) {
        for (const Fixture& fixture : l1) {
            if (isReportedFixture(fixture.label)) reportFixture(fixture);
        }
        for (const Fixture& fixture : l2) {
            if (isReportedFixture(fixture.label)) reportFixture(fixture);
        }
        return 0;
    }

    // THE SYNTHETIC PINS FIRST, so a machine without fixtures still exercises the logic through the
    // report/skip path... the pins themselves run only when the corpus is present, like the N-SPC gate.
    assertShortNoteIsNotNoise();
    assertTempoIsNotCrossfade();
    assertVolumeLaw();
    assertAkaoPathUnchanged();
    assertSameByteTwoDrivers();

    // THE CORPUS. Every track of every decoded .spc from both games.
    std::size_t l1Tracks = 0;
    std::size_t l2Tracks = 0;
    std::size_t tracksWithVolume = 0;
    std::size_t tracksWithPan = 0;
    std::size_t tracksWithEcho = 0;
    std::size_t tracksWithPitch = 0;
    const auto runCorpus = [&](std::vector<Fixture>& fixtures, bool lufia2, std::size_t* trackCount) {
        for (const Fixture& fixture : fixtures) {
            check(fixture.sequence.driver == SourceDriver::LufiaSnes,
                  fixture.label + ": the document is a Neverland landing (driver == LufiaSnes)");
            for (std::size_t t = 0; t < fixture.sequence.tracks.size(); ++t) {
                const auto track = static_cast<std::uint8_t>(t);
                if (fixture.sequence.tracks[t].events.empty()) continue;
                ++*trackCount;
                assertTrack(fixture.label, fixture.sequence, lufia2, track);
                if (hasMnemonic(fixture.sequence, track, "vol")) ++tracksWithVolume;
                if (hasMnemonic(fixture.sequence, track, "pan")) ++tracksWithPan;
                const bool seed = fixture.sequence.snesEcho.present && fixture.sequence.snesEcho.enabled &&
                                  track < 8 &&
                                  (fixture.sequence.snesEcho.routingMask &
                                   (static_cast<std::uint8_t>(1u << track))) != 0;
                if (seed || hasMnemonic(fixture.sequence, track, "eon_on") ||
                    hasMnemonic(fixture.sequence, track, "eon_off")) {
                    ++tracksWithEcho;
                }
                if (fixture.sequence.tracks[t].voiceKind != VoiceKind::Percussion &&
                    hasMnemonic(fixture.sequence, track, "detune")) {
                    ++tracksWithPitch;
                }
            }
        }
    };
    runCorpus(l1, false, &l1Tracks);
    runCorpus(l2, true, &l2Tracks);

    // THE REPORT'S OTHER HALF: the driver's real effects are still REPORTED. A fix that hid every tab
    // would pass the "no FF7 tabs" check and fail the user's actual request ("the noise isn't used...
    // some misfiring opcodes" means the REAL ones should be right).
    check(tracksWithVolume > 0,
          "the corpus reports Volume tabs where the streams carry $F1 (" +
              std::to_string(tracksWithVolume) + " tracks)");
    check(tracksWithPan > 0,
          "the corpus reports Pan tabs where the streams carry $F2 (" + std::to_string(tracksWithPan) +
              " tracks)");
    check(tracksWithEcho > 0,
          "the corpus reports Echo tabs where the streams carry the EON send (" +
              std::to_string(tracksWithEcho) + " tracks)");
    check(tracksWithPitch > 0,
          "the corpus reports Pitch tabs where the streams carry $F6 detune (" +
              std::to_string(tracksWithPitch) + " tracks)");
    std::printf("%zu Lufia 1 documents (%zu tracks), %zu Lufia 2 documents (%zu tracks)\n", l1.size(),
                l1Tracks, l2.size(), l2Tracks);
    std::printf("tabs reported: volume=%zu pan=%zu echo=%zu pitch=%zu\n", tracksWithVolume, tracksWithPan,
                tracksWithEcho, tracksWithPitch);

    if (failures == 0) {
        std::printf("PASS\n");
        return 0;
    }
    std::printf("FAILURES: %d\n", failures);
    return 1;
}
