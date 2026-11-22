// Reading an iNES ROM — see nes_rom.h for what is identified and why by signature.

#include "akseq/codec/nes/nes_rom.h"

#include "akseq/codec/nes/nes_bank.h"
#include "akseq/codec/nes/nes_drivers.h"
#include "akseq/codec/nes/nes_ff1.h"
#include "akseq/codec/nes/nes_ff2.h"
#include "akseq/codec/nes/nes_ff3.h"
#include "akseq/codec/nes/nes_hub.h"

#include <algorithm>
#include <array>

namespace akseq::codec::nes {
namespace {

constexpr std::size_t kINesHeaderSize = 16;

// The signatures the three games' drivers cannot hide (docs/36-38; the same ones the validators
// use against real images).
constexpr std::uint8_t kFf1PointerFingerprint[16] = {0xC0, 0x80, 0xBD, 0x81, 0xBC, 0x82, 0x00, 0x00,
                                                     0xC1, 0x82, 0x0B, 0x83, 0x57, 0x83, 0x00, 0x00};
constexpr std::uint8_t kFf1EnvPatterns[16] = {0x0F, 0x0F, 0x0E, 0x0E, 0x0D, 0x0D, 0x0C, 0x0C,
                                              0x0B, 0x0B, 0x0A, 0x0A, 0x09, 0x09, 0x08, 0x08};
constexpr std::uint8_t kFf2Durations[16] = {0x60, 0x48, 0x30, 0x24, 0x20, 0x18, 0x12, 0x10,
                                            0x0C, 0x09, 0x08, 0x06, 0x04, 0x03, 0x02, 0x01};
// FF3's frequency table's first eight words: octave 0 C is $06AB (docs/38 §2.2).
constexpr std::uint8_t kFf3Frequencies[8] = {0xAB, 0x06, 0x4D, 0x06, 0xF3, 0x05, 0x9D, 0x05};

bool matches(std::span<const std::uint8_t> rom, std::size_t at, const std::uint8_t* bytes,
             std::size_t length) noexcept {
  if (at + length > rom.size()) return false;
  for (std::size_t i = 0; i < length; ++i) {
    if (rom[at + i] != bytes[i]) return false;
  }
  return true;
}

// The bank image a game's tables live in, as a span whose index 0 is the bank's window base.
std::span<const std::uint8_t> bankImage(std::span<const std::uint8_t> rom,
                                        std::uint32_t bankFileOffset) noexcept {
  if (bankFileOffset >= rom.size()) return {};
  const std::size_t available = rom.size() - bankFileOffset;
  return rom.subspan(bankFileOffset, std::min<std::size_t>(available, 0x4000));
}

std::uint16_t readWord(std::span<const std::uint8_t> bank, std::size_t offset) noexcept {
  if (offset + 1 >= bank.size()) return 0xFFFF;
  return static_cast<std::uint16_t>(bank[offset] | (bank[offset + 1] << 8));
}

}  // namespace

INesHeader parseINesHeader(std::span<const std::uint8_t> rom) noexcept {
  INesHeader header;
  if (rom.size() < kINesHeaderSize || rom[0] != 'N' || rom[1] != 'E' || rom[2] != 'S' ||
      rom[3] != 0x1A) {
    header.detail = "not an iNES image (the magic is missing)";
    return header;
  }
  header.valid = true;
  header.prgBanks16k = rom[4];
  header.chrBanks8k = rom[5];
  header.mapper = static_cast<int>((rom[6] >> 4) | (rom[7] & 0xF0));
  header.hasTrainer = (rom[6] & 0x04) != 0;
  header.detail = std::to_string(header.prgBanks16k) + " x 16 KB PRG, mapper " +
                  std::to_string(header.mapper);
  return header;
}

const char* nesGameId(NesGame game) noexcept {
  switch (game) {
    case NesGame::Ff1: return "ff1";
    case NesGame::Ff2: return "ff2";
    case NesGame::Ff3: return "ff3";
    case NesGame::Unknown: break;
  }
  return "unknown";
}

NesRomProbe probeNesRom(std::span<const std::uint8_t> rom) {
  NesRomProbe probe;
  probe.header = parseINesHeader(rom);
  if (!probe.header.valid) {
    probe.detail = probe.header.detail;
    return probe;
  }

  // FF1 and FF2 share bank $0D and even the same ROM offset for it, so the signatures inside the
  // bank are what tell them apart.
  const std::uint32_t bank0d = kNesDrivers[0].engineBankRomOffset;  // $34010 for both
  const auto bank = bankImage(rom, bank0d);
  if (!bank.empty()) {
    if (matches(bank, 0x0000, kFf1PointerFingerprint, sizeof(kFf1PointerFingerprint)) &&
        matches(bank, 0xB3C9 - 0x8000, kFf1EnvPatterns, sizeof(kFf1EnvPatterns))) {
      probe.game = NesGame::Ff1;
      probe.engineBankFileOffset = bank0d;
      probe.songCount = kNesDrivers[0].trackTableEntries;
      probe.detail = "FF1's pointer table and envelope patterns are both present in bank $0D";
      return probe;
    }
    if (matches(bank, 0x9CFD - 0x8000, kFf2Durations, sizeof(kFf2Durations))) {
      probe.game = NesGame::Ff2;
      probe.engineBankFileOffset = bank0d;
      probe.songCount = kNesDrivers[1].trackTableEntries;
      probe.detail = "FF2's duration table is present in bank $0D";
      return probe;
    }
  }

  // FF3's engine bank is $36, whose file base the registry carries.
  const std::uint32_t bank36 = kNesDrivers[2].engineBankRomOffset;
  const auto ff3Bank = bankImage(rom, bank36);
  if (!ff3Bank.empty() &&
      matches(ff3Bank, 0x872D - 0x8000, kFf3Frequencies, sizeof(kFf3Frequencies))) {
    probe.game = NesGame::Ff3;
    probe.engineBankFileOffset = bank36;
    probe.songCount = kNesFf3TrackCount;
    probe.detail = "FF3's frequency table is present in bank $36";
    return probe;
  }

  probe.detail = "an iNES image, but not one of the three Final Fantasy engines";
  return probe;
}

NesRomSong decodeNesRomSong(std::span<const std::uint8_t> rom, int songNumber,
                            const NesTargetOptions& options) {
  NesRomSong out;
  const NesRomProbe probe = probeNesRom(rom);
  out.game = probe.game;
  out.songNumber = songNumber;
  out.detail = probe.detail;
  if (probe.game == NesGame::Unknown) {
    out.error = probe.detail;
    return out;
  }
  if (songNumber < 0 || songNumber >= probe.songCount) {
    out.error = "song " + std::to_string(songNumber) + " is outside this game's 0.." +
                std::to_string(probe.songCount - 1);
    return out;
  }

  Result<Ff1Song> ff1;
  Result<Ff2Song> ff2;
  Result<Ff3Song> ff3;

  if (probe.game == NesGame::Ff1) {
    const auto bank = bankImage(rom, probe.engineBankFileOffset);
    if (bank.size() < 0x4000) {
      out.error = "FF1's bank $0D is truncated in this image";
      return out;
    }
    const std::size_t entry = static_cast<std::size_t>(songNumber) * 8;
    std::array<std::uint16_t, kFf1ChannelCount> offsets = {readWord(bank, entry),
                                                           readWord(bank, entry + 2),
                                                           readWord(bank, entry + 4)};
    ff1 = decodeFf1Song(bank, offsets, static_cast<std::uint8_t>(songNumber + 1));
    if (!ff1.ok()) {
      out.error = ff1.error.detail;
      return out;
    }
    const NesHubSong hub = ff1ToHub(*ff1);
    out.hubTally = hub.tally;
    NesTargetSong target = nesToAkao(hub.sequence, {}, options);
    out.targetTally = target.tally;
    out.sequence = std::move(target.sequence);
    out.ok = true;
    return out;
  }

  if (probe.game == NesGame::Ff2) {
    const auto bank = bankImage(rom, probe.engineBankFileOffset);
    if (bank.size() < 0x4000) {
      out.error = "FF2's bank $0D is truncated in this image";
      return out;
    }
    ff2 = decodeFf2Song(bank, static_cast<std::uint8_t>(songNumber));
    if (!ff2.ok()) {
      out.error = ff2.error.detail;
      return out;
    }
    // THE DECODER'S OWN COUNTS, ON REQUEST. Two rounds went to walker hypotheses that the LANDED
    // sequence's counts could never distinguish from a landing-side loss, so the layers must be
    // comparable: `AKSEQ_NES_TRACE=1` prints what `decodeFf2Track` found per channel, which is exactly
    // what `scratch/nes/validate_ff2_nsf.py`'s independent walk measures on the same bytes. Song 19's
    // reference is 506/776/646 notes: if these match, the defect is in the landing; if not, it is here.
    // `_dupenv_s` rather than `std::getenv`: the CRT deprecates the latter (C4996), and this tree holds
    // a zero-WARNING bar, not merely a zero-error one.
#ifdef _WIN32
    char* traceValue = nullptr;
    std::size_t traceSize = 0;
    _dupenv_s(&traceValue, &traceSize, "AKSEQ_NES_TRACE");
    const bool traceDecode = traceValue != nullptr;
    std::free(traceValue);
#else
    const bool traceDecode = std::getenv("AKSEQ_NES_TRACE") != nullptr;
#endif
    if (traceDecode) {
      std::fprintf(stderr, "ff2 decode: song %d ->", static_cast<int>(songNumber));
      for (const auto& track : ff2->tracks) {
        // NOTES AND SOURCE TICKS TOGETHER, because the ratio between them is what decides whether the
        // landing faithfully collapsed the walker's unrolled passes. If the landing's tick total stays
        // near the decoder's while its note count falls to ~40%, content is being dropped INSIDE the
        // same span — which is the "jumbled" signature. If both fall by the same factor, the landing is
        // simply representing the passes as loop edges, as the hub contract says it should.
        int sourceTicks = 0;
        for (const auto& note : track.notes) sourceTicks += note.lengthTicks;
        // AND THE CYCLE, because the player loops on ONE window for every track. Whether that window can
        // represent the song is decided by these numbers: FF2 Chocobo's three channels close their endless
        // cycles at 270, 24 and 36 ticks — three different rates, which one window cannot express. Printed
        // here so the defect and any fix for it are measured in the application rather than in a script.
        std::fprintf(stderr, " %zu/%d(cycle@%d%s%s)", track.notes.size(), sourceTicks,
                     track.loopTick, track.loopsForever ? ",endless" : "",
                     track.loopDest != 0 ? "" : "");
      }
      std::fprintf(stderr, "\n");
      const NesHubSong probeHub = ff2ToHub(*ff2);
      // THE LANDED WINDOW, per track: the ticks the model's own LoopStart/LoopUntil sit at. Compare the
      // set of them with the cycles above — one window for all tracks is what the player wraps at.
      for (std::size_t t = 0; t < probeHub.sequence.tracks.size(); ++t) {
        std::int32_t start = -1;
        std::int32_t end = -1;
        for (const auto& e : probeHub.sequence.tracks[t].events) {
          if (e.mnemonic == nullptr) continue;
          const std::string_view name(e.mnemonic);
          if (name == "LoopStart") start = e.tick;
          if (name == "LoopUntil") end = e.tick;
        }
        std::fprintf(stderr, "  hub track %zu: window %d..%d, endTick %d\n", t + 1, start, end,
                     probeHub.sequence.tracks[t].endTick);
      }
      std::fprintf(stderr,
                   "ff2 hub: notes=%d rests=%d ties=%d volume=%d octave=%d loops=%d infin=%d losses=%zu\n",
                   probeHub.tally.notes, probeHub.tally.rests, probeHub.tally.tiesFolded,
                   probeHub.tally.volumeChanges, probeHub.tally.octaveChanges,
                   probeHub.tally.countableLoops, probeHub.tally.infiniteLoops,
                   probeHub.tally.losses.size());
      for (const std::string& loss : probeHub.tally.losses) {
        std::fprintf(stderr, "  loss: %s\n", loss.c_str());
      }
    }
    const NesHubSong hub = ff2ToHub(*ff2);
    out.hubTally = hub.tally;
    NesTargetSong target = nesToAkao(hub.sequence, {}, options);
    out.targetTally = target.tally;
    out.sequence = std::move(target.sequence);
    out.ok = true;
    return out;
  }

  // FF3: find which of the five segment tables holds this song, read its header from THAT bank,
  // then decode the five channel streams out of the same bank (the header's words are bank-relative,
  // docs/38 §1.1).
  int remaining = songNumber;
  const NesFf3TrackTable* segment = nullptr;
  for (const NesFf3TrackTable& table : kNesFf3TrackTables) {
    if (remaining < table.entries) {
      segment = &table;
      break;
    }
    remaining -= table.entries;
  }
  if (segment == nullptr) {
    out.error = "FF3's segment tables do not cover this song";
    return out;
  }
  const std::uint32_t bankFileOffset = segment->bankRomOffset;
  const auto bank = bankImage(rom, bankFileOffset);
  if (bank.size() < 0x2000) {
    out.error = "FF3's music bank is truncated in this image";
    return out;
  }
  const std::size_t tableIndex = static_cast<std::size_t>(remaining);
  const std::size_t tableOffset = segment->tableAddress & 0x1FFF;
  const std::uint16_t headerAddress = readWord(bank, tableOffset + tableIndex * 2);
  if (headerAddress == 0xFFFF) {
    out.error = "this FF3 song has no header";
    return out;
  }
  const std::size_t headerOffset = headerAddress & 0x1FFF;
  std::array<std::uint16_t, kFf3ChannelCount> offsets{};
  bool anyChannel = false;
  for (int channel = 0; channel < kFf3ChannelCount; ++channel) {
    offsets[static_cast<std::size_t>(channel)] =
        readWord(bank, headerOffset + static_cast<std::size_t>(channel) * 2);
    if (offsets[static_cast<std::size_t>(channel)] != 0xFFFF) anyChannel = true;
  }
  // REBASE THE STREAM ADDRESSES INTO THE WINDOW THE DECODER SPEAKS.
  //
  // THE BUG THIS FIXES, and it is the user's "FF3's sequences are all wrong, it sounds like part of the
  // Big Fat Chocobo theme is playing for most songs". FF3's five segment tables do NOT all sit in the
  // same CPU window: the tables for tracks $00-$18 and $19-$2A are at $A000 (banks $37 / $38), so their
  // headers name streams at $Axxx — this ROM's segment-0 header, read at bank $37 base+$32, is
  // `A03C A05F A067 FFFF FFFF`. The decoder's contract is a $8000 window masked to 13 bits
  // (`kFf3BankBase`), so it computes `offset = cpuAddr - $8000`: `$A03C` became `0x203C`, one 8 KB bank
  // PAST the music bank. The walker's bounds check passed because the span runs on into the next bank,
  // so segments 0 and 1 — 43 of the 65 songs — played whatever stream lives one bank later.
  //
  // FF3's MUSIC BANKS ARE 8 KB SLOTS THE ENGINE MAPS AT EITHER $8000 OR $A000 (which window a segment
  // uses is exactly the test's own rule, `tableAddress < 0xA000 ? $8000 : $A000`). So instead of
  // teaching the decoder about windows, hand it a 16 KB image whose two halves are the SAME bank: every
  // address the format can name — $8xxx via the low half, $Axxx and $Bxxx via the high half — then
  // resolves to that bank's own byte, and so do the LOOP DESTINATIONS, which are CPU addresses too.
  // (Rebasing only the entry offsets was tried and is not enough: segment 1's first track then failed
  // with "FF3 loop end outside the bank window", because a `$FC xx yy` destination is also $Axxx.)
  const std::size_t kFf3BankBytes = 0x2000;
  std::vector<std::uint8_t> window(kFf3BankBytes * 2);
  std::copy(bank.begin(), bank.begin() + static_cast<std::ptrdiff_t>(kFf3BankBytes), window.begin());
  std::copy(bank.begin(), bank.begin() + static_cast<std::ptrdiff_t>(kFf3BankBytes),
            window.begin() + static_cast<std::ptrdiff_t>(kFf3BankBytes));
  ff3 = decodeFf3Song(window, offsets, static_cast<std::uint8_t>(songNumber));
  if (!anyChannel) {
    out.error = "this FF3 song's header names no channels";
    return out;
  }
  // (The decode call itself is above, where the two-half window is built: the walker must see the bank
  // through both of the windows FF3's engine can map it into.)
  if (!ff3.ok()) {
    out.error = ff3.error.detail;
    return out;
  }
  // AND THE DRIVER'S VOLUME ENVELOPES, which live in bank $36 at $9A7C rather than in the music bank.
  // Without them a `$F5-$F7` volume-envelope index is carried and tallied but never sounded - item 5's
  // remaining FF3 gap. A failure to read the table leaves the import exactly as it was.
  std::vector<akseq::codec::nes::Ff3AsrEnvelope> envelopes;
  if (const auto decoded =
          akseq::codec::nes::decodeFf3VolumeEnvelopes(bankImage(rom, 16 + 0x36 * 0x2000));
      decoded.ok()) {
    envelopes = decoded.value;
  }
  // AND THE DRIVER'S PITCH ENVELOPES, `word[0x10]` at 36:9EAB — FF3's vibrato table. Without it a
  // `$F5-$F7` pitch-envelope index is carried in the model's `target` and stops there, so no `0xB4`
  // is ever emitted and the imported song has no vibrato at all.
  std::vector<akseq::codec::nes::Ff3PitchEnvelope> pitchEnvelopes;
  if (const auto decoded =
          akseq::codec::nes::decodeFf3PitchEnvelopes(bankImage(rom, 16 + 0x36 * 0x2000));
      decoded.ok()) {
    pitchEnvelopes = decoded.value;
  }
  const NesHubSong hub = ff3ToHub(*ff3, envelopes.empty() ? nullptr : &envelopes,
                                  pitchEnvelopes.empty() ? nullptr : &pitchEnvelopes);
  out.hubTally = hub.tally;
  // THE NOISE CHANNEL'S ENVELOPE, AS AN ARTICULATION ADSR.
  //
  // The user's instruction: "the noise also needs to have ADSR applied to it based on the fadeout of the
  // FF3 NES envelopes set.. that should not be set as sequence fade outs, it should be set as ADSR". The
  // hub has already measured WHICH envelope the noise channel spends the song in (`noiseEnvelope`) and
  // how long its notes run, and the driver's tick law turns both into seconds: FF3's tempo operand is
  // the BPM (nes_hub.cpp, `$E0-$EF`), and the hub's master tick is one NES tick (docs/39 §1), i.e. a
  // sixteenth of a beat at the sequence's own PPQN. The fit is against the driver's curve, and its
  // residual is reported rather than hidden.
  // Carried from the ADSR fit below: the noise channel's mid-song envelope loss, attached to the target
  // sequence once it exists (`hub` is const).
  std::string midSongAdsrNote;
  if (hub.noiseEnvelope >= 0 && hub.noiseEnvelope < static_cast<int>(envelopes.size()) &&
      hub.noiseSpanTicks > 0) {
    int bpm = 0;
    for (const auto& track : hub.sequence.tracks) {
      for (const auto& event : track.events) {
        if (event.category != akseq::codec::akao::Category::Tempo) continue;
        if (event.operand > 0) bpm = event.operand;  // FF3's tempo operand IS the BPM
        break;
      }
      if (bpm > 0) break;
    }
    if (bpm <= 0) bpm = 120;
    const double tickSeconds =
        60.0 / (static_cast<double>(bpm) * static_cast<double>(hub.sequence.ppqn));
    // The envelope advances one level per master tick (`ff3EnvelopeSteps(..., masterTick(1), ...)`),
    // and the sequence's master tick is what `masterTick(1)` widens an NES tick to.
    const double stepSeconds = tickSeconds;
    const double noteSeconds = static_cast<double>(hub.noiseSpanTicks) * tickSeconds;
    const auto fitted = adsrForFf3Envelope(envelopes[static_cast<std::size_t>(hub.noiseEnvelope)],
                                           stepSeconds, noteSeconds);
    const std::size_t slot = static_cast<std::size_t>(NesVoiceIndex::Noise);
    // THE NOISE ENVELOPE NOW TRAVELS AS EXPRESSION, SO THE ARTICULATION STAYS NEUTRAL.
    //
    // The user: "Fanfare definitely has an issue with the noise envelope, if you can't do it via ADSR then
    // do it via the expression settings and expression fades. When it can be done via ADSR we should be
    // though." One ADSR cannot do this channel's law - the driver's envelope has a PER-NOTE release at 3/4
    // of each note (docs/38 §4.2) - and the fit was measured missing by tens of milliseconds: docs/67 §12.4
    // #4 records it still at 0.11/0.37/0.70 of full scale where the hardware is silent, with tails 70-150 ms
    // long. So `landFf3Track` now expands the noise envelope into expression writes like the squares', and
    // writing the fitted ADSR as well would MULTIPLY a second copy of the same shape on top of them.
    //
    // The fit is still computed and reported: `voiceAdsrMiss` is the measurement of what the ADSR alone
    // would have cost, which is what says whether the expression path is the right answer for a given song.
    out.voiceAdsrMiss[slot] = fitted.missSeconds;
    // THE MID-SONG ADSR LOSS, REPORTED. One articulation carries one envelope, so the fit above is made
    // against the envelope the noise channel spends the MOST time in - and every note it spent in a
    // different one gets that shape instead of its own. This is the "mid-song ADSR" item on the standing
    // list, and the numbers here say how much of the song that is, so the cost of the single-articulation
    // model is visible rather than assumed away.
    if (hub.envelopeLossTicks > 0) {
      const double lossSeconds = static_cast<double>(hub.envelopeLossTicks) * tickSeconds;
      char detail[320];
      std::snprintf(detail, sizeof(detail),
                    "mid-song ADSR: the noise channel selects %d FF3 envelopes over the song, but an "
                    "articulation carries one - the fitted shape is envelope %d's, and %.3f s of note "
                    "time (over %.1f%% of the channel) belongs to a different envelope and gets the "
                    "wrong fade",
                    hub.envelopesSeen, hub.noiseEnvelope, lossSeconds,
                    hub.envelopeLossTicks * 100.0 /
                        static_cast<double>(hub.envelopeLossTicks + hub.noiseSpanTicks));
      // `hub` is const, so the note is carried to the target sequence below rather than attached here.
      midSongAdsrNote = detail;
    }
  }
  NesTargetSong target = nesToAkao(hub.sequence, {}, options);
  out.targetTally = target.tally;
  out.sequence = std::move(target.sequence);
  if (!midSongAdsrNote.empty()) out.sequence.diagnostics.push_back(midSongAdsrNote);
  out.ok = true;
  return out;
}

}  // namespace akseq::codec::nes
