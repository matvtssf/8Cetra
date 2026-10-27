// THE INSTRUMENT GROUPING A SOURCE BANK DECLARES: which regions belong to ONE instrument.
//
// WHY THIS EXISTS. The model's default shape is one instrument per articulation (FF4-FF7: a
// `ProgramChange` selects one sample, docs/12). Some source formats do not work that way. FFX's WD
// bank is the measured case (docs/123 §123.5): ONE instrument owns a chain of key regions, and a
// stereo piano is ten pairs of them, each half a separate region with its own sample and its own
// key-on pan. Flattened 1:1 - which is what `modelFromBank` used to do for every bank - that reads as
// "20 instruments", so the Instruments tab listed twenty rows of "WD 130 region N (instr 0)" for one
// piano.
//
// So a bank that HAS a grouping hands it over as this list, and the model is built from it: one
// `Instrument` per entry, its regions on `Instrument::regions`, its samples on `Instrument::samples`.
// A bank that has no such record leaves the list EMPTY, and an empty list is not "no instruments": it
// means the source format has no grouping to carry and the 1:1 model is the right description, which
// is what every PSF bank (FF7/FF8/FF9) and every cartridge build (FF4/FF5/FF6) does today.
//
// THE TYPES LIVE HERE, in `config`, rather than in `play::AkaoBank` or in an importer, because they
// are the MODEL's input: `play/akao_bank.h` includes this header to carry a bank's grouping and
// `config/instrument_model.h` includes it to consume one. Keeping them in this small header stops the
// model (a leaf layer) from having to include the Player's bank header to name its own input.
//
// IT IS A DESCRIPTION, NOT THE PLAYER'S DATA. Nothing here is read to sound a note: the Player resolves
// a program through `AkaoBank::articulations`/`programMap` exactly as before. The pan in particular is
// the source's KEY-ON pan in the player's per-note units (0 = hard left, 64 = centre, 127 = hard
// right), which for FFX is what `AkaoArticulation::percussionPan` already carries; the layout repeats
// it so a REGION row can show the pan the driver would write for that half of a stereo pair.

#pragma once

#include <string>
#include <vector>

namespace akseq::config {

// ONE REGION of a grouped instrument: the articulation that answers the key range, and the pan the
// source's driver writes for that region at key-on.
//
// `-1` for `articulation` means "this region names no sample" (a hole in the map), which the model
// keeps rather than silently dropping: the driver's own region table can have such an entry, and a
// row that exists but sounds nothing is a fact to show, not to invent around.
struct BankRegionLayout {
  int articulation = -1;  // SAMPLE id in the model = the bank's articulation index
  int keyLow = 0;         // 0..127 inclusive
  int keyHigh = 127;      // 0..127 inclusive; >= keyLow
  // THE REGION'S KEY-ON PAN, in the player's per-note units: 0 hard left, 64 centre, 127 hard right.
  // This is the same value the FFX importer writes into `AkaoArticulation::percussionPan`, so a row
  // cannot disagree with what a note on that region actually sounds.
  int pan = 64;
  // THE SOURCE'S OWN PAN BYTE, when the format has one (-1 when it does not). Kept beside the
  // converted value because the conversion is a LAW with exceptions (an FFX byte <= 127 is centre,
  // whatever it says), and a reader that wants to check the law needs the input it was applied to.
  int rawPan = -1;
};

// ONE INSTRUMENT of a grouped bank: the thing a `ProgramChange` selects, with the regions it assigns.
//
// `name` is the source's display label for the instrument ("WD 130 instrument 0"). An EMPTY name is
// allowed and means the source carries no name for it; the model then falls back to its numbered
// label, exactly as it does for an unnamed articulation.
struct BankInstrumentLayout {
  std::string name;
  std::vector<BankRegionLayout> regions;
  // WHETHER THIS INSTRUMENT IS ONE PIECE OF THE SOURCE'S PERCUSSION KIT.
  //
  // The flat 1:1 model has no way to say this: a drum row built from a snapshot is one articulation like
  // any other, and its only evidence used to be its NAME ("Drum 0"), which the kind classifier cannot
  // read - "drum" is not one of its families (config::inferInstrumentKindFromName reads "snare"/"kick"/
  // "maracas"/..., the words a game's own sample library uses). An N-SPC or Suzuki snapshot carries no
  // such library, so a percussion row there had no name that could make it a drum and the model reported
  // every row as melodic. A bank that DECLARES the grouping already knows which of its rows the driver
  // reaches through the percussion path, so it says so here and `modelFromBank` marks the instrument
  // `InstrumentKind::Drum` (docs/150).
  //
  // NOT A KEY. The note a kit piece plays is the ROW's own business (`AkaoArticulation::percussionPan`
  // and the row's unity key), not this record's: the model's `drumNote` stays `kDrumNoteAny` ("percussion,
  // unspecified") unless a user assigns one, exactly as it does for an FF4 row whose name the classifier
  // cannot place.
  bool drum = false;
};

}  // namespace akseq::config
