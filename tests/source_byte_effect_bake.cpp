// Tests for the same-driver effect bake (docs/158 Phase 2, docs/159 §159.3.2).
//
// The point of these checks is the promise in the header: an UNEDITED projection bakes to no change at all
// (event-for-event), a deleted volume/pan lane loses only its own native commands, a deleted reverb-send lane
// clears that track's EON bit and the stream's EchoOn operand follows it, and clearing the hub's echo
// disables the captured echo. Refusals are named for a foreign driver and for a hub score that is not a
// projection of the document.
//
// Fixture-free: the sequence and bank are built in the test; the hub state is the Phase 1 projection of the
// very same sequence.

#include "akseq/hub/akao_effect_bake.h"
#include "akseq/hub/source_byte_effect_bake.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/editor.h"
#include "akseq/hub/source_byte_projection.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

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

Event makeEvent(Category category, std::int32_t tick, const char* mnemonic) {
  Event event;
  event.category = category;
  event.tick = tick;
  event.mnemonic = mnemonic;
  return event;
}

Event makeControl(std::int32_t tick, const char* mnemonic, std::uint8_t opcode, std::uint8_t operand) {
  Event event = makeEvent(Category::Control, tick, mnemonic);
  event.opcode = opcode;
  event.operandBytes = 1;
  event.raw = {operand, 0, 0};
  event.operand = operand;
  return event;
}

Sequence makeSequence() {
  Sequence sequence;
  sequence.ppqn = 48;
  sequence.driver = SourceDriver::NinSnes;
  sequence.snesEcho.present = true;
  sequence.snesEcho.delay = 3;
  sequence.snesEcho.feedback = 0xA6;
  sequence.snesEcho.volume = 100;
  sequence.snesEcho.routingMask = 0x05;
  sequence.snesEcho.enabled = true;
  sequence.snesEcho.source = "fixture";

  Track lead;
  lead.endTick = 48;
  {
    Event tempo = makeEvent(Category::Tempo, 0, "Tempo");
    tempo.opcode = 0xE7;
    tempo.operandBytes = 1;
    tempo.raw = {32, 0, 0};
    tempo.operand = 32;
    lead.events.push_back(tempo);
    lead.events.push_back(makeControl(0, "Volume", 0xED, 100));
    lead.events.push_back(makeControl(0, "Pan", 0xE1, 32));
    lead.events.push_back(makeControl(0, "EchoOn", 0xF5, 0x05));
    Event note = makeEvent(Category::Note, 0, "Note");
    note.opcode = 0x80;
    note.key = 60;
    note.duration = 24;
    note.deltaTime = 24;
    lead.events.push_back(note);
  }
  Track backing;
  backing.endTick = 48;
  {
    Event note = makeEvent(Category::Note, 0, "Note");
    note.opcode = 0x90;
    note.key = 72;
    note.duration = 16;
    note.deltaTime = 16;
    backing.events.push_back(note);
  }
  sequence.tracks = {lead, backing};
  sequence.noteCount = 2;
  return sequence;
}

akseq::play::AkaoBank makeBank() {
  akseq::play::AkaoBank bank;
  bank.spuDest = 0x2000;
  bank.samples = std::vector<std::uint8_t>(32, 0);
  akseq::play::AkaoArticulation art;
  art.unityKey = 60;
  art.spuLoop = 0x2010;
  art.sourceBrrBytes = 288;
  bank.articulations = {art};
  bank.articulationNames = {"lead"};
  return bank;
}

akseq::hub::HubScore project(const Sequence& sequence, const akseq::play::AkaoBank& bank) {
  akseq::hub::SourceByteProjectionOptions options;
  options.sourceDriver = "actraiser";
  options.sourceName = "bake fixture";
  return akseq::hub::projectSourceByteSequence(sequence, &bank, options).score;
}

std::size_t countMnemonic(const Sequence& sequence, std::size_t trackIndex, const char* mnemonic) {
  std::size_t count = 0;
  for (const Event& event : sequence.tracks[trackIndex].events) {
    if (event.mnemonic != nullptr && std::string(event.mnemonic) == mnemonic) ++count;
  }
  return count;
}

bool sameEvents(const Sequence& a, const Sequence& b) {
  if (a.tracks.size() != b.tracks.size()) return false;
  for (std::size_t t = 0; t < a.tracks.size(); ++t) {
    if (a.tracks[t].events.size() != b.tracks[t].events.size()) return false;
    for (std::size_t i = 0; i < a.tracks[t].events.size(); ++i) {
      const Event& x = a.tracks[t].events[i];
      const Event& y = b.tracks[t].events[i];
      if (x.category != y.category || x.tick != y.tick || x.opcode != y.opcode ||
          x.operand != y.operand || x.operandBytes != y.operandBytes ||
          (x.mnemonic == nullptr) != (y.mnemonic == nullptr)) {
        return false;
      }
      if (x.mnemonic != nullptr && y.mnemonic != nullptr && std::string(x.mnemonic) != y.mnemonic) {
        return false;
      }
    }
  }
  return true;
}

const Event* findMnemonic(const Sequence& sequence, std::size_t trackIndex, const char* mnemonic) {
  for (const Event& event : sequence.tracks[trackIndex].events) {
    if (event.mnemonic != nullptr && std::string(event.mnemonic) == mnemonic) return &event;
  }
  return nullptr;
}

}  // namespace

int main() {
  using namespace akseq::hub;

  std::printf("== effect bake: an unedited projection bakes to no change ==\n");
  const Sequence original = makeSequence();
  const akseq::play::AkaoBank bank = makeBank();
  const HubScore hub = project(original, bank);
  {
    Sequence sequence = original;
    const EffectBakeResult baked = bakeSourceByteEffects(sequence, hub);
    check(baked.ok, "identity: the bake succeeds: " + baked.detail);
    check(baked.removedEvents == 0 && baked.rewrittenEvents == 0 && !baked.echoChanged,
          "identity: no event is removed, rewritten or echoed over");
    check(sameEvents(sequence, original), "identity: the sequence is event-for-event unchanged");
    check(sequence.snesEcho.routingMask == original.snesEcho.routingMask &&
              sequence.snesEcho.enabled == original.snesEcho.enabled,
          "identity: the captured echo state is unchanged");
  }

  std::printf("== effect bake: deleting a volume/pan lane removes only its own commands ==\n");
  {
    HubScore edited = hub;
    check(removeControlFamily(edited, 0, HubLevelParam::Pan) == 1,
          "pan: the hub lane is removed before the bake");
    Sequence sequence = original;
    const EffectBakeResult baked = bakeSourceByteEffects(sequence, edited);
    check(baked.ok, "pan: the bake succeeds: " + baked.detail);
    check(countMnemonic(sequence, 0, "Pan") == 0, "pan: the native Pan command is gone");
    check(countMnemonic(sequence, 0, "Volume") == 1,
          "pan: the volume command the hub still carries is untouched");
    check(countMnemonic(sequence, 0, "Note") == 1 && countMnemonic(sequence, 1, "Note") == 1,
          "pan: notes are untouched");
    check(baked.removedEvents == 1, "pan: exactly one native event was removed");
  }
  {
    HubScore edited = hub;
    removeControlFamily(edited, 0, HubLevelParam::Volume);
    Sequence sequence = original;
    const EffectBakeResult baked = bakeSourceByteEffects(sequence, edited);
    check(baked.ok && countMnemonic(sequence, 0, "Volume") == 0,
          "volume: the native Volume command is removed when the hub lane is gone");
    check(countMnemonic(sequence, 0, "Pan") == 1, "volume: the pan command is untouched");
  }

  std::printf("== effect bake: a removed reverb-send lane clears the EON bit ==\n");
  {
    HubScore edited = hub;
    removeControlFamily(edited, 0, HubLevelParam::ReverbSend);
    Sequence sequence = original;
    const EffectBakeResult baked = bakeSourceByteEffects(sequence, edited);
    check(baked.ok && baked.echoChanged, "reverb: the bake reports the echo change: " + baked.detail);
    check(sequence.snesEcho.routingMask == 0x04,
          "reverb: track 0's EON bit is cleared and the other track keeps its route");
    const Event* echoOn = findMnemonic(sequence, 0, "EchoOn");
    check(echoOn != nullptr && echoOn->operandBytes >= 1 && echoOn->raw[0] == 0x04,
          "reverb: the stream's EchoOn operand follows the mask, so the route cannot come back");
  }

  std::printf("== effect bake: clearing the hub echo disables the captured echo ==\n");
  {
    HubScore edited = hub;
    check(clearEcho(edited) == 1, "echo: the hub's echo object is cleared");
    Sequence sequence = original;
    const EffectBakeResult baked = bakeSourceByteEffects(sequence, edited);
    check(baked.ok && baked.echoChanged && !sequence.snesEcho.enabled,
          "echo: the captured echo is disabled to match the hub state");
  }

  std::printf("== effect bake: refusals are named ==\n");
  {
    Sequence foreign = original;
    foreign.driver = SourceDriver::Akao;
    const EffectBakeResult refused = bakeSourceByteEffects(foreign, hub);
    check(!refused.ok && refused.detail.find("REFUSED") != std::string::npos,
          "refusal: a non-source-byte document is refused");
    Sequence mismatched = original;
    HubScore truncated = hub;
    truncated.tracks.pop_back();
    const EffectBakeResult mismatch = bakeSourceByteEffects(mismatched, truncated);
    check(!mismatch.ok && mismatch.detail.find("track") != std::string::npos,
          "refusal: a hub score that is not a projection of the document is refused");
  }

  // THE DIFFERENTIAL FORM (docs/159 increment 3): a family whose adapter does not project effect lanes must NOT be
  // read as a deletion. This is the SMRPG-snapshot defect the shell seam found: the two-argument bake cleared the
  // captured EON routing of an UNEDITED song because its projection carries no reverb-send lane.
  std::printf("== effect bake: the base projection separates unprojected from deleted ==\n");
  {
    const Sequence differentialSource = makeSequence();
    const akseq::play::AkaoBank differentialBank = makeBank();
    akseq::hub::HubScore noLanes = project(differentialSource, differentialBank);
    for (akseq::hub::HubTrack& track : noLanes.tracks) track.controls.clear();

    Sequence withBase = differentialSource;
    const EffectBakeResult differential = bakeSourceByteEffects(withBase, noLanes, noLanes);
    check(differential.ok && differential.removedEvents == 0 && !differential.echoChanged,
          "differential: an unprojected effect family is not read as a deletion: " + differential.detail);
    check(withBase.snesEcho.routingMask == 0x05, "differential: the captured EON routing mask is left intact");
    check(sameEvents(withBase, differentialSource), "differential: the sequence is event-for-event unchanged");

    Sequence withoutBase = differentialSource;
    const EffectBakeResult legacy = bakeSourceByteEffects(withoutBase, noLanes);
    check(legacy.ok && (legacy.removedEvents > 0 || legacy.echoChanged),
          "two-argument form: without a base the missing lanes ARE read as deletions (documented limitation)");
  }
  // THE AKAO-MODEL BAKE (docs/189 C/D): the same differential idea for the PS1/AKAO decode. It must UPDATE a value at
  // its tick, INSERT the command for a hub point the sequence does not have (the editor's ADD gesture), and REMOVE the
  // command when the hub point is gone - all with the realization's own operand encoding.
  std::printf("== akako-model level-lane bake: update / insert / remove ==\n");
  {
    Sequence model;
    model.driver = SourceDriver::Akao;
    model.ppqn = 48;
    Track track;
    track.events.push_back(makeControl(0, "Volume", 0xA3, 100));
    track.events.push_back(makeControl(0, "Pan", 0xAA, 40));
    track.endTick = 96;
    model.tracks.push_back(track);
    akseq::hub::HubScore hubScore;
    akseq::hub::HubTrack hubTrack;
    akseq::hub::HubControlPoint volume;
    volume.tick = 0;
    volume.param = akseq::hub::HubLevelParam::Volume;
    volume.value = 0.5;
    akseq::hub::HubControlPoint pan;
    pan.tick = 0;
    pan.param = akseq::hub::HubLevelParam::Pan;
    pan.value = 0.0;
    akseq::hub::HubControlPoint expression;
    expression.tick = 24;
    expression.param = akseq::hub::HubLevelParam::Expression;
    expression.value = 0.75;
    hubTrack.controls = {volume, pan, expression};
    hubScore.tracks.push_back(hubTrack);

    akseq::hub::AkaoEffectBakeResult baked = akseq::hub::bakeAkaoLevelLanes(model, hubScore);
    check(baked.ok && baked.updatedEvents == 2 && baked.insertedEvents == 1 && baked.removedEvents == 0,
          "akao bake: a changed value is updated and a hub-only point is inserted: " + baked.detail);
    bool volumeUpdated = false;
    bool panUpdated = false;
    bool expressionInserted = false;
    for (const Event& event : model.tracks.front().events) {
      if (event.opcode == 0xA3) volumeUpdated = event.raw[0] == 64;           // 0.5 * 127
      if (event.opcode == 0xAA) panUpdated = event.raw[0] == 64;              // centre
      if (event.opcode == 0xA8) expressionInserted = event.tick == 24 && event.raw[0] == 95;  // 0.75 * 127
    }
    check(volumeUpdated, "akao bake: the volume command takes the hub value");
    check(panUpdated, "akao bake: the pan command takes the hub value");
    check(expressionInserted, "akao bake: the hub-only Expression point becomes an 0xA8 command at its tick");

    // DELETION: a hub point removed by the editor removes its command (the family is the identity).
    akseq::hub::HubScore deleted = hubScore;
    deleted.tracks.front().controls.erase(
        deleted.tracks.front().controls.begin() + 1);  // drop the pan point
    akseq::hub::AkaoEffectBakeResult removed = akseq::hub::bakeAkaoLevelLanes(model, deleted);
    check(removed.ok && removed.removedEvents == 1,
          "akao bake: a hub-deleted point removes its command: " + removed.detail);
    bool panGone = true;
    for (const Event& event : model.tracks.front().events) {
      if (event.opcode == 0xAA) panGone = false;
    }
    check(panGone, "akao bake: the deleted pan command is gone");

    // UNEDITED: a hub that IS the document's own projection bakes to ZERO changes (the promise the source-byte bake
    // also makes) - the value equality skip is what makes that true.
    {
      akseq::hub::HubScore sameValues;
      akseq::hub::HubTrack sameTrack;
      akseq::hub::HubControlPoint sameVolume;
      sameVolume.tick = 0;
      sameVolume.param = akseq::hub::HubLevelParam::Volume;
      sameVolume.value = 100.0 / 127.0;
      akseq::hub::HubControlPoint samePan;
      samePan.tick = 0;
      samePan.param = akseq::hub::HubLevelParam::Pan;
      samePan.value = (40.0 - 64.0) / 64.0;
      sameTrack.controls = {sameVolume, samePan};
      sameValues.tracks.push_back(sameTrack);
      Sequence unchanged;
      unchanged.driver = SourceDriver::Akao;
      unchanged.ppqn = 48;
      Track unchangedTrack;
      unchangedTrack.events.push_back(makeControl(0, "Volume", 0xA3, 100));
      unchangedTrack.events.push_back(makeControl(0, "Pan", 0xAA, 40));
      unchangedTrack.endTick = 96;
      unchanged.tracks.push_back(unchangedTrack);
      const akseq::hub::AkaoEffectBakeResult zero = akseq::hub::bakeAkaoLevelLanes(unchanged, sameValues);
      check(zero.ok && zero.insertedEvents == 0 && zero.updatedEvents == 0 && zero.removedEvents == 0,
            "akao bake: an unedited hub bakes to zero changes: " + zero.detail);
    }

    // REFUSAL: not an AKAO-model document.
    Sequence foreign = model;
    foreign.driver = SourceDriver::NinSnes;
    const akseq::hub::AkaoEffectBakeResult refused = akseq::hub::bakeAkaoLevelLanes(foreign, hubScore);
    check(!refused.ok && refused.detail.find("REFUSED") != std::string::npos,
          "akao bake: a non-AKAO document is refused by name");
  }

  std::printf("source-byte effect bake: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
