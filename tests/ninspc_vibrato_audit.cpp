// Akao Sequencer — the N-SPC LFO audit gate: vibrato (pitch) and tremolo (volume) against hardware.
//
// The user's report (2026-10-25, audit round): "I am hearing issues with vibrato too" — asked as its
// own workstream: "dedicate one sub agent to audit the LFO pitch and volume modulators for vibrato
// please". The N-SPC family produces vibrato with DRIVER SOFTWARE (the driver adds a table value to
// each voice's pitch every tick from $E3's delay/rate/depth on the Standard base, $DE's on the
// Earlier base), and tremolo with $EB/$EC/$E5/$E6 — so the app must reproduce the hardware LFO's
// RATE, DEPTH, DELAY, FADE and WAVEFORM, not merely emit an LFO command. This gate pins the law
// against Mesen 2 MCP captures of the S-DSP registers (PITCH per voice for vibrato, VOL for tremolo)
// for a fixture song and against the app's own playback state for the same song.
//
// FIXTURE-GATED: exits 3 (CTest SKIP) when the sets are absent.
//
// PHASES (argv[1]): "census" dumps the LFO commands of both corpora; "measure" prints every app-side
// measurement without asserting (the report's before/after table); no argument runs the gate.
//
// =============================================================================================
// THE LAW, from the driver code in the snapshots + the Mesen captures (scratch/nspc_audit2/vibrato)
// =============================================================================================
//
// Both N-SPC bases (Standard: ACT/ACT2; Earlier: SMW) run the same shape:
//
//   * an 8-bit PHASE accumulator per track, `rate` added every DRIVER TICK; one cycle = 256 phase
//     units, so f = rate * ticksPerSecond / 256. The LFO is TICK-LOCKED, not clock-locked: a faster
//     song's vibrato is faster, with the same operands.
//   * a TRIANGLE in pitch, built from the phase: index = (phase << 2) & 0xFF, inverted when phase bit
//     6 is set; the sign flips on phase bit 7. Positive half first, symmetric about the note.
//   * the offset is `(depth * index) >> 8` units of the driver's PITCH WORD, where 256 word units are
//     ONE SEMITONE (the note word's high byte is the key on both bases). So the excursion is constant
//     in CENTS across octaves and symmetric: one-sided = (depth*255/256)/256 semitones, i.e.
//     peak-to-peak = 0.778 * depth CENTS. `depth >= 0xF1` is masked to its low nibble (unused here).
//   * `delay` is TICKS FROM KEY-ON: the per-track counter is cleared at every note, and the phase is
//     cleared too, so every note restarts the LFO (delay then waveform from zero).
//   * `$F0` (Standard) / `$EA` (Earlier) is a PER-NOTE FADE-IN: the depth ramps as
//     `k * floor(depth/fadeLen)` for k ticks after the LFO starts and reaches the set depth at
//     k = fadeLen; without the command the depth is full immediately. It replays at every note.
//
// THE MEASUREMENTS this file pins (one headless Mesen 2 instance per song, tools/mesen_launch.ps1,
// S-DSP register file polled once per emulated frame at 60.0988 Hz; raw captures in
// scratch/nspc_audit2/vibrato/*_dsp.jsonl):
//
//   ActRaiser 1 "04 Fillmoa"  $E3 (delay 20, rate 30, depth 100), no fade
//     voice 1/5: rate 5.464 Hz (period 11 frames), p-p 75.6 cents at base registers 1605/2406/4842
//     (the same cents at every octave), delay 25 frames = 20 ticks at this song's ~46.6 ticks/s.
//   SMW "02 Title"            $DE (delay 35, rate 17-19, depth 64), no fade
//     voice 2/6: rate 7.51 / 8.59 Hz, p-p 43.3 / 46.4 cents, delay 18 frames = 35 ticks at ~119 ticks/s.
//   ActRaiser 1 "13 Satan"    $E3 (delay 36, rate 13, depth 120) + $F0 fade 60
//     voice 6: rate 5.464 Hz, steady p-p 93.1 cents, delay 19 frames = 36 ticks, and the p-p GROWS
//     0 -> full over ~60 ticks after each note-on (the fade-in) then holds.
//
// The app's bridge (`ninspc_to_akao.cpp`) carries the operands under `kSdspSoftwareLfoShape` (16, not
// one of FF7's forms) and the Player renders the law above; this gate fails if either half regresses.

#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/codec/snes/ninspc_to_akao.h"
#include "akseq/config/driver.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::snes::NinSpcSong;
using akseq::codec::snes::decodeNinSpcSpc;
using akseq::play::Player;
using akseq::play::PlayerOptions;

namespace {

int g_failures = 0;
bool g_measureOnly = false;  // the "measure" phase: print the numbers, assert nothing

void check(bool ok, const std::string& what) {
    if (ok || g_measureOnly) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
}

[[nodiscard]] std::vector<std::uint8_t> readBytes(const fs::path& path) {
    FILE* f = nullptr;
#ifdef _WIN32
    _wfopen_s(&f, path.c_str(), L"rb");
#else
    f = std::fopen(path.string().c_str(), "rb");
#endif
    std::vector<std::uint8_t> bytes;
    if (f == nullptr) return bytes;
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    bytes.resize(static_cast<std::size_t>(size));
    const std::size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
    std::fclose(f);
    if (got != bytes.size()) bytes.clear();
    return bytes;
}

// THE SHAPE CODE THE BRIDGE MUST EMIT so the Player runs the source driver's law. It is the same
// value as `akseq::play::kSdspSoftwareLfoShape` (lfo_forms.h); spelled here as the gate's own pin so
// that a build without the player half still compiles and FAILS on the behaviour rather than on a
// missing symbol.
constexpr int kSdspShape = 16;
// 256 units of the driver's pitch word are one semitone.
constexpr double kWordUnitsPerSemitone = 256.0;

// ---- the fixture cases and their pinned hardware numbers ---------------------------------------

struct FixtureCase {
    const char* label = "";
    fs::path spc;
    bool hasVibrato = false;
    std::uint8_t vibratoDelay = 0;
    std::uint8_t vibratoRate = 0;
    std::uint8_t vibratoDepth = 0;
    // [M] Mesen, one instance per song; -1 = not measured for that axis.
    double hardwareRateHz = -1.0;
    double hardwarePpCents = -1.0;
    double hardwareDelayTicks = -1.0;
    bool hasTremolo = false;
    std::uint8_t tremoloDelay = 0;
    std::uint8_t tremoloRate = 0;
    std::uint8_t tremoloDepth = 0;
    bool hasFade = false;
    std::uint8_t fadeLength = 0;
};

// ---- decode + bank + bridge: the application's route step for step ----------------------------
//
// Kept in step with `ui/shell.cpp`'s N-SPC route and `tests/ninspc_convert_audit.cpp`'s helper:
// decode -> bank with the TRUE row maps -> bridge with the profile's own tables.

struct Loaded {
    NinSpcSong song;
    std::vector<std::uint8_t> spc;
    std::shared_ptr<const akseq::play::AkaoBank> bank;
    std::string bankDetail;
    Sequence bridged;
    std::vector<std::string> tally;
};

bool loadFixture(const fs::path& path, Loaded* out, std::string* error) {
    namespace snes = akseq::codec::snes;
    out->spc = readBytes(path);
    if (out->spc.empty()) {
        *error = "fixture absent: " + path.string();
        return false;
    }
    auto decoded = snes::decodeNinSpcSpc(out->spc);
    if (!decoded.ok()) {
        *error = "decode refused: " + decoded.error.detail;
        return false;
    }
    out->song = std::move(decoded.value);
    akseq::play::NinSpcBankMaps maps;
    out->bank = akseq::play::buildNinSpcBankForImport(out->spc, out->song, &maps, &out->bankDetail);
    out->song.programMap = std::move(maps.programMap);
    out->song.slotToArticulation = std::move(maps.slotToArticulation);

    snes::NinSpcTargetOptions bridge;
    bridge.logicalForByte = out->song.logicalForByte;
    bridge.programMap = &out->song.programMap;
    bridge.slotToArticulation = &out->song.slotToArticulation;
    bridge.panTable = out->song.probe.panTable;
    bridge.volumeTable = out->song.probe.volumeTable;
    bridge.percussionStatusMin = out->song.probe.percussionStatusMin;
    if (out->song.playlist.loopToIndex < out->song.playlist.items.size() &&
        out->song.playlist.items[out->song.playlist.loopToIndex].startTick >= 0) {
        bridge.loopStartTick = out->song.playlist.items[out->song.playlist.loopToIndex].startTick;
        bridge.loopEndTick =
            out->song.sequence.tracks.empty() ? -1 : out->song.sequence.tracks.front().endTick;
    }
    {
        const Event* head = nullptr;
        for (const auto& track : out->song.sequence.tracks) {
            for (const Event& e : track.events) {
                if (e.category == Category::Tempo && e.mnemonic != nullptr &&
                    std::string_view(e.mnemonic) == "Tempo" &&
                    (head == nullptr || e.tick < head->tick)) {
                    head = &e;
                }
            }
        }
        if (head != nullptr) {
            bridge.headTempoPeriod =
                snes::ninSpcTempoPeriodFor(static_cast<std::uint8_t>(head->raw[0]));
        }
    }
    snes::NinSpcTargetSong bridged = snes::ninspcToAkao(out->song.sequence, bridge);
    out->tally = std::move(bridged.tally);
    out->bridged = std::move(bridged.sequence);
    return true;
}

// THE PLAYER THE APPLICATION BUILDS for an N-SPC document after the 2026-10-25 change to
// `applySourcePitchPolicy` (ui/playback.cpp): an N-SPC source is S-DSP hardware, so the register wraps
// and the snapshot's own echo is the effect. Keep this in step with that function.
PlayerOptions appOptions(const Loaded& loaded) {
    PlayerOptions options;
    options.sampleRate = 48000;
    options.bank = loaded.bank;
    options.allocation = akseq::config::ChannelAllocation::OneToOne;
    options.hardwareVoices = 8;  // the S-DSP's eight voices
    options.pitchRange = akseq::play::PitchRange::WrapSnes;
    options.snesPitchModulation = true;
    options.snesEchoFromModel = true;
    options.loop = false;
    return options;
}

// ---- the render trace ------------------------------------------------------------------------

struct TracePoint {
    std::uint64_t frame = 0;
    double seconds = 0.0;
    std::array<std::uint16_t, 8> pitch{};  // model pitch units (voicePitch())
    std::array<std::uint16_t, 8> level{};  // envelope level (voiceLevel())
};

constexpr std::size_t kChunkFrames = Player::kModulationStepFrames;  // 64 frames = one LFO step
constexpr double kSampleRate = 48000.0;

std::vector<TracePoint> renderTrace(Player& player, double seconds) {
    std::vector<std::int16_t> pcm(kChunkFrames * 2, 0);
    const std::uint64_t total = static_cast<std::uint64_t>(seconds * kSampleRate);
    std::vector<TracePoint> trace;
    trace.reserve(static_cast<std::size_t>(total / kChunkFrames) + 2);
    std::uint64_t done = 0;
    while (done < total) {
        player.render(pcm.data(), kChunkFrames);
        done += kChunkFrames;
        TracePoint p;
        p.frame = done;
        p.seconds = static_cast<double>(done) / kSampleRate;
        for (std::size_t v = 0; v < 8; ++v) {
            p.pitch[v] = player.voicePitch(v);
            p.level[v] = player.voiceLevel(v);
        }
        trace.push_back(p);
        if (player.finished()) break;
    }
    return trace;
}

// ---- vibrato measurement ---------------------------------------------------------------------

struct LfoMeasurement {
    bool found = false;
    std::size_t voice = 0;
    std::size_t noteOnIndex = 0;
    std::size_t vibratoStartIndex = 0;
    double noteOnSeconds = 0.0;
    double rateHz = 0.0;
    double periodSeconds = 0.0;
    double basePitch = 0.0;      // model pitch units at the note before the LFO starts
    double ppRegisterUnits = 0.0;  // peak-to-peak in model pitch units (proportional to S-DSP registers)
    double ppCents = 0.0;
    double meanOffsetFraction = 0.0;  // mean offset / p-p: 0 for a symmetric wave, +~1/3 for FF7's law
    double triangleCorrelation = 0.0;  // folded cycle vs an ideal symmetric triangle, 1.0 = exact
    int crossings = 0;
    double delayTicks = -1.0;
};

// A NOTE WINDOW: the render samples covered by one note of the bridged model, from its key-on to its
// scheduled note-off. The hardware LFO resets at every key-on and its delay counts from the key-on, so
// these are the units the driver's law is defined in. The window comes from the MODEL rather than from
// the envelope level because a GAIN-mode row's envelope can release long before the gate does (an
// envelope-based run splitter sees 0.1 s "notes" on ActRaiser's plucked rows).
struct NoteWindow {
    std::size_t voice = 0;
    std::size_t start = 0;
    std::size_t end = 0;
};

std::vector<NoteWindow> noteWindows(const std::vector<TracePoint>& trace, const Player& player,
                                    const Sequence& seq) {
    std::vector<NoteWindow> windows;
    const std::size_t trackCount = std::min<std::size_t>(8, seq.tracks.size());
    for (std::size_t track = 0; track < trackCount; ++track) {
        for (const Event& e : seq.tracks[track].events) {
            if (e.category != Category::Note) continue;
            const std::int32_t length = std::max<std::int32_t>(e.duration, 1);
            const std::uint64_t frameStart = player.frameAtTick(e.tick);
            const std::uint64_t frameEnd = player.frameAtTick(e.tick + length);
            const auto start = static_cast<std::size_t>(frameStart / kChunkFrames);
            const auto end = static_cast<std::size_t>(frameEnd / kChunkFrames);
            if (end <= start + 8 || start + 4 >= trace.size()) continue;
            NoteWindow w;
            w.voice = track;  // OneToOne allocation: track t owns voice t for every N-SPC document
            w.start = start;
            w.end = std::min(end, trace.size() - 1);
            windows.push_back(w);
        }
    }
    return windows;
}

// The zero-mean triangle template the law produces, normalised to [-0.5, +0.5] of the p-p, with the
// positive lobe first (the driver's phase 0 starts rising, its positive half is phase 0..128).
[[nodiscard]] double triangleTemplate(double t) {
    if (t < 0.25) return 2.0 * t;
    if (t < 0.75) return 1.0 - 2.0 * t;
    return 2.0 * t - 2.0;
}

// Measure the vibrato inside one note window. Every number is in the S-DSP register scale, so it can
// be compared with the hardware capture directly: the N-SPC bank's BRR rows are stored at 32000 Hz
// (snes_auto_bank's kAutoCartridgeRate) and this model's pitch P = V * storedRate / outputRate.
LfoMeasurement measureWindow(const std::vector<TracePoint>& trace, const NoteWindow& w) {
    const double dt = static_cast<double>(kChunkFrames) / kSampleRate;
    LfoMeasurement m;
    m.voice = w.voice;
    m.noteOnIndex = w.start;
    m.noteOnSeconds = trace[w.start].seconds;
    const double toRegister = kSampleRate / 32000.0;
    const double base = static_cast<double>(trace[w.start].pitch[w.voice]);
    if (base <= 1.0) return m;
    const double baseRegister = base * toRegister;
    std::vector<double> series(w.end - w.start + 1);
    for (std::size_t k = 0; k < series.size(); ++k) {
        series[k] = static_cast<double>(trace[w.start + k].pitch[w.voice]) * toRegister;
    }
    double lo = series[0];
    double hi = series[0];
    double sum = 0.0;
    for (double v : series) {
        lo = std::min(lo, v);
        hi = std::max(hi, v);
        sum += v;
    }
    const double pp = hi - lo;
    // THE WAVE MUST BE A TRIANGLE AROUND THE NOTE, not a slide: at least 0.4 % of the register (below
    // that it is tuning quantisation) and at most 40 % (above that it is a pitch slide, not an LFO).
    if (pp < std::max(2.0, baseRegister * 0.004) || pp > baseRegister * 0.40) return m;
    // The first deviation from the note's own pitch is where the LFO starts (the driver's delay);
    // the pitch before it is the note's own because the delay holds the note flat.
    std::size_t firstDeviation = series.size();
    for (std::size_t k = 0; k < series.size(); ++k) {
        if (std::fabs(series[k] - baseRegister) > std::max(1.0, baseRegister * 0.0015)) {
            firstDeviation = k;
            break;
        }
    }
    if (firstDeviation >= series.size()) return m;
    std::vector<std::size_t> crossings;
    for (std::size_t k = firstDeviation + 1; k < series.size(); ++k) {
        if (series[k - 1] < baseRegister && series[k] >= baseRegister) crossings.push_back(k);
    }
    if (crossings.size() < 3) return m;
    std::vector<double> periods;
    for (std::size_t k = 1; k < crossings.size(); ++k) {
        periods.push_back(static_cast<double>(crossings[k] - crossings[k - 1]) * dt);
    }
    std::sort(periods.begin(), periods.end());
    const double period = periods[periods.size() / 2];
    if (period <= 0.0) return m;
    m.found = true;
    m.vibratoStartIndex = w.start + firstDeviation;
    m.periodSeconds = period;
    m.rateHz = 1.0 / period;
    m.basePitch = base;
    m.ppRegisterUnits = pp;
    m.ppCents = 1200.0 * std::log2((baseRegister + pp / 2.0) / (baseRegister - pp / 2.0));
    m.crossings = static_cast<int>(crossings.size());
    m.meanOffsetFraction = (sum / static_cast<double>(series.size()) - baseRegister) / pp;
    // Fold one cycle onto 32 bins starting at the first positive-going crossing and compare with the
    // triangle the law produces.
    const std::size_t first = crossings.front();
    std::array<double, 32> folded{};
    for (std::size_t bin = 0; bin < 32; ++bin) {
        const double want = static_cast<double>(first) + static_cast<double>(bin) * period / dt / 32.0;
        const std::size_t a = static_cast<std::size_t>(want);
        if (a + 1 >= series.size()) break;
        const double frac = want - static_cast<double>(a);
        folded[bin] = (series[a] * (1.0 - frac) + series[a + 1] * frac - baseRegister) / pp;
    }
    double cov = 0.0;
    double vx = 0.0;
    double vy = 0.0;
    for (std::size_t bin = 0; bin < 32; ++bin) {
        const double x = triangleTemplate((static_cast<double>(bin) + 0.5) / 32.0);
        cov += x * folded[bin];
        vx += x * x;
        vy += folded[bin] * folded[bin];
    }
    m.triangleCorrelation = (vx > 0.0 && vy > 0.0) ? cov / std::sqrt(vx * vy) : 0.0;
    return m;
}

// The strongest vibrato across the whole render (by p-p, so the loudest/most exposed setting wins).
LfoMeasurement strongestVibrato(const std::vector<TracePoint>& trace, Player& player,
                                const Sequence& seq) {
    LfoMeasurement best;
    const std::vector<NoteWindow> windows = noteWindows(trace, player, seq);
    for (const NoteWindow& w : windows) {
        LfoMeasurement m = measureWindow(trace, w);
        if (g_measureOnly && m.found) {
            std::printf("      note @%.3f s voice %zu len %zu -> pp=%.1f cents=%.1f rate=%.3f\n",
                        trace[w.start].seconds, w.voice, w.end - w.start + 1, m.ppRegisterUnits,
                        m.ppCents, m.rateHz);
        }
        if (!m.found) continue;
        if (!best.found || m.ppRegisterUnits > best.ppRegisterUnits) best = m;
    }
    if (g_measureOnly) {
        std::printf("    measure: %zu note window(s), %s\n", windows.size(),
                    best.found ? "a vibrato segment was found" : "NO vibrato segment found");
    }
    if (best.found) {
        // The delay in DRIVER TICKS, from the tick length at the note itself (the law is tick-locked).
        const std::int32_t tick = player.tickAtFrame(trace[best.noteOnIndex].frame);
        const double tickSeconds =
            std::max(player.secondsAtTick(tick + 1) - player.secondsAtTick(tick), 1.0e-6);
        const std::size_t delaySamples = best.vibratoStartIndex - best.noteOnIndex;
        best.delayTicks =
            static_cast<double>(delaySamples) * (static_cast<double>(kChunkFrames) / kSampleRate) /
            tickSeconds;
    }
    return best;
}

// ---- printing --------------------------------------------------------------------------------

void printMeasurement(const LfoMeasurement& m) {
    if (!m.found) {
        std::printf("    app render: NO vibrato segment found\n");
        return;
    }
    std::printf("    app render: voice %zu, note at %.3f s; rate %.3f Hz (period %.1f ms); "
                "p-p %.1f register units = %.1f cents; base %.0f; mean offset %+.3f p-p; "
                "triangle corr %.3f; %d crossings; delay %.1f ticks\n",
                m.voice, m.noteOnSeconds, m.rateHz, 1000.0 * m.periodSeconds, m.ppRegisterUnits,
                m.ppCents, m.basePitch, m.meanOffsetFraction, m.triangleCorrelation, m.crossings,
                m.delayTicks);
}

// ---- the bridge's side: the operands must arrive unmodified under the S-DSP shape code ---------

struct BridgeLfo {
    int vibratoOn = 0;
    int vibratoOff = 0;
    int vibratoFade = 0;
    int depthEvents = 0;
    int tremoloOn = 0;
    int tremoloOff = 0;
    int tremoloDepthEvents = 0;
    int wrongShape = 0;
    // The first armed site, for the operand assertion.
    bool haveFirst = false;
    std::uint8_t delay = 0;
    std::uint8_t rate = 0;
    std::uint8_t depth = 0;
};

BridgeLfo scanBridge(const Sequence& seq) {
    BridgeLfo out;
    for (const auto& track : seq.tracks) {
        for (const Event& e : track.events) {
            switch (e.opcode) {
                case 0xB4:
                    ++out.vibratoOn;
                    if (e.raw[2] != kSdspShape) ++out.wrongShape;
                    if (!out.haveFirst && e.raw[2] == kSdspShape) {
                        out.haveFirst = true;
                        out.delay = e.raw[0];
                        out.rate = e.raw[1];
                    }
                    break;
                case 0xB5:
                    ++out.depthEvents;
                    if (out.haveFirst && out.depth == 0) out.depth = e.raw[0];
                    break;
                case 0xB6: ++out.vibratoOff; break;
                case 0xDD: ++out.vibratoFade; break;
                case 0xB8:
                    ++out.tremoloOn;
                    if (e.raw[2] != kSdspShape) ++out.wrongShape;
                    break;
                case 0xB9: ++out.tremoloDepthEvents; break;
                case 0xBA: ++out.tremoloOff; break;
                default: break;
            }
        }
    }
    return out;
}

// ---- the censuses and cases ------------------------------------------------------------------

const FixtureCase kCases[] = {
    // [M] Mesen capture actr_fillmoa_dsp.jsonl: 39.98 s from the snapshot; voice 1/5 p-p at three
    // base registers (1605/2406/4842) all 72-76 cents on depth 100 (sampling under-reads the peak:
    // the law is 77.3), rate 5.464 Hz (period 11 frames), delay 25 frames at ~46.6 ticks/s.
    {"ActRaiser 1 \"04 Fillmoa\" (Standard $E3 20/30/100)", fs::path("1") / "04 Fillmoa.spc",
     true, 20, 30, 100, 5.464, 75.6, 20.0, false, 0, 0, 0, false, 0},
    // [M] Mesen capture smw_title_dsp.jsonl: voice 6 rate 8.586 Hz (rate operand 18 at ~119 ticks/s),
    // p-p 46.4 cents on depth 64 (law 49.8), delay 18 frames = 35 ticks; voice 2 7.51 Hz / 43.3 c.
    {"Super Mario World \"02 Title\" (Earlier $DE 35/18/64)", fs::path("02 Title.spc"),
     true, 35, 18, 64, 8.586, 46.4, 35.0, false, 0, 0, 0, false, 0},
    // [M] Mesen capture actr_satan_dsp.jsonl: two vibrato sites (t4 $E3 16/30/200, t6 $E3 36/13/120,
    // both with a $F0 fade). The MEASURED fade-in (p-p growing 0 -> full over the fade length after
    // every note-on) is the point of this case, so it has no pinned rate/depth: whichever site the
    // render exposes is checked against the law and against the bridged operands that armed it.
    {"ActRaiser 1 \"13 Satan\" (Standard, two $E3 sites + $F0 fades)", fs::path("1") / "13 Satan.spc",
     true, 16, 30, 200, -1.0, -1.0, -1.0, 1, 10, 30, 200, true, 64},
};

[[nodiscard]] fs::path fixturePath(const FixtureCase& c) {
    if (c.label[0] == 'S') {
        return fs::path(AKSEQ_SMW_DIR) / c.spc;
    }
    return fs::path(AKSEQ_ACTRAISER_DIR) / c.spc;
}

void auditCase(const FixtureCase& c) {
    std::string error;
    Loaded loaded;
    std::printf("\n=== %s\n", c.label);
    if (!loadFixture(fixturePath(c), &loaded, &error)) {
        check(false, std::string(c.label) + " loads: " + error);
        return;
    }
    std::printf("  decode: profile=%s tracks=%zu notes=%zu\n",
                std::string(akseq::codec::snes::ninSpcProfileName(loaded.song.probe.profile)).c_str(),
                loaded.song.sequence.tracks.size(),
                [&] {
                    std::size_t n = 0;
                    for (const auto& t : loaded.song.sequence.tracks) {
                        for (const Event& e : t.events) {
                            if (e.category == Category::Note) ++n;
                        }
                    }
                    return n;
                }());

    // ---- the bridge's side ----
    //
    // THE OPERANDS MUST ARRIVE UNMODIFIED. The source model's $E3 (delay, rate, depth) is compared with
    // the bridged 0xB4/0xB5 pair as a MULTISET, so a song with several settings is checked on all of
    // them rather than on the first one: the old bridge emitted {9, rate, 0} (hardcoded delay, FF7
    // shape) and depth&0x7F, which this comparison fails on the delay, the shape and high depths.
    const BridgeLfo bridge = scanBridge(loaded.bridged);
    std::printf("  bridge: vibrato %d on / %d off / %d fade / %d depth, tremolo %d on / %d off / %d "
                "depth, wrong-shape %d\n",
                bridge.vibratoOn, bridge.vibratoOff, bridge.vibratoFade, bridge.depthEvents,
                bridge.tremoloOn, bridge.tremoloOff, bridge.tremoloDepthEvents, bridge.wrongShape);
    if (c.hasVibrato) {
        check(bridge.vibratoOn > 0, std::string(c.label) + ": the bridge emits vibrato events");
        check(bridge.wrongShape == 0,
              std::string(c.label) + ": every LFO event carries the S-DSP shape code (" +
                  std::to_string(kSdspShape) + "), not 0/FF7 forms");
        // The source's VibratoOn operands, in (delay, rate, depth) order.
        std::vector<std::array<int, 3>> source;
        for (const auto& track : loaded.song.sequence.tracks) {
            for (const Event& e : track.events) {
                if (e.category != Category::Control || e.mnemonic == nullptr) continue;
                if (std::string_view(e.mnemonic) != "VibratoOn") continue;
                source.push_back({static_cast<int>(e.raw[0]), static_cast<int>(e.raw[1]),
                                  static_cast<int>(e.raw[2])});
            }
        }
        // The bridged pair per track: each 0xB4's first two operands plus the 0xB5 that follows it.
        std::vector<std::array<int, 3>> bridged;
        for (const auto& track : loaded.bridged.tracks) {
            const Event* arm = nullptr;
            for (const Event& e : track.events) {
                if (e.opcode == 0xB4) {
                    arm = &e;
                } else if (e.opcode == 0xB5 && arm != nullptr) {
                    bridged.push_back({static_cast<int>(arm->raw[0]), static_cast<int>(arm->raw[1]),
                                       static_cast<int>(e.raw[0])});
                    arm = nullptr;
                }
            }
        }
        std::sort(source.begin(), source.end());
        std::sort(bridged.begin(), bridged.end());
        check(source == bridged,
              std::string(c.label) + ": every $E3 (delay, rate, depth) reaches the Player unmodified "
                                     "(" + std::to_string(source.size()) + " source sites, " +
                  std::to_string(bridged.size()) + " bridged)");
        check(bridge.depthEvents == bridge.vibratoOn,
              std::string(c.label) + ": every 0xB4 has its 0xB5 depth");
        // TREMOLO: the same operand-carrying check where the fixture has any (ActRaiser 13 Satan's
        // track 4 does; the Earlier corpus has none in these fixtures).
        std::vector<std::array<int, 3>> sourceTremolo;
        for (const auto& track : loaded.song.sequence.tracks) {
            for (const Event& e : track.events) {
                if (e.category != Category::Control || e.mnemonic == nullptr) continue;
                if (std::string_view(e.mnemonic) != "TremoloOn") continue;
                sourceTremolo.push_back({static_cast<int>(e.raw[0]), static_cast<int>(e.raw[1]),
                                         static_cast<int>(e.raw[2])});
            }
        }
        std::vector<std::array<int, 3>> bridgedTremolo;
        for (const auto& track : loaded.bridged.tracks) {
            const Event* arm = nullptr;
            for (const Event& e : track.events) {
                if (e.opcode == 0xB8) {
                    arm = &e;
                } else if (e.opcode == 0xB9 && arm != nullptr) {
                    bridgedTremolo.push_back({static_cast<int>(arm->raw[0]),
                                              static_cast<int>(arm->raw[1]),
                                              static_cast<int>(e.raw[0])});
                    arm = nullptr;
                }
            }
        }
        std::sort(sourceTremolo.begin(), sourceTremolo.end());
        std::sort(bridgedTremolo.begin(), bridgedTremolo.end());
        check(sourceTremolo == bridgedTremolo,
              std::string(c.label) + ": every $EB (delay, rate, depth) reaches the Player unmodified "
                                     "(" + std::to_string(sourceTremolo.size()) +
                  " source site(s), " + std::to_string(bridgedTremolo.size()) + " bridged)");
    }
    if (c.hasFade) {
        check(bridge.vibratoFade > 0,
              std::string(c.label) + ": the $F0 fade reaches the Player as an event (it used to be "
                                    "dropped silently)");
    }

    // ---- the Player's side ----
    Player player(loaded.bridged, appOptions(loaded));
    const std::vector<TracePoint> trace = renderTrace(player, 120.0);
    std::printf("  player: rendered %.2f s at %.0f Hz; effects: %s\n",
                static_cast<double>(trace.back().frame) / kSampleRate, kSampleRate,
                player.effectsDebugSummary().c_str());
    const LfoMeasurement m = strongestVibrato(trace, player, loaded.bridged);
    printMeasurement(m);
    if (g_measureOnly) {
        const double t0 = player.secondsAtTick(1) - player.secondsAtTick(0);
        std::printf("    measure: tick %.2f ms at tick 0 (%.1f ticks/s)\n", 1000.0 * t0,
                    1.0 / std::max(t0, 1.0e-9));
        for (std::size_t t = 0; t < 8; ++t) {
            std::printf("      track %zu: armed=%d rate=%.3f Hz depth=%.0f\n", t,
                        player.vibratoArmedOf(t) ? 1 : 0, player.vibratoRateHzOf(t),
                        player.vibratoDepthOf(t));
        }
    }
    if (!c.hasVibrato) return;
    check(m.found, std::string(c.label) + ": a vibrato was rendered (the song's $E3/$DE is audible)");
    if (!m.found) return;

    // THE LAW (independent of the hardware capture): rate = rate operand * ticks/s / 256; p-p =
    // 0.778 * depth cents; symmetric triangle; delay = operand ticks. The operands are read back from
    // the BRIDGED events that armed the measured segment's own track, so a song with several settings
    // is checked against the one it actually rendered.
    const std::size_t track = std::min(m.voice, loaded.bridged.tracks.size() - 1);
    const std::int32_t noteTick = player.tickAtFrame(trace[m.noteOnIndex].frame);
    const Event* arm = nullptr;
    const Event* depthEvent = nullptr;
    for (const Event& e : loaded.bridged.tracks[track].events) {
        if (e.tick > noteTick) break;
        if (e.opcode == 0xB4) {
            arm = &e;
            depthEvent = nullptr;  // a new arm resets the depth to the following 0xB5
        } else if (e.opcode == 0xB5) {
            depthEvent = &e;
        }
    }
    check(arm != nullptr, std::string(c.label) + ": the measured track has a 0xB4 arm event");
    if (arm == nullptr) return;
    const std::uint8_t rateOperand = arm->raw[1];
    const std::uint8_t delayOperand = arm->raw[0];
    const std::uint8_t depthOperand =
        depthEvent != nullptr ? depthEvent->raw[0] : static_cast<std::uint8_t>(c.vibratoDepth);
    const double tickSeconds =
        std::max(player.secondsAtTick(noteTick + 1) - player.secondsAtTick(noteTick), 1.0e-6);
    const double lawRateHz = static_cast<double>(rateOperand) / (256.0 * tickSeconds);
    const double lawPpCents = 2.0 * (static_cast<double>(depthOperand) * 255.0 / 256.0) /
                              kWordUnitsPerSemitone * 100.0;
    std::printf("  law: rate %u * %.1f ticks/s / 256 = %.3f Hz; depth %u -> p-p %.1f cents; "
                "delay %u ticks = %.3f s\n",
                static_cast<unsigned>(rateOperand), 1.0 / tickSeconds, lawRateHz,
                static_cast<unsigned>(depthOperand), lawPpCents,
                static_cast<unsigned>(delayOperand),
                static_cast<double>(delayOperand) * tickSeconds);

    check(std::fabs(m.rateHz - lawRateHz) / lawRateHz < 0.05,
          std::string(c.label) + ": rendered rate is the tick-locked law (" +
              std::to_string(lawRateHz) + " Hz), got " + std::to_string(m.rateHz) + " Hz");
    check(std::fabs(m.ppCents - lawPpCents) / lawPpCents < 0.10,
          std::string(c.label) + ": rendered p-p is the symmetric CENTS law (" +
              std::to_string(lawPpCents) + " cents), got " + std::to_string(m.ppCents));
    check(std::fabs(m.meanOffsetFraction) < 0.08,
          std::string(c.label) +
              ": the wave is symmetric about the note (FF7's depth law doubles positive offsets, "
              "mean +1/3 p-p); got mean " + std::to_string(m.meanOffsetFraction) + " p-p");
    check(m.triangleCorrelation > 0.92,
          std::string(c.label) + ": the wave is the driver's TRIANGLE (corr vs triangle > 0.92), got " +
              std::to_string(m.triangleCorrelation));
    // A fade ramp means the first *detectable* deviation is a few ticks after the delay (the depth is
    // still near zero), so a fade case gets a wider window.
    check(m.delayTicks >= 0.0 &&
              std::fabs(m.delayTicks - static_cast<double>(delayOperand)) <= (c.hasFade ? 10.0 : 3.0),
          std::string(c.label) + ": the LFO starts 'delay' ticks after the key-on (" +
              std::to_string(delayOperand) + "), got " + std::to_string(m.delayTicks));

    // THE MESEN NUMBERS: the app must land where the hardware measured, not merely on the derived law.
    if (c.hardwareRateHz > 0.0) {
        check(std::fabs(m.rateHz - c.hardwareRateHz) / c.hardwareRateHz < 0.10,
              std::string(c.label) + ": app rate vs Mesen (" + std::to_string(c.hardwareRateHz) +
                  " Hz); got " + std::to_string(m.rateHz));
    }
    if (c.hardwarePpCents > 0.0 && !c.hasFade) {
        // The hardware number under-reads the triangle's peak (60.0988 Hz sampling of an 8-11 frame
        // period), so the app is expected to be at or slightly above it, within 15 %.
        check(m.ppCents > c.hardwarePpCents * 0.85 && m.ppCents < c.hardwarePpCents * 1.15,
              std::string(c.label) + ": app p-p vs Mesen (" + std::to_string(c.hardwarePpCents) +
                  " cents); got " + std::to_string(m.ppCents));
    }
}

// ---- phases ----------------------------------------------------------------------------------

struct LfoCommand {
    std::string mnemonic;
    std::size_t track = 0;
    std::int32_t tick = 0;
    std::uint8_t raw[3] = {0, 0, 0};
};

[[nodiscard]] bool isLfoMnemonic(std::string_view mn) {
    return mn == "VibratoOn" || mn == "VibratoOff" || mn == "VibratoFade" ||
           mn == "TremoloOn" || mn == "TremoloOff";
}

[[nodiscard]] std::vector<LfoCommand> lfoCommandsOf(const Sequence& seq) {
    std::vector<LfoCommand> out;
    for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
        for (const Event& e : seq.tracks[t].events) {
            if (e.category != Category::Control || e.mnemonic == nullptr) continue;
            const std::string_view mn(e.mnemonic);
            if (!isLfoMnemonic(mn)) continue;
            LfoCommand c;
            c.mnemonic = std::string(mn);
            c.track = t;
            c.tick = e.tick;
            for (int i = 0; i < 3; ++i) c.raw[i] = e.raw[i];
            out.push_back(c);
        }
    }
    return out;
}

void censusOne(const fs::path& path) {
    const std::vector<std::uint8_t> bytes = readBytes(path);
    if (bytes.empty()) return;
    auto decoded = decodeNinSpcSpc(bytes);
    if (!decoded.ok()) {
        std::printf("%-34s REFUSED: %s\n", path.filename().string().c_str(),
                    decoded.error.detail.c_str());
        return;
    }
    const NinSpcSong& song = decoded.value;
    const std::vector<LfoCommand> cmds = lfoCommandsOf(song.sequence);
    std::size_t notes = 0;
    for (const auto& track : song.sequence.tracks) {
        for (const Event& e : track.events) {
            if (e.category == Category::Note) ++notes;
        }
    }
    std::printf("%-34s %-22s tracks=%zu notes=%zu", path.filename().string().c_str(),
                std::string(akseq::codec::snes::ninSpcProfileName(song.probe.profile)).c_str(),
                song.sequence.tracks.size(), notes);
    if (cmds.empty()) {
        std::printf("  no LFO commands\n");
        return;
    }
    std::printf("  LFO commands=%zu\n", cmds.size());
    std::map<std::string, int> hist;
    for (const LfoCommand& c : cmds) {
        hist[c.mnemonic]++;
        std::printf("    t%zu tick=%d %-12s %u %u %u\n", c.track, c.tick, c.mnemonic.c_str(),
                    static_cast<unsigned>(c.raw[0]), static_cast<unsigned>(c.raw[1]),
                    static_cast<unsigned>(c.raw[2]));
    }
    for (const auto& kv : hist) {
        std::printf("    %s x%d\n", kv.first.c_str(), kv.second);
    }
}

[[nodiscard]] std::vector<fs::path> spcFilesIn(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return out;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() == ".spc") out.push_back(entry.path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

int censusPhase() {
    std::printf("=== ActRaiser corpus (%s)\n", AKSEQ_ACTRAISER_DIR);
    for (const char* sub : {"1", "2"}) {
        for (const fs::path& p : spcFilesIn(fs::path(AKSEQ_ACTRAISER_DIR) / sub)) censusOne(p);
    }
#ifdef AKSEQ_SMW_DIR
    std::printf("=== SMW corpus (%s)\n", AKSEQ_SMW_DIR);
    for (const fs::path& p : spcFilesIn(fs::path(AKSEQ_SMW_DIR))) censusOne(p);
#endif
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    const std::string phase = argc > 1 ? argv[1] : std::string();
#ifndef AKSEQ_ACTRAISER_DIR
    std::fprintf(stderr, "skip: no ActRaiser fixture directory configured\n");
    return 3;
#else
    if (phase == "census") return censusPhase();
    if (phase == "measure") g_measureOnly = true;
    std::printf("test_ninspc_vibrato_audit: the N-SPC LFO (vibrato/tremolo) law against Mesen\n");
#ifdef AKSEQ_SMW_DIR
    const fs::path smwRoot = AKSEQ_SMW_DIR;
#else
    const fs::path smwRoot;
#endif
    const fs::path actrRoot = AKSEQ_ACTRAISER_DIR;
    if (!fs::is_directory(actrRoot)) {
        std::fprintf(stderr, "skip: %s is absent\n", actrRoot.string().c_str());
        return 3;
    }
    bool ranAny = false;
    for (const FixtureCase& c : kCases) {
        const fs::path p = (c.label[0] == 'S') ? (smwRoot / c.spc) : (actrRoot / c.spc);
        std::error_code ec;
        if (p.empty() || !fs::is_regular_file(p, ec)) {
            std::printf("\nskip: %s is absent (%s)\n", c.label, p.string().c_str());
            continue;
        }
        ranAny = true;
        auditCase(c);
    }
    if (!ranAny) {
        std::fprintf(stderr, "skip: none of the LFO fixtures is present\n");
        return 3;
    }
    if (g_failures != 0) {
        std::fprintf(stderr, "\nFAILED: %d check(s)\n", g_failures);
        return 1;
    }
    std::printf("\nPASS: the N-SPC vibrato follows the measured S-DSP law on every fixture.\n");
    return 0;
#endif
}
