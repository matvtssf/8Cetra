// Akao Sequencer — the music system driver registry.
//
// =============================================================================
// Why this exists, in the user's words
// =============================================================================
//
//   "Put a 'Driver Mode' label and value. Just like New Song, all drivers listed will be 'future'
//    except for FF7. Our current driver is FF7 as this is our starting point, but please architect it
//    knowing that in the future, we will be adding other music systems. (We might even do something
//    crazy and import NES/Famicom/2A03 music systems. In fact, please add Final Fantasy 1, 2 and 3 to
//    the list as To-Dos.)"
//
//   "Final Fantasy 8 and 9 use channel priority systems where it doesn't map, it just finds the
//    lowest channel priority and utilizes that, it doesn't matter what channel it is."
//
// So a DRIVER is a music system: a thing with its own channel allocation rule, its own hardware
// output width, and its own memory budget. The registry is portable data with no window handle and no
// file I/O, which is what lets it be asserted instead of eyeballed — the same reason `view/` is
// separate from `app/`.
//
// =============================================================================
// THREE NUMBERS, NOT ONE, AND THAT IS THE WHOLE POINT
// =============================================================================
//
// The user drew the distinction explicitly: "we need to keep track of both the Track count, and the
// hardware channel count. The reason of course is some songs may have more than 24 tracks but only
// output on the hardware's maximum. PSF can only output to 24 channels. SPC export ... can only
// output to 8 channels."
//
//   * TRACK COUNT belongs to the SONG. It is how many parts the music is written in, and it is not
//     limited by anything: a song may have 30 tracks and still play on a 24-voice chip because the
//     allocation rule mixes them down.
//   * CHANNEL COUNT belongs to the DRIVER. It is how many voices the hardware can sound at once.
//   * ARAM is the hardware's sample memory. Running out does not drop notes — the driver streams and
//     overlaps — but it is the number a musician needs on screen, which is why the user asked for a
//     meter rather than enforcement: "We should not have limits (everything should always play back),
//     but we should show hardware limits at the very least."
//
// Collapsing these into one number is the mistake this header exists to prevent.
//
// =============================================================================
// THE AKAO VERSIONS ARE NOT A GUESS
// =============================================================================
//
// The `akaoVersion` field is quoted from the reference implementation's own enum
// (`scratch/vgmtrans/src/main/formats/Akao/AkaoFormatVersion.h`), which names the game each version
// was written for in a comment beside it:
//
//   VERSION_1_0  Final Fantasy 7
//   VERSION_3_1  Final Fantasy 8   (also Chocobo Racing, SaGa Frontier 2, Racing Lagoon)
//   VERSION_3_2  Final Fantasy 9   (also Legend of Mana, Front Mission 3, Chrono Cross,
//                                   Vagrant Story, Final Fantasy Origins - Final Fantasy 2)
//
// FF8's and FF9's entries below therefore carry the version their music is actually encoded in, which
// is what makes "migrate the driver" a real operation rather than a label change.
//
// WHAT IS NOT CLAIMED. The channel-priority mechanism itself — the alternation that lets an ADSR
// release ring out, and FF8/FF9's lowest-priority allocation — is recorded here as a CAPABILITY of
// each driver and as a TODO, NOT as implemented behaviour. Nothing in `core/` allocates voices by
// priority yet. Naming the flag is what stops the UI from implying otherwise.
//
// THIS PARAGRAPH USED TO SAY "the player maps one track to one voice", AND THAT IS NO LONGER TRUE OF
// THE WHOLE TRACK. FF7's own `0xF4 OverlayVoiceOn` makes a track sound on TWO voices at once — its own
// plus a second holding a different articulation — and that is implemented now (docs/21, docs/22 item
// 2.1 and section 3.4). What remains unimplemented is PRIORITY: the second voice is allocated once, to
// the lowest free voice, when the overlay is armed, rather than being re-chosen per note by an ADSR or
// a priority rule. So `OneToOne` below still describes how a track's PRIMARY voice is chosen, and the
// second voice is an addition to it rather than a replacement for it.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace akseq::config {

// The AKAO driver generation a music system's data is encoded in. Values are the reference
// implementation's own ordering (`AkaoPs1Version`), so `driver.akaoVersion` can be compared and shown
// without a second naming scheme.
enum class AkaoVersion : std::uint8_t {
  Unknown = 0,
  V1_0 = 1,  // Final Fantasy 7
  V1_2 = 3,  // Front Mission 2, Chocobo's Mysterious Dungeon
  V2 = 4,    // Parasite Eve
  V3_0 = 5,  // Another Mind
  V3_1 = 6,  // Final Fantasy 8
  V3_2 = 7,  // Final Fantasy 9
};

// HOW A DRIVER DECIDES WHICH VOICE A NOTE USES. This is the user's own distinction, stated twice:
// "channels are typically mapped 1 to 1 in this driver", and of FF8/FF9 "it doesn't map, it just
// finds the lowest channel priority and utilizes that, it doesn't matter what channel it is."
enum class ChannelAllocation : std::uint8_t {
  // Track N always sounds on voice N. FF7's model, and the one this application implements today.
  OneToOne = 0,
  // Track N prefers voice N, but a track whose ADSR release is still ringing may be moved to a free
  // voice so the release is not cut off. The user's words: "there is some driver features which can
  // technically start using channel priority (Tifa's Theme for example has a setting that can make a
  // channel alternate so that a ADSR release setting can ring out)."
  OneToOneWithReleaseAlternation = 1,
  // No mapping at all: the lowest-priority free voice is taken, whatever the track is. FF8 and FF9.
  LowestPriority = 2,
};

// HOW FAR ALONG A DRIVER IS. Only `Current` is playable; the rest are on the roadmap and the UI must
// say so rather than offering a driver that silently does nothing.
enum class DriverStatus : std::uint8_t {
  Current = 0,  // the driver this build implements and plays
  Future = 1,   // a music system this project intends to support
  Todo = 2,     // named by the user as a target, with no design work started
};

// One driver's hardware budget. Kept as a struct rather than three loose fields because these three
// numbers travel together and are compared together.
struct DriverBudget {
  // How many voices the hardware can sound at once. PSF's ceiling is 24 (the SPU has 24 voices);
  // SPC's is 8.
  int channels = 24;
  // Sample memory, in bytes. 512 KiB for the PlayStation SPU.
  std::uint32_t aramBytes = 512u * 1024u;
  // How many tracks this driver can address at all, or 0 for "no architectural limit". The FF7 driver
  // addresses 16 by default and 24 in the end credits (user: "The end credits theme uses 24
  // channels"), and the format's own track-allocation mask is what bounds it.
  int maxTracks = 0;
};

struct MusicSystemDriver {
  std::string_view id;      // stable, persisted in the settings file; never translated
  std::string_view title;   // a catalogue key, so the driver list is translated like everything else
  AkaoVersion akaoVersion = AkaoVersion::Unknown;
  DriverStatus status = DriverStatus::Future;
  ChannelAllocation allocation = ChannelAllocation::OneToOne;
  DriverBudget budget{};
  // DOES THIS DRIVER NEED THE CHANNEL-PRIORITY EFFECT? Set for the drivers above and shown in the UI
  // as a TODO. It is a statement about the driver, not about this build: the effect is not
  // implemented for any of them yet.
  bool channelPriorityEffect = false;
  // Does this driver's release behaviour require an alternation (the 1:1-with-alternation row above)?
  // Separate from the effect flag because a driver can allocate lowest-priority-only without the
  // per-note alternation, and the user described both.
  bool adsrReleaseAlternation = false;

  // =========================================================================
  // DOES THIS DRIVER HAVE A LEGATO MODE? — the flag the 2A03 import now reads
  // =========================================================================
  //
  // The user's request, 2026-10-11: "all 2A03 imports should have legato (not slur) mode enabled if the
  // output driver supports it ... This will make the NES songs sound a bit more authentic."
  //
  // WHY IT IS RIGHT FOR A 2A03 SOURCE, in one paragraph: an AKAO note byte sounds for `delta - 2`
  // ticks unless slur or legato is in force (`akao_seq.cpp:276`, `tools/vgmref/vgmref_akao.py:363`),
  // and a NES driver's channel-write per note has no such gap — it re-writes `$4000` duty+volume and
  // `$4002/$4003` period, so the note sounds its whole written span and the envelope RE-ATTACKS. Of
  // the two switches that suppress the cut, only legato keeps the re-attack. Measured on this driver
  // by A/B on the user's own files (docs/10 §10.5.3): with legato off, `205 Farm Boy` keys on exactly
  // as many times (455) and writes 330 MORE key-offs; with slur off, `314 Tango of Tears` keys on 74
  // more times with the same pitch writes. So legato = "do not cut", slur = "do not cut, and do not
  // re-attack either" — and slur is exactly the wrong switch here, because a voice that is never
  // re-attacked never applies the volume macro a NES import writes at each note (the user's reports:
  // "ADSRs seem to have notes releasing when release should be instant", "I'm not hearing any volume
  // expression set for the macros"). `nes_to_akao.cpp` opened every track with SlurOff for that
  // reason; it opens with LegatoOn now.
  //
  // WHY IT IS A DRIVER FIELD AND NOT A CONSTANT IN THE CODEC: the user's own second half — "it could
  // import it and the driver could just ignore the commands if it doesn't support it" — is NOT safe
  // for this format, and the repository has already paid to learn that. docs/10 §10.5.3's method note:
  // twelve slur bytes in Tango of Tears rewritten as `0xF3` ("unknown meaning, but harmless" in
  // docs/02) produced 22 key-ons instead of 93 — the music fell apart while the file still decoded to
  // the same events. An unknown opcode is harmless to OUR decoder, not to the driver. So an import
  // must ask, and the answer is data.
  //
  // WHO ANSWERS TRUE, AND WHO CANNOT:
  //   * VERSION_1_0 (FF7) — yes, `0xD0`/`0xD1` exist and the cut is real. Measured, above.
  //   * VERSION_1_2 / VERSION_2 — not in this registry yet; the same law (`version < 3.0`) applies,
  //     so they would answer yes too, and `legatoClaimsAreHonest` below allows it.
  //   * VERSION_3_x (FF8/FF9) — no. Below VERSION_3_0 the note's length is implicit in the delta table
  //     and the driver cuts it; from VERSION_3_0 the note byte carries its own length
  //     (`vgmref_akao.py:341`) and there is no cut for legato to suppress, so a flag here would be
  //     claiming an effect that does not exist (and `0xD0`'s meaning in those generations is
  //     unverified).
  //   * The SNES AKAO V1 line (FF4/FF5/FF6) — no, and this one is stated by our own decoder:
  //     `akao_snes_v1.cpp:1192` — "V1 has no slur or legato command, so the reference's slur branch is
  //     unreachable". Also `AkaoVersion::Unknown` for all three.
  //   * The 2A03 rows (FF1/FF2/FF3) — no. They are SOURCES; their engines have no such switch, and the
  //     whole point of this field is what an OUTPUT format can do.
  bool legatoMode = false;
};

// The registry, in the order the UI shows it: the driver that WORKS first, then the ones that are
// coming, then the ones the user named as targets. Ordering is data, not a sort in the view, so the
// list cannot disagree with itself in two places.
inline constexpr MusicSystemDriver kDrivers[] = {
    // FF7 is the starting point and the only driver this build plays. 16 tracks is the in-game norm;
    // the end-credits theme uses 24, and the format's track mask is what bounds it — hence maxTracks
    // 24 rather than 16. `adsrReleaseAlternation` is true because the user named it for THIS driver
    // ("Tifa's Theme for example"), even though OneToOne is the norm.
    //
    // `legatoMode` is TRUE for FF7 and true only here: `0xD0 LegatoOn`/`0xD1 LegatoOff` are in its
    // VERSION_1_0 opcode table and the driver honours them (docs/10 §10.5.3). Every 2A03 import now
    // opens its converted tracks with it — see the long note on the field.
    {"ff7", "driver.title.ff7", AkaoVersion::V1_0, DriverStatus::Current,
     ChannelAllocation::OneToOneWithReleaseAlternation, {24, 512u * 1024u, 24}, true, true, true},

    {"ff8", "driver.title.ff8", AkaoVersion::V3_1, DriverStatus::Future,
     ChannelAllocation::LowestPriority, {24, 512u * 1024u, 24}, true, false},

    {"ff9", "driver.title.ff9", AkaoVersion::V3_2, DriverStatus::Future,
     ChannelAllocation::LowestPriority, {24, 512u * 1024u, 24}, true, false},

    // THE NES/SNES LINE. FF1 and FF2 first appeared on the Famicom/NES, where the 2A03 gives three
    // tone channels plus noise and DPCM; FF3 (and FF2 on the Famicom too) is the NES. The user's
    // "we might even do something crazy and import NES/Famicom/2A03 music systems" is why they are on
    // the list — and why the budget below is the NES's, not the PlayStation's.
    //
    // THEY ARE `Future`, NOT `Todo`, AND THAT IS THE USER'S DECISION. "Under New Song, why use future and todo?
    // use Future for everything." Two words for one state made the list read as two shelves when it is one:
    // everything here except FF7 is a music system this project intends to support, at whatever distance. The
    // `Todo` status survives as an enumerator but no entry uses it — see the enum's own comment.
    {"ff1", "driver.title.ff1", AkaoVersion::Unknown, DriverStatus::Future,
     ChannelAllocation::LowestPriority, {5, 0, 5}, false, false},

    {"ff2", "driver.title.ff2", AkaoVersion::Unknown, DriverStatus::Future,
     ChannelAllocation::LowestPriority, {5, 0, 5}, false, false},

    {"ff3", "driver.title.ff3", AkaoVersion::Unknown, DriverStatus::Future,
     ChannelAllocation::LowestPriority, {5, 0, 5}, false, false},

    // FF4, FF5 AND FF6 WERE MISSING ENTIRELY. The user: "Where's FF4 5 and 6's listings?" — the list jumped
    // from the NES line (FF1-3) to the PlayStation one (FF7-9), which is not a line at all: FF4, FF5 and FF6
    // are the Super Famicom/SNES trilogy, and the Sound System those games use is the direct ancestor of the
    // AKAO engine FF7's driver grew out of. They belong between the two, and they are `Future` for the same
    // reason as everything else that is not FF7.
    //
    // The SNES's SPC700 gives eight voices and 64 KiB of sample RAM, so that is their budget — a different
    // memory model from the PlayStation's 512 KiB, which is exactly the kind of fact this table exists to
    // keep in one place rather than in three dialogs.
    //
    // FF4 IS `Current` AND THAT CORRECTS A LIE THE LIST WAS TELLING. FF4 has been implemented end to end for
    // several rounds — `akao_snes_v1.cpp` decodes the `.spc` and the ROM, the mapping modal has its own
    // transpose column and two audition columns, and `--selftest-snes-modal` exists — while this entry still
    // said `Future`, so the driver list told the user "not supported" about the driver they were using. The
    // declaration is `Current`; `aramBytes` is the SPC's real 64 KiB, which is what distinguishes a supported
    // entry from a placeholder (see `supportedEntriesAreHonest`). Nothing about the STATUS gates the import:
    // the ROM path sets `driverId_ = "ff4"` on its own, which is exactly why the wrong status could sit here
    // unnoticed for so long.
    {"ff4", "driver.title.ff4", AkaoVersion::Unknown, DriverStatus::Current,
     ChannelAllocation::LowestPriority, {8, 64u * 1024u, 8}, false, false},

    // FF5 IS `Current` NOW, and the entry's own numbers were already right.
    //
    // The three numbers are FACTS ABOUT THE HARDWARE rather than claims about our code: the SPC700 has eight
    // voices and 64 KiB of ARAM, and FF5 uses all eight (docs/44 §2.1 -- `dp $BF` takes all eight bits, and
    // the eight zero-page track pointers resolve for every song). Eight tracks is the format's own ceiling:
    // the header is eight pointers and nothing more.
    //
    // WHAT CHANGED, and why the status had to: a user opening an FF5 ROM song saw the SONG INFO pane report
    // the PLAYSTATION's hardware -- "PS1 SPU", "ARAM PSX", and a "512 KiB" budget -- because `runningDriver()`
    // answered with the editing target and nothing had told the shell this song came from a Super Famicom.
    // That is the whole defect this status was blocking: with FF5 left `Future`, `runningDriver()` refused it
    // and fell through to FF7. The import itself did not depend on the status, which is exactly how a wrong
    // status can sit unnoticed -- the same trap FF4's entry documents above.
    //
    // `akaoVersion` stays `Unknown` DELIBERATELY. The field quotes VGMTrans's PlayStation-authored
    // `AkaoFormatVersion` enum, whose values are VERSION_1_0/3_1/3_2 and name FF7/FF8/FF9. FF5 is AKAO SNES
    // V3 -- a different enum from a different codebase (docs/44 §1) -- and putting `V3_1` here because the
    // strings look similar would be a category error: it would make "migrate the driver" a label change
    // that silently targeted the PlayStation reverb. FF4's entry carries `Unknown` for the same reason.
    {"ff5", "driver.title.ff5", AkaoVersion::Unknown, DriverStatus::Current,
     ChannelAllocation::LowestPriority, {8, 64u * 1024u, 8}, false, false},

    // FF6 IS `Current` NOW, and the entry's numbers were already right for the same reason FF5's are:
    // eight SPC700 voices, 64 KiB of ARAM, and eight tracks because the V4 header is eight pointers.
    //
    // WHAT THIS STATUS UNBLOCKS is the same defect FF5's entry documents, and it would have been identical:
    // `runningDriver()` answers with the editing target unless the song's driver id is `Current`, so with
    // FF6 left `Future` an FF6 song's Song Info pane would have reported the PLAYSTATION's hardware --
    // "PS1 SPU", "ARAM PSX", a 512 KiB budget -- while the import itself worked. The import never depends
    // on this status, which is exactly how a wrong status sits unnoticed.
    //
    // `akaoVersion` stays `Unknown` for the reason FF4's and FF5's do: the field quotes VGMTrans's
    // PLAYSTATION-authored enum (VERSION_1_0/3_1/3_2). FF6 is AKAO SNES V4 -- a different enum from a
    // different codebase (docs/49 section 1) -- so `UnsupportedVersion`-style guesses are a category error.
    {"ff6", "driver.title.ff6", AkaoVersion::Unknown, DriverStatus::Current,
     ChannelAllocation::LowestPriority, {8, 64u * 1024u, 8}, false, false},
};

// The driver this build implements. Named once, so the fallback cannot differ between the New Song
// dialog, the Song tab and a settings file that names a driver that no longer exists.
inline constexpr std::string_view kDefaultDriverId = "ff7";

// =============================================================================
// WHICH CHIP THE ARAM PANE IS TALKING ABOUT
// =============================================================================
//
// The pane's label answers one question: whose memory are these numbers? It must therefore come from the
// same driver the NUMBERS come from, and there are exactly two answers, because there are exactly two
// memory models in this registry that a session can be showing:
//
//   * the PlayStation SPU - 512 KiB - which is what this build actually plays. EVERY session shows its
//     numbers, including an FF4/FF5/FF6 import: their sequences and (with Replace Soundbank) their
//     samples are played by the PSX driver, so their byte counts are PlayStation byte counts.
//   * the Super Famicom's SPC700 - 64 KiB - which becomes the answer when a SNES driver is `Current`
//     and its own account is what the bar is drawing.
//
// IT IS DERIVED FROM THE BUDGET, NOT FROM AN ID LIST. The label used to be a chain of `id == "ff4" ||
// id == "ff5" ...` in the shell, which keyed it off THE GAME THE SONG CAME FROM - the very mistake the
// code below `runningDriver()` documents at length. `openRom` stamps a ROM import's id with "ff4", so
// every FF4 import showed a SNES label over PlayStation numbers. Taking the budget that is already being
// printed makes the label and the figures structurally incapable of disagreeing.
//
// The NES drivers carry `aramBytes == 0` ("not yet established") and are all `Future`, so they never
// reach this function through `runningDriver()`; when an NES engine is implemented it will need its own
// account and its own label, in the same change as its `Current` status.
[[nodiscard]] constexpr std::string_view driverChipLabel(const MusicSystemDriver& driver) noexcept {
  return driver.budget.aramBytes >= 512u * 1024u ? "PSX" : "SNES/SFC";
}

[[nodiscard]] constexpr std::span<const MusicSystemDriver> drivers() noexcept {
  return {kDrivers, sizeof(kDrivers) / sizeof(kDrivers[0])};
}

// A driver by its stable id, or nullptr. A null answer is a real state (an old settings file naming
// a driver this build does not have) and is never silently turned into the default here — the caller
// decides whether to fall back.
[[nodiscard]] constexpr const MusicSystemDriver* driverById(std::string_view id) noexcept {
  for (const MusicSystemDriver& driver : drivers()) {
    if (driver.id == id) return &driver;
  }
  return nullptr;
}

[[nodiscard]] constexpr const MusicSystemDriver& defaultDriver() noexcept {
  const MusicSystemDriver* found = driverById(kDefaultDriverId);
  // Deliberately not `nullptr`-tolerant via a fallback object: the default id is a compile-time
  // constant checked by `driver_registry_checks` below, so reaching this line with a null means the
  // table was edited without the id, and that is a build-time mistake rather than a runtime one.
  return *found;
}

// The AKAO version's own name, for a provenance line in the UI. Untranslated, like an error code:
// "VERSION_1_0" identifies a format, and a translated format name helps nobody.
[[nodiscard]] constexpr std::string_view akaoVersionName(AkaoVersion version) noexcept {
  switch (version) {
    case AkaoVersion::V1_0: return "VERSION_1_0";
    case AkaoVersion::V1_2: return "VERSION_1_2";
    case AkaoVersion::V2: return "VERSION_2";
    case AkaoVersion::V3_0: return "VERSION_3_0";
    case AkaoVersion::V3_1: return "VERSION_3_1";
    case AkaoVersion::V3_2: return "VERSION_3_2";
    case AkaoVersion::Unknown: break;
  }
  return "unknown";
}

// The catalogue key for a status word. Every driver label goes through the catalog, so a Japanese
// build says the same thing (docs/07 7.2, L-1: a missing key fails the build rather than falling back).
[[nodiscard]] constexpr std::string_view driverStatusKey(DriverStatus status) noexcept {
  switch (status) {
    case DriverStatus::Current: return "driver.status.current";
    case DriverStatus::Future: return "driver.status.future";
    case DriverStatus::Todo: return "driver.status.todo";
  }
  return "driver.status.future";
}

// The catalogue key for the channel-allocation sentence, and for its short form used on the Song tab.
[[nodiscard]] constexpr std::string_view channelAllocationKey(ChannelAllocation allocation) noexcept {
  switch (allocation) {
    case ChannelAllocation::OneToOne: return "driver.alloc.onetoone";
    case ChannelAllocation::OneToOneWithReleaseAlternation:
      return "driver.alloc.alterning";
    case ChannelAllocation::LowestPriority: return "driver.alloc.lowest";
  }
  return "driver.alloc.onetoone";
}

// ---------------------------------------------------------------------------------------------
// The check that keeps the registry honest at compile time.
// ---------------------------------------------------------------------------------------------
//
// A table of string_views is exactly the kind of data that gets edited without being re-read: a
// duplicate id would make `driverById` return the first and silently hide the second, and a missing
// default would make `defaultDriver()` dereference a null. Both are compile errors below rather than
// runtime surprises, because this project has paid for the runtime kind too often.
namespace detail {

[[nodiscard]] constexpr bool idsAreUnique() noexcept {
  const auto all = drivers();
  for (std::size_t i = 0; i < all.size(); ++i) {
    for (std::size_t j = i + 1; j < all.size(); ++j) {
      if (all[i].id == all[j].id) return false;
    }
  }
  return true;
}

[[nodiscard]] constexpr bool allTitlesAreKeys() noexcept {
  for (const MusicSystemDriver& driver : drivers()) {
    if (driver.title.empty()) return false;
    // Every title is a catalogue key, and every key in this file starts with `driver.` — a literal
    // English title here would be the one string the translator never sees.
    if (driver.title.substr(0, 7) != "driver.") return false;
  }
  return true;
}

[[nodiscard]] constexpr bool budgetsAreSane() noexcept {
  for (const MusicSystemDriver& driver : drivers()) {
    if (driver.budget.channels <= 0) return false;
    if (driver.budget.maxTracks < 0) return false;
    // An implementable driver must have sample memory to play from; a Todo entry records the
    // hardware's own figure, or 0 when the figure is not yet established.
    if (driver.status == DriverStatus::Current && driver.budget.aramBytes == 0) return false;
  }
  return true;
}

// A DRIVER MAY ONLY CLAIM A LEGATO MODE WHERE THE FORMAT REALLY HAS ONE. This is the whole point of
// putting the flag on the registry rather than in the importer: the claim and its justification sit
// beside each other, and a row that asserts the capability without the basis is a build error.
//
// The basis is exactly "the format implicitly cuts the note, so there is something to suppress":
// `version < VERSION_3_0` (`tools/vgmref/vgmref_akao.py:363`). The SNES line carries
// `AkaoVersion::Unknown` because its AKAO V1 is a different family entirely, and `akao_snes_v1.cpp`
// records that V1 has no slur or legato command — so Unknown is refused here too, which also covers
// the three 2A03 rows (sources, not output formats).
[[nodiscard]] constexpr bool legatoClaimsAreHonest() noexcept {
  for (const MusicSystemDriver& driver : drivers()) {
    if (!driver.legatoMode) continue;
    if (driver.akaoVersion == AkaoVersion::Unknown) return false;
    if (driver.akaoVersion >= AkaoVersion::V3_0) return false;
  }
  return true;
}

// AND THE CLAIM IS USED. A flag nothing reads is a comment with a type; this one is read by the 2A03
// import (`nes_to_akao.h`'s `NesTargetOptions`), and the driver this build plays must answer for it.
[[nodiscard]] constexpr bool theRunningDriverCanExpressLegato() noexcept {
  return defaultDriver().legatoMode;
}

}  // namespace detail

static_assert(detail::idsAreUnique(), "two drivers share an id: driverById would silently hide one");
static_assert(detail::allTitlesAreKeys(), "every driver title must be a catalogue key (driver.*)");
static_assert(detail::budgetsAreSane(), "a driver has an impossible channel or memory budget");
static_assert(detail::legatoClaimsAreHonest(),
              "a driver claims a legato mode its format cannot have: legato suppresses the implicit "
              "`delta - 2` cut, which exists only below VERSION_3_0 (vgmref_akao.py:363), and the "
              "SNES V1 family has no such command at all (akao_snes_v1.cpp)");
static_assert(detail::theRunningDriverCanExpressLegato(),
              "the driver this build plays has no legato mode, so a 2A03 import cannot ask for the "
              "full written span; either give that driver the command or state the fallback "
              "explicitly at the import site");
static_assert(driverById(kDefaultDriverId) != nullptr, "kDefaultDriverId names no driver in the table");
static_assert(drivers().size() >= 6, "the user asked for FF1, FF2 and FF3 on the list as To-Dos");

}  // namespace akseq::config
