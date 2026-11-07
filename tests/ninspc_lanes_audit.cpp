// Akao Sequencer — the N-SPC EFFECT-LANE / TAB audit gate.
//
// The user's audit round (2026-10-25): an FF7 AKAO "Crossfade" tab is detected on N-SPC songs, "a number of
// effect tabs being shown that shouldn't be there", an ActRaiser sound effect has "no Volume tab" while its
// stream carries volume commands, the Markers tab is shown with no markers, and "there's no pitch bends" while
// the Pitch tab exists. The measured root cause is that `effectLanes()`/`effectRack()` read the DOCUMENT's
// raw bytes in the AKAO/FF7 opcode vocabulary — an N-SPC `$F4` (tuning) is FF7's OverlayVoiceOn, so FF7 tabs
// appear on an N-SPC song, and the N-SPC volume commands match no FF7 volume opcode, so no Volume tab.
//
// This gate pins the driver-aware derivation. For every decoded fixture it asserts, per track:
//   * the EXACT lane set and the EXACT rack row set, against the commands the stream actually carries
//     (read off the document's own mnemonics, independently of the derivation);
//   * the FF7-only kinds (Crossfade, Sustaining, SampleOffset, Slur, Legato, Noise, Sustain) never appear;
//   * Echo lane points equal the per-track bit of the song's `$F5`/`$EF` EON mask over time, and `$F6`/`$F0`
//     switches every track off;
//   * Volume is present exactly where the dialect's volume commands ($E5/$E6/$ED/$EE Standard,
//     $E0/$E1/$E7/$E8 Earlier) are, and its values are the master x track product the bridge hands the Player;
//   * Pitch is present exactly where the pitch commands are ($F9 + $F1-$F3 Standard, $DD + $EB/$EC Earlier,
//     plus a STANDING transpose/tuning register only when it has a visible value);
//   * a Standard document's `$C8`/`$C9` are tie/rest and never a loop, and no N-SPC document is given a
//     fabricated marker — the Markers tab exists only for a real playlist loop (the rack hides it when
//     `Sequence::markers` is empty, which is the only state today's decoder produces).
// It also asserts the AKAO/FF7 path is untouched: the same `$F4` event still yields a Crossfade lane for an
// AKAO document and never for an N-SPC one.
//
// FIXTURE-GATED: exits 3 (CTest SKIP) when the fixture sets are absent.
//
// `ninspc_lanes_audit report` prints the measured BEFORE/AFTER tab lists and lane contents (the evidence for
// the audit report) and exits 0 without asserting.

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/ninspc_actr_sfx.h"
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/edit/effect_lanes.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SourceDriver;
using akseq::codec::snes::NinSpcProfile;
using akseq::edit::EffectKind;
using akseq::edit::EffectLane;
using akseq::edit::EffectRackEntry;
using akseq::edit::NinSpcDialect;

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

// ---- small printing/naming helpers -------------------------------------------------------------

[[nodiscard]] std::string kindName(EffectKind kind) {
    return std::string(akseq::edit::effectKindName(kind)) +
           (kind == EffectKind::ReverbDepth ? "(Echo)" : "");
}

[[nodiscard]] std::string kindsText(const std::vector<EffectKind>& kinds) {
    std::string out = "[";
    for (std::size_t i = 0; i < kinds.size(); ++i) {
        if (i != 0) out += " ";
        out += kindName(kinds[i]);
    }
    return out + "]";
}

[[nodiscard]] std::string laneKindsText(const std::vector<EffectLane>& lanes) {
    std::vector<EffectKind> kinds;
    kinds.reserve(lanes.size());
    for (const auto& lane : lanes) kinds.push_back(lane.kind);
    return kindsText(kinds);
}

[[nodiscard]] std::string inUseKindsText(const std::vector<EffectRackEntry>& rows) {
    std::vector<EffectKind> kinds;
    for (const auto& row : rows) {
        if (row.inUse) kinds.push_back(row.kind);
    }
    return kindsText(kinds);
}

[[nodiscard]] std::vector<EffectKind> allKinds(const std::vector<EffectRackEntry>& rows) {
    std::vector<EffectKind> kinds;
    kinds.reserve(rows.size());
    for (const auto& row : rows) kinds.push_back(row.kind);
    return kinds;
}

// The FF7/AKAO-only kinds an N-SPC document may never offer.
[[nodiscard]] bool isAkaoOnlyKind(EffectKind kind) noexcept {
    switch (kind) {
        case EffectKind::SampleOffset:
        case EffectKind::Slur:
        case EffectKind::Legato:
        case EffectKind::Sustaining:
        case EffectKind::Crossfade:
        case EffectKind::PitchMod:
        case EffectKind::Noise:
        case EffectKind::Sustain:
        case EffectKind::Adsr:
        case EffectKind::Velocity:
            return true;
        default:
            return false;
    }
}

// The six effect kinds the N-SPC dialects can express, in the rack's order.
constexpr EffectKind kNinSpcRackKinds[] = {EffectKind::Volume,       EffectKind::Pan,
                                           EffectKind::VibratoDepth, EffectKind::TremoloDepth,
                                           EffectKind::ReverbDepth,  EffectKind::PitchWheel};

[[nodiscard]] std::vector<EffectKind> ninSpcRackKinds() {
    return std::vector<EffectKind>(std::begin(kNinSpcRackKinds), std::end(kNinSpcRackKinds));
}

// ---- Pinned laws, mirroring the bridge (`ninspc_to_akao.cpp`) so the expectation is independent of the
// production code but agrees with what the Player is handed. ----------------------------------------

constexpr std::array<std::uint8_t, 21> kPanTable = {
    0x00, 0x01, 0x03, 0x07, 0x0D, 0x15, 0x1E, 0x29, 0x34, 0x42, 0x51,
    0x5E, 0x67, 0x6E, 0x73, 0x77, 0x7A, 0x7C, 0x7D, 0x7E, 0x7F};

[[nodiscard]] int panValueFor(std::uint8_t operand) {
    const bool reverseLeft = (operand & 0x80) != 0;
    const bool reverseRight = (operand & 0x40) != 0;
    constexpr int kMaxIndex = static_cast<int>(kPanTable.size()) - 1;
    const int index = std::clamp<int>(operand & 0x1F, 0, kMaxIndex);
    int left = kPanTable[static_cast<std::size_t>(index)];
    int right = kPanTable[static_cast<std::size_t>(kMaxIndex - index)];
    if (reverseLeft != reverseRight) std::swap(left, right);
    const int sum = left + right;
    return sum <= 0 ? 64 : static_cast<int>(std::lround(127.0 * right / sum));
}

[[nodiscard]] int volumeProduct(int master, int track) {
    return std::clamp((master * track + 0x100) >> 9, 0, 127);
}

[[nodiscard]] bool isEchoMnemonic(std::string_view mnemonic) noexcept {
    return mnemonic == "EchoOn" || mnemonic == "EchoOff" || mnemonic == "EchoParam" ||
           mnemonic == "EchoVolumeFade";
}

// ---- the fixture documents ---------------------------------------------------------------------

[[nodiscard]] std::vector<std::uint8_t> readBytes(const fs::path& path) {
    FILE* file = nullptr;
#ifdef _WIN32
    _wfopen_s(&file, path.c_str(), L"rb");
#else
    file = std::fopen(path.string().c_str(), "rb");
#endif
    std::vector<std::uint8_t> bytes;
    if (file == nullptr) return bytes;
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    if (size > 0) {
        bytes.resize(static_cast<std::size_t>(size));
        const std::size_t got = std::fread(bytes.data(), 1, bytes.size(), file);
        if (got != bytes.size()) bytes.clear();
    }
    std::fclose(file);
    return bytes;
}

struct Fixture {
    std::string label;
    Sequence sequence;
};

[[nodiscard]] std::vector<Fixture> actRaiserSongs(const fs::path& root) {
    std::vector<Fixture> out;
    for (const char* game : {"1", "2"}) {
        std::error_code error;
        for (const auto& entry : fs::directory_iterator(root / game, error)) {
            if (entry.path().extension() != ".spc") continue;
            const auto bytes = readBytes(entry.path());
            if (bytes.empty()) continue;
            const auto song = akseq::codec::snes::decodeNinSpcSpc(bytes);
            if (!song.ok()) continue;
            out.push_back({std::string(game) + "/" + entry.path().stem().string(), song.value.sequence});
        }
    }
    return out;
}

struct SfxFixture {
    std::string label;
    Sequence sequence;
};

[[nodiscard]] std::vector<SfxFixture> actRaiserSfx(const fs::path& root, const char* game,
                                                   NinSpcProfile profile, const char* romName) {
    std::vector<SfxFixture> out;
    const auto rom = readBytes(root / game / romName);
    if (rom.empty()) return out;
    for (const auto& effect : akseq::codec::snes::listNinSpcActrRomSoundEffects(rom, profile)) {
        const auto image = akseq::codec::snes::buildNinSpcActrRomSfxSpc(rom, profile, effect.index);
        if (!image.ok()) continue;
        const auto song = akseq::codec::snes::decodeNinSpcSpc(image.value);
        if (!song.ok()) continue;
        out.push_back({std::string(game == std::string("1") ? "SFX1" : "SFX2") + "-" +
                           std::to_string(effect.index),
                       song.value.sequence});
    }
    return out;
}

// ---- THE EXPECTATION, READ OFF THE STREAM ITSELF -----------------------------------------------

// What each track's own commands say it must offer. The gate compares this to the derivation: a lane the
// derivation invents, or one it misses, disagrees here.
struct ExpectedCommands {
    bool volume = false;
    bool pan = false;
    bool vibrato = false;
    bool tremolo = false;
    bool pitchGesture = false;
    bool pitchStanding = false;  // a transpose/tuning register with a VISIBLE (non-zero) lane value
    // Echo is a song-level command; these are per track.
    bool echoCommandOnTrack = false;
    std::vector<std::pair<std::int32_t, int>> echoPoints;  // (tick, 0/1) this track's send over time
    bool echoOn = false;
};

struct StandingTransition {
    std::int32_t tick = 0;
    int value = 0;
};

// The standing pitch lane's value on the page's integer semitone scale: the per-track transpose, the shared
// global transpose and the model tuning byte's 0.09375-semitone step, summed and rounded. (The decode FOLDS
// transposes into the note keys; this lane is the driver register's own record and is only drawn when it has
// a value the page can show - that rule is what "pitchStanding" encodes.)
[[nodiscard]] std::vector<StandingTransition> standingPitchOf(const Sequence& sequence, std::uint8_t track) {
    struct StandingEvent {
        std::int32_t tick = 0;
        std::uint8_t track = 0;
        std::size_t order = 0;
        enum class Kind { GlobalTranspose, Transpose, Tuning } kind = Kind::Tuning;
        std::uint8_t raw = 0;
    };
    std::vector<StandingEvent> events;
    for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
        const auto& trackEvents = sequence.tracks[t].events;
        for (std::size_t i = 0; i < trackEvents.size(); ++i) {
            const Event& e = trackEvents[i];
            const std::string_view mnemonic =
                e.mnemonic != nullptr ? std::string_view(e.mnemonic) : std::string_view();
            StandingEvent event;
            event.tick = e.tick;
            event.track = static_cast<std::uint8_t>(t);
            event.order = i;
            event.raw = e.raw[0];
            if (mnemonic == "GlobalTranspose") {
                event.kind = StandingEvent::Kind::GlobalTranspose;
            } else if (mnemonic == "Transpose" && t == track) {
                event.kind = StandingEvent::Kind::Transpose;
            } else if (mnemonic == "Tuning" && t == track) {
                event.kind = StandingEvent::Kind::Tuning;
            } else {
                continue;
            }
            events.push_back(event);
        }
    }
    std::stable_sort(events.begin(), events.end(), [](const StandingEvent& a, const StandingEvent& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        if (a.track != b.track) return a.track < b.track;
        return a.order < b.order;
    });
    int globalTranspose = 0;
    int trackTranspose = 0;
    int tuning = 0;
    std::vector<StandingTransition> out;
    for (const StandingEvent& event : events) {
        switch (event.kind) {
            case StandingEvent::Kind::GlobalTranspose:
                globalTranspose = static_cast<std::int8_t>(event.raw);
                break;
            case StandingEvent::Kind::Transpose:
                trackTranspose = static_cast<std::int8_t>(event.raw);
                break;
            case StandingEvent::Kind::Tuning:
                tuning = static_cast<std::int8_t>(event.raw);
                break;
        }
        out.push_back({event.tick,
                       static_cast<int>(std::lround(static_cast<double>(globalTranspose + trackTranspose) +
                                                    static_cast<double>(tuning) * 0.09375))});
    }
    return out;
}

[[nodiscard]] ExpectedCommands expectedFor(const Sequence& sequence, std::uint8_t track) {
    ExpectedCommands expected;
    const auto& events = sequence.tracks[track].events;
    for (const Event& e : events) {
        const std::string_view mnemonic =
            e.mnemonic != nullptr ? std::string_view(e.mnemonic) : std::string_view();
        if (mnemonic == "Volume" || mnemonic == "VolumeFade" || mnemonic == "MasterVolume" ||
            mnemonic == "MasterVolumeFade") {
            expected.volume = true;
        } else if (mnemonic == "Pan" || mnemonic == "PanFade") {
            expected.pan = true;
        } else if (mnemonic == "VibratoOn" || mnemonic == "VibratoOff" || mnemonic == "VibratoFade") {
            expected.vibrato = true;
        } else if (mnemonic == "TremoloOn" || mnemonic == "TremoloOff") {
            expected.tremolo = true;
        } else if (mnemonic == "PitchSlide" || mnemonic == "PitchEnvelopeTo" ||
                   mnemonic == "PitchEnvelopeFrom" || mnemonic == "PitchEnvelopeOff") {
            expected.pitchGesture = true;
        } else if (isEchoMnemonic(mnemonic)) {
            expected.echoCommandOnTrack = true;
        }
    }
    // Echo: walk every track's commands in (tick, track, order) and take this track's EON bit.
    struct EchoCommand {
        std::int32_t tick = 0;
        std::uint8_t track = 0;
        std::size_t order = 0;
        std::string_view mnemonic;
        std::uint8_t mask = 0;
    };
    std::vector<EchoCommand> commands;
    for (std::size_t t = 0; t < sequence.tracks.size() && t < 8; ++t) {
        const auto& trackEvents = sequence.tracks[t].events;
        for (std::size_t i = 0; i < trackEvents.size(); ++i) {
            const Event& e = trackEvents[i];
            const std::string_view mnemonic =
                e.mnemonic != nullptr ? std::string_view(e.mnemonic) : std::string_view();
            if (!isEchoMnemonic(mnemonic)) continue;
            commands.push_back({e.tick, static_cast<std::uint8_t>(t), i, mnemonic, e.raw[0]});
        }
    }
    std::stable_sort(commands.begin(), commands.end(),
                     [](const EchoCommand& a, const EchoCommand& b) {
                         if (a.tick != b.tick) return a.tick < b.tick;
                         if (a.track != b.track) return a.track < b.track;
                         return a.order < b.order;
                     });
    // THE SEED MIRRORS THE LANE'S LAW (2026-11-06): the lane starts from the snapshot's captured
    // EON state — the same authority the bridge and the Player read — and the stream's commands
    // move it from there. A track the captured mask routes shows a tick-0 ON point even when its
    // own stream states no echo command (the user's "the reverb tabs are empty" report).
    bool enabled = sequence.snesEcho.present && sequence.snesEcho.enabled;
    std::uint8_t mask = sequence.snesEcho.routingMask;
    bool last = enabled && track < 8 && (mask & (1u << track)) != 0;
    bool havePoint = false;
    if (last) {
        expected.echoPoints.push_back({0, 1});
        havePoint = true;
    }
    for (const EchoCommand& command : commands) {
        if (command.mnemonic == "EchoOn") {
            enabled = true;
            mask = command.mask;
        } else if (command.mnemonic == "EchoOff") {
            enabled = false;
            mask = 0;
        } else if (command.mnemonic == "EchoVolumeFade") {
            enabled = true;  // the bridge enables the echo at an EVOL fade's target
        }
        const bool routed = enabled && track < 8 && (mask & (1u << track)) != 0;
        if (routed != last || (!havePoint && routed)) {
            if (!expected.echoPoints.empty() && expected.echoPoints.back().first == command.tick) {
                expected.echoPoints.back().second = routed ? 1 : 0;
            } else {
                expected.echoPoints.push_back({command.tick, routed ? 1 : 0});
            }
            havePoint = true;
            last = routed;
        }
    }
    expected.echoOn = last;

    // Pitch standing: only offered when no gesture, and only when a value is visible.
    if (!expected.pitchGesture) {
        for (const StandingTransition& transition : standingPitchOf(sequence, track)) {
            if (transition.value != 0) expected.pitchStanding = true;
        }
    }
    return expected;
}

// ---- the assertions ---------------------------------------------------------------------------

void assertTrack(const std::string& label, const Sequence& sequence, std::uint8_t track) {
    const ExpectedCommands expected = expectedFor(sequence, track);
    const std::string where = label + " track " + std::to_string(static_cast<int>(track) + 1);
    const auto lanes = akseq::edit::effectLanes(sequence, track);
    const auto rows = akseq::edit::effectRack(sequence, track);

    // 1. THE RACK IS THE N-SPC SET, in the fixed order, and nothing FF7-only.
    check(allKinds(rows) == ninSpcRackKinds(), where + ": rack rows are exactly the six N-SPC kinds, got " +
                                                    kindsText(allKinds(rows)));
    for (const auto& row : rows) {
        check(!isAkaoOnlyKind(row.kind),
              where + ": no FF7-only rack row, got " + kindName(row.kind));
    }
    for (const auto& lane : lanes) {
        check(!isAkaoOnlyKind(lane.kind), where + ": no FF7-only lane, got " + kindName(lane.kind));
    }

    // 2. THE IN-USE SET IS EXACTLY WHAT THE STREAM CARRIES.
    std::vector<EffectKind> expectedInUse;
    if (expected.volume) expectedInUse.push_back(EffectKind::Volume);
    if (expected.pan) expectedInUse.push_back(EffectKind::Pan);
    if (expected.vibrato) expectedInUse.push_back(EffectKind::VibratoDepth);
    if (expected.tremolo) expectedInUse.push_back(EffectKind::TremoloDepth);
    if (expected.echoCommandOnTrack || !expected.echoPoints.empty()) expectedInUse.push_back(EffectKind::ReverbDepth);
    if (expected.pitchGesture || expected.pitchStanding) expectedInUse.push_back(EffectKind::PitchWheel);
    check(inUseKindsText(rows) == kindsText(expectedInUse),
          where + ": in-use tabs are exactly the commands the stream carries, got " + inUseKindsText(rows) +
              " expected " + kindsText(expectedInUse));
    // The lane list is the same set (the N-SPC walk reports one lane per in-use effect).
    check(laneKindsText(lanes) == kindsText(expectedInUse),
          where + ": lanes are the same set as the tabs, got " + laneKindsText(lanes));

    // 3. VOLUME: present exactly where the volume commands are, and carrying the bridge's product law.
    for (const auto& lane : lanes) {
        if (lane.kind != EffectKind::Volume) continue;
        check(expected.volume, where + ": a Volume lane cannot exist without a volume command");
        check(!lane.points.empty(), where + ": the Volume lane has a point");
        for (const auto& point : lane.points) {
            check(point.value >= 0 && point.value <= 127,
                  where + ": a Volume lane value is in 0..127, got " + std::to_string(point.value));
        }
    }
    // A pinned envelope, in the song's own units: ActRaiser SFX 1's one `$ED FF` track volume at full master
    // is the product law at full scale; Opening track 1's master `$E5 E6` x track `$ED 82` is 58.
    if (label == "SFX1-1" && track == 0 && !lanes.empty() && !lanes.front().points.empty()) {
        check(lanes.front().kind == EffectKind::Volume, "SFX1-1 track 1: first lane is Volume");
        check(lanes.front().points.front().value == volumeProduct(0xFF, 0xFF),
              "SFX1-1 track 1: the volume envelope starts at the full-scale product " +
                  std::to_string(volumeProduct(0xFF, 0xFF)) + ", got " +
                  std::to_string(lanes.front().points.front().value));
    }
    if (label == "1/01 Opening" && track == 0) {
        const EffectLane* volumeLane = nullptr;
        for (const auto& lane : lanes) {
            if (lane.kind == EffectKind::Volume) volumeLane = &lane;
        }
        bool holdsProduct = false;
        if (volumeLane != nullptr) {
            for (const auto& point : volumeLane->points) {
                if (point.value == volumeProduct(0xE6, 0x82)) holdsProduct = true;
            }
        }
        check(holdsProduct, "Opening track 1: Volume holds master $E6 x track $82 = " +
                               std::to_string(volumeProduct(0xE6, 0x82)));
    }
    // Pan, pinned: Opening track 2's first `$E1 07` reads through the balance table.
    if (label == "1/01 Opening" && track == 1) {
        for (const auto& lane : lanes) {
            if (lane.kind != EffectKind::Pan || lane.points.empty()) continue;
            check(lane.points.front().value == panValueFor(0x07),
                  "Opening track 2: Pan $E1 07 reads " + std::to_string(panValueFor(0x07)) + ", got " +
                      std::to_string(lane.points.front().value));
        }
    }

    // 4. ECHO: the per-track send lane equals this track's bit of the mask over time.
    for (const auto& lane : lanes) {
        if (lane.kind != EffectKind::ReverbDepth) continue;
        check(expected.echoPoints.size() == lane.points.size(),
              where + ": Echo lane point count is the send history (" +
                  std::to_string(lane.points.size()) + " vs " + std::to_string(expected.echoPoints.size()) + ")");
        const std::size_t shared = std::min(lane.points.size(), expected.echoPoints.size());
        for (std::size_t i = 0; i < shared; ++i) {
            check(lane.points[i].tick == expected.echoPoints[i].first,
                  where + ": Echo point " + std::to_string(i) + " tick " +
                      std::to_string(lane.points[i].tick) + " equals the command tick " +
                      std::to_string(expected.echoPoints[i].first));
            check(lane.points[i].value == expected.echoPoints[i].second,
                  where + ": Echo point " + std::to_string(i) + " value " +
                      std::to_string(lane.points[i].value) + " equals the EON bit " +
                      std::to_string(expected.echoPoints[i].second));
        }
    }
    // And the row's "on" is the send at the end of the track.
    for (const auto& row : rows) {
        if (row.kind != EffectKind::ReverbDepth) continue;
        check(row.on == expected.echoOn,
              where + ": the Echo row's on state equals the final EON bit (" +
                  std::to_string(expected.echoOn ? 1 : 0) + ")");
    }

    // 5. PITCH: present where the pitch commands are. A pitch slide's additive delta is pinned: Opening track
    // 5's `$F9 1E 12 BA` is length 18 to +58 semitones.
    bool havePitchLane = false;
    for (const auto& lane : lanes) {
        if (lane.kind == EffectKind::PitchWheel) havePitchLane = true;
    }
    check(havePitchLane == (expected.pitchGesture || expected.pitchStanding),
          where + ": Pitch tab is present exactly when the stream carries pitch content");
    if (label == "1/01 Opening" && track == 4) {
        // `$F9 1E 12 BA` is DELAY $1E (30 ticks), LENGTH $12 (18), target note $BA -> `$BA - $80` = +58
        // semitones. The lane draws the source's own ramp: it starts at the command's tick + delay and lands
        // LENGTH ticks later on the target. THE ABSOLUTE TICKS ARE READ FROM THE EVENT, not written here: the
        // decoder's section-length law is still being corrected (nspc-decode, 2026-10-25: a section ends at the
        // first track's END), and a literal tick would pin a law this gate does not own. What IS pinned is the
        // operand triple and the lane's geometry relative to the event. This is the fixture the pitch complaint
        // is about: a note sits ON the command's tick and the bridge drops the delay, so the app currently plays
        // no bend at all - the lane shows what the stream commands, and the divergence is reported as a bridge
        // defect.
        const Event* slide = nullptr;
        for (const Event& e : sequence.tracks[track].events) {
            if (e.mnemonic != nullptr && std::string_view(e.mnemonic) == "PitchSlide") {
                slide = &e;
                break;
            }
        }
        check(slide != nullptr, "Opening track 5: the stream carries the one PitchSlide");
        if (slide != nullptr) {
            check(slide->raw[0] == 0x1E && slide->raw[1] == 0x12 && slide->raw[2] == 0xBA,
                  "Opening track 5: the fixture's $F9 is 1E 12 BA (delay, length, target)");
            const std::int32_t expectedStart = slide->tick + static_cast<std::int32_t>(slide->raw[0]);
            const std::int32_t expectedLand = expectedStart + static_cast<std::int32_t>(slide->raw[1]);
            const int expectedTarget = static_cast<int>(static_cast<std::int8_t>(
                static_cast<std::uint8_t>(slide->raw[2] - 0x80)));
            const EffectLane* pitchLane = nullptr;
            for (const auto& lane : lanes) {
                if (lane.kind == EffectKind::PitchWheel) pitchLane = &lane;
            }
            check(pitchLane != nullptr && pitchLane->points.size() == 2,
                  "Opening track 5: the PitchSlide is one ramp (2 points)");
            if (pitchLane != nullptr && pitchLane->points.size() == 2) {
                check(pitchLane->points[0].tick == expectedStart && pitchLane->points[0].value == 0 &&
                          pitchLane->points[0].fadeStart,
                      "Opening track 5: the ramp starts at the $F9 tick + delay (t" +
                          std::to_string(expectedStart) + ", 0)");
                check(pitchLane->points[1].tick == expectedLand && pitchLane->points[1].value == expectedTarget &&
                          pitchLane->points[1].fadeEnd,
                      "Opening track 5: the ramp lands at t" + std::to_string(expectedLand) + " on +" +
                          std::to_string(expectedTarget) + " semitones");
            }
        }
    }
    // ActRaiser SFX 3's eight slides are all `$F9 00 08 80`: delay 0, length 8, target note $80 -> 0
    // semitones, so the lane exists and stays on zero - no bend is invented where the stream commands none.
    if (label == "SFX1-3" && track == 0) {
        for (const auto& lane : lanes) {
            if (lane.kind != EffectKind::PitchWheel) continue;
            check(!lane.points.empty(), "SFX1-3 track 1: Pitch lane has points");
            for (const auto& point : lane.points) {
                check(point.value == 0, "SFX1-3 track 1: a zero-target slide draws no invented bend");
            }
        }
    }

    // 6. THE VIBRATO / TREMOLO LANES: one point per depth command, at that command's own operand.
    for (const auto& lane : lanes) {
        if (lane.kind != EffectKind::VibratoDepth && lane.kind != EffectKind::TremoloDepth) continue;
        const bool vibrato = lane.kind == EffectKind::VibratoDepth;
        std::vector<std::pair<std::int32_t, int>> expectedPoints;
        for (const Event& e : sequence.tracks[track].events) {
            const std::string_view mnemonic =
                e.mnemonic != nullptr ? std::string_view(e.mnemonic) : std::string_view();
            if (vibrato && mnemonic == "VibratoOn") {
                expectedPoints.push_back({e.tick, static_cast<int>(e.raw[2]) & 0x7F});
            } else if (vibrato && mnemonic == "VibratoOff") {
                expectedPoints.push_back({e.tick, 0});
            } else if (!vibrato && mnemonic == "TremoloOn") {
                expectedPoints.push_back({e.tick, static_cast<int>(e.raw[2]) & 0x7F});
            } else if (!vibrato && mnemonic == "TremoloOff") {
                expectedPoints.push_back({e.tick, 0});
            }
        }
        check(expectedPoints.size() == lane.points.size(),
              where + ": " + kindName(lane.kind) + " lane point count is the command count");
        const std::size_t shared = std::min(lane.points.size(), expectedPoints.size());
        for (std::size_t i = 0; i < shared; ++i) {
            check(lane.points[i].tick == expectedPoints[i].first &&
                      lane.points[i].value == expectedPoints[i].second,
                  where + ": " + kindName(lane.kind) + " point " + std::to_string(i) +
                      " is the command's own tick and depth");
        }
    }
}

void assertSequence(const std::string& label, const Sequence& sequence, NinSpcDialect expectedDialect) {
    check(sequence.driver == SourceDriver::NinSnes, label + ": the document is an N-SPC landing");
    const NinSpcDialect dialect = akseq::edit::ninSpcDialectOf(sequence);
    check(dialect == expectedDialect, label + ": the dialect is " +
                                          (expectedDialect == NinSpcDialect::Standard ? "Standard"
                                                                                      : "Earlier"));

    // NO FABRICATED MARKERS. The decoder writes the DRIVER'S PLAYLIST LOOP as markers and nothing else, so a
    // document either has no markers (the playlist does not loop - every sound effect is like this) or exactly
    // the "Loop Start"/"Loop End" pair. A Standard document's $C8/$C9 are tie/rest, never a loop, which is the
    // bug the old FF7-vocabulary walk created; asserting the marker NAMES is the honest gate, because a marker
    // fabricated from a tie byte could not carry the playlist's own name.
    const bool hasLoopMarkers = sequence.markers.size() == 2;
    check(sequence.markers.empty() || hasLoopMarkers,
          label + ": markers are empty or the playlist loop pair, got " +
              std::to_string(sequence.markers.size()));
    if (hasLoopMarkers) {
        check(sequence.markers[0].name == "Loop Start" && sequence.markers[1].name == "Loop End",
              label + ": the markers are the playlist loop pair (Loop Start / Loop End)");
        check(sequence.markers[0].tick <= sequence.markers[1].tick,
              label + ": the loop starts no later than it ends");
    }
    for (const auto& marker : sequence.markers) {
        check(marker.name == "Loop Start" || marker.name == "Loop End",
              label + ": a marker is the playlist loop, not a fabricated one (" + marker.name + ")");
    }
    for (const auto& track : sequence.tracks) {
        for (const Event& e : track.events) {
            if (dialect != NinSpcDialect::Standard) continue;
            if (e.opcode == 0xC8) {
                check(e.category == Category::Tie, label + ": $C8 is a tie, not a loop marker");
            } else if (e.opcode == 0xC9) {
                check(e.category == Category::Rest, label + ": $C9 is a rest, not a loop marker");
            }
        }
    }

    const std::size_t trackCount = sequence.tracks.size();
    for (std::size_t t = 0; t < trackCount; ++t) {
        assertTrack(label, sequence, static_cast<std::uint8_t>(t));
    }
    // A track out of range reports no lane and an all-off row set (the rack still lists the six kinds it could
    // add, exactly as the AKAO rack lists its sixteen with `inUse` false).
    check(akseq::edit::effectLanes(sequence, static_cast<std::uint8_t>(trackCount + 2)).empty(),
          label + ": a track past the end reports no lanes");
    const auto pastEnd = akseq::edit::effectRack(sequence, static_cast<std::uint8_t>(trackCount + 2));
    bool anyPastEndInUse = false;
    for (const auto& row : pastEnd) anyPastEndInUse = anyPastEndInUse || row.inUse;
    check(allKinds(pastEnd) == ninSpcRackKinds() && !anyPastEndInUse,
          label + ": a track past the end reports the six rows, none in use");
}

// ---- synthetic AKAO regression: the FF7 path must be untouched ---------------------------------

[[nodiscard]] Sequence syntheticAkao(bool withCrossfade, bool withReverb, bool withPitchSlide) {
    Sequence sequence;
    sequence.driver = SourceDriver::Akao;
    sequence.ppqn = 48;
    sequence.tracks.resize(1);
    auto& events = sequence.tracks[0].events;
    if (withCrossfade) {
        Event e;
        e.opcode = 0xF4;
        e.category = Category::Control;
        e.mnemonic = "OverlayVoiceOn";
        e.tick = 0;
        e.operandBytes = 2;
        e.raw = {3, 4, 0};
        e.offset = 0x10;
        events.push_back(e);
    }
    if (withReverb) {
        Event e;
        e.opcode = 0xC2;
        e.category = Category::Control;
        e.mnemonic = "ReverbOn";
        e.tick = 0;
        e.offset = 0x20;
        events.push_back(e);
    }
    if (withPitchSlide) {
        Event e;
        e.opcode = 0xA4;
        e.category = Category::Control;
        e.mnemonic = "PitchSlide";
        e.tick = 0;
        e.operandBytes = 2;
        e.raw = {24, 7, 0};
        e.offset = 0x30;
        events.push_back(e);
    }
    return sequence;
}

void assertAkaoPathUnchanged() {
    // The FF7 vocabularies still produce their own tabs and lanes for an AKAO document...
    const Sequence akao = syntheticAkao(true, true, true);
    const auto akaoLanes = akseq::edit::effectLanes(akao, 0);
    bool crossfade = false;
    bool reverb = false;
    bool pitch = false;
    for (const auto& lane : akaoLanes) {
        if (lane.kind == EffectKind::Crossfade) crossfade = true;
        if (lane.kind == EffectKind::ReverbDepth) reverb = true;
        if (lane.kind == EffectKind::PitchWheel) pitch = true;
    }
    check(crossfade, "AKAO: $F4 OverlayVoiceOn still yields the Crossfade lane");
    check(reverb, "AKAO: $C2 still yields the Reverb/Echo switch lane");
    check(pitch, "AKAO: $A4 still yields the PitchWheel lane");
    const auto akaoRows = akseq::edit::effectRack(akao, 0);
    check(akaoRows.size() == 16, "AKAO: the rack still lists all sixteen AKAO rows");
    bool akaoCrossfadeRow = false;
    for (const auto& row : akaoRows) {
        if (row.kind == EffectKind::Crossfade && row.inUse) akaoCrossfadeRow = true;
    }
    check(akaoCrossfadeRow, "AKAO: the Crossfade row is in use for an AKAO document");

    // ...and NEVER for an N-SPC document carrying the same bytes. This is the user's reported defect stated as
    // a gate: the same opcode $F4 is N-SPC tuning there, and no FF7 tab may be read out of it.
    Sequence ninspc = akao;
    ninspc.driver = SourceDriver::NinSnes;
    for (auto& track : ninspc.tracks) {
        for (auto& e : track.events) e.category = Category::Control;
    }
    const auto nspcLanes = akseq::edit::effectLanes(ninspc, 0);
    for (const auto& lane : nspcLanes) {
        check(!isAkaoOnlyKind(lane.kind), std::string("N-SPC: byte $") +
                                              (lane.kind == EffectKind::Crossfade ? "F4" : "?") +
                                              " yields no FF7 lane");
    }
    const auto nspcRows = akseq::edit::effectRack(ninspc, 0);
    check(allKinds(nspcRows) == ninSpcRackKinds(), "N-SPC: the same bytes yield only the six N-SPC rows");
    // The dialect helper also answers on a byte-only synthetic document without inventing an Earlier profile.
    check(akseq::edit::ninSpcDialectOf(ninspc) == NinSpcDialect::Standard,
          "N-SPC: a document with no discriminating command reports Standard");
}

// ---- the report (evidence for the audit) -------------------------------------------------------

void printLane(const std::string& prefix, const EffectLane& lane) {
    std::printf("    %s%-22s %2zu pts:", prefix.c_str(), kindName(lane.kind).c_str(), lane.points.size());
    for (std::size_t i = 0; i < lane.points.size() && i < 10; ++i) {
        std::printf(" t%d=%d", lane.points[i].tick, lane.points[i].value);
    }
    if (lane.points.size() > 10) std::printf(" ...");
    std::printf("\n");
}

// THE SOURCE COMMANDS, for the fixtures the audit report names: what each stream actually carries, so every
// lane above is attributable to an opcode. Curated rather than every document - the evidence list is short.
[[nodiscard]] bool reportSourcesFor(const std::string& label) {
    return label == "1/01 Opening" || label == "1/04 Fillmoa" || label == "SFX1-1" || label == "SFX1-3" ||
           label == "SFX1-6" || label == "12a Athletic.spc" || label == "08 Valley of Bowser.spc";
}

void reportSources(const std::string& label, const Sequence& sequence) {
    if (!reportSourcesFor(label)) return;
    std::printf("  sources:\n");
    for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
        for (const Event& e : sequence.tracks[t].events) {
            if (e.category == Category::Note || e.category == Category::Tie ||
                e.category == Category::Rest || e.category == Category::End) {
                continue;
            }
            const char* mnemonic = e.mnemonic != nullptr ? e.mnemonic : "?";
            if (std::string_view(mnemonic) == "NoteParam") continue;
            std::printf("    T%zu t%-6d %-20s op=%02X raw=%02X %02X %02X\n", t + 1, e.tick, mnemonic,
                        e.opcode, e.raw[0], e.raw[1], e.raw[2]);
        }
    }
}

void reportSequence(const std::string& label, const Sequence& sequence) {
    const NinSpcDialect dialect = akseq::edit::ninSpcDialectOf(sequence);
    std::printf("== %s  dialect=%s tracks=%zu markers=%zu echo(present=%d enabled=%d edl=%u efb=%u evol=%u eon=%02X)\n",
                label.c_str(), dialect == NinSpcDialect::Standard ? "Standard" : "Earlier",
                sequence.tracks.size(), sequence.markers.size(), sequence.snesEcho.present ? 1 : 0,
                sequence.snesEcho.enabled ? 1 : 0, sequence.snesEcho.delay, sequence.snesEcho.feedback,
                sequence.snesEcho.volume, sequence.snesEcho.routingMask);
    for (const auto& marker : sequence.markers) {
        std::printf("  marker: %s @ t%d\n", marker.name.c_str(), marker.tick);
    }
    // BEFORE: the same bytes read with the old, driver-blind AKAO walk (driver forced to Akao).
    Sequence before = sequence;
    before.driver = SourceDriver::Akao;
    for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
        const auto beforeRows = akseq::edit::effectRack(before, static_cast<std::uint8_t>(t));
        const auto afterRows = akseq::edit::effectRack(sequence, static_cast<std::uint8_t>(t));
        const auto lanes = akseq::edit::effectLanes(sequence, static_cast<std::uint8_t>(t));
        if (!beforeRows.empty() || !afterRows.empty()) {
            std::printf("  track %zu BEFORE tabs %s\n", t + 1, inUseKindsText(beforeRows).c_str());
            std::printf("  track %zu AFTER  tabs %s\n", t + 1, inUseKindsText(afterRows).c_str());
            for (const auto& lane : lanes) printLane("lane: ", lane);
        }
    }
    reportSources(label, sequence);
}

}  // namespace

int main(int argc, char** argv) {
    const bool reportOnly = argc > 1 && std::strcmp(argv[1], "report") == 0;
#ifdef AKSEQ_ACTRAISER_DIR
    const fs::path actRoot = AKSEQ_ACTRAISER_DIR;
#else
    const fs::path actRoot;
#endif
#ifdef AKSEQ_SMW_DIR
    const fs::path smwRoot = AKSEQ_SMW_DIR;
#else
    const fs::path smwRoot;
#endif

    std::vector<Fixture> songs = actRoot.empty() ? std::vector<Fixture>() : actRaiserSongs(actRoot);
    std::vector<SfxFixture> sfx;
    if (!actRoot.empty()) {
        for (auto& entry : actRaiserSfx(actRoot, "1", NinSpcProfile::QuintetActR, "ActRaiser (USA).sfc")) {
            sfx.push_back(std::move(entry));
        }
        for (auto& entry : actRaiserSfx(actRoot, "2", NinSpcProfile::QuintetActR2, "ActRaiser 2 (USA).sfc")) {
            sfx.push_back(std::move(entry));
        }
    }
    std::vector<Fixture> smw;
    if (!smwRoot.empty()) {
        std::error_code error;
        for (const char* name : {"12a Athletic.spc", "05 Vanilla Dome.spc", "08 Valley of Bowser.spc",
                                 "02 Title.spc", "20 Bonus Game Clear.spc"}) {
            const auto bytes = readBytes(smwRoot / name);
            if (bytes.empty()) continue;
            const auto song = akseq::codec::snes::decodeNinSpcSpc(bytes);
            if (!song.ok()) continue;
            smw.push_back({name, song.value.sequence});
        }
    }

    if (songs.empty() && sfx.empty() && smw.empty()) {
        std::fprintf(stderr, "skip: no N-SPC fixtures configured (docs/132 section 9)\n");
        return 3;
    }

    if (reportOnly) {
        for (const auto& song : songs) reportSequence(song.label, song.sequence);
        for (const auto& effect : sfx) reportSequence(effect.label, effect.sequence);
        for (const auto& song : smw) reportSequence(song.label, song.sequence);
        return 0;
    }

    // The corpus: every ActRaiser 1/2 song fixture, every cartridge sound effect of both games, and the
    // Super Mario World songs that exercise echo, pitch slides and the Earlier profile.
    for (const auto& song : songs) assertSequence(song.label, song.sequence, NinSpcDialect::Standard);
    for (const auto& effect : sfx) assertSequence(effect.label, effect.sequence, NinSpcDialect::Standard);
    for (const auto& song : smw) assertSequence(song.label, song.sequence, NinSpcDialect::Earlier);
    assertAkaoPathUnchanged();

    // The user's specific complaint: ActRaiser SFX 00-equivalent (the first row of the cartridge's effect
    // table) had "no Volume tab" while its stream carries `$ED`; every listed sound effect must offer it.
    std::size_t sfxWithVolumeTab = 0;
    for (const auto& effect : sfx) {
        bool anyVolume = false;
        for (std::size_t t = 0; t < effect.sequence.tracks.size(); ++t) {
            for (const auto& row : akseq::edit::effectRack(effect.sequence, static_cast<std::uint8_t>(t))) {
                if (row.kind == EffectKind::Volume && row.inUse) anyVolume = true;
            }
        }
        if (anyVolume) ++sfxWithVolumeTab;
    }
    check(!sfx.empty() && sfxWithVolumeTab == sfx.size(),
          "every ActRaiser sound effect offers the Volume tab its `$ED` commands demand (" +
              std::to_string(sfxWithVolumeTab) + "/" + std::to_string(sfx.size()) + ")");

    // The user's Crossfade complaint: no N-SPC document anywhere in the corpus may offer an FF7-only tab.
    std::size_t documents = songs.size() + sfx.size() + smw.size();
    std::printf("%zu N-SPC documents checked (%zu songs, %zu sound effects, %zu SMW)\n", documents,
                songs.size(), sfx.size(), smw.size());
    if (failures == 0) {
        std::printf("PASS\n");
        return 0;
    }
    std::printf("FAILURES: %d\n", failures);
    return 1;
}
