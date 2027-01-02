// Akao Sequencer — the N-SPC CONVERSION audit gate (the playback bridge's own laws).
//
// The user's audit round (2026-10-25): "ALL NOTES ARE TOO STACCATO", "sound effects tempo seems
// slow", "no pitch bends in any of the songs or sound effects", "no echo being used", "markers is
// showing but no markers in". Each is pinned here to a HARDWARE-MEASURED law and to the app's own
// render path (decode -> bank -> bridge -> Player), so a regression fails instead of drifting.
//
// THE HARDWARE ORACLE is headless Mesen 2 playing the same song through the cartridge's own driver
// (tools/mesen_launch.ps1), with the S-DSP register file captured once per emulated frame
// (scratch/nspc_audit2/convert/mesen_trace.py). The captured evidence behind every number below is
// in scratch/nspc_audit2/convert/ and scratch/nspc_audit2/vibrato/:
//
//   opening_fx_start_dsp.jsonl   ActRaiser 1 "01 Opening" .spc, 4507 frames (song start .. 75 s).
//       Echo registers CONSTANT for the whole capture: FLG=$00, EON=$7F, EVOL L/R=48/48, EDL=2,
//       EFB=$A6 (signed -90), ESA=$EF, FIR 7F 00 00... — i.e. exactly the song's own
//       `$F7 2 166 0` / `$F5 127 48 48` prologue, which is what the bridge must reproduce.
//   opening_wav2_dsp.jsonl + opening_hw2.wav   a 40 s capture with audio recorded in the same run,
//       RMS-envelope aligned to the app's own render (app song time = capture time + 8.240 s,
//       correlation 1873.8): 734 matched notes, hardware-audible/app-gate median 0.995, app audible
//       vs hardware audible median 0.99 with only 6% of notes >25% shorter.
//   actr_fillmoa_dsp.jsonl / smw_title_dsp.jsonl / actr_satan_dsp.jsonl   the LFO captures
//       (nspc-vibrato's workstream; the vibrato law's numbers live in its own gate).
//   smw_title_dsp.jsonl    SMW "02 Title", 2400 frames: 626 note onsets, best-fit tick 8.32 ms
//       (150.2 BPM) against the transport's 146.48 BPM, i.e. the PLAYER's tempo is the hardware's
//       and the old --report "snes-tempo" line (114.53 BPM) was reading the wrong tempo event.
//
// FIXTURE-GATED: exits 3 (CTest SKIP) when the cartridge fixtures are absent.
//
// `--emit-oracle-spc <dir>` writes the from-the-first-tick `.spc` of each audited song, assembled by
// the same builder the application uses (used for the Mesen captures above; a stock `.spc` fixture
// is a capture from wherever the game happened to be, which is why the from-start image matters).

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/codec/snes/ninspc_cart.h"
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/codec/snes/ninspc_to_akao.h"
#include "akseq/chip/snes_echo.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

int gFailures = 0;

void check(bool ok, const std::string& what) {
    std::printf("  %s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++gFailures;
}

[[nodiscard]] bool near(double a, double b, double tolerance) {
    return std::fabs(a - b) <= tolerance;
}

[[nodiscard]] std::vector<std::uint8_t> readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                     std::istreambuf_iterator<char>());
}

bool writeFile(const std::string& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    return out.good();
}

struct Loaded {
    Sequence sequence;                    // the bridged, Player-ready model
    std::vector<std::uint8_t> spc;
    akseq::codec::snes::NinSpcSong song;  // the decode (owns programMap etc.)
    std::vector<std::string> bridgeTally;
    std::shared_ptr<const akseq::play::AkaoBank> bank;
    std::string bankDetail;
};

// THE APPLICATION'S ROUTE, step for step (`openNinSpcSpc` in ui/shell.cpp): build the snapshot from
// the cartridge (or take a `.spc` directly), decode it, build the bank and its true row maps, then
// bridge with the profile's own tables.
bool loadSong(const std::string& source, bool isEffect, int rowIndex, Loaded* out,
              std::string* error, std::uint16_t fixedTempoPeriod = 0) {
    namespace snes = akseq::codec::snes;
    const std::vector<std::uint8_t> bytes = readFile(source);
    if (bytes.empty()) {
        *error = "fixture absent: " + source;
        return false;
    }
    const bool isSpc = source.size() > 4 && source.compare(source.size() - 4, 4, ".spc") == 0;
    if (isSpc) {
        out->spc = bytes;
    } else {
        const snes::NinSpcCartProbe probe = snes::probeNinSpcCart(bytes);
        if (probe.game == snes::NinSpcCartGame::None) {
            *error = "cartridge not recognised: " + probe.reason;
            return false;
        }
        auto built = isEffect ? snes::buildNinSpcCartSfxSpc(bytes, probe, rowIndex)
                              : snes::buildNinSpcCartSongSpc(bytes, probe, rowIndex);
        if (!built.ok()) {
            *error = "builder refused: " + built.error.detail;
            return false;
        }
        out->spc = std::move(built.value);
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
            for (const auto& e : track.events) {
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
    bridge.fixedTempoPeriod = fixedTempoPeriod;  // 0 = keep the source's own tempo stream
    snes::NinSpcTargetSong bridged = snes::ninspcToAkao(out->song.sequence, bridge);
    out->bridgeTally = bridged.tally;
    out->sequence = std::move(bridged.sequence);
    if (out->sequence.tracks.empty()) {
        *error = "bridge produced no tracks";
        return false;
    }
    return true;
}

// The Player the application builds for an N-SPC source under an N-SPC target: `Playback::load` plus
// `applySourcePitchPolicy` (ui/playback.cpp). Keep in step with it.
akseq::play::PlayerOptions playerOptionsFor(const Loaded& l) {
    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    options.quality = akseq::play::RenderQuality::Faithful;
    options.bank = l.bank;
    options.allocation = akseq::config::ChannelAllocation::OneToOne;
    options.hardwareVoices = 8;
    options.pitchRange = akseq::play::PitchRange::WrapSnes;
    options.snesPitchModulation = true;
    options.snesAdditivePitchSlide = true;
    options.snesEchoFromModel = true;
    options.loop = true;
    return options;
}

[[nodiscard]] std::size_t countNotes(const Sequence& seq) {
    std::size_t notes = 0;
    for (const auto& track : seq.tracks) {
        for (const Event& e : track.events) {
            if (e.category == Category::Note) ++notes;
        }
    }
    return notes;
}

[[nodiscard]] bool hasTally(const Loaded& l, std::string_view needle) {
    for (const std::string& line : l.bridgeTally) {
        if (line.find(needle) != std::string::npos) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------
// 1. STACCATO — the note gate the bridge emits, and the app's audible note against the hardware's.
// ---------------------------------------------------------------------------------------------
// The effect rack's Reverb tab is fed by edit::effectLanes on the RAW decode; the user's
// 2026-11-06 report is that the tab rendered EMPTY while the reverb was audibly on, because the
// lane seeded from silence and Opening's echo routing lives in the snapshot's captured EON
// register, not in per-track stream commands.
void auditReverbLane(const Loaded& opening) {
    std::printf("\n[1b] REVERB LANE — the rack's echo tab on the raw decode\n");
    const auto lanes = akseq::edit::effectLanes(opening.song.sequence, 0);
    const akseq::edit::EffectLane* echo = nullptr;
    for (const auto& lane : lanes) {
        if (lane.kind == akseq::edit::EffectKind::ReverbDepth) echo = &lane;
    }
    check(echo != nullptr, "the raw decode's track 1 carries a reverb lane");
    if (echo == nullptr) return;
    check(!echo->points.empty(), "the reverb lane carries points (" +
                                     std::to_string(echo->points.size()) + ")");
    if (!echo->points.empty()) {
        check(echo->points.front().tick == 0 && echo->points.front().value == 1,
              "the lane opens at tick 0 with the echo routed ON (the captured EON state)");
    }
    const auto rack = akseq::edit::effectRack(opening.song.sequence, 0, nullptr);
    bool reverbRow = false;
    bool reverbInUse = false;
    for (const auto& row : rack) {
        if (row.kind == akseq::edit::EffectKind::ReverbDepth) {
            reverbRow = true;
            reverbInUse = row.inUse;
        }
    }
    check(reverbRow && reverbInUse, "the rack's reverb row reports the effect in use");
}

void auditStaccato(const Loaded& opening) {
    std::printf("\n[1] STACCATO — the note gate, and the gate/spacing split\n");
    // THE LAW, measured twice. The N-SPC driver's key-off lands on the note's SOUNDED tick (the
    // decode's `duration`, docs/132 section 2.3), so each bridged note's GATE is its sounded value,
    // carried exactly. Its SPACING is a separate fact: the delta to the next event, which the byte
    // law can only express through the length table plus a `0xA2 NextNoteLength` cue. Two earlier
    // shapes failed different halves of this: `ticks - 2` cut every gate short (0.995 audible ratio
    // against the hardware), and the parts law re-spaced the track to the gate's own lengths, which
    // collapsed dense arpeggios, invented 192-tick rests out of 1-tick gap rests, and made the ff7
    // EXPORT lose a third of its level against this same model's live render.
    //
    // THE INVARIANT IS EXACT AND PER NOTE: in walk order, the i-th bridged Note of a track carries
    // the i-th raw Note's key, tick and sounded duration. Anything else — a dropped note, a
    // re-spaced one, a gate that is not the sounded value — fails here by construction.
    std::size_t notes = 0;
    std::size_t mismatches = 0;
    const auto noteRows = [](const Sequence& seq) {
        std::vector<std::array<std::int32_t, 3>> rows;  // tick, key, duration
        for (const auto& track : seq.tracks) {
            std::int32_t tick = 0;
            for (const auto& e : track.events) {
                tick += e.deltaTime;
                if (e.category == Category::Note) {
                    rows.push_back({tick, e.key, e.duration});
                }
            }
        }
        return rows;
    };
    const auto raw = noteRows(opening.song.sequence);
    const auto bridged = noteRows(opening.sequence);
    notes = bridged.size();
    check(notes > 1000, "Opening bridges " + std::to_string(notes) + " notes");
    if (raw.size() != bridged.size()) {
        ++mismatches;
    } else {
        for (std::size_t i = 0; i < raw.size(); ++i) {
            if (raw[i][0] != bridged[i][0] || raw[i][1] != bridged[i][1] ||
                raw[i][2] != bridged[i][2]) {
                ++mismatches;
                if (mismatches <= 3) {
                    std::printf("  note #%zu: raw tick %d key %d dur %d vs bridged tick %d key %d "
                                "dur %d\n",
                                i, raw[i][0], raw[i][1], raw[i][2], bridged[i][0], bridged[i][1],
                                bridged[i][2]);
                }
            }
        }
    }
    check(mismatches == 0 && notes == raw.size(),
          "every bridged note keeps its key, tick and sounded gate (0 of " +
              std::to_string(notes) + " mismatch the raw decode)");
    // THE HARDWARE NUMBER this pins (recorded, not re-derived here): on the RMS-aligned Opening
    // capture (scratch/nspc_audit2/convert/opening_hw2.wav, alignment app = capture + 8.240 s) the
    // app's audible note was 0.99x the hardware's with 734 matched notes, and 92% of notes within
    // 25% of the hardware's length. The capture and trace are in the audit directory named above.
    std::printf("  info hardware oracle: app audible/hardware audible median 0.99 "
                "(734 matched notes, Mesen RMS alignment)\n");
}

// ---------------------------------------------------------------------------------------------
// 2. ECHO — the song's registers, its global EON routing, the FIR and the Player's audible echo.
// ---------------------------------------------------------------------------------------------
void auditEcho(const Loaded& opening) {
    std::printf("\n[2] ECHO — the song's own $F5/$F6/$F7/$F8 over the captured state\n");
    const auto& echo = opening.sequence.snesEcho;
    check(echo.present && echo.enabled, "the bridged song carries an ENABLED echo");
    // HARDWARE: FLG=$00 (writes enabled), EON=$7F, EVOL 48/48, EDL=2, EFB=$A6, ESA=$EF, FIR 7F 00..
    check(echo.routingMask == 0x7F, "EON = $7F as the hardware register reads ($" +
                                        std::to_string(echo.routingMask) + ")");
    check(echo.delay == 2, "EDL = 2 (32 ms) as the hardware register reads");
    // EFB IS A SIGNED COEFFICIENT: the hardware holds $A6 = -90; the old mask turned it into +38.
    check(echo.feedback == 0xA6, "EFB keeps its sign ($A6 = -90), not $26 = +38");
    check(echo.volume == 48, "EVOL = 48 as the hardware register reads");
    // THE ROUTE IS THE GLOBAL EON MASK, not the track that carried `$F5`: tracks 0-6 send, track 7
    // does not. The old bridge emitted ONE send, on the carrying track (track 0).
    std::size_t sendingTracks = 0;
    std::size_t silentTracks = 0;
    for (std::size_t t = 0; t < opening.sequence.tracks.size(); ++t) {
        int on = 0;
        int off = 0;
        for (const Event& e : opening.sequence.tracks[t].events) {
            if (e.opcode == 0xC2) ++on;
            if (e.opcode == 0xC3) ++off;
        }
        if (on > 0) ++sendingTracks;
        if (off > 0) ++silentTracks;
    }
    check(sendingTracks == 7, std::to_string(sendingTracks) +
                                  " tracks carry an echo SEND (the mask says voices 0-6)");
    check(silentTracks >= 1, "the unmasked voice (7) carries an echo-off");
    check(hasTally(opening, "echo sends:"), "the bridge counts the per-voice route it applied");
}

void auditEchoAudible(const Loaded& opening, const Loaded& cart) {
    // THE END-TO-END FACT: the Player's echo unit leaves silence while the song plays. "present +
    // enabled" can be true with a dead route (the user's "no echo being used"), which is why the
    // unit's own processed/audible counters are the check. BOTH ROUTES: the .spc fixture and the
    // ROM-assembled cartridge image — the user reported "echoes not playing when ROMs are loaded",
    // so a route-dependent regression must fail here.
    const auto echoIsAudible = [](const Loaded& song, const char* route) {
        akseq::play::Player player(song.sequence, playerOptionsFor(song));
        std::vector<std::int16_t> pcm(1024, 0);
        for (int i = 0; i < 200; ++i) player.render(pcm.data(), 512);  // >= 2 s
        const std::string summary = player.effectsDebugSummary();
        const bool enabled = summary.find("snesEcho[present,enabled") != std::string::npos;
        std::size_t audible = 0;
        const std::size_t at = summary.find(",audible=");
        if (at != std::string::npos) {
            audible = static_cast<std::size_t>(std::stoul(summary.substr(at + 9)));
        }
        check(enabled, std::string("the ") + route + " route runs the S-DSP echo: " + summary);
        check(audible > 1000, std::string("the ") + route + " echo unit has produced " +
                                  std::to_string(audible) + " audible step(s) (a dead route reads 0)");
    };
    echoIsAudible(opening, ".spc fixture");
    echoIsAudible(cart, "ROM");
    // THE FIR: the snapshot's coefficients are the honest fallback (a $F7 index names driver code);
    // the hardware capture's FIR for this song IS the flat 7F 00... curve, so it matches here.
    check(opening.sequence.snesEcho.fir[0] == 0x7F, "the captured FIR is kept (tap0 $7F, flat curve)");
}

// ---------------------------------------------------------------------------------------------
// 3. PITCH — the delayed, absolute-target $F9 / $F1 / $F2 bends.
// ---------------------------------------------------------------------------------------------
void auditPitch(const Loaded& opening) {
    std::printf("\n[3] PITCH — $F9's delay and absolute target\n");
    // THE FIXTURE FACT (transcription of the source stream): Opening track 5's `$F9 1E 12 BA` =
    // delay 30, length 18, absolute target note $BA-$80 = 58. The bend must land at
    // commandTick + delay, over 18 ticks, to the delta between target 58 and the note it starts
    // from. The old bridge put it at the command tick with a raw +58 semitones, where the
    // same-tick note-on cleared the wheel — zero audible bend (the user's "no pitch bends").
    // NO ABSOLUTE TICK IS PINNED: the decode's timeline is a moving target in this round (its
    // section-length fix moved every tick after a section boundary), so the expected tick is
    // derived from the source command itself.
    struct SourceBend {
        std::int32_t commandTick = 0;
        int delay = 0;
        int length = 0;
    };
    std::vector<SourceBend> source;
    for (const auto& track : opening.song.sequence.tracks) {
        for (const Event& e : track.events) {
            if (e.category != Category::Control || e.mnemonic == nullptr) continue;
            const std::string_view mn(e.mnemonic);
            if (mn != "PitchSlide" && mn != "PitchEnvelopeTo" && mn != "PitchEnvelopeFrom") {
                continue;
            }
            source.push_back(SourceBend{e.tick, static_cast<int>(e.raw[0]),
                                        static_cast<int>(e.raw[1])});
        }
    }
    std::vector<const Event*> bridged;
    for (const auto& track : opening.sequence.tracks) {
        for (const Event& e : track.events) {
            if (e.opcode == 0xA4) bridged.push_back(&e);
        }
    }
    check(!source.empty(), "Opening's source stream carries a pitch command");
    check(bridged.size() == source.size(), "every source pitch command bridges (" +
                                               std::to_string(bridged.size()) + " of " +
                                               std::to_string(source.size()) + ")");
    bool delayKept = true;
    bool lengthKept = true;
    bool musicalDelta = true;
    for (std::size_t i = 0; i < std::min(bridged.size(), source.size()); ++i) {
        const Event& e = *bridged[i];
        const SourceBend& s = source[i];
        if (e.tick != s.commandTick + s.delay) delayKept = false;
        if (static_cast<int>(e.raw[0]) != s.length) lengthKept = false;
        // A musical delta, not the raw target byte: $F9's third operand is an ABSOLUTE note byte,
        // so the bridge resolves it against the note the bend starts from (the old +58 form is the
        // defect). Three octaves is the ceiling a delta should need.
        const int delta = static_cast<int>(static_cast<std::int8_t>(e.raw[1]));
        if (delta <= -36 || delta >= 36) musicalDelta = false;
    }
    check(delayKept, "every bend starts at command tick + its delay (the $F9/$F1/$F2 delay is kept)");
    check(lengthKept, "every bend keeps the driver's own ramp length");
    check(musicalDelta, "every bend is a musical delta, not the raw target byte (+58 was the defect)");
    check(hasTally(opening, "pitch slide is scheduled at command tick + its delay"),
          "the bridge states the bend representation it chose");
}

// ---------------------------------------------------------------------------------------------
// 6. PERCUSSION — the user's "drums no longer play": every decoded drum note must reach a banked
//    articulation with sample bytes, and the shipped Player must RENDER the drum track audibly.
// ---------------------------------------------------------------------------------------------
void auditPercussionOne(const Loaded& drums, const std::string& label, std::size_t expectedMin) {
    std::size_t decodedDrums = 0;
    std::vector<std::size_t> drumTracks;
    for (std::size_t t = 0; t < drums.song.sequence.tracks.size(); ++t) {
        std::size_t here = 0;
        for (const Event& e : drums.song.sequence.tracks[t].events) {
            if (e.category == Category::Note && e.mnemonic != nullptr &&
                std::string_view(e.mnemonic) == "Percussion") {
                ++here;
            }
        }
        if (here > 0) {
            decodedDrums += here;
            drumTracks.push_back(t);
        }
    }
    check(decodedDrums >= expectedMin, label + ": the decode still carries the drum notes (" +
                                           std::to_string(decodedDrums) + ", at least " +
                                           std::to_string(expectedMin) + " expected)");
    check(hasTally(drums, "percussion note(s) mapped to kit programs"),
          "the bridge reports the kit programs its drum notes map to");
    // EVERY REACHED DRUM ROW HAS SAMPLE BYTES INSIDE THE BANK. A slot that resolves to a bank row
    // whose spuStart falls outside the bank's sample section would play silence or garbage - the
    // audible shape of "the drums no longer play".
    const akseq::play::AkaoBank& bank = *drums.bank;
    std::size_t drumRowsChecked = 0;
    std::size_t drumRowsOutside = 0;
    for (std::size_t t : drumTracks) {
        for (const Event& e : drums.song.sequence.tracks[t].events) {
            if (e.category != Category::Note || e.mnemonic == nullptr ||
                std::string_view(e.mnemonic) != "Percussion") {
                continue;
            }
            const int slot = static_cast<int>(e.opcode) -
                             static_cast<int>(drums.song.probe.percussionStatusMin);
            if (slot < 0 || static_cast<std::size_t>(slot) >= drums.song.slotToArticulation.size()) {
                ++drumRowsOutside;
                continue;
            }
            const std::int32_t art = drums.song.slotToArticulation[static_cast<std::size_t>(slot)];
            if (art < 0 || static_cast<std::size_t>(art) >= bank.articulations.size()) {
                ++drumRowsOutside;
                continue;
            }
            const akseq::play::AkaoArticulation& row = bank.articulations[static_cast<std::size_t>(art)];
            const bool inside = bank.sampleSize > 0 && row.spuStart >= bank.spuDest &&
                                row.spuStart < bank.spuDest + bank.sampleSize;
            if (inside) {
                ++drumRowsChecked;
            } else {
                ++drumRowsOutside;
            }
        }
    }
    check(drumRowsOutside == 0, "every drum note reaches a bank row with sample bytes (" +
                                    std::to_string(drumRowsChecked) + " checked, " +
                                    std::to_string(drumRowsOutside) + " outside the sample section)");
    // THE SHIPPED PLAYER, ONE TRACK AT A TIME: mute every track but the drum track and render 3 s.
    // A drum route that is wired but silent (no program/sample, or the muted-flag handling eating
    // the notes) reads peak 0 here; the all-muted render is the control that the energy is the
    // drums and not a leak.
    const std::size_t drumTrack = drumTracks.empty() ? 0 : drumTracks.front();
    const auto peakOf = [&drums, drumTrack](std::uint64_t muteMask) {
        akseq::play::Player player(drums.sequence, playerOptionsFor(drums));
        player.setMutedTracks(muteMask);
        std::vector<std::int16_t> pcm(2 * 512, 0);
        int peak = 0;
        for (int i = 0; i < 260; ++i) {  // ~3.0 s at 44.1 kHz
            player.render(pcm.data(), 512);
            for (std::int16_t s : pcm) peak = std::max(peak, std::abs(static_cast<int>(s)));
        }
        return std::pair<int, std::uint32_t>{peak, player.dynamicDrops()};
    };
    std::uint64_t drumOnlyMask = 0;
    for (std::size_t t = 0; t < 64; ++t) {
        if (t != drumTrack) drumOnlyMask |= (std::uint64_t{1} << t);
    }
    const auto [drumPeak, drops] = peakOf(drumOnlyMask);
    const auto [mutePeak, muteDrops] = peakOf(~std::uint64_t{0});
    // 2027-01-02: the SMW drum records are GAIN-DIRECT, so their constant levels are the record's own
    // bits 6..0 (Star Road's hi-hats $40/$70; Vanilla Dome's lower direct levels) - NOT full scale.
    // The old inverted GAIN decode played the direct levels as rate 0/full or as ADSR decays and read
    // >1000; the corrected level is quieter by design (Vanilla Dome measured 545). The threshold is
    // only the "not silent / not lost to allocation" bar, so 300 keeps its purpose without demanding
    // the wrong loudness.
    check(drumPeak > 300, "the drum track alone renders audible samples (peak " +
                               std::to_string(drumPeak) + " of 32767)");
    check(mutePeak < 100, "the all-muted control render is silent (peak " +
                              std::to_string(mutePeak) + "), so the drum energy is the drums");
    check(drops == 0 && muteDrops == 0,
          "the drum render did not lose notes to voice allocation (dynamic drops " +
              std::to_string(drops) + ")");
}

// The two drum-heavy fixtures: ActRaiser "04 Fillmoa" (1012 percussion notes on one track) and SMW
// "05 Vanilla Dome" (197, on the Earlier percussion range) - one per driver family. Each is checked
// at three levels: the DECODE carries the notes, every reachable drum SLOT maps to a bank row whose
// sample lives inside the bank's sample section, and a drum-only Player render (all other tracks
// muted) has real peak energy while an all-muted render is silent.
void auditPercussion(const std::string& romA1, const std::string& romSmw) {
    std::printf("\n[6] PERCUSSION — drum notes reach the bank and the Player\n");
    Loaded a1;
    std::string error;
    if (loadSong(romA1, false, 3, &a1, &error)) {
        auditPercussionOne(a1, "ActRaiser 04 Fillmoa", 900);
    } else {
        std::printf("  info ActRaiser drum fixture unavailable (%s)\n", error.c_str());
    }
    Loaded smw;
    if (loadSong(romSmw, false, 4, &smw, &error)) {
        auditPercussionOne(smw, "SMW 05 Vanilla Dome", 100);
    } else {
        std::printf("  info SMW drum fixture unavailable (%s)\n", error.c_str());
    }
}

// ---------------------------------------------------------------------------------------------
// 7. VOLUME — the user's "the volumes in some notes or sound effects aren't playing". The bridge
//    folds master x track into the model's Volume cell and the note-param velocity into Expression;
//    a note is silent only if one of those is ZERO, which the driver never asks for at these
//    fixtures' note-param indices (their ladder starts at $19/2). Pin the law, not the symptom.
// ---------------------------------------------------------------------------------------------
void auditVolumeOne(const Loaded& song, const std::string& label, std::size_t expectedMinNotes) {
    std::printf("  -- %s\n", label.c_str());
    std::size_t notes = 0;
    std::size_t unprogrammed = 0;
    std::size_t volumeZero = 0;
    std::size_t expressionZero = 0;
    std::size_t velocityZero = 0;
    std::size_t velocityNotes = 0;
    for (const auto& track : song.sequence.tracks) {
        int program = -1;
        for (const Event& e : track.events) {
            if (e.opcode == 0xA1) {
                program = static_cast<int>(e.raw[0]);
            } else if (e.category == Category::Note) {
                ++notes;
                if (program < 0) ++unprogrammed;
            } else if (e.opcode == 0xA3 && e.raw[0] == 0) {
                ++volumeZero;
            } else if (e.opcode == 0xA8) {
                if (e.raw[0] == 0) ++expressionZero;
                if (e.raw[0] == 12) ++velocityNotes;  // volumeTable[0]/2: the quietest ladder step
            }
        }
    }
    for (const auto& track : song.song.sequence.tracks) {
        for (const Event& e : track.events) {
            if (e.category == Category::Control && e.mnemonic != nullptr &&
                std::string_view(e.mnemonic) == "NoteParam" && e.operandBytes >= 1 &&
                (e.raw[0] & 15) == 0) {
                ++velocityZero;
            }
        }
    }
    check(notes >= expectedMinNotes, label + ": the bridged song carries its notes (" +
                                        std::to_string(notes) + ")");
    check(unprogrammed == 0, "every bridged note follows a program (" +
                                 std::to_string(unprogrammed) + " before any program)");
    check(volumeZero == 0, "no bridged volume cell is zero (" + std::to_string(volumeZero) +
                               " written 0 by the master x track product)");
    check(expressionZero == 0, "no bridged expression cell is zero (" + std::to_string(expressionZero) +
                                   " notes silenced by the velocity ladder)");
    // The source DOES ask for the quietest ladder step on some note params (velIndex 0); that is the
    // driver's own value (hardware volume table $19 -> /2 = 12 here), not a drop, so it is counted
    // and printed rather than treated as a defect.
    std::printf("  info notes under a velIndex-0 note param: %zu (expression 12/127 = the hardware's "
                "quietest step, not silence)\n", velocityZero);
    (void)velocityNotes;
}

void auditVolume(const std::string& romA1, const std::string& romSmw) {
    std::printf("\n[7] VOLUME — velocity and volume cells are never silently zeroed\n");
    Loaded a1;
    std::string error;
    if (loadSong(romA1, false, 3, &a1, &error)) {
        auditVolumeOne(a1, "ActRaiser 04 Fillmoa", 1000);
    } else {
        std::printf("  info ActRaiser volume fixture unavailable (%s)\n", error.c_str());
    }
    Loaded smw;
    if (loadSong(romSmw, false, 4, &smw, &error)) {
        auditVolumeOne(smw, "SMW 05 Vanilla Dome", 200);
    } else {
        std::printf("  info SMW volume fixture unavailable (%s)\n", error.c_str());
    }
}

// ---------------------------------------------------------------------------------------------
// 3b. TUNING — the N-SPC `$F4` byte is 1/256 SEMITONE, not the model's 0xD8 unit.
// ---------------------------------------------------------------------------------------------
void auditTuning(const std::string& romA1) {
    std::printf("\n[3b] TUNING — $F4's unit (the user's \"detune in Sky Palast is far too deep\")\n");
    // Sky Palast (ActRaiser 1, ROM song 1) carries `$F4 0A` on one track: +3.91 CENTS on hardware
    // (VGMTrans NinSnesSeq.cpp EVENT_TUNING: addFineTuning((newTuning/256)*100) cents). The model's
    // 0xD8 is FF7's tuning command whose documented unit is 1/128 octave = 9.375 cents per step, so
    // the bridged value must be the NEAREST step (0 here) — never the raw byte 0x0A, which the old
    // bridge passed through and the Player then played as +93.75 cents: 24x too deep.
    Loaded sky;
    std::string error;
    if (!loadSong(romA1, false, 1, &sky, &error)) {
        std::printf("  info Sky Palast could not be loaded (%s); the tuning pin is skipped\n",
                    error.c_str());
        return;
    }
    std::size_t tuningEvents = 0;
    long units = 0;
    for (const auto& track : sky.sequence.tracks) {
        for (const auto& event : track.events) {
            if (event.category != Category::Control || event.opcode != 0xD8) continue;
            ++tuningEvents;
            units = static_cast<int>(static_cast<std::int8_t>(event.raw[0]));
        }
    }
    check(tuningEvents == 1, "Sky Palast's $F4 bridges as exactly one 0xD8 tuning event");
    check(units == 0, "the raw $F4 0A byte is RESCALED to the model step (" + std::to_string(units) +
                          "), not passed through as the raw +10 (which played 24x too deep)");
    bool tallied = false;
    for (const std::string& line : sky.bridgeTally) {
        if (line.find("tuning byte was rescaled") != std::string::npos) tallied = true;
    }
    check(tallied, "the rescale is counted in the bridge tally");
}

// ---------------------------------------------------------------------------------------------
// 4. TEMPO — the law, the transport, and the hardware's own onset spacing.
// ---------------------------------------------------------------------------------------------
void auditTempo(const Loaded& opening, const Loaded& smw) {
    std::printf("\n[4] TEMPO — the $E7/$E2 law and the transport\n");
    // N-SPC: BPM = 625 * operand / 256 at 48 PPQN (VGMTrans NinSnesSeq::getTempoInBPM). The model's
    // own law is period = round(bpm / kBpmPerPeriod); check the round trip on the fixture's operand.
    const std::uint16_t period = akseq::codec::snes::ninSpcTempoPeriodFor(49);
    const double bpm = static_cast<double>(period) * 0.0046511628;
    check(near(bpm, 119.63, 0.05), "operand 49 -> 119.63 BPM (hardware law 625*49/256) through the "
                                   "model's period (" + std::to_string(bpm) + ")");
    // THE PLAYER'S TRANSPORT IS THE HARDWARE'S TEMPO: the aligned Opening capture (tick 10.449 ms,
    // 734 notes) and SMW Title's 626 hardware onsets (best-fit tick 8.32 ms = 150.2 BPM) both agree
    // with the transport, not with the old --report scan (114.53 BPM on SMW).
    akseq::play::Player player(smw.sequence, playerOptionsFor(smw));
    const double transportBpm = player.bpmAtTick(0);
    check(transportBpm > 140.0 && transportBpm < 155.0,
          "SMW Title's transport tempo is the hardware's (" + std::to_string(transportBpm) +
              " BPM; hardware onset fit 150.2 BPM)");
    akseq::play::Player openingPlayer(opening.sequence, playerOptionsFor(opening));
    check(near(openingPlayer.bpmAtTick(0), 119.63, 0.1), "Opening's transport is 119.63 BPM");
}

// ---------------------------------------------------------------------------------------------
// 5. LOOP / MARKERS — the loop pair must sit on material, and the Player must find the region.
// ---------------------------------------------------------------------------------------------
// ---------------------------------------------------------------------------------------------
// 4b. SFX TEMPO — the gated `$E7` and the driver's fixed timer rate.
// ---------------------------------------------------------------------------------------------
void auditSfxTempo(const std::string& romA1) {
    namespace snes = akseq::codec::snes;
    std::printf("\n[4b] SFX TEMPO — the gated $E7 and the driver's fixed tick\n");
    Loaded normal;
    std::string error;
    if (!loadSong(romA1, /*isEffect=*/true, 1, &normal, &error)) {
        std::printf("  info SFX fixture unavailable (%s); the music tempo law above still pins "
                    "the converter\n",
                    error.c_str());
        return;
    }
    // THE HARDWARE'S SFX PATH DOES NOT READ THE STREAM'S TEMPO: the ActRaiser `$E7` handler is
    // SFX-gated (returns without writing the music tempo cell `$52/$53`), and the effect loop is
    // advanced by its own SFX tick (MEASURED live while playing: median 7.96 ms/unit = ~157.04 BPM at
// 48 PPQN; the light-scene accumulator read 8.60 ms and the old derivation 8.5 ms). All 39
    // ActRaiser effects carry the composer default `$E7 34` (= 126.95 BPM). Honouring it — what
    // every bridge caller does by default — is the user's "sound effects tempo seems slow".
    {
        akseq::play::Player player(normal.sequence, playerOptionsFor(normal));
        check(near(player.bpmAtTick(0), 126.95, 0.5),
              "the source-faithful effect plays its stream's $E7 34 (126.95 BPM) — the "
              "behaviour the effect route must override");
    }
    Loaded fixed;
    if (!loadSong(romA1, /*isEffect=*/true, 1, &fixed, &error,
                  snes::ninSpcSfxFixedTempoPeriod())) {
        check(false, std::string("the fixed-rate effect bridges: ") + error);
        return;
    }
    // The option replaces the tempo stream with ONE head period: the driver's fixed rate.
    std::size_t bridgedTempoEvents = 0;
    for (const auto& track : fixed.sequence.tracks) {
        for (const Event& e : track.events) {
            if (e.opcode == 0xE8) ++bridgedTempoEvents;
        }
    }
    check(bridgedTempoEvents == 1,
          "the fixed-rate bridge emits ONE tempo event (the driver's rate), not the stream's");
    check(hasTally(fixed, "sound-effect tempo:"),
          "the bridge states that the effect's $E7 is SFX-gated and reports the rate it used");
    akseq::play::Player player(fixed.sequence, playerOptionsFor(fixed));
    check(near(player.bpmAtTick(0), 157.04, 0.3),
          "the effect's transport is the live-gameplay median SFX tick (7.96 ms/unit, ~157.04 "
          "BPM), not the ignored stream tempo 126.95");
    // And the stream's Tempo events are counted as suppressed, never silently dropped.
    check(hasTally(fixed, "Tempo event(s) are the composer default"),
          "the suppressed source tempo event(s) are counted in the tally");
}

// ---------------------------------------------------------------------------------------------
// 5. LOOP / MARKERS — the loop pair must sit on material, and the Player must find the region.
// ---------------------------------------------------------------------------------------------
void auditLoop(const Loaded& opening, const Loaded& smw) {
    std::printf("\n[5] LOOP — the 0xC8/0xC9 pair and the Player's loop region\n");
    std::size_t tracksWithPair = 0;
    std::size_t badPairs = 0;
    for (std::size_t t = 0; t < opening.sequence.tracks.size(); ++t) {
        const Track& track = opening.sequence.tracks[t];
        bool hasStart = false;
        bool hasEnd = false;
        std::int32_t startTick = 0;
        for (const Event& e : track.events) {
            if (e.opcode == 0xC8) {
                hasStart = true;
                startTick = e.tick;
            }
            if (e.opcode == 0xC9) hasEnd = true;
        }
        if (!hasStart && !hasEnd) continue;
        ++tracksWithPair;
        // THE PAIR MUST SIT BEYOND NO MATERIAL: the loop start has to be at or before the track's
        // last tick, or loopPoint points past the end and the region resolves to nothing.
        const std::int32_t lastTick = track.events.empty() ? 0 : track.events.back().tick;
        if (!hasStart || !hasEnd || startTick > lastTick || track.loopPoint == 0 ||
            track.loopPoint >= track.events.size() || track.loopEnd >= track.events.size()) {
            ++badPairs;
        }
    }
    check(tracksWithPair > 0 && badPairs == 0,
          "every bridged loop pair sits on real material and indexes in range (" +
              std::to_string(tracksWithPair) + " track(s))");
    akseq::play::Player player(opening.sequence, playerOptionsFor(opening));
    check(player.hasLoop(), "the Player resolves Opening's loop region");
    // The hardware's playlist jump resumes at the section that starts at tick 96 in the model.
    check(player.loopStartTick() == 96,
          "the loop starts at tick 96 as the playlist jump does (" +
              std::to_string(player.loopStartTick()) + ")");
    // SMW's playlist loop start (23940) lies beyond some tracks' material (track 0 ends at 7544):
    // those tracks must take NO pair, which is what keeps the marker lane honest.
    std::size_t smwBad = 0;
    for (const Track& track : smw.sequence.tracks) {
        for (const Event& e : track.events) {
            if (e.opcode != 0xC8) continue;
            const std::int32_t lastTick = track.events.empty() ? 0 : track.events.back().tick;
            if (e.tick > lastTick) ++smwBad;
        }
    }
    check(smwBad == 0, "SMW Title's loop markers are never placed past their track's material");
    // MARKERS ARE THE DOCUMENT'S (nspc-decode fills Sequence::markers from the playlist jump); this
    // gate asserts the bridged PLAYBACK side, which is what the markers lane and transport use.
}

// ---------------------------------------------------------------------------------------------
// 8. PERCUSSION BASE + PITCH — the ROM route starts from ARAM the driver has not run yet, so the
//    percussion base must come from the song's own $FA; and the drum key is the driver's 0x24
//    pitch class, not 60+slot. The user's "drums playing a trumpet" (ROM route) and "the crash
//    plays an octave too high" (SPC route), both measured 2026-10-25.
// ---------------------------------------------------------------------------------------------
void auditActrPercussionBase(const std::string& romA1, const std::string& openingSpc) {
    std::printf("\n[8] PERCUSSION BASE + KEY — the song's $FA and the driver's 0x24 pitch class\n");
    Loaded rom;
    std::string error;
    if (!loadSong(romA1, false, 0, &rom, &error)) {
        std::printf("  info ActRaiser Opening (ROM) unavailable (%s)\n", error.c_str());
        return;
    }
    Loaded snap;
    if (!loadSong(openingSpc, false, 0, &snap, &error)) {
        std::printf("  info ActRaiser Opening (.spc) unavailable (%s)\n", error.c_str());
        return;
    }
    // THE $FA BASE. The driver writes zp $5F from `$FA` (A1 $09EB-$09EF, music mode only); a
    // snapshot taken mid-song has it, a freshly assembled ROM image does not (it decodes before the
    // driver runs). Reading only ARAM made the ROM route use base 0, so slot+12 pointed at the
    // MELODIC rows: the user's trumpet on the drum channel. Opening's stream says `$FA 05`.
    check(rom.song.probe.percussionBase == 5,
          "the ROM route takes Opening's $FA 05 as the percussion base (was ARAM $5F = 0 -> melodic "
          "rows, the trumpet)");
    check(snap.song.probe.percussionBase == 5,
          "the snapshot route reads the same base from its own ARAM ($5F = 5)");
    std::size_t percEvents = 0;
    std::size_t badKeys = 0;
    std::size_t unmapped = 0;
    const auto& logicals = rom.song.logicalForByte;
    for (const Track& track : rom.song.sequence.tracks) {
        for (const Event& event : track.events) {
            if (event.category != Category::Note || event.mnemonic == nullptr ||
                std::string_view(event.mnemonic) != "Percussion") {
                continue;
            }
            ++percEvents;
            const int slot = static_cast<int>(event.opcode) -
                             static_cast<int>(rom.song.probe.percussionStatusMin);
            if (event.key != 48 + slot) ++badKeys;
            const std::size_t byte = static_cast<std::size_t>(event.opcode);
            if (byte >= logicals.size() || logicals[byte] < 0) ++unmapped;
        }
    }
    check(percEvents > 100, "Opening still carries its drum notes (" + std::to_string(percEvents) + ")");
    check(badKeys == 0, "every drum note is at the driver's pitch class 48+slot (was 60+slot: the "
                        "crash an octave high; " + std::to_string(badKeys) + " wrong)");
    check(unmapped == 0, "every drum note resolves to an instrument row through the $FA base (" +
                             std::to_string(unmapped) + " fell back to a melodic row)");
    check(rom.song.logicalForByte[0xCA] == snap.song.logicalForByte[0xCA] &&
              rom.song.logicalForByte[0xCB] == snap.song.logicalForByte[0xCB],
          "the ROM and snapshot routes map drum slots to the same instrument rows ($CA->row " +
              std::to_string(rom.song.logicalForByte[0xCA]) + ", $CB->row " +
              std::to_string(rom.song.logicalForByte[0xCB]) + ")");
    check(hasTally(rom, "percussion note(s) mapped to kit programs"),
          "the bridge reports the drum kit programs it emitted");
}

// ---------------------------------------------------------------------------------------------
// 9. VOLUME FADES — the user's ActRaiser 2 "loud to quiet when it should be quiet to loud".
// ---------------------------------------------------------------------------------------------
void auditVolumeFades(const std::string& romA2) {
    std::printf("\n[9] VOLUME FADES — the ramp runs from the channel's current value\n");
    Loaded overworld;
    std::string error;
    if (!loadSong(romA2, false, 1, &overworld, &error)) {
        std::printf("  info ActRaiser 2 Overworld unavailable (%s)\n", error.c_str());
        return;
    }
    // THE SCORE: `$ED 32` (channel volume 50), then `$EE FF 8C` = length 255, target $8C/2 = 70 —
    // a FADE-IN from 50 to 70. The old bridge wrote the target into the EXPRESSION cell at the
    // command tick, and the Player ramps expression from its current 127 down to the folded target:
    // loud -> quiet. The fix ramps the VOLUME cell from the channel's current value.
    std::size_t expressionFades = 0;
    std::vector<std::pair<std::int32_t, int>> ramp;  // (tick, model volume)
    for (const Track& track : overworld.sequence.tracks) {
        for (const Event& e : track.events) {
            if (e.opcode == 0xA9) ++expressionFades;
        }
    }
    for (const Event& e : overworld.sequence.tracks.front().events) {
        if (e.opcode == 0xA3 && e.tick > 0 && e.tick <= 255) {
            ramp.emplace_back(e.tick, static_cast<int>(e.raw[0]));
        }
    }
    check(expressionFades == 0, "no volume fade rides the expression cell any more (" +
                                    std::to_string(expressionFades) + " expression fades)");
    check(ramp.size() >= 2, "the opening fade is a stepped volume ramp (" +
                                std::to_string(ramp.size()) + " steps)");
    bool rising = !ramp.empty();
    for (std::size_t i = 1; i < ramp.size(); ++i) {
        if (ramp[i].second < ramp[i - 1].second) rising = false;
    }
    if (ramp.size() >= 2) rising = rising && ramp.back().second > ramp.front().second;
    check(rising, "the opening fade RISES (folded volume " +
                      (ramp.empty() ? std::string("?")
                                    : std::to_string(ramp.front().second) + " -> " +
                                          std::to_string(ramp.back().second)) +
                      "), i.e. quiet -> loud as the hardware does");
    check(hasTally(overworld, "a volume fade ramps the track's volume cell"),
          "the bridge states the ramp representation it chose");
}

// ---------------------------------------------------------------------------------------------
// 10. SUPER MARIO WORLD PERCUSSION — the user's "Star Road's hi-hat plays the glockenspiel".
//     SMW's driver indexes a 6-byte drum-record table (not the 5-byte melodic rows); the record
//     SRCN/ADSR are the drums. The hardware capture of Star Road's drum voice (Mesen, per-frame
//     S-DSP registers, scratch/nspc_audit2/diag/starrow_dsp.jsonl) shows exactly these records:
//     slot 1 -> SRCN 6 / ADSR $0E,$6A, gain $40; slot 2 -> SRCN 6 / $8C,$E0, gain $70.
// ---------------------------------------------------------------------------------------------
[[nodiscard]] std::optional<double> drumRowSemis(const Loaded& song, std::size_t slot);  // [11] below

void auditSmwPercussion(const std::string& smwDir) {
    std::printf("\n[10] SMW PERCUSSION — the drum records, not the melodic rows\n");
    Loaded star;
    std::string error;
    if (!loadSong(smwDir + "/09 Star Road.spc", false, 0, &star, &error)) {
        std::printf("  info Star Road fixture unavailable (%s)\n", error.c_str());
        return;
    }
    check(star.song.probe.percussionRecordAram == 0x5FA5,
          "the driver's percussion pointer names the drum-record table ($" +
              [](std::uint32_t v) {
                  char hex[8];
                  std::snprintf(hex, sizeof(hex), "%04X", v);
                  return std::string(hex);
              }(star.song.probe.percussionRecordAram) +
              "; the 6-byte records start there)");
    check(star.song.probe.dirEntryCount == 20, "the DIR's own entry count is 20 (" +
                                                   std::to_string(star.song.probe.dirEntryCount) +
                                                   ")");
    // THE MELODIC TABLE IS 19 ROWS; the rows past it are the record bytes and must be holes, not
    // invented instruments (their "SRCNs" looked legal, which is how they became wrong samples).
    check(!star.song.instruments[18].hole && star.song.instruments[19].hole &&
              star.song.instruments[20].hole,
          "the melodic table stops at 19 rows; the record bytes are holes (room 18 valid, 19/20 "
          "holes)");
    check(star.song.percussionRecords.size() == 10,
          "ten drum slots are considered (" + std::to_string(star.song.percussionRecords.size()) +
              ")");
    const auto& rec1 = star.song.percussionRecords[1];
    const auto& rec2 = star.song.percussionRecords[2];
    const auto attrs = [](const akseq::codec::snes::NinSpcSong::PercussionRecord& r) {
        char text[64];
        std::snprintf(text, sizeof(text), "SRCN %u ADSR %02X/%02X gain %02X", r.srcn, r.adsr1,
                      r.adsr2, r.gain);
        return std::string(text);
    };
    check(rec1.valid && rec1.srcn == 6 && rec1.adsr1 == 0x0E && rec1.adsr2 == 0x6A &&
              rec1.gain == 0x40,
          "slot 1's record is the hardware's hi-hat (" + attrs(rec1) +
              "; Mesen voice 3 shows exactly $06/$0E/$6A/$40)");
    check(rec2.valid && rec2.srcn == 6 && rec2.adsr1 == 0x8C && rec2.adsr2 == 0xE0 &&
              rec2.gain == 0x70,
          "slot 2's record is the hardware's other hi-hat (" + attrs(rec2) +
              "; Mesen voice 3 shows $06/$8C/$E0/$70)");
    check(!star.song.percussionRecords[9].valid,
          "slot 9 has no record (the table ends with $FF padding), so it stays unplayable");
    // PITCH: the record's own scale + low-byte note. Hardware (Mesen Star Road capture, drum voice):
    // record 1 = $0EA1 and record 2 = $0C4E, a 3.00-semitone gap: ($0EA1/$0C4E = 2^(3/12)).
    const auto rec1Semis = drumRowSemis(star, 1);
    const auto rec2Semis = drumRowSemis(star, 2);
    if (rec1Semis && rec2Semis) {
        check(near(*rec1Semis - *rec2Semis, 3.0, 0.5),
              "Star Road's two hi-hat records play 3.00 semitones apart (hardware $0EA1 vs $0C4E; " +
                  std::to_string(*rec1Semis - *rec2Semis).substr(0, 5) + ")");
    }
    // THE BANK: nine drum rows, one per valid record — and the bridge's drum notes resolve to them.
    std::size_t drumRows = 0;
    for (const auto& name : star.bank->articulationNames) {
        if (name.rfind("Drum ", 0) == 0) ++drumRows;
    }
    check(drumRows == 9, "the bank carries nine drum rows, one per valid record (" +
                             std::to_string(drumRows) + ")");
    check(hasTally(star, "percussion note(s) mapped to kit programs"),
          "the bridge reports the drum kit programs it emitted");
    // THE SECOND FIXTURE SHARES THE SAME TABLE (resident upload): a regression to a per-song
    // hardcoded base would show up here.
    Loaded vanilla;
    if (loadSong(smwDir + "/05 Vanilla Dome.spc", false, 0, &vanilla, &error)) {
        check(vanilla.song.probe.percussionRecordAram == 0x5FA5 &&
                  vanilla.song.percussionRecords.size() == star.song.percussionRecords.size(),
              "Vanilla Dome finds the same resident drum-record table");
    }
}

// The pitch a drum row actually plays at, in semitones relative to unity (the rendered-rate exponent
// at its own drum note key); the same stored-rate shift applies to every row, so DIFFERENCES between
// two rows are the hardware's pitch-register ratio exactly.
[[nodiscard]] std::optional<double> drumRowSemis(const Loaded& song, std::size_t slot) {
    namespace snes = akseq::codec::snes;
    if (song.bank == nullptr || slot >= song.song.slotToArticulation.size()) return std::nullopt;
    const std::int32_t row = song.song.slotToArticulation[slot];
    if (row < 0 || static_cast<std::size_t>(row) >= song.bank->articulations.size()) {
        return std::nullopt;
    }
    const auto& art = song.bank->articulations[static_cast<std::size_t>(row)];
    const int baseKey = song.song.probe.profile == snes::NinSpcProfile::Earlier ? 36 : 48;
    // The row's unity key also folds in the transcoded sample's stored-rate shift (the bank's
    // 44.1 kHz register rate against the S-DSP's 32 kHz sample rate). Subtract it so the reported
    // number is the DRIVER's pitch-register ratio alone: two rows with different stored rates
    // otherwise compare like different chips.
    double storedShift = 0.0;
    if (art.storedRateHz > 0) {
        storedShift = 12.0 * std::log2(static_cast<double>(art.storedRateHz) / 44100.0);
    }
    return static_cast<double>(baseKey + static_cast<int>(slot) - art.unityKey) +
           static_cast<double>(art.fineTuneCents) / 100.0 - storedShift;
}

// ---------------------------------------------------------------------------------------------
// 11. THE CRASH CYMBAL'S PITCH (ActRaiser Opening) — the user's "chipsynth says pitch 06A9".
//     Hardware: the S-DSP PITCH register for the drum rows, from the same Mesen Opening capture:
//     percussion slot 0 (instrument row 17, pitch word $0330) = $06A9; slot 1 (row 18, $07A8) =
//     $1000. P = ((pitchWord * $0217) >> 8) mod $4000, which is the driver's own scale arithmetic.
// ---------------------------------------------------------------------------------------------
void auditActrDrumPitch(const Loaded& opening, const Loaded& cart) {
    std::printf("\n[11] DRUM PITCH — the crash cymbal's $06A9 register\n");
    const auto slot0 = drumRowSemis(opening, 0);
    const auto slot1 = drumRowSemis(opening, 1);
    if (!slot0 || !slot1) {
        std::printf("  info Opening drum rows unavailable; the crash-pitch pin is skipped\n");
        return;
    }
    // TARGET: pitch register 0x06A9 for slot 0 and 0x1000 for slot 1. Both rows' P derive from their
    // instrument pitch words; the DIFFERENCE is independent of the sample-bank stored-rate shift.
    const double expectedDelta = 12.0 * std::log2(0x06A9 / 4096.0);  // -15.17 semitones
    check(near(*slot0 - *slot1, expectedDelta, 0.6),
          "Opening's crash row plays " + std::to_string(*slot0 - *slot1).substr(0, 6) +
              " semitones below the other drum (hardware P $06A9 vs $1000 = " +
              std::to_string(expectedDelta).substr(0, 6) + ")");
    // The $1000 row sits only the bank's own stored-rate shift (32 kHz sample against the model's
    // 44.1 kHz register rate = -5.47 semitones) away from its natural rate. The OLD natural-rate row
    // read 0 for both slots — which is exactly the crash tuning defect.
    check(*slot0 < -14.0 && *slot0 > -16.5,
          "the crash row's driver pitch is $06A9 (expected " +
              std::to_string(expectedDelta).substr(0, 6) + " semitones; reads " +
              std::to_string(*slot0).substr(0, 6) + ")");
    check(*slot1 < 1.0 && *slot1 > -1.0,
          "the $1000 drum row plays at its natural register (" +
              std::to_string(*slot1).substr(0, 5) + " semitones)");
    // BOTH ROUTES: the cartridge assembly uses the same bank builder, and the user listens to the ROM.
    const auto romSlot0 = drumRowSemis(cart, 0);
    const auto romSlot1 = drumRowSemis(cart, 1);
    if (romSlot0 && romSlot1) {
        check(near(*romSlot0 - *romSlot1, expectedDelta, 0.6),
              "the ROM route's crash row carries the same $06A9 pitch relation");
    }
}

// ---------------------------------------------------------------------------------------------
// The media: one song from each audited route + the sound-effect template.
// ---------------------------------------------------------------------------------------------
void auditSmwTrackAlignment(const Loaded& smw) {
    std::printf("\n[12] SMW TRACK ALIGNMENT — silent N-SPC sections keep exact note ticks\n");
    std::size_t totalNotes = 0;
    std::size_t mismatched = 0;
    for (std::size_t t = 0; t < smw.song.sequence.tracks.size() && t < smw.sequence.tracks.size(); ++t) {
        std::vector<std::int32_t> srcTicks;
        for (const Event& e : smw.song.sequence.tracks[t].events) {
            if (e.category == Category::Note) srcTicks.push_back(e.tick);
        }
        std::vector<std::int32_t> dstTicks;
        for (const Event& e : smw.sequence.tracks[t].events) {
            if (e.category == Category::Note) dstTicks.push_back(e.tick);
        }
        totalNotes += srcTicks.size();
        const std::size_t n = std::min(srcTicks.size(), dstTicks.size());
        if (srcTicks.size() != dstTicks.size()) {
            mismatched += srcTicks.size() > dstTicks.size()
                              ? srcTicks.size() - dstTicks.size()
                              : dstTicks.size() - srcTicks.size();
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (srcTicks[i] != dstTicks[i]) ++mismatched;
        }
    }
    check(mismatched == 0 && totalNotes == 662,
          "every SMW Title bridged note keeps its decoded tick (" +
              std::to_string(totalNotes) + " notes, " + std::to_string(mismatched) + " mismatch(es))");

    const auto noteTicksOf = [&](std::size_t trackIdx) {
        std::vector<std::int32_t> ticks;
        if (trackIdx < smw.sequence.tracks.size()) {
            for (const Event& e : smw.sequence.tracks[trackIdx].events) {
                if (e.category == Category::Note) ticks.push_back(e.tick);
            }
        }
        return ticks;
    };
    const auto t2 = noteTicksOf(2);
    check(!t2.empty() && t2.front() == 408,
          "SMW Title track 2 (ch3) first bridged note starts at tick 408 (got " +
              (t2.empty() ? std::string("none") : std::to_string(t2.front())) + ")");
    const auto t4 = noteTicksOf(4);
    bool t4ResumesAt4200 = false;
    for (std::int32_t tick : t4) {
        if (tick >= 4200) {
            t4ResumesAt4200 = true;
            break;
        }
    }
    check(t4ResumesAt4200, "SMW Title track 4 (ch5) resumes at tick >= 4200");
    const std::vector<std::int32_t> expectedT6{1152, 1248, 1344, 1440, 1536, 1632, 1728};
    const auto t6 = noteTicksOf(6);
    check(t6 == expectedT6,
          "SMW Title track 6 (ch7) bridged notes sit at 1152..1728 (got " +
              std::to_string(t6.size()) + " note(s), first=" +
              (t6.empty() ? std::string("none") : std::to_string(t6.front())) + ")");
}

void auditSongs() {
    const std::string romA1 = std::string(AKSEQ_ACTRAISER_DIR) + "/1/ActRaiser (USA).sfc";
    const std::string romSmw = AKSEQ_SMW_ROM;
    const std::string openingSpc = std::string(AKSEQ_ACTRAISER_DIR) + "/1/01 Opening.spc";
    Loaded opening;
    Loaded smw;
    std::string error;
    std::printf("N-SPC conversion audit (bridge / bank / Player)\n");
    if (!loadSong(openingSpc, false, 0, &opening, &error)) {
        std::printf("skip: %s\n", error.c_str());
        std::exit(3);
    }
    if (!loadSong(romSmw, false, 6, &smw, &error)) {
        std::printf("skip: %s\n", error.c_str());
        std::exit(3);
    }
    std::printf("Opening: %zu track(s), %zu note(s), %zu bank row(s) — %s\n",
                opening.sequence.tracks.size(), countNotes(opening.sequence),
                opening.bank != nullptr ? opening.bank->articulations.size() : 0,
                opening.bankDetail.c_str());
    std::printf("SMW Title: %zu track(s), %zu note(s)\n", smw.sequence.tracks.size(),
                countNotes(smw.sequence));
    // THE CARTRIDGE ROUTE, loaded before the echo checks so the same assertion covers both routes
    // (the user reported "echoes not playing when ROMs are loaded").
    Loaded cart;
    if (!loadSong(romA1, false, 0, &cart, &error)) {
        std::printf("skip: %s\n", error.c_str());
        std::exit(3);
    }
    auditStaccato(opening);
    auditReverbLane(opening);
    auditEcho(opening);
    auditEchoAudible(opening, cart);
    auditActrDrumPitch(opening, cart);
    auditPitch(opening);
    auditTuning(romA1);
    auditPercussion(romA1, romSmw);
    auditActrPercussionBase(romA1, std::string(AKSEQ_ACTRAISER_DIR) + "/1/01 Opening.spc");
    auditVolume(romA1, romSmw);
    auditVolumeFades(std::string(AKSEQ_ACTRAISER_DIR) + "/2/ActRaiser 2 (USA).sfc");
    auditSmwPercussion(AKSEQ_SMW_DIR);
    auditTempo(opening, smw);
    auditSfxTempo(romA1);
    auditLoop(opening, smw);
    auditSmwTrackAlignment(smw);
    // The ActRaiser CTX fixtures exist too (the cartridge's own song), so a ROM-only build still
    // exercises the assembly path: both routes must agree on the melodic bank.
    check(countNotes(cart.sequence) == countNotes(opening.sequence),
          "the ROM route and the .spc fixture decode the same note count (" +
              std::to_string(countNotes(cart.sequence)) + ")");
}

int emitOracleSpc(const std::string& dir) {
    namespace snes = akseq::codec::snes;
    struct Emit {
        const char* file;
        const char* rom;
        int index;
        bool effect;
        int game;
    };
    const std::string romA1 = std::string(AKSEQ_ACTRAISER_DIR) + "/1/ActRaiser (USA).sfc";
    const std::string romSmw = AKSEQ_SMW_ROM;
    const Emit emits[] = {
        {"actr_opening_oracle.spc", romA1.c_str(), 0, false, 1},
        {"smw_title_oracle.spc", romSmw.c_str(), 6, false, 3},
        {"actr_sfx01_oracle.spc", romA1.c_str(), 1, true, 1},
    };
    int written = 0;
    for (const Emit& e : emits) {
        const std::vector<std::uint8_t> rom = readFile(e.rom);
        if (rom.empty()) {
            std::printf("emit: SKIP %s (fixture absent)\n", e.rom);
            continue;
        }
        const snes::NinSpcCartProbe probe = snes::probeNinSpcCart(rom);
        if (static_cast<int>(probe.game) != e.game) {
            std::printf("emit: SKIP %s (cartridge is not the expected game)\n", e.rom);
            continue;
        }
        auto built = e.effect ? snes::buildNinSpcCartSfxSpc(rom, probe, e.index)
                              : snes::buildNinSpcCartSongSpc(rom, probe, e.index);
        if (!built.ok()) {
            std::printf("emit: FAIL %s: %s\n", e.file, built.error.detail.c_str());
            continue;
        }
        const std::string path = dir + "/" + e.file;
        if (!writeFile(path, built.value)) {
            std::printf("emit: FAIL could not write %s\n", path.c_str());
            continue;
        }
        auto decoded = snes::decodeNinSpcSpc(built.value);
        if (!decoded.ok()) {
            std::printf("emit: FAIL %s does not decode: %s\n", e.file, decoded.error.detail.c_str());
            continue;
        }
        std::size_t notes = 0;
        for (const auto& track : decoded.value.sequence.tracks) {
            for (const auto& event : track.events) {
                if (event.category == Category::Note) ++notes;
            }
        }
        std::printf("emit: %s (%zu bytes, %zu note(s))\n", path.c_str(), built.value.size(), notes);
        ++written;
    }
    return written > 0 ? 0 : 3;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "--emit-oracle-spc") == 0) {
        return emitOracleSpc(argv[2]);
    }
    auditSongs();
    if (gFailures != 0) {
        std::printf("\nFAILED: %d check(s)\n", gFailures);
        return 1;
    }
    std::printf("\nPASS\n");
    return 0;
}
