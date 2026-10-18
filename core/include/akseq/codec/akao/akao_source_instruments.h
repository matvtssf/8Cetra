// Akao Sequencer — THE SOURCE INSTRUMENT SET: an FF8/FF9 import's own instrument data, exposed.
//
// WHY THIS EXISTS. The FF8/FF9 importers convert a song into the FF7 model, and their conversion decision
// is deliberate: "the different sample regions should be baked into the sequence, not modelled as
// instruments" (docs/68 header, the user's instruction). That is right for PLAYBACK, and it is why the
// converted bank holds one program per (articulation, composed envelope) - a shape that is meaningless as
// an INSTRUMENT list for the instrument tab.
//
// But the instrument tab has to show the song's real instruments, and docs/79 measured exactly what they
// are: sixteen key-split slots of 8-byte regions, the direct-articulation rows, and the drum kit. The
// importers already PARSE all of that (docs/62 section 4.2, docs/72 sections 3-4); this header is the
// shared shape they hand to the application, so the tab, the mapping modal and a future FF8/FF9 output
// driver all read one description of the source instruments instead of three.
//
// IT IS SOURCE DATA, NOT THE PLAYER'S MODEL. Nothing here is used to sound a note: the converted
// sequence and synthesized bank do that. The values are the driver's own, byte for byte, including the raw
// `panReverb` byte rather than a split pan/reverb pair - a caller that wants the split fields uses
// `config::InstrumentDrumRecord`, and a caller that wants the raw byte for an oracle comparison keeps it.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::akao {

// ONE REGION of a key-split multisample slot: FF8's and FF9's 8-byte record, field for field.
// `art` is the source articulation id (FF9's are absolute, docs/72 section 2), and the four envelope
// bytes compose with that articulation's ADSR words exactly as docs/62 section 9.3 records.
struct SourceInstrumentRegion {
  int art = 0;
  int keyLow = 0;
  int keyHigh = 127;
  int attack = 0;
  int sustainRate = 0;
  int sustainMode = 3;
  int releaseRate = 0;
  int volume = 127;
};

// ONE drum record: the 8-byte record both VERSION_3_x drivers read. The key is the record's INDEX in the
// kit - for FF8 the written note indexes it directly; for FF9 the note's absolute `pitchClass + 12*octave`
// does (docs/72 section 4, "no transpose").
struct SourceDrumRecord {
  int key = 0;
  int art = 0;
  int relUnity = 60;
  int attack = 0;
  int sustainRate = 0;
  int sustainMode = 3;
  int releaseRate = 0;
  int attenuation = 127;
  int panReverb = 0;  // raw +7: low 7 bits pan (0x40 = centre), bit 7 = reverb on
};

// ONE INSTRUMENT of the source song: the thing the instrument tab lists and the mapping modal maps.
//
//   row 0..15     a bank slot / instrument slot: a key-split multisample (`regions` non-empty)
//   row 100+art   a direct articulation selected by `A1` / `FE 0A` (`directArt` names it)
//   row 300       the drum kit (`drumKit`, and the kit itself is `SourceInstrumentSet::drums`)
struct SourceInstrument {
  int row = 0;
  int program = -1;  // the synthesized bank program that auditions this instrument
  std::string label;
  bool drumKit = false;
  int directArt = -1;
  std::vector<SourceInstrumentRegion> regions;
};

// THE WHOLE SET one document declares. `instruments` is what the pane/modal list; `drums` is the kit
// table itself (shared by the kit row, and needed by the oracle comparisons), and the two presence flags
// say whether the document has an instrument set / a drum table at all - several FF8 documents have
// neither, which is a fact the importer reports rather than inventing an empty list for.
struct SourceInstrumentSet {
  std::vector<SourceInstrument> instruments;
  std::vector<SourceDrumRecord> drums;
  bool hasInstrumentSet = false;
  bool hasDrumKit = false;
};

// The source bank program that plays `art` for an instrument row: the synthesized bank's programs are
// (art, composed-envelope) pairs, so one source articulation can name several. The first program carrying
// the art is the one an audition should use - it is what the mapping modal already sets as the row's
// `program`, and this helper lets the instrument tab resolve a REGION's sample the same way.
//
// `programArtIds` is the importer's own table (parallel to the bank's articulations), so the caller passes
// it in rather than this header depending on the import result type. -1 when the art has no program (a
// direct art the song never played, or a malformed id).
inline int sourceBankProgramForArt(const std::vector<int>& programArtIds, int art) noexcept {
  for (std::size_t i = 0; i < programArtIds.size(); ++i) {
    if (programArtIds[i] == art) return static_cast<int>(i);
  }
  return -1;
}

}  // namespace akseq::codec::akao
