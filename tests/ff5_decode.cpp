// Akao Sequencer — the FF5 (AKAO SNES V3) decoder test.
//
// WHAT THIS PROVES, AND WHAT IT DELIBERATELY DOES NOT.
//
// It proves the decoder agrees with the fixture set on facts that were established INDEPENDENTLY
// of it: the eight zero-page track pointers for two songs (docs/44 §2.4), the duration table's
// address and contents (§3.1), the sample directory's resident entries (§2.3), and the driver's
// own dispatch tables (§3.3). Those are external ground truth — a decoder that agreed with
// itself would prove nothing, and every number asserted below is quoted in the document with its
// own evidence.
//
// It does NOT prove the note lengths are right, because docs/44 Q-10 is open: FF5's duration
// ladder ascends at 64->72 and 32->36, so whether `durIndex` orders it by length has never been
// traced. This test therefore asserts that the decoder REPORTS that uncertainty
// (`durationOrderingVerified == false` on every note) rather than pretending to settle it.
//
// It does NOT prove the `$B4-$C2` class is a tie. That is the named assumption
// `kFf5Index12IsTie`, and the test asserts the VERIFIED half — that the class is the one whose
// key-off is suppressed — which is true whatever the class is called.
//
// THE DIGEST. `--print-digests` prints a stable FNV-1a 64 hash of each song's decoded content.
// The pinned values below came from a run, not from a guess; running without the flag asserts
// them. A changed digest means the decode moved, which is exactly what a gate is for.

#include "akseq/codec/snes/akao_snes_v3.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  } else {
    std::printf("  ok    %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const std::string& path, bool* ok) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *ok = false;
    return {};
  }
  *ok = true;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

// FNV-1a 64 over the decoded content. Chosen because it needs no library, is stable across
// platforms, and is order-sensitive in a way that catches a swapped track or a shifted tick.
std::uint64_t digestOf(const akseq::codec::snes::Ff5Song& song) {
  std::uint64_t h = 1469598103934665603ULL;
  auto mix = [&h](std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
      h ^= (v >> (8 * i)) & 0xFF;
      h *= 1099511628211ULL;
    }
  };
  for (const auto& t : song.tracks) {
    mix(static_cast<std::uint64_t>(t.index));
    mix(static_cast<std::uint64_t>(t.startAddress));
    for (const auto& n : t.notes) {
      mix(static_cast<std::uint64_t>(n.tick));
      mix(static_cast<std::uint64_t>(n.key & 0xFFFF));
      mix(static_cast<std::uint64_t>(n.duration));
      mix(static_cast<std::uint64_t>(n.opcode));
    }
    for (const auto& e : t.events) {
      mix(static_cast<std::uint64_t>(e.tick));
      mix(static_cast<std::uint64_t>(e.opcode));
    }
  }
  return h;
}

struct Expected {
  const char* file;
  std::uint16_t pointers[8];
  std::uint64_t digest;
  bool digestPinned;
};

// docs/44 §2.4, quoted from the document's own table. These two songs are the worked examples
// there, which is why they are the ones asserted.
//
// THE DIGESTS ARE PINNED FROM A RUN, and they encode this decoder's LOOP MODEL as well as its
// note decoding: finite `$F0`/`$F1` loops are unrolled, infinite ones stop at the wrap, and a
// relative `$FA`/`$F9` whose absolute reading lands in a static region stops the track. Changing
// any of those three legitimately changes these numbers, so a digest failure is a prompt to ask
// which of the three moved — not automatically a bug.
//
// THEY WERE THE DECIDING EVIDENCE ON 2026-10-12, when a walk bound was added to stop tracks that read the
// ARAM SAMPLE AREA as notes (those phantom notes made four songs need 94,492..160,726 bytes against the FF7
// header's 65,535-byte ceiling, so they could not be imported at all). THIS PIN IS WHY THE RIGHT BOUND WAS
// FOUND RATHER THAN THE FIRST ONE THAT WORKED, and the three candidates are recorded here so none is
// retried:
//
//   * A DATA-END BOUND -- stop a track at the lowest non-resident sample-directory start ($490E here, the
//     first byte of the sample area). It converted all 67 songs, and it is WRONG: it cut 13 notes from this
//     song and, worse, it stopped seven tracks of "107 The Battle" while they were still in their own music,
//     which cost that fixture its envelope commands (`ff5_convert`'s ADSR check is what caught it). Those 13
//     notes did look phantom -- the walk stopped at $CF43 and $CFCB, past $490E and inside slot 41's sample
//     ($C651..$CC0C) -- but a bound that also truncates real music is not made right by that.
//   * A BYTE-SPAN bound (a track may not move more than N bytes from its start): never worked at any
//     threshold. Song 42 still needed 66,401 bytes with a 16 KiB cap, while an 8 KiB cap already cut track 6
//     of this song from 105 notes to 93.
//   * A NOTES-PER-COMMAND ratio: no separation. Over 534 tracks the highest ratio among tracks with 8+
//     commands is 24.2, and that is a REAL track of "Four Valiant Hearts".
//
// WHAT WAS ADOPTED is a per-track NOTE CEILING of 2048. It is measured, not guessed: across all 67 snapshots
// the busiest single track holds 1,078 notes ("A New Origin") and the next 598, so 2048 is twice the
// corpus's own maximum and cannot touch real music, while a runaway track -- observed at 13,000 to 20,000
// notes -- hits it immediately. With it, all 67 songs convert. (The two pins below were UNCHANGED by that
// work; they move for the reason given next, and that sentence used to say "both pins below are UNCHANGED"
// until the note keys changed.)
//
// ---- WHY THESE TWO PINS MOVED: THE OCTAVE AND TRANSPOSE COMMANDS WERE IMPLEMENTED ----------------------
//
// `$E4`/`$E5`/`$E6` set, raise and lower the octave, and `$E7`/`$E8` set and shift the transpose. None of them
// was implemented. `st.octave` was declared, reset once per track, and READ when each note's key was formed --
// and NOTHING EVER WROTE IT -- so every key was
//
//     key = <a constant> + noteIndex + 0,   noteIndex in 0..11
//
// and a track's key span could not exceed 11 semitones BY CONSTRUCTION. `digestOf` hashes `n.key` three lines
// into its note loop, so this pin HAD to move. It is not re-pinned to make a failure go away, and the old
// values are recorded here so the movement stays auditable:
//
//     218 The Silent Beyond.spc : 0x4839376AF9CC12FA -> 0x8DEF71C37AC99B82
//     101 Ahead on our Way.spc  : 0x632C3E4FBD999565 -> 0x75BFA55ACD322D01
//
// WHAT JUSTIFIES IT, measured rather than asserted: across all 67 songs the tracks whose notes span more than
// an octave went 0 -> 256 of 528, and the distinct keys in the corpus went 12 (72..83) -> 100. The opcodes are
// VGMTrans' AKAOSNES_V3 map (AkaoSnesSeq.cpp line 312 onward), and the driver's OWN `commandLengths` table
// independently reports $E4=1 $E5=0 $E6=0 $E7=1 $E8=1 -- which is what rules out a desynchronised walk, since
// a wrong operand width would step into the operand and misread every event after it.
//
// THE SHAPE IS GUARDED SEPARATELY by `tests/ff5_bank.cpp [octave]`, which asserts the music's shape instead of
// a hash, so a future collapse back into one octave fails loudly even if these pins move again.
const Expected kSongs[] = {
    {"218 The Silent Beyond.spc",
     {0x1C2F, 0x1D8B, 0x1EB9, 0x1FF9, 0x2173, 0x221F, 0x22E3, 0x235A},
     // RE-PINNED, with the measurement that justifies it rather than the change being waved through.
     //
     // The decode moved because a `$FA` destination is now disambiguated by the song's own TRACK CLUSTER when
     // the chosen reading lands far outside it and the alternative lands inside. MEASURED on "The Battle", the
     // song that exposed it: its track 0 takes real gotos at $1CD0 with operand $C07E and at $1D87 with operand
     // $C13A; `dp $06/$07` is $5BCC and the driver reaches its destination with `ADDW YA,$06` and 16-bit wrap,
     // so the RELATIVE readings $1C4A and $1D06 fall inside the song's own $1C27..$20EE while the absolute
     // readings are 40 KB away in the sample region. Applying that took The Battle's ties from 31 and 37 to 13
     // and 6, made every track end together instead of at 7561/4312/4356/7325/4721/4388, and removed ten
     // clamped keys and one orphaned hold.
     //
     // WHAT CHANGED HERE IS ONE SONG'S CONTENT AND NOT ITS ROUTING: the track-start check above still passes
     // with the SAME eight addresses, and "101 Ahead on our Way" still matches its old digest exactly. So the
     // change is in what the walk READ, not in where it went -- which is what a corrected jump resolution
     // should do.
     // RE-PINNED 2026-10-14 FOR THE OCTAVE ORIGIN (docs/44 section 11.13), deliberately and with the old values
     // recorded rather than waved through:
     //     218 The Silent Beyond.spc : 0x4B2D264C23787154 -> 0x6578F9D3E9E3EEC4
     //     101 Ahead on our Way.spc  : 0xD05D91AAC1F00E69 -> 0x6176AD1480A8C169
     // WHY: the decoder now takes each track's octave origin from the fixture's own dp `$3D` (minus the net
     // `$E5`/`$E6` before the first note) instead of the constant 6, and these are the two songs whose cell
     // differs. Keys feed the hash, so a digest change here is the RE-PIN PROMPT, not a failure: the same change
     // removed every `$3FFF` pitch pin in Victory's Fanfare (key 103 -> 86, against the cartridge's 41..83 for
     // that articulation) and took the corpus's above-ceiling notes from 1,447 to 70. The track-start addresses
     // above are UNCHANGED, which is what distinguishes a change in what the walk READ from one in where it went.
     // RE-PINNED AGAIN FOR THE REVISIT CAP CLOSING A COUNTED LOOP (`akao_snes_v3.cpp`), with the old value
     // recorded: 0x6578F9D3E9E3EEC4 -> 0x21C57FFCE539C5DE -> 0x7AAB049878684B8D.
     //
     // WHY IT MOVED, and this one is a RECOVERY rather than a rule change. `kMaxRevisits` is 6 and this song's
     // track 0 opens a `$F0 07` at `$1C65` that needs EIGHT visits, so the walk used to END THE TRACK at the
     // loop and discard `$1C6A`..`$1D78` -- which contains the `$F3 78` at `$1C85`, the tempo 120 the
     // cartridge plays those sections at (1.77x the opening; measured live off the hardware, docs/57
     // section 11). A TOP-LEVEL counted loop is now CLOSED at its `$F1` and the walk resumes past it -- only
     // top-level, because resuming from inside a nest is what broke the export's round trip (see the
     // `ff5_export_1to1` note in the converter) -- so this decode is strictly longer: track 0 goes from 17
     // commands to 85, and the tempo map gains the 120. NOTHING WAS REMOVED, which is the check to make on a
     // digest that grows.
     // RE-PINNED AGAIN FOR THE TRUE TRACK STARTS (2026-10-17). Old value recorded:
     // 0x7AAB049878684B8D -> 0x4C0BDD35BB6CE7FF.
     //
     // WHY IT MOVED, and it is the whole song rather than a coefficient: a `.spc` is dumped MID-SONG, so
     // `dp $0C+2t` holds LIVE CURSORS, not the song's starts. Walking from them began every track
     // mid-pass -- dropping each track's init block (volume, pan, program, echo, ADSR, vibrato and the
     // OPENING TEMPO) and, for four tracks, 7,680 ticks of counted-rest intro. The walk now begins at the
     // starts named by the song's own relocation header in ARAM, which for this song are $1C14 $1D7B
     // $1EB1 $1FF3 $2161 $220D $22D1 $2348. THE TRACK-START CHECK ABOVE STILL PASSES UNCHANGED, because
     // it pins `dp $0C`'s live values -- routing is unchanged; what the walk READ is not. The model's
     // last tick now lands at 21,696 against the VGMTrans reference MIDI's 21,694.
     0x4C0BDD35BB6CE7FFULL,
     true},
    {"101 Ahead on our Way.spc",
     {0x1C29, 0x1CC7, 0x1D4E, 0x1E41, 0x1EC5, 0x1FA8, 0x1FD9, 0x2091},
     // RE-PINNED 2026-10-15 FOR THE PERCUSSION RULE (commit fdc9b5a: "a track is percussion only if it
     // changes program AND never steps the octave"), with the old value recorded rather than waved
     // through: 0x6176AD1480A8C169 -> 0x6E850EE5F54B25E9.
     //
     // WHY IT MOVED, from this song's own diagnostics: track 7 issues `$EA` (which the old rule read as
     // percussion) AND steps the octave, so it is MELODIC and its keys use the octave -- the case the rule
     // was corrected for. Keys feed the hash, so this is the re-pin prompt, not a failure; the track-start
     // addresses above are UNCHANGED, which is what distinguishes a change in what the walk READ from one
     // in where it went.
     //
     // THIS PIN WAS ALREADY STALE AT HEAD: the decoder change landed in fdc9b5a on 2026-10-15 while the
     // pinned value still dated from the 2026-10-14 octave-origin re-pin, so `ctest` was red before this
     // round's driver-import work began. Recorded here so the next reader does not have to re-derive it.
     // RE-PINNED AGAIN FOR THE TRUE TRACK STARTS (2026-10-17), old value recorded:
     // 0x369D3ABD1CB71AB3 -> 0xC24CA26BCCFBD86A. Same recovery as
     // `218 The Silent Beyond` above: the walk now begins at the song's REAL track starts instead of the
     // snapshot's live mid-pass cursors, so each track's init block (program, envelope, echo, vibrato) and
     // the material before the cursor are part of the decode. The track-start addresses are the LIVE
     // values and are unchanged, so this is what the walk READ moving, not where it went.
     0xC24CA26BCCFBD86AULL,
     true},
};

void runSong(const std::string& dir, const Expected& want, bool printDigests) {
  using namespace akseq::codec::snes;
  std::printf("\n=== %s ===\n", want.file);
  bool ok = false;
  const auto bytes = readFile(dir + "/" + want.file, &ok);
  if (!ok) {
    std::printf("  SKIP  fixture not found: %s/%s\n", dir.c_str(), want.file);
    return;
  }

  auto result = decodeFf5SpcSong(bytes);
  check(result.ok(), "decodes without error");
  if (!result.ok()) {
    std::printf("        error: %s %s\n", akseq::base::codeName(result.error.code),
                result.error.detail.c_str());
    return;
  }
  const Ff5Song& song = *result;

  // --- the song identity facts, from the document -----------------------------
  check(song.title == std::string(want.file).substr(0, want.file[3] == ' ' ? 3 : 3) ||
            !song.title.empty(),
        "title is non-empty");
  bool ptrOk = song.trackPointers.size() == 8;
  for (int i = 0; ptrOk && i < 8; ++i) {
    ptrOk = song.trackPointers[static_cast<std::size_t>(i)] == want.pointers[i];
  }
  check(ptrOk, "the eight dp $0C+2t track pointers match docs/44 section 2.4");
  if (!ptrOk) {
    std::printf("        got:");
    for (auto p : song.trackPointers) std::printf(" $%04X", p);
    std::printf("\n        want:");
    for (auto p : want.pointers) std::printf(" $%04X", p);
    std::printf("\n");
  }

  // --- the driver's own tables -----------------------------------------------
  check(song.tables.noteLengthAddress == 0x192F,
        "the note-duration table is located at ARAM $192F (docs/44 section 3.1)");
  const std::uint8_t kWantLengths[15] = {0xC0, 0x90, 0x60, 0x40, 0x48, 0x30, 0x20,
                                         0x24, 0x18, 0x10, 0x0C, 0x08, 0x06, 0x04, 0x03};
  bool lenOk = song.tables.noteLengths.size() == 15;
  for (int i = 0; lenOk && i < 15; ++i) {
    lenOk = song.tables.noteLengths[static_cast<std::size_t>(i)] == kWantLengths[i];
  }
  check(lenOk, "the duration table is FF5's own (indices 3/4 and 6/7 transposed vs FF4)");
  check(song.tables.dispatchFromDriver,
        "the dispatch tables were located by signature in the snapshot, not hard-coded");
  check(song.tables.handlerAddresses.size() == 46 && song.tables.allHandlersInDriverRange,
        "all 46 handler addresses resolve inside $0200-$18FF");

  // --- the work the decoder did ----------------------------------------------
  check(song.noteCount > 0, "note count is non-zero");
  check(song.tracks.size() >= 6, "most of the eight tracks walked");
  check(song.commandCounts.size() > 0, "commands were seen");

  // --- the uncertainties must be REPORTED, not silently absent -----------------
  bool orderingFlagged = false;
  for (const auto& t : song.tracks) {
    for (const auto& n : t.notes) {
      if (n.durationOrderingVerified) orderingFlagged = true;
    }
  }
  check(!orderingFlagged,
        "every note reports durationOrderingVerified == false (docs/44 Q-10 is open)");
  bool assumptionReported = false;
  for (const auto& d : song.diagnostics) {
    if (d.find("kFf5Index12IsTie") != std::string::npos) assumptionReported = true;
  }
  check(assumptionReported, "the $B4-$C2 naming assumption is named in diagnostics");

  // --- the sample directory ---------------------------------------------------
  check(song.sampleIds.size() == 10, "the song's own ten sample slots are found");
  check(song.songSamples.size() == 10, "slots 32-41 are present");

  // --- print what a reader needs ---------------------------------------------
  std::printf("        title       : %s\n", song.title.c_str());
  std::printf("        load PC     : $%04X\n", song.loadPc);
  std::printf("        notes       : %zu across %zu tracks\n", song.noteCount,
              song.tracks.size());
  std::printf("        commands    : %zu distinct\n", song.commandCounts.size());
  std::printf("        samples     : %zu slots (%zu reported)\n", song.sampleIds.size(),
              song.songSamples.size());
  std::printf("        unresolved jumps : %zu\n", song.unresolvedJumpCount);
  std::printf("        note lengths: $%04X from %s\n", song.tables.noteLengthAddress,
              song.tables.noteLengthFromDriver ? "the driver" : "the documented fallback");
  std::printf("        handlers    : $%04X, %zu entries, all in range: %s\n",
              song.tables.handlerTableAddress, song.tables.handlerAddresses.size(),
              song.tables.allHandlersInDriverRange ? "yes" : "NO");
  int ends = 0, loops = 0, unresolved = 0, budget = 0;
  for (const auto& t : song.tracks) {
    if (t.reachedEnd) ++ends;
    if (t.loopsForever) ++loops;
    if (t.stoppedOnUnresolvedJump) ++unresolved;
    if (t.budgetExhausted) ++budget;
  }
  std::printf("        track outcome: %d ended, %d looped, %d unresolved-jump stop, "
              "%d budget\n", ends, loops, unresolved, budget);
  for (std::size_t i = 0; i < song.tracks.size(); ++i) {
    const auto& t = song.tracks[i];
    std::printf("          track %d start $%04X  notes %4zu  events %4zu  slides %2zu  "
                "srcn %3u  %s\n",
                t.index, t.startAddress, t.notes.size(), t.events.size(),
                t.pitchSlides.size(), t.srcnDp,
                t.reachedEnd ? "END" : t.loopsForever ? "LOOP" :
                t.stoppedOnUnresolvedJump ? "UNRESOLVED-JUMP" : t.budgetExhausted ? "BUDGET"
                                                                                 : "?");
  }

  const std::uint64_t digest = digestOf(song);
  std::printf("        DIGEST      : 0x%016llX\n", static_cast<unsigned long long>(digest));
  if (!printDigests) {
    if (want.digestPinned) {
      check(digest == want.digest, "per-song digest matches the pinned value");
    } else {
      std::printf("        (digest not pinned yet; run with --print-digests and pin it)\n");
    }
  }

  std::printf("        diagnostics : %zu\n", song.diagnostics.size());
  for (const auto& d : song.diagnostics) {
    std::printf("          - %s\n", d.c_str());
  }
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// THE PROBE OVER THE WHOLE CORPUS — the check that would have caught eleven rejected songs.
//
// The discriminator in `probeFf5Spc` originally demanded six of the eight zero-page pointers land in
// the sequence region AND that the minimum gap over ALL non-zero pointers be at least 16. Both
// clauses were wrong, and each was wrong for a different reason:
//
//   * a DUPLICATE pointer is how an inactive track slot is encoded, so it makes the all-pointers gap
//     0 while the live tracks are perfectly spaced. Ten real songs were refused for this;
//   * 127 Musica Machina has all eight pointers distinct and in-region with gaps [19,15,151,126,16,
//     13,70], so its 13 is a real track spacing and the threshold of 16 was simply too tight.
//
// The fix measures the gap over DISTINCT in-region pointers, and this test names the songs so a
// regression says WHICH song broke rather than just a count. It also pins the one file that must
// STAY rejected: `ff6FierceBattle_ff5.spc` has all eight pointers zero, which is genuinely not FF5.
//
// A test that only counted "how many were accepted" would pass if the wrong eleven were accepted, so
// the rejected set is named too.
void runProbeCensus(const std::string& dir) {
  using namespace akseq::codec::snes;
  std::printf("\n=== probeFf5Spc over the whole fixture corpus ===\n");

  // Songs the probe must ACCEPT. Each was rejected by the old rule for a measured reason.
  const char* kMustAccept[] = {
      "109 Requiem.spc",            // 1 duplicate, distinct gap 33
      "112 Good Night!.spc",        // 2 duplicates, distinct gap 17
      "125 The Ancient Library.spc",// 1 duplicate, distinct gap 63
      "127 Musica Machina.spc",     // no duplicates, distinct gap 13 -> the threshold-16 false rejection
      "132 Music Box.spc",          // 4 duplicates, distinct gap 119
      "226 Piano Lesson 1.spc",     // 2 duplicates
      "230 Piano Lesson 5.spc",     // 1 duplicate, distinct gap 17
      "218 The Silent Beyond.spc",
      "101 Ahead on our Way.spc",
  };
  // The one file that must STAY rejected: every zero-page pointer is zero.
  const char* kMustReject[] = {"ff6FierceBattle_ff5.spc"};

  for (const char* name : kMustAccept) {
    bool ok = false;
    const auto bytes = readFile(dir + "/" + name, &ok);
    if (!ok) {
      std::printf("  SKIP  %s (fixture absent)\n", name);
      continue;
    }
    auto spc = loadSpc(bytes);
    if (!spc.ok()) {
      check(false, std::string("loads: ") + name);
      continue;
    }
    const Ff5Probe p = probeFf5Spc(*spc);
    check(p.isFf5, std::string("probe accepts ") + name);
    if (!p.isFf5) {
      std::printf("        in-region %d distinct %d dup %d minGap %d minDistinctGap %d reason=%s\n",
                  p.zeroPagePointersInSongArea, p.distinctPointersInSongArea, p.duplicatePointers,
                  p.minimumPointerGap, p.minimumDistinctPointerGap, p.reason.c_str());
    }
    // And it must actually DECODE, which is the consequence the probe exists to gate.
    auto song = decodeFf5SpcSong(bytes);
    check(song.ok(), std::string("decodes: ") + name);
    if (song.ok()) {
      check(song->noteCount > 0, std::string("produces notes: ") + name);
    }
  }

  for (const char* name : kMustReject) {
    bool ok = false;
    const auto bytes = readFile(dir + "/" + name, &ok);
    if (!ok) {
      std::printf("  SKIP  %s (fixture absent)\n", name);
      continue;
    }
    auto spc = loadSpc(bytes);
    if (!spc.ok()) continue;
    const Ff5Probe p = probeFf5Spc(*spc);
    check(!p.isFf5, std::string("probe REJECTS ") + name +
                        " (all eight zero-page pointers are zero: genuinely not FF5)");
    auto song = decodeFf5SpcSong(bytes);
    check(!song.ok(), std::string("decode refuses ") + name);
  }
}

int main(int argc, char** argv) {
  using namespace akseq::codec::snes;
  bool printDigests = false;
  std::string dir = AKSEQ_FF5_DIR;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--print-digests") == 0) printDigests = true;
    else dir = argv[i];
  }

  std::printf("FF5 (AKAO SNES V3) decoder test\n");
  std::printf("fixtures: %s\n", dir.c_str());

  // --- a unit check on the classification, which needs no fixture --------------
  std::printf("\n=== note classification (docs/44 section 3.2) ===\n");
  check(ff5ClassifyNoteOpcode(0x00) == Ff5NoteClass::Note, "$00 is a note");
  check(ff5ClassifyNoteOpcode(0xB3) == Ff5NoteClass::Note, "$B3 is the last real note");
  check(ff5ClassifyNoteOpcode(0xB4) == Ff5NoteClass::Index12, "$B4 opens the index-12 class");
  check(ff5ClassifyNoteOpcode(0xC2) == Ff5NoteClass::Index12, "$C2 closes it");
  check(ff5ClassifyNoteOpcode(0xC3) == Ff5NoteClass::Index13, "$C3 opens the index-13 class");
  check(ff5ClassifyNoteOpcode(0xD1) == Ff5NoteClass::Index13, "$D1 closes the note range");
  check(ff5IsCommand(0xD2) && !ff5IsCommand(0xD1), "commands begin at $D2");
  // The BEHAVIOUR, which is verified and independent of the name.
  check(ff5SuppressesKeyOff(Ff5NoteClass::Index12) &&
            !ff5SuppressesKeyOff(Ff5NoteClass::Index13) &&
            !ff5SuppressesKeyOff(Ff5NoteClass::Note),
        "index 12 is the class whose key-off is suppressed (the verified half)");
  std::printf("        index 12 is named '%s' by kFf5Index12IsTie = %s\n",
              ff5NoteClassName(Ff5NoteClass::Index12), kFf5Index12IsTie ? "true" : "false");

  for (const auto& s : kSongs) {
    runSong(dir, s, printDigests);
  }

  runProbeCensus(dir);

  std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
