// Tests for effect-tab editing on SOURCE-BYTE documents (docs/158; the owner's ruling that imported music is
// always editable as the output music). Fixture-free: the landed N-SPC model is built in the test.

#include "akseq/edit/source_effects.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"

#include <cstdint>
#include <cstdio>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::Track;
using akseq::edit::EffectKind;

Event makeControl(std::int32_t tick, const char* mnemonic, std::uint8_t opcode,
                  std::initializer_list<std::uint8_t> raw) {
  Event event;
  event.category = Category::Control;
  event.mnemonic = mnemonic;
  event.opcode = opcode;
  event.tick = tick;
  event.operandBytes = static_cast<std::uint8_t>(raw.size());
  std::size_t i = 0;
  for (std::uint8_t value : raw) {
    if (i < event.raw.size()) event.raw[static_cast<std::size_t>(i++)] = value;
  }
  event.operand = event.raw[0];
  return event;
}

Event makeNote(std::int32_t tick) {
  Event note;
  note.category = Category::Note;
  note.mnemonic = "Note";
  note.opcode = 0xA4;
  note.key = 60;
  note.tick = tick;
  note.duration = 24;
  note.deltaTime = 24;
  return note;
}

Sequence makeSequence() {
  Sequence sequence;
  sequence.ppqn = 48;
  sequence.driver = SourceDriver::NinSnes;
  sequence.snesEcho.present = true;
  sequence.snesEcho.routingMask = 0x05;
  sequence.snesEcho.enabled = true;
  sequence.snesEcho.source = "fixture";
  Track lead;
  lead.endTick = 96;
  lead.events.push_back(makeControl(0, "Volume", 0xED, {100}));
  lead.events.push_back(makeControl(0, "Pan", 0xE1, {32}));
  lead.events.push_back(makeControl(0, "EchoOn", 0xF5, {0x05}));
  lead.events.push_back(makeControl(0, "VibratoOn", 0xE3, {0, 0, 64}));
  lead.events.push_back(makeNote(0));
  Track backing;
  backing.endTick = 48;
  backing.events.push_back(makeNote(0));
  sequence.tracks = {lead, backing};
  return sequence;
}

std::size_t countMnemonic(const Sequence& sequence, std::size_t track, const char* mnemonic) {
  std::size_t count = 0;
  for (const Event& event : sequence.tracks[track].events) {
    if (event.mnemonic != nullptr && std::string(event.mnemonic) == mnemonic) ++count;
  }
  return count;
}

const Event* findMnemonic(const Sequence& sequence, std::size_t track, const char* mnemonic) {
  for (const Event& event : sequence.tracks[track].events) {
    if (event.mnemonic != nullptr && std::string(event.mnemonic) == mnemonic) return &event;
  }
  return nullptr;
}

}  // namespace

int main() {
  using namespace akseq::edit;

  std::printf("== source effects: delete removes the dialect's own commands ==\n");
  {
    Sequence sequence = makeSequence();
    const SourceEffectResult volume = deleteSourceEffect(sequence, 0, EffectKind::Volume);
    check(volume.ok() && volume.removedEvents == 1 && countMnemonic(sequence, 0, "Volume") == 0,
          "delete: the Volume command that made the tab is removed: " + volume.detail);
    check(countMnemonic(sequence, 0, "Pan") == 1, "delete: other effect commands stay");
  }
  {
    // THE MASTER-VOLUME FAMILY IS PART OF THE VOLUME TAB (2026-11-07). The lane's `inUse` is set by Volume,
    // VolumeFade, MasterVolume and MasterVolumeFade, but the DELETE family only listed the first three: a track
    // whose volume commands were master-volume commands kept its Volume tab no matter how often the user
    // deleted it - the owner's "I still can't delete a slur tab and have it actually disappear" shape. Every
    // family the lane reads must be a family the delete removes, and this test pins the master pair.
    Sequence sequence = makeSequence();
    // Remove the fixture's plain Volume command so the tab's ONLY source is the master pair below.
    std::erase_if(sequence.tracks[0].events,
                  [](const Event& event) {
                    return event.mnemonic != nullptr && std::string(event.mnemonic) == "Volume";
                  });
    sequence.tracks[0].events.push_back(makeControl(12, "MasterVolume", 0xE8, {90}));
    sequence.tracks[0].events.push_back(makeControl(24, "MasterVolumeFade", 0xE9, {8, 70}));
    const std::size_t before = sequence.tracks[0].events.size();
    const SourceEffectResult removed = deleteSourceEffect(sequence, 0, EffectKind::Volume);
    check(removed.ok() && removed.removedEvents == 2,
          "delete: a track whose volume was master-volume commands loses those commands too: " +
              removed.detail);
    check(sequence.tracks[0].events.size() == before - 2,
          "delete: both master-volume commands are gone");
    bool volumeStillInUse = false;
    for (const auto& row : akseq::edit::effectRack(sequence, 0, nullptr)) {
      if (row.kind == EffectKind::Volume && row.inUse) volumeStillInUse = true;
    }
    check(!volumeStillInUse, "delete: the Volume tab is no longer in use on this track");
  }
  {
    Sequence sequence = makeSequence();
    check(deleteSourceEffect(sequence, 0, EffectKind::Pan).ok() &&
              countMnemonic(sequence, 0, "Pan") == 0,
          "delete: the Pan command is removed");
    check(deleteSourceEffect(sequence, 0, EffectKind::VibratoDepth).ok() &&
              countMnemonic(sequence, 0, "VibratoOn") == 0,
          "delete: the vibrato arm command is removed");
  }

  std::printf("== source effects: the reverb tab is the EON route ==\n");
  {
    Sequence sequence = makeSequence();
    const SourceEffectResult deleted = deleteSourceEffect(sequence, 0, EffectKind::ReverbDepth);
    check(deleted.ok() && deleted.echoChanged, "reverb: deleting the tab changes the echo state");
    check(sequence.snesEcho.routingMask == 0x04,
          "reverb: track 1's routing bit is cleared, the other track keeps its route");
    const Event* echoOn = findMnemonic(sequence, 0, "EchoOn");
    check(echoOn != nullptr && echoOn->raw[0] == 0x04,
          "reverb: the stream's EchoOn operand follows the mask");
    const SourceEffectResult again = deleteSourceEffect(sequence, 0, EffectKind::ReverbDepth);
    check(again.ok() && !again.echoChanged, "reverb: deleting an absent route is a named no-op");
  }

  std::printf("== source effects: add uses the song's own vocabulary ==\n");
  {
    Sequence sequence = makeSequence();
    const SourceEffectResult added = addSourceEffect(sequence, 0, EffectKind::Volume, 24);
    check(added.ok(), "add: a volume command is added: " + added.detail);
    const Event* addedVolume = nullptr;
    for (const Event& event : sequence.tracks[0].events) {
      if (event.mnemonic != nullptr && std::string(event.mnemonic) == "Volume" && event.tick == 24) {
        addedVolume = &event;
        break;
      }
    }
    check(addedVolume != nullptr && addedVolume->operandBytes == 1 && addedVolume->raw[0] == 0xFF,
          "add: the volume command sits at the requested tick at full level");
  }
  {
    Sequence sequence = makeSequence();
    check(addSourceEffect(sequence, 0, EffectKind::Pan, 0).ok() &&
              findMnemonic(sequence, 0, "Pan") != nullptr,
          "add: a pan command is added");
    check(addSourceEffect(sequence, 1, EffectKind::ReverbDepth, 0).ok(),
          "add: the reverb tab routes the track");
    check(sequence.snesEcho.routingMask == 0x07, "add: the EON mask gains the track's bit");
    check(addSourceEffect(sequence, 1, EffectKind::VibratoDepth, 0).ok(),
          "add: a vibrato command is cloned from the song's own measured vocabulary");
  }
  {
    Sequence sequence = makeSequence();
    sequence.tracks[0].events.erase(sequence.tracks[0].events.begin() + 3);  // no vibrato in the song
    const SourceEffectResult refused = addSourceEffect(sequence, 1, EffectKind::VibratoDepth, 0);
    check(!refused.ok() && refused.detail.find("never uses") != std::string::npos,
          "add: a family the song never used is refused by name, not fabricated");
  }

  std::printf("== source effects: other drivers are named ==\n");
  {
    Sequence sequence = makeSequence();
    sequence.driver = SourceDriver::Akao;
    check(!addSourceEffect(sequence, 0, EffectKind::Volume, 0).ok(),
          "refusal: an AKAO document is not handled by the source-dialect path");
    Sequence nes = makeSequence();
    nes.driver = SourceDriver::Nes;
    check(deleteSourceEffect(nes, 0, EffectKind::Volume).ok() &&
              countMnemonic(nes, 0, "Volume") == 0,
          "the NES model's Volume events are removable");
    Sequence nesPan = makeSequence();
    nesPan.driver = SourceDriver::Nes;
    const SourceEffectResult noNesPan = deleteSourceEffect(nesPan, 0, EffectKind::Pan);
    check(!noNesPan.ok() && noNesPan.detail.find("mono") != std::string::npos,
          "refusal: the NES 2A03 is mono and has no pan command");
  }

  std::printf("source effects: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
