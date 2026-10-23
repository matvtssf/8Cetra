// GENERATED FILE -- do not edit by hand. Regenerate with
// GENERATED-PROVENANCE generator-sha256=1c7366b8e0f291a287fe3ddbb3320e39259e64d291d649d2470290161667fd24 generators=tools/make_ct_sfx_names.py
//     python tools/make_ct_sfx_names.py
// Provenance: generated from the Chrono Compendium sound-effect pack's `soundfx.txt`
// (sha256 6952dafcc0052ac696f36d5cef3c698109ce936afa3bf88137e388fdbff2b86e), and from the effect table of
// `CTSNES/Chrono Trigger (USA).sfc` (ROM 0x07430B, ARAM $2F00). Both fixtures are gitignored;
// the measured evidence is docs/130-chrono-trigger-sound-effects.md.
//
// WHERE THE NAMES COME FROM, STATED AS A CLAIM. The cartridge names none of its sound
// effects. These names are the pack's -- "CHRONO TRIGGER SOUND EFFECTS PACK, Compiled by
// Dirtie, named by JLukas, Released through the Chrono Compendium,
// http://www.chronocompendium.com" (v1.01, 12/8/05) -- and are research, not cartridge data.
// A caller MUST keep `Sound Effect XX` as the fallback when a name is empty, because an empty
// name is what an id outside the pack's list gets.
//
// THE PACK'S EDITORIAL MARKERS ARE BAKED AS FACTS, NOT TITLES.
//   * `loops` is the pack's `[LOOPS]` marker (51 ids). The loop itself is MEASURED by the
//     decode: 53 ids carry an infinite `$E2 00` after `$E9`/`$EA` flattening, the pack marks 51
//     of them, and 0xE3/0xF4 are the documented extras. A title that also said `[LOOPS]` would
//     state the same fact twice, once as text and once as a sequence property.
//   * `notInEvents` is the pack's "- NOT USED IN EVENTS" (9 ids): the effect exists in the
//     cartridge but no game event triggers it.
//   * `requiresSong` is the pack's "- REQUIRES SONG n" (0x45 -> 11, 0x7E -> 17): the capture
//     only works in a song's context. These are exactly two of the ids whose streams select
//     non-resident sample programs, which the decode reports (docs/130 section 5).
//
// WHICH IDS EXIST. Ids are listed when EITHER of the table's two little-endian u16 stream
// words lands inside the resident stream area ARAM $3300-$46FF: 183 ids, which is exactly the
// 183 `.spc` files the pack ships. 0x67 and 0x80 have a NULL first word and a valid SECOND
// word (`secondWordOnlyId`); their captures show the driver playing that second stream, so
// they are effects and not omissions. The pack also names 0x3F; its table entry is fully null,
// so it is not listed -- there is no effect the name could belong to.
//
// Counts: 183 listed ids, 183 named, 51 [LOOPS], 9 NOT-USED-IN-EVENTS, 2 REQUIRES-SONG,
// 0x67/0x80 second-word-only. The header is expected to compile warning-free as C++20.

#pragma once

#include <cstddef>
#include <cstdint>

namespace akseq::codec::snes {

// One sound effect the pack names. `loops` / `notInEvents` / `requiresSong` are the pack's
// editorial markers, kept as facts so the title is only the effect's name.
struct CtSfxOracleName {
  std::uint8_t id = 0;
  const char* name = "";
  bool loops = false;
  bool notInEvents = false;
  // The pack's REQUIRES SONG number (0 = no such marker).
  std::uint8_t requiresSong = 0;
  // True for 0x67/0x80: the table's first stream word is null and the SECOND word starts the
  // effect. The list still offers the id; the decode starts the one voice that exists.
  bool secondWordOnlyId = false;
};

inline constexpr CtSfxOracleName kCtSfxOracleNames[] = {
    {0x00, "Cursor selection", false, false, 0, false},
    {0x01, "Invalid cursor selection", false, false, 0, false},
    {0x02, "Falling sprite", false, false, 0, false},
    {0x03, "Pendant reacting", false, false, 0, false},
    {0x04, "Received item", false, false, 0, false},
    {0x05, "Activating portal", false, false, 0, false},
    {0x06, "HP/MP restored", false, false, 0, false},
    {0x07, "End of Time HP/MP restore bucket", false, false, 0, false},
    {0x08, "Weapon readied", false, false, 0, false},
    {0x09, "Pendant reacting to Zeal throne room door", false, false, 0, false},
    {0x0A, "Flying object", false, false, 0, false},
    {0x0B, "Save point", false, false, 0, false},
    {0x40, "Curtains", false, false, 0, false},
    {0x41, "Wind", true, false, 0, false},
    {0x42, "Machine engine", true, false, 0, false},
    {0x43, "PC/NPC KO'd", false, false, 0, false},
    {0x44, "Machine powering up", true, false, 0, false},
    {0x45, "Leene Square fireworks on 1000 A.D. map", false, false, 11, false},
    {0x46, "Ocean waves", true, false, 0, false},
    {0x47, "Bats flying", true, false, 0, false},
    {0x48, "Frog catches Gold Rock", false, false, 0, false},
    {0x49, "Long explosions", false, false, 0, false},
    {0x4A, "Stomach growling", false, false, 0, false},
    {0x4B, "Computer screen error", true, false, 0, false},
    {0x4C, "Ferry horn", false, false, 0, false},
    {0x4D, "Enemy surprises party", false, false, 0, false},
    {0x4E, "Cat meow", false, false, 0, false},
    {0x4F, "Long fall", false, false, 0, false},
    {0x50, "Heavy sirens", true, false, 0, false},
    {0x51, "Sealed door opening", false, false, 0, false},
    {0x52, "Switch pressed", false, false, 0, false},
    {0x53, "Door opened", false, false, 0, false},
    {0x54, "Earthquake/rumbling", true, false, 0, false},
    {0x55, "Gold received", false, false, 0, false},
    {0x56, "Giant doors opened", false, false, 0, false},
    {0x57, "Metal mug put down", false, false, 0, false},
    {0x58, "Unknown", true, true, 0, false},
    {0x59, "Metal objects colliding 1", false, false, 0, false},
    {0x5A, "Metal objects colliding 2", false, false, 0, false},
    {0x5B, "Magic Urn enemy", false, false, 0, false},
    {0x5C, "Exhaust", false, false, 0, false},
    {0x5D, "Unknown", true, true, 0, false},
    {0x5E, "Conveyor belt", true, false, 0, false},
    {0x5F, "Frog versus Magus battle", false, false, 0, false},
    {0x60, "Metal gate crashing", false, false, 0, false},
    {0x61, "Squeak", false, false, 0, false},
    {0x62, "Running", true, false, 0, false},
    {0x63, "Weapon readied", false, false, 0, false},
    {0x64, "Poly rolling", true, false, 0, false},
    {0x65, "Treasure chest opened", false, false, 0, false},
    {0x66, "Carpenter's tools", false, false, 0, false},
    {0x67, "Invalid password entry", false, false, 0, true},
    {0x68, "Crane password prompt", false, false, 0, false},
    {0x69, "Dactyl flying", true, false, 0, false},
    {0x6A, "Cup clang", false, false, 0, false},
    {0x6B, "Evil laugh", false, false, 0, false},
    {0x6C, "Machine malfunction", true, false, 0, false},
    {0x6D, "Elevator moving", true, false, 0, false},
    {0x6E, "Frog croak", false, false, 0, false},
    {0x6F, "Enemy scream 1", false, false, 0, false},
    {0x70, "Portal opening/closing", false, false, 0, false},
    {0x71, "Moving machine", true, false, 0, false},
    {0x72, "Guardia Knight attack", false, false, 0, false},
    {0x73, "Enemy scream 2", false, false, 0, false},
    {0x74, "Pathway opens", false, false, 0, false},
    {0x75, "Unknown", true, true, 0, false},
    {0x76, "Unknown", false, true, 0, false},
    {0x77, "Big explosion", false, false, 0, false},
    {0x78, "Teleport", false, false, 0, false},
    {0x79, "Monster snarl", false, false, 0, false},
    {0x7A, "NPC scream", false, false, 0, false},
    {0x7B, "Lightning on 2300 A.D. map", false, false, 0, false},
    {0x7C, "Thunder on 2300 A.D. map", false, false, 0, false},
    {0x7D, "Ground cracking before Lavos battle", false, false, 0, false},
    {0x7E, "Gavel strike", false, false, 17, false},
    {0x7F, "Prisoner sigh", false, false, 0, false},
    {0x80, "Rooster", false, false, 0, true},
    {0x81, "Lucca shoots Guard", false, false, 0, false},
    {0x82, "Metal bars rattling", false, false, 0, false},
    {0x83, "Guard KO'd", false, false, 0, false},
    {0x84, "Bushes/trees rustling", false, false, 0, false},
    {0x85, "Forest Ruins pyramid breaking", true, false, 0, false},
    {0x86, "Telepod powering up", true, false, 0, false},
    {0x87, "Sword slice", false, false, 0, false},
    {0x88, "Object powering up", true, false, 0, false},
    {0x89, "Transformation", false, false, 0, false},
    {0x8A, "Unknown", false, true, 0, false},
    {0x8B, "Slice", false, false, 0, false},
    {0x8C, "Crashing metal", false, false, 0, false},
    {0x8D, "Sprite lands", false, false, 0, false},
    {0x8E, "Collision", false, false, 0, false},
    {0x8F, "Bat squeak", false, false, 0, false},
    {0x90, "Enemy scream 3", false, false, 0, false},
    {0x91, "Imp Ace flying", false, false, 0, false},
    {0x92, "Dragon Tank moving", true, false, 0, false},
    {0x93, "Ghosts", true, false, 0, false},
    {0x94, "Sewer bridge extending", false, false, 0, false},
    {0x95, "Giant doors rumbling", false, false, 0, false},
    {0x96, "Bike race countdown", false, false, 0, false},
    {0x97, "Countdown start signal", false, false, 0, false},
    {0x98, "Robot noise", false, false, 0, false},
    {0x99, "Multiple explosions", false, false, 0, false},
    {0x9A, "Explosion", false, false, 0, false},
    {0x9B, "Ringing", true, false, 0, false},
    {0x9C, "Enertron", false, false, 0, false},
    {0x9D, "Bones rattling", false, false, 0, false},
    {0x9E, "Computer display power on", false, false, 0, false},
    {0x9F, "Computer display power off", false, false, 0, false},
    {0xA0, "Typing", true, false, 0, false},
    {0xA1, "Light sirens", true, false, 0, false},
    {0xA2, "Retinite moving", true, false, 0, false},
    {0xA3, "Orb enemy blinking", false, false, 0, false},
    {0xA4, "Enemy scream 4", false, false, 0, false},
    {0xA5, "Trial audience cheers", false, false, 0, false},
    {0xA6, "Trial audience boos", false, false, 0, false},
    {0xA7, "Enemy sleeping", true, false, 0, false},
    {0xA8, "Pop", false, false, 0, false},
    {0xA9, "Powerful sword swing", false, false, 0, false},
    {0xAA, "Enemy startled", false, false, 0, false},
    {0xAB, "Water splash", false, false, 0, false},
    {0xAC, "Epoch preparing to warp", false, false, 0, false},
    {0xAD, "Epoch time warps", false, false, 0, false},
    {0xAE, "Epoch powering down", false, false, 0, false},
    {0xAF, "Epoch powering up 1", true, false, 0, false},
    {0xB0, "Tonic obtained", false, false, 0, false},
    {0xB1, "Laughing", false, false, 0, false},
    {0xB2, "Lavos spawn scream", false, false, 0, false},
    {0xB3, "Crono obtains magic", false, false, 0, false},
    {0xB4, "Soldier walking", true, false, 0, false},
    {0xB5, "Parried attack", false, false, 0, false},
    {0xB6, "Scout enemies appear", false, false, 0, false},
    {0xB7, "Hyper Kabob cooking", false, false, 0, false},
    {0xB8, "Digging", false, false, 0, false},
    {0xB9, "Power Stew bubbling", false, false, 0, false},
    {0xBA, "Screen wipe", false, false, 0, false},
    {0xBB, "Machinery", true, false, 0, false},
    {0xBC, "Ozzie's barrier shattering", false, false, 0, false},
    {0xBD, "Ozzie falling", false, false, 0, false},
    {0xBE, "Masamune", true, false, 0, false},
    {0xBF, "Masamune light beam", true, false, 0, false},
    {0xC0, "Crane chain", true, false, 0, false},
    {0xC1, "Unknown", false, true, 0, false},
    {0xC2, "Magic Cave splits", false, false, 0, false},
    {0xC3, "Keeper's Dome Epoch warp", true, false, 0, false},
    {0xC4, "Robot computing 1", false, false, 0, false},
    {0xC5, "Tyrano roar", false, false, 0, false},
    {0xC6, "Robot computing 2", false, false, 0, false},
    {0xC7, "Robot computing slow", false, false, 0, false},
    {0xC8, "Epoch time warp", false, false, 0, false},
    {0xC9, "Teleport", false, false, 0, false},
    {0xCA, "Soda can bouncing", false, false, 0, false},
    {0xCB, "Blackbird cargo door opening", true, false, 0, false},
    {0xCC, "Blackbird cargo door opened", false, false, 0, false},
    {0xCD, "Dinosaur skull opening", false, false, 0, false},
    {0xCE, "Epoch firing laser", true, false, 0, false},
    {0xCF, "Rapid explosions", true, false, 0, false},
    {0xD0, "Epoch powering up 2", true, false, 0, false},
    {0xD1, "Wormhole warp", true, false, 0, false},
    {0xD2, "Epoch laser damaging Blackbird", true, false, 0, false},
    {0xD3, "Robot computing 3", false, false, 0, false},
    {0xD4, "Large splash", false, false, 0, false},
    {0xD5, "Lavos beams destroying Zeal", false, false, 0, false},
    {0xD6, "Dinner chime", false, false, 0, false},
    {0xD7, "Power roast meal being prepared", false, false, 0, false},
    {0xD8, "Lavos breathing", true, false, 0, false},
    {0xD9, "Epoch preparing to fly at Lavos", true, false, 0, false},
    {0xDA, "Epoch flying into Lavos Mode 7 scene (3rd person side view)", true, false, 0, false},
    {0xDB, "Epoch flying into Lavos Mode 7 scene (1st person)", true, false, 0, false},
    {0xDC, "Epoch crashes into Lavos", false, false, 0, false},
    {0xDD, "Octo enemy", false, false, 0, false},
    {0xDF, "Light beams", false, false, 0, false},
    {0xE0, "Top of Black Omen", true, false, 0, false},
    {0xE1, "Mammon Machine", true, false, 0, false},
    {0xE2, "Lavos 2nd form", true, false, 0, false},
    {0xE3, "Lavos 2nd form defeated", false, false, 0, false},
    {0xE4, "Unknown", false, true, 0, false},
    {0xE5, "Explosion engulfing Black Omen", false, false, 0, false},
    {0xE6, "Lavos eruption explosion", false, false, 0, false},
    {0xE7, "Computer analyzing map 1", false, false, 0, false},
    {0xE8, "Computer analyzing map 2", true, false, 0, false},
    {0xE9, "Ending slideshow", true, false, 0, false},
    {0xF4, "Unknown", false, true, 0, false},
    {0xFE, "Unknown", true, true, 0, false},
};

inline constexpr std::size_t kCtSfxOracleNameCount =
    sizeof(kCtSfxOracleNames) / sizeof(kCtSfxOracleNames[0]);
inline constexpr std::size_t kCtSfxOracleLoopCount = 51;
inline constexpr std::size_t kCtSfxOracleNotInEventsCount = 9;
inline constexpr std::size_t kCtSfxOracleRequiresSongCount = 2;

// The pack's name for an effect id, or nullptr when the pack has none (never listed, but a
// caller that has only an id must not be handed an invented name).
[[nodiscard]] inline const char* ctSfxOracleNameFor(int id) noexcept {
  for (const CtSfxOracleName& entry : kCtSfxOracleNames) {
    if (entry.id == id) return entry.name;
  }
  return nullptr;
}

// The pack's [LOOPS] marker for an effect id. Research, not a measurement: the decode is what
// establishes the loop (docs/130 section 4).
[[nodiscard]] inline bool ctSfxOracleLoopsFor(int id) noexcept {
  for (const CtSfxOracleName& entry : kCtSfxOracleNames) {
    if (entry.id == id) return entry.loops;
  }
  return false;
}

}  // namespace akseq::codec::snes
