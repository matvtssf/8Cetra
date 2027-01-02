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
// THE CHANNEL-PRIORITY MECHANISM IS IMPLEMENTED NOW (2026-10-18). FF8/FF9's lowest-priority allocation —
// lowest free voice, else steal the smallest live ENVX, else drop — runs in the Player when the session's
// output driver asks for it (`ChannelAllocation::LowestPriority`), with FF9's reserved-voice cursor behind
// `PlayerOptions::reservedVoiceCursor`; FF7 stays `OneToOne`. FF8 and FF9 also gained OUTPUT drivers this
// round (VERSION_3_1 MiniPSF / self-contained VERSION_3_2 PSF), so their rows are `Current` in both
// directions. Evidence: docs/78, docs/82, docs/83 and docs/85. The per-note release ALTERNATION of FF7's own
// 1:1 driver (`OneToOneWithReleaseAlternation`) remains unimplemented and is still named as such.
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

// The AKAO driver generation a music system's data is encoded in.
//
// TWO FAMILIES, AND THAT IS WHY THE ENUM HAS TWO RANGES. The values below VERSION_1_0's range are
// VGMTrans's PlayStation-authored `AkaoPs1Version`, in its own ordering, so `driver.akaoVersion` can be
// compared and shown without a second naming scheme; the SNES range is VGMTrans's
// `AkaoSnesVersion` — a DIFFERENT enum from a different codebase — and the 2A03 range is this project's
// own, because the three NES engines predate and sit outside both version series.
//
// WHY THE FAMILIES ARE SEPARATE ENUMERATORS RATHER THAN ONE SEQUENCE. The user, 2026-10-14: "The akao
// version field needs to be updated for FF1/2/3/4/5/6/7." Every one of those games now carries its real
// identity here. The alternative — putting `V3_1` on FF5 because the strings look similar — is the
// category error the FF4/FF5/FF6 entries used to document as their reason for `Unknown`, and it would
// make "migrate the driver" a label change that silently targeted the PlayStation reverb. Keeping the
// SNES and 2A03 generations in their own ranges means a comparison ACROSS families is not meaningful,
// which is exactly what `akaoVersionFamily()` below makes explicit for the one predicate that compares.
enum class AkaoVersion : std::uint8_t {
  Unknown = 0,
  // --- VGMTrans's PlayStation line (`AkaoPs1Version`): the values are that enum's own -------------
  V1_0 = 1,   // Final Fantasy 7
  V1_2 = 3,   // Front Mission 2, Chocobo's Mysterious Dungeon
  V2 = 4,     // Parasite Eve
  V3_0 = 5,   // Another Mind
  V3_1 = 6,   // Final Fantasy 8
  V3_2 = 7,   // Final Fantasy 9
  // --- VGMTrans's SNES line (`AkaoSnesVersion`), docs/44 section 1 ---------------------------------
  SnesV1 = 16,  // Final Fantasy IV / Final Fantasy II (SNES)
  SnesV2 = 17,  // Romancing SaGa
  SnesV3 = 18,  // Final Fantasy V
  SnesV4 = 19,  // Romancing SaGa 2, Final Fantasy VI, Chrono Trigger and others
  // --- The 2A03 line: three engines, none of them an AKAO version in either series -----------------
  Nes2A03 = 24,  // Final Fantasy / II / III on the NES: 2A03 sources, not output formats
  // --- The PlayStation NON-AKAO line (implemented 2026-10-20, docs/100-105) ------------------------
  // These two are INPUT music systems only: neither is a version of AKAO, and neither has an output
  // driver of its own. A song imported from one is converted into the FF7-shaped model and targets the
  // FF9 writer by default (see `preferredOutputTargetForSource` below), which is the user's instruction:
  // "by default we are going to have it convert to the Final Fantasy IX Akao driver."
  SonySeqVab = 32,  // FF5 PSX / FF Origins FF1: Sony PSY-Q `libsnd` SEQ (pQES) + VAB (pBAV)
  ToseSntp = 33,    // FF6 PSX / Chrono Trigger PSX: the undocumented TOSE "SNTp" engine
  // SQUARE SMD/WDS: Xenogears' engine (the one VGMTrans calls "FFT"). Like the two above it has no
  // native SMD/WDS PSF writer yet, but its song PLAYBACK targets its own registered `xgpsx` output
  // driver (a playback-only driver, the `gc` precedent) so the XG driver's OneToOne channel policy is
  // used instead of FF9's LowestPriority allocator; a native XG file export is a named refusal.
  SquareSmdWds = 34,
  // NINTENDO DS / NITRO SOUND (2026-10-21, docs/121): the 2SF container whose `.2sflib` carries the
  // DS ARM7 firmware image with an SDAT archive inside (SSEQ sequences, SBNK banks, SWAR/SWAV samples).
  // A source-only system like the four above: the imported songs are the FF7-shaped model from the
  // moment they land (samples transcoded to PSX ADPCM, exactly like the SNES/NES imports), and they
  // target the FF9 writer by default. It is not an AKAO version in either series and the enum value
  // exists so a loaded DS song reports the DS's own hardware rather than the PlayStation's.
  NdsSdat = 40,
  // SQUARE PS2 / SPU2 — FINAL FANTASY X (2026-10-21, docs/122/123): the Square PS2 engine over
  // Sony's libsd (BGM sequence + WD bank in a PSF2 container; the 128-opcode driver decoded in
  // docs/123). NOT source-only: the `ffx` PSF2 OUTPUT writer registered with the input (the user's
  // 2026-10-21 decision, docs/122 §122.0), and the same-id rule routes an FFX import to it —
  // input and output match by id, the user's 2026-10-22 ruling. Not an AKAO version in either
  // series — the family predicate answers None.
  SquarePs2 = 41,
  // NINTENDO SPC700 "N-SPC" (2026-10-22, docs/132): Super Mario World's Earlier generation and
  // Quintet's ActRaiser / ActRaiser 2 Standard base. NOT an AKAO version in either series — the
  // family predicate answers None — but unlike the source-only systems above it HAS output
  // writers of its own, and the user's ruling is that an N-SPC import targets its own driver
  // ("input drivers must target same output target if it exists ... NOT FF7 by default"). The
  // landed model carries the N-SPC bytes (`SourceDriver::NinSnes`).
  NinSpcSpc700 = 42,
  // SUZUKI SNES (2026-10-23, docs/134): Square's SPC700 driver for Seiken Densetsu 3, Super Mario
  // RPG and Bahamut Lagoon. NOT an AKAO version in either series (family None) — same status as
  // N-SPC above: its imported songs carry the model with `SourceDriver::SuzukiSnes` bytes, and each
  // game targets its own pending native writer rather than ff7.
  SuzukiSnes = 43,
  // IMPULSE TRACKER (2026-10-24, docs/138): Jeffrey Lim's PC tracker, the format the user asked for by
  // name ("we need to start supporting impulse tracker files"). NOT an AKAO version in either series and
  // not a console system at all: IT is a software mixer on a PC, so its "hardware" is 64 mixer channels
  // with no fixed sample RAM. Family None, so every AKAO capability comparison (legato, multisample)
  // answers None and no claim leaks. It is BOTH a source and a target: the import maps a module into the
  // FF7-shaped model (through the same `ppqn`/tempo law every other imported source uses) and the
  // `it` output writer turns the model back into a module, so the same-id target rule points an IT
  // session at its own writer. The PLAYBACK path is the PlayStation SPU like every non-PSX source: the
  // module's samples are transcoded to PSX ADPCM and uploaded to SPU ARAM, which is why the registry row's
  // budget carries the PSX figures (the NDS rows' precedent).
  ImpulseTracker = 44,
  // NINTENDO 64 — EAD AUDIOSEQ / MUSIC MACRO LANGUAGE (2026-11-08, docs/165-170): Super Mario 64 and
  // Ocarina of Time / Majora's Mask share one byte-code interpreter with per-ABI opcode tables. A
  // source-and-target family like IT: the imported songs are the FF7-shaped model (samples transcoded to
  // PSX ADPCM, the NDS route), and the family has its own sequence WRITER plus the source-bytes
  // passthrough anchor as output drivers, so the same-id target rule points an N64 session at its own
  // writer. NOT an AKAO version in either series — family None, no capability comparison leaks.
  N64Mml = 45,
  // NEVERLAND SNES (2026-11-12, docs/179): Lufia & the Fortress of Doom / Estpolis Denki
  // (`SFC`) and Lufia II: Rise of the Sinistrals / Estpolis Denki II (`S2C`). Not AKAO (family
  // None); imported songs carry `SourceDriver::LufiaSnes` and target `lufia1`/`lufia2` rather
  // than falling back to FF7.
  LufiaSnes = 46,
  // NINTENDO GAMECUBE / WII — JSYSTEM "JAudio" (2026-11-14, docs/194/195): the Zelda Collector's
  // Edition shell's sequenced music, the embedded Wind Waker demo and Twilight Princess. A SOURCE-ONLY
  // family (no output writer) whose DSP renderer is deferred, so playback declares the GC DSP engine and
  // runs the documented PS1 SPU fallback (docs/189 D189-6). Family None: it is not an AKAO version and no
  // AKAO capability comparison may leak.
  JAudio = 47,
  // CAPCOM SNES "V3" — MEGA MAN X2 (2026-12-07, docs/237): Capcom's in-house SPC700 driver, the
  // generation VGMTrans calls CAPCOMSNES_V3 (BGM at a fixed ARAM location, no song list). Not an
  // AKAO version in either series (family None) — same contract as N-SPC/Suzuki/Lufia: imported
  // songs carry `SourceDriver::CapcomSnes` bytes, playback bridges them (mmx2_to_akao) onto the
  // S-DSP engine, and there is no writer this round. The hardware predicate answers S-DSP:
  // the driver boots the echo (EVOL $B0/$50, MVOL $70) and plays the 8-voice SPC700.
  CapcomSnesV3 = 48,
  // SEGA GENESIS / MEGA DRIVE FAMILY: YM2612 FM, SN76489 PSG, and the
  // add-on chips handled by the same renderer (Sega CD RF5C164, 32X PWM).
  // One version value keeps the hardware-family comparisons honest; the
  // three catalogue rows name their target-specific budgets and labels.
  Genesis = 49,
  // KONAMI SNES (V1-V6) — Contra III, Dracula X, etc. (docs/252): Konami's proprietary SPC700
  // driver. Not an AKAO version (family None); S-DSP hardware predicate answers true.
  KonamiSnes = 50,
  // SNESMOD: Impulse Tracker modules converted into a Super Famicom SPC700 program (SMCONV v0.1.6
  // extended driver). Not an AKAO version; S-DSP hardware predicate answers true.
  SnesMod = 51,
};

// WHICH VERSION SERIES A VALUE BELONGS TO. One predicate, so the range comparisons below cannot silently
// mix the families: a bare `<` between a PlayStation value and a SNES one would be meaningless, and the
// legato check downstream is exactly the kind of comparison that would have gone wrong quietly.
enum class AkaoVersionFamily : std::uint8_t {
  None = 0,   // Unknown
  Ps1 = 1,    // VERSION_1_0 .. VERSION_3_2
  Snes = 2,   // SNES V1 .. V4
  Nes = 3,    // the 2A03 engines
};

[[nodiscard]] constexpr AkaoVersionFamily akaoVersionFamily(AkaoVersion version) noexcept {
  switch (version) {
    case AkaoVersion::V1_0:
    case AkaoVersion::V1_2:
    case AkaoVersion::V2:
    case AkaoVersion::V3_0:
    case AkaoVersion::V3_1:
    case AkaoVersion::V3_2:
      return AkaoVersionFamily::Ps1;
    case AkaoVersion::SnesV1:
    case AkaoVersion::SnesV2:
    case AkaoVersion::SnesV3:
    case AkaoVersion::SnesV4:
      return AkaoVersionFamily::Snes;
    case AkaoVersion::Nes2A03:
      return AkaoVersionFamily::Nes;
    case AkaoVersion::SonySeqVab:
    case AkaoVersion::ToseSntp:
    case AkaoVersion::SquareSmdWds:
    case AkaoVersion::NdsSdat:
    case AkaoVersion::SquarePs2:
    case AkaoVersion::NinSpcSpc700:
    case AkaoVersion::SuzukiSnes:
    case AkaoVersion::LufiaSnes:
    case AkaoVersion::ImpulseTracker:
    case AkaoVersion::N64Mml:
    case AkaoVersion::JAudio:
    case AkaoVersion::CapcomSnesV3:
    case AkaoVersion::KonamiSnes:
    case AkaoVersion::SnesMod:
    case AkaoVersion::Genesis:
      // Not AKAO at all (docs/100-105, docs/118, docs/121, docs/123, docs/134, docs/138, docs/194,
      // docs/237): their imported songs carry their own source bytes, so the family predicate answers
      // None and no AKAO capability comparison can accidentally treat them as AKAO.
      return AkaoVersionFamily::None;
    case AkaoVersion::Unknown:
      break;
  }
  return AkaoVersionFamily::None;
}

// THE VERSIONS WHOSE RUNNING HARDWARE IS THE SFC'S SPC700 + S-DSP, whether or not the driver is an AKAO
// one: AKAO's SNES generations AND the N-SPC / Suzuki SPC700 engines (docs/132-134). This is the HARDWARE
// question — "does this driver keep an echo, play the S-DSP's 14-bit wrapping pitch register and sound on
// eight voices" — which `akaoVersionFamily` deliberately answers None for N-SPC/Suzuki so that no AKAO
// capability comparison can treat them as AKAO. The playback path and the song-list preview carried local
// switch lambdas with exactly these cases (the 2026-10-25 and 2026-11-07 hardware fixes); this is the one
// predicate they all mean, so a fourth generation cannot be forgotten at one call site again.
// MEASURED 2026-11-12 (the io-driver audit): the instrument destinations table still asked the family
// question, so an actraiser/SMW/SMRPG target's effect rows said REVERB where the driver keeps an ECHO.
[[nodiscard]] constexpr bool isSdspHardwareVersion(AkaoVersion version) noexcept {
  switch (version) {
    case AkaoVersion::SnesV1:
    case AkaoVersion::SnesV2:
    case AkaoVersion::SnesV3:
    case AkaoVersion::SnesV4:
    case AkaoVersion::NinSpcSpc700:
    case AkaoVersion::SuzukiSnes:
    case AkaoVersion::LufiaSnes:
    case AkaoVersion::CapcomSnesV3:
    case AkaoVersion::KonamiSnes:
    case AkaoVersion::SnesMod:
      return true;
    default:
      // The PlayStation/PS2/N64/IT/2A03 rows and Unknown.
      return false;
  }
}

// Whether this driver's PlayStation software engine masks the computed VxPitch with `andi ..., 0x3FFF`
// (modulo 0x4000) before storing it to the SPU register. Confirmed in the embedded PSF drivers:
//   - FF7 (0x8002F1D0), FF8 (0x80015A34), FF9 (0x800580F8), CC (0x8004CA48), PE (0x8008896C)
//   - XG (0x8003EE04), FFT (0x80017364)
// SonySeqVab and ToseSntp (CTPSX clamps via slti 0x4000 -> 0x3FFF) are excluded until confirmed.
[[nodiscard]] constexpr bool wrapsPsxPitchRegister(AkaoVersion version) noexcept {
  switch (version) {
    case AkaoVersion::V1_0:
    case AkaoVersion::V1_2:
    case AkaoVersion::V2:
    case AkaoVersion::V3_0:
    case AkaoVersion::V3_1:
    case AkaoVersion::V3_2:
    case AkaoVersion::SquareSmdWds:
      return true;
    default:
      return false;
  }
}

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

// WHICH HARDWARE THE SESSION EMULATES — distinct from the output WRITER driver (plan 122 §122.2.1).
// The profile drives voice arrays, the ARAM budget, the VU presentation and the tests; a song import
// declares which profile it needs and the shell switches. PS1 is today's behaviour; PS2/SPU2 is the
// FFX profile (docs/123).
struct HardwareProfile {
  // Stable id, persisted in settings; never translated. "ps1" / "ps2".
  std::string_view id = "ps1";
  // Sounding voices: SPU 24; SPU2 two cores x 24 = 48.
  int voices = 24;
  // Independent cores (register files / key masks): 1 on PS1, 2 on SPU2.
  int cores = 1;
  // Sample RAM the profile's hardware offers: 512 KiB PS1, 2 MB SPU2 (oracle provider uses 2 MB).
  std::uint32_t aramBytes = 512u * 1024u;
  // The DAC rate the hardware specs (PS1 44.1k, PS2 48k). The MIX stays at the session's output
  // rate: the SPU pitch unit is 44100-referenced on both (docs/123's pitch law was measured at
  // 44100 through the oracle), so native-48k mixing would change nothing audible here — decide
  // again only if DAC-accurate 48k output is ever asked for (plan 122 risk 5, resolved for P1).
  std::uint32_t dacRate = 44100;
  // VU channel-count views the right-edge button triplet offers (user spec 2026-10-21: an 8 / 24 / 48
  // switch when PS2 music is loaded). Empty = no triplet (PS1 keeps the 12/24 width-driven layout).
  // Sized 3 for PS2; rendered only when the session profile offers more than one view.
  int vuViews[3] = {0, 0, 0};
  int vuViewCount = 0;
};

inline constexpr HardwareProfile kPs1Profile{"ps1", 24, 1, 512u * 1024u, 44100, {0, 0, 0}, 0};
inline constexpr HardwareProfile kPs2Profile{"ps2", 48, 2, 2u * 1024u * 1024u, 48000,
                                             {8, 24, 48}, 3};
// The Super Famicom view: 8 S-DSP voices and 64 KiB of ARAM (the SNES writers' budget rows).
// Shown by the VU/ARAM system-mode buttons when a SNES-target session is in force.
inline constexpr HardwareProfile kSfcProfile{"sfc", 8, 1, 64u * 1024u, 32000, {0, 0, 0}, 0};
// The Nintendo 64 view: 16 voices and 512 KiB ARAM ceiling.
inline constexpr HardwareProfile kN64Profile{"n64", 16, 1, 512u * 1024u, 32000, {0, 0, 0}, 0};
// The GameCube/Wii view: 16 voices and the GameCube's 16 MiB ARAM, the same hardware budget the
// GC catalogue row carries. The VU strip draws 16 cells for it, so it never draws the PSX's
// channels 17-24 (the user, 2026-11-14: "why are the output vu meters red for channels 17 to 24
// instead of just removing them like all other drivers do?").
inline constexpr HardwareProfile kGcProfile{"gc", 16, 1, 16u * 1024u * 1024u, 44100, {0, 0, 0}, 0};
// The PC / Impulse Tracker view: 64 tracker channels (backed by 256 virtual voices in the software
// mixer) and no fixed sample-RAM ceiling (`aramBytes = 0`).
inline constexpr HardwareProfile kItProfile{"it", 64, 2, 0u, 44100, {0, 0, 0}, 0};

// The chip word the ARAM pane and the transport show for a profile — the same literal-hardware
// convention driverChipLabel uses ("PSX"/"SNES/SFC"), three words because the surface now has
// three system modes (the user's 2026-10-22 request: buttons reading SFC/PSX/PS2).
[[nodiscard]] constexpr std::string_view hardwareProfileLabel(const HardwareProfile& profile) noexcept {
  if (profile.id == "ps2") return "PS2";
  if (profile.id == "sfc") return "SFC";
  if (profile.id == "n64") return "N64";
  if (profile.id == "gc") return "GC";
  if (profile.id == "it") return "PC";
  return "PSX";
}

// One driver's SOURCE-FORMAT capacity: how many voices its own music system sounds, how much sample memory
// its hardware offers, and how many tracks its format can address. Kept as a struct rather than three loose
// fields because these three numbers travel together and are compared together.
//
// THIS IS NOT THE PLAYBACK BUDGET (docs/189 D189-5, 2026-11-13). The unit that actually sounds a session is
// the OUTPUT driver's `PlaybackProfile` below (engine, voices, sample format, reverb stage, and the sample
// memory it really offers — or NO FIXED CEILING for a software engine). Every surface that prints a
// machine's numbers must ask the playback profile and name its owner; a surface that prints this field as
// "the playback limit" is the M4 coupling docs/188 measured (the N64 pane claiming the PSX's 512 KiB).
// The rows whose `aramBytes` still repeats the PlayStation playback figure are the pre-split state; P0 of
// docs/189 corrects those rows together with their readers, deliberately, in one change.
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

  // =========================================================================
  // CAN ONE INSTRUMENT SPAN SEVERAL SAMPLES, CHOSEN BY KEY? — the multisample flag
  // =========================================================================
  //
  // THE PSX/S-DSP PITCH REGISTER IS 4x UNITY. A voice plays at `4096 * 2^((key - unityKey)/12)`, and both
  // hardware families clip anything above 4x (0x4000): the SPU does it (`spu_pitch.h`, "values above
  // 0x3FFF are clipped to 0x4000") and so does this project's player (`AkaoBank::pitchFor`). So a note
  // more than 24 semitones above the articulation's unity key CANNOT be played by that sample: it pins at
  // the ceiling and sounds flat.
  //
  // WHAT THE DRIVER CAN DO ABOUT IT IS THE FLAG:
  //   * FF4, FF5, FF6 and FF7 are ONE SAMPLE PER ARTICULATION (a single base-pitch table, one root per
  //     record). An import that needs notes above that root's +24 semitones has to carry the fix IN THE
  //     SEQUENCE: higher-rooted copies of the sample exist as separate articulations, and the note is
  //     preceded by a `0xA1 ProgramChange` that selects the copy whose register range contains it. That is
  //     what the NES import does, and docs/60 records the mechanism and its measurements.
  //   * FF8 and FF9 (AKAO VERSION_3_x) are MULTISAMPLE: one instrument names several samples and the
  //     driver selects the region whose key range contains the note, so the pitch stays a note property
  //     and nothing has to be baked into the stream. This build does not have either driver yet; when they
  //     work, the import must stop baking (the flag below is what it will ask) and the bank must build
  //     multisample instruments instead of octave copies — docs/60 §5 is the standing note for that.
  //
  // WHY IT IS A DRIVER FIELD AND NOT A CONSTANT IN THE IMPORTER: the same reason `legatoMode` is one. The
  // answer is a property of the OUTPUT format, the mechanism is the importer's, and a future multisample
  // driver must be able to say "do not bake" without editing the 2A03 codec.
  //
  // WHO ANSWERS TRUE: VERSION_3_0 and above of the PlayStation family (FF8's VERSION_3_1 and FF9's
  // VERSION_3_2 are the only two in this registry). Everything else is `false`, and
  // `multisampleClaimsAreHonest` below makes a row that claims it outside that range a BUILD ERROR.
  bool multisample = false;

  // =========================================================================
  // THE LAWS THAT USED TO BE ID CHAINS — the two facts a user-written driver could not declare
  // =========================================================================
  //
  // Both were `id == "…"` lists inside shared paths until 2026-11-12 (docs/185 §185.7 G-2). That is the
  // mechanism by which a driver someone else wrote becomes second-class: it cannot join a list it does
  // not own, so the shared path either misses it or has to be edited for it. Both are facts about the
  // DRIVER, so they are catalogue data here and the shared paths ask this row:
  //
  //   * `reverbHardware` — does this hardware have a reverb/echo unit playback may route into? Read by
  //     `driver::driverSupportsReverb` (driver.h), which the Player, the mapping modal and the Song Info
  //     pane use. False means "play this session dry": no 0xC2 send may reach a unit that does not exist
  //     (the user's 2026-11-06 item). The PS1 SPU, PS2 SPU2, S-DSP echo, the N64 engine's simulated
  //     reverb and the default rows answer true; the module driver (`it`) and the four NDS rows answer
  //     false.
  //
  //   * `writesSpcSnapshot` — does this id own a REAL `.spc` output writer (`OutputForm::SpcSnapshot`)?
  //     Read by `isSnesWriterDriverId` below (the export dispatch, the export modal's SPC label, the
  //     SNES→SNES bank rules). A PENDING writer stub — registered so the same-id target rule resolves,
  //     like `lufia1`/`lufia2` today — must leave this FALSE until it emits real bytes: the flag
  //     describes the writer's OUTPUT, not the row's ambition (docs/185 §185.7 G-1's "pending stub"
  //     rule).
  //
  // THE RUNTIME ANSWER FOR AN UNKNOWN ID IS THE HISTORICAL DEFAULT, not a crash and not a guess: an id
  // with no catalogue row (a driver registered through the plugin API without a row) keeps the
  // permissive answer — reverb yes, SPC writer no — exactly what the old id chains answered for an id
  // they did not know. A row that wants to claim an SNES writer without being one fails
  // `tests/driver_registry.cpp`.
  bool reverbHardware = true;
  bool writesSpcSnapshot = false;
};

// =============================================================================
// THE PLAYBACK UNIT — the OUTPUT driver's engine (docs/189 D189-2/D189-5, 2026-11-13).
// =============================================================================
//
// THE USER'S 2026-11-12 DIRECTION, which this block is the catalogue-data half of:
//
//   "everything outputting through a playstation layer is bad. because it should be using a central format
//    and then relaying to the output drivers which are not all playstation, this causes multiple
//    conversions which confuses things."
//
// and, on memory limits:
//
//   "In the future, N64 and other software-based output drivers won't have memory limits (well, sorta.. I am
//    assuming the memory limit will be the system hardware that's playing it back. Like N64 won't show an
//    ARAM limit except for what's on the system output, or whatever the driver intentionally limits if it
//    has one)"
//
// So: PLAYBACK IS THE OUTPUT DRIVER'S PROPERTY. The selected output driver names its engine, and the engine
// owns the voice pool, the sample format it can sound natively, its envelope/pitch laws, its reverb/echo
// output stage, and its playback budget. The source contributes MATERIAL; the target bake converts it. This
// is the catalogue half only (P0 of docs/189): the renderers behind these declarations land one at a time
// (docs/189 §189.5 P1-P5), and until an engine's renderer exists `rendererBuilt` is false so every caller can
// say the honest thing — the target plays the documented PSX SPU fallback, and the UI names BOTH engines
// (docs/189 D189-6). Never relabel one machine's numbers as another's.
//
// WHAT IS DELIBERATELY *NOT* HERE: `MusicSystemDriver::budget` above stays the SOURCE format's capacity. The
// two facts have different owners and different numbers, and collapsing them is exactly the defect (M4) this
// block exists to end.

// WHICH ENGINE SOUNDS THE MUSIC. The enum is the renderer boundary (docs/189 §189.3), not a hardware label.
enum class PlaybackEngine : std::uint8_t {
  PsxSpu = 0,        // PlayStation SPU: 24 voices, PSX ADPCM, SPU reverb (today's Player core)
  Spu2 = 1,          // PS2 SPU2: two cores, 48 voices, 2 MiB, SPU2 reverb
  Sdsp = 2,          // Super Famicom S-DSP: 8 voices, BRR, GAIN/ADSR, S-DSP echo
  NesApu = 3,        // NES 2A03 APU: five channels of synthesised waves, no sample RAM, no reverb
  N64Audio = 4,      // Nintendo 64 RSP audio engine: per-game note pools, VADPCM, AL aux-bus reverb
  SoftwareMixer = 5, // a host/software mixer: software channels, PCM samples, no fixed sample ceiling
  GcDsp = 6,         // GameCube/Wii DSP (AX): ADPCM4 voices, 44.1 kHz — the simulation engine (GcDspRenderer)
  Genesis = 7,       // Sega Genesis family: YM2612 FM synthesis, PSG, RF5C164 / PWM PCM (GenesisRenderer)
};

// THE SAMPLE FORMAT AN ENGINE CAN SOUND WITHOUT A CONVERSION (docs/189 D189-4).
enum class PlaybackSampleFormat : std::uint8_t {
  PsxAdpcm = 0,
  Brr = 1,
  Vadpcm = 2,
  Pcm16 = 3,
  Synthetic = 4, // generated by the engine (2A03 pulse/triangle/noise), no sample storage at all
  GcAdpcm4 = 5,  // the GameCube/Wii DSP's own ADPCM4 frames (9 bytes / 16 samples, docs/194)
};

// THE ENGINE'S REVERB/ECHO OUTPUT STAGE (docs/189 D189-7). `None` = the song plays dry.
enum class PlaybackReverb : std::uint8_t {
  None = 0,
  PsxSpu = 1,
  Spu2 = 2,
  SdspEcho = 3,
  N64AlAuxBus = 4,
  GcDspReverb = 5,  // the GC/Wii DSP's reverb (the room table is unmeasured, docs/195)
};

// ONE PLAYBACK UNIT'S DECLARATION. See the block comment above for why this lives beside the catalogue and
// not in the Player: the Player is one renderer, not the policy.
struct PlaybackProfile {
  PlaybackEngine engine = PlaybackEngine::PsxSpu;
  PlaybackSampleFormat sampleFormat = PlaybackSampleFormat::PsxAdpcm;
  PlaybackReverb reverb = PlaybackReverb::PsxSpu;
  // The engine's own sounding voices; 0 = the song/engine decides (a per-ABI note pool, or a software mixer
  // whose size is the host's business). NEVER the source's channel count — that is `DriverBudget`.
  int voices = 24;
  // Sample memory the engine really offers, in bytes; 0 = NO FIXED CEILING (the user's rule above). A
  // software engine that declares 0 here must not be shown an ARAM-style meter.
  std::uint32_t sampleBytes = 512u * 1024u;
  // The engine's short hardware name, untranslated like `driverChipLabel` ("PS1 SPU", "N64 RSP audio engine").
  std::string_view engineLabel = "PS1 SPU";
  // The reverb/echo stage's own name, untranslated ("SP1 reverb", "S-DSP echo", "dry").
  std::string_view reverbLabel = "PS1 SPU reverb";
  // IS THIS ENGINE'S RENDERER BUILT INTO THE TREE? docs/189 D189-6: false = the target's declared engine is
  // not implemented yet and playback runs the documented PSX SPU fallback; every surface must say both.
  bool rendererBuilt = true;
};

// The declared playback profiles, one per engine family. These are catalogue constants (constexpr), so a
// renderer and a UI surface read the same declaration.
inline constexpr PlaybackProfile kPsxSpuPlayback{PlaybackEngine::PsxSpu, PlaybackSampleFormat::PsxAdpcm,
                                                 PlaybackReverb::PsxSpu, 24, 512u * 1024u, "PS1 SPU",
                                                 "PS1 SPU reverb", true};
inline constexpr PlaybackProfile kSpu2Playback{PlaybackEngine::Spu2, PlaybackSampleFormat::PsxAdpcm,
                                               PlaybackReverb::Spu2, 48, 2u * 1024u * 1024u, "PS2 SPU2",
                                               "SPU2 reverb", true};
inline constexpr PlaybackProfile kSdspPlayback{PlaybackEngine::Sdsp, PlaybackSampleFormat::Brr,
                                               PlaybackReverb::SdspEcho, 8, 64u * 1024u, "SNES S-DSP",
                                               "S-DSP echo", false};
// THE NES RENDERER EXISTS BUT IS NOT YET A DECLARABLE TARGET (docs/189 P5). `play::NesApuRenderer` is built and tested
// (unit_known_answers) and `Playback` selects it when the session target declares `NesApu` - but NO session can select
// such a target yet: an NES import's output target is ff7, and the ff1/ff2/ff3 rows are `DriverStatus::Future`
// source-only rows. Declaring `rendererBuilt = true` here would make `runningPlaybackFor` claim the 2A03 runs on a
// session where it cannot, so the flag stays FALSE until one of the two activation routes lands (a playback-capable NES
// target, or source-family routing for NES documents) and the surfaces can say declared == running.
inline constexpr PlaybackProfile kNesApuPlayback{PlaybackEngine::NesApu, PlaybackSampleFormat::Synthetic,
                                                 PlaybackReverb::None, 5, 0, "NES 2A03 APU", "dry", false};
// THE N64 RENDERER IS BUILT (2026-11-15, docs/200 §200.9): `play::N64Renderer` sounds the hub plan from the bank's
// native VADPCM material (the Zelda builder fills it now), the app's Playback constructs it at
// ui/playback.cpp:3046 with named refusals, and the pitch law is verified against the Player's own `pitchFor` to
// 0.8 cents. The `false` here was the STALE half of the user's "our output driver is N64" report: it made every N64
// session (OoT/MM included) render on the PS1 SPU fallback - 24 PSX voices, the PS1 preset network, the PSX step
// ceiling - while every surface correctly said "declared N64". Declaring it built makes declared and running the
// same machine, which is what this row's own assertion has claimed since the engine landed.
  inline constexpr PlaybackProfile kN64Playback{PlaybackEngine::N64Audio, PlaybackSampleFormat::Vadpcm,
                                                PlaybackReverb::N64AlAuxBus, 0, 0, "N64 RSP audio engine",
                                                "N64 AL aux bus", true};
// GAMECUBE / WII DSP (docs/189 D189-6, docs/194/195). THE ENGINE IS BUILT (2026-11-14, the user: "if the
// gamecube output driver does not exist, create it"): `play::GcDspRenderer` sounds the hub plan with the
// source's own ADPCM4-decoded samples. It is a SIMULATOR (the user's word: "not creating an emulator ... just
// trying to sound like it"), so the profile records what the simulation uses, not claimed hardware numbers:
// voices/sample memory stay 0 = UNMEASURED (docs/195 s10) rather than borrowed from the PlayStation, and the
// reverb unit is declared but dry-played (the AX room table is unmeasured) - the engine's report names both.
inline constexpr PlaybackProfile kGcDspPlayback{PlaybackEngine::GcDsp, PlaybackSampleFormat::GcAdpcm4,
                                                PlaybackReverb::GcDspReverb, 0, 16u * 1024u * 1024u, "GC DSP",
                                                "GC DSP reverb", true};
inline constexpr PlaybackProfile kSoftwareMixerPlayback{PlaybackEngine::SoftwareMixer,
                                                        PlaybackSampleFormat::Pcm16, PlaybackReverb::None, 0,
                                                        0, "software mixer", "dry", true};
// Impulse Tracker's own software mixer: 64 pattern channels feeding up to 256 virtual voices (NNA
// continue/off/fade tails), 16-bit PCM, no reverb unit, and no fixed sample-RAM ceiling.
inline constexpr PlaybackProfile kItPlayback{PlaybackEngine::SoftwareMixer,
                                             PlaybackSampleFormat::Pcm16, PlaybackReverb::None, 256,
                                             0, "IT software mixer", "dry", true};
// SEGA GENESIS / MEGA DRIVE FAMILY: six YM2612 FM voices, four SN76489 PSG
// voices, and the add-on chips (Sega CD RF5C164 eight voices, 32X PWM stereo).
// The engine count is the largest hardware surface; the per-row DriverBudget
// chooses how many cells that session's VU strip exposes.
inline constexpr PlaybackProfile kGenesisPlayback{
    PlaybackEngine::Genesis, PlaybackSampleFormat::Pcm16, PlaybackReverb::None, 20, 64u * 1024u,
    "Genesis YM2612 + PSG", "dry", true};

// THE USER'S MEMORY RULE AS A BUILD-TIME PIN: an engine that sounds in software declares NO fixed sample
// ceiling (docs/189 D189-5). A future renderer may add its own intentional limit, but it may not inherit the
// PSX's 512 KiB by copy-paste — that is the exact number the N64 pane printed as if it were Nintendo's.
static_assert(kN64Playback.sampleBytes == 0 && kSoftwareMixerPlayback.sampleBytes == 0 &&
                  kItPlayback.sampleBytes == 0 && kNesApuPlayback.sampleBytes == 0,
              "a software-sounding engine must declare no fixed sample-memory ceiling (docs/189 D189-5, the "
              "user's 2026-11-12 rule); give it its own intentional limit rather than the PSX figure");
static_assert(kSdspPlayback.voices == 8 && kSdspPlayback.reverb == PlaybackReverb::SdspEcho &&
                  kSdspPlayback.sampleFormat == PlaybackSampleFormat::Brr,
              "the S-DSP profile is eight voices, BRR samples and the S-DSP echo (docs/87, docs/132-134)");
static_assert(kPsxSpuPlayback.rendererBuilt && kSpu2Playback.rendererBuilt,
              "the PS1 SPU and PS2 SPU2 renderers are the ones this build's Player implements; a profile "
              "that flips this must make the corresponding renderer land in the same change");

// WHICH DECLARED PROFILE A DRIVER'S MUSIC PLAYS THROUGH. Derived from the catalogue row's own format fact
// (`akaoVersion` + the hardware predicate), so a new row cannot forget its playback unit; the mapping is
// data-free by construction and the registry test pins each family.
[[nodiscard]] constexpr PlaybackProfile playbackProfileForVersion(AkaoVersion version) noexcept {
  if (isSdspHardwareVersion(version)) return kSdspPlayback;
  switch (version) {
    case AkaoVersion::SquarePs2: return kSpu2Playback;
    case AkaoVersion::N64Mml: return kN64Playback;
    case AkaoVersion::JAudio: return kGcDspPlayback;
    case AkaoVersion::Nes2A03: return kNesApuPlayback;
    case AkaoVersion::NdsSdat: return kSoftwareMixerPlayback;
    case AkaoVersion::ImpulseTracker: return kItPlayback;
    case AkaoVersion::Genesis: return kGenesisPlayback;
    case AkaoVersion::SonySeqVab:
    case AkaoVersion::ToseSntp:
    case AkaoVersion::SquareSmdWds: return kPsxSpuPlayback; // PlayStation hardware engines
    case AkaoVersion::Unknown: return kPsxSpuPlayback;
    default: return kPsxSpuPlayback;
  }
}

// THE DECLARED PLAYBACK UNIT FOR A DRIVER ID is `playbackProfileForDriver` below, beside `driverById` (it
// needs the catalogue row and this header's constants must stay above the table they annotate).

// WHAT IS ACTUALLY RUNNING versus WHAT WAS DECLARED (docs/189 D189-6). When the declared engine has no
// renderer in this build, playback runs the PS1 SPU core and the caller must say so by name; this struct is
// the one answer every surface reads, so the declaration and the running engine cannot drift apart.
struct RunningPlayback {
  PlaybackProfile declared{}; // what the selected output driver's engine is
  PlaybackProfile running{};  // the engine that sounds the session in this build
  bool fallback = false;      // true = declared has no renderer yet; `running` is the PS1 SPU
};

[[nodiscard]] constexpr RunningPlayback runningPlaybackFor(const PlaybackProfile& declared) noexcept {
  if (declared.rendererBuilt) return {declared, declared, false};
  return {declared, kPsxSpuPlayback, true};
}

// THE REGISTRY, IN RELEASE ORDER — the order every picker shows.
//
// The user, 2026-11-08: "please reorder the output driver dropdown lists to match their release orders
// (you don't need to put the years in them but it would be nice to have their system name before.. ie:
// SFC/SNES - Final Fantasy IV, SFC/SNES - Final Fantasy V, SFC/SNES - Final Fantasy VI, etc etc.. or
// PSX - Final Fantasy VII ...)". So the list is grouped by the hardware each system's games shipped on
// — NES/Famicom, SFC/SNES, PSX, PS2, NDS, then the PC tracker line — and inside a group by the game's
// first release. The dates beside each row are the Japanese first releases (the original release for
// every title here; the PlayStation ports are ordered by their own first release, March 1998 onward)
// and are recorded as COMMENTS only: the user does not want the years shown in the dropdown.
//
// ORDERING IS DATA, NOT A SORT IN THE VIEW, and that has not changed: `config::drivers()` hands this
// order to every surface — the New Song dialog, the Song Info driver-change picker, the Song List's
// output-target picker, the instrument-destinations target picker and the MIDI import target picker —
// so those lists cannot disagree with each other. The plugin registry's own order
// (`builtinOutputDrivers()`) is a DIFFERENT fact (its first entry fixes the "lowest target" fallback at
// ff7) and this ordering does not touch it. `driverSystemName` below is what the pickers print before
// a game's title, and `detail::systemGroupsAreContiguous` makes a row in the wrong group a build error.
inline constexpr MusicSystemDriver kDrivers[] = {
    // =============================================================================================
    // NES / FAMICOM (2A03)
    // =============================================================================================
    // THE NES LINE. FF1 and FF2 first appeared on the Famicom/NES, where the 2A03 gives three tone
    // channels plus noise and DPCM; FF3 (and FF2 on the Famicom too) is the NES. The user's "we might
    // even do something crazy and import NES/Famicom/2A03 music systems" is why they are on the
    // list — and why the budget below is the NES's, not the PlayStation's.
    //
    // THEY ARE `Future`, NOT `Todo`, AND THAT IS THE USER'S DECISION. "Under New Song, why use future and todo?
    // use Future for everything." Two words for one state made the list read as two shelves when it is one:
    // everything here except FF7 is a music system this project intends to support, at whatever distance. The
    // `Todo` status survives as an enumerator but no entry uses it — see the enum's own comment.
    {"ff1", "driver.title.ff1", AkaoVersion::Nes2A03, DriverStatus::Future,
     ChannelAllocation::LowestPriority, {5, 0, 5}, false, false},  // released 1987-12-18

    {"ff2", "driver.title.ff2", AkaoVersion::Nes2A03, DriverStatus::Future,
     ChannelAllocation::LowestPriority, {5, 0, 5}, false, false},  // released 1988-12-17

    {"ff3", "driver.title.ff3", AkaoVersion::Nes2A03, DriverStatus::Future,
     ChannelAllocation::LowestPriority, {5, 0, 5}, false, false},  // released 1990-04-27

    // =============================================================================================
    // SUPER FAMICOM / SUPER NES
    // =============================================================================================
    // N-SPC — NINTENDO SPC700 (2026-10-22, docs/132). Three rows, one per profile, because the id
    // names the GAME the Song List and the default output target talk about: Super Mario World's
    // Earlier driver and Quintet's two Standard-base drivers. `Current`: each has an input reader
    // and an output writer of its own, and the user's ruling is that an N-SPC song defaults to its
    // own writer. The budget is the SPC700's: eight voices, 64 KiB ARAM, eight tracks (the section
    // header is eight pointers and nothing more). The family's other two rows sit at their own
    // release dates below (ActRaiser 1990-12-16, ActRaiser 2 1993-10-29).
    {"smw", "driver.title.smw", AkaoVersion::NinSpcSpc700, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1990-11-21

    {"actraiser", "driver.title.actraiser", AkaoVersion::NinSpcSpc700, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1990-12-16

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
    // THE ALLOCATION IS `OneToOne`, NOT `LowestPriority`, AND THIS WAS THE USER'S 2026-10-18 REPORT:
    // "In Final Fantasy IV, V, VI, and VII the VU meters should be 1:1 for tracks to VU hardware meters.
    // They're not. I'm seeing playback voices on channels higher than 8 for the SNES music." The SPC700 has
    // eight voices and the V1/V3/V4 drivers map track N onto voice N — there is no priority allocator on this
    // family (that is FF8's/FF9's mechanism, docs/78/82). `LowestPriority` here made the Player hand the eight
    // tracks to any of the PlayStation engine's 24 voices, which is exactly what the user heard and saw. The
    // row is data the Player reads, so the value must say what the hardware does.
    {"ff4", "driver.title.ff4", AkaoVersion::SnesV1, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1991-07-19

    // KONAMI N-SPC (docs/252): Super Castlevania IV (1991-10-31) and TMNT IV (1992-07-24).
    // Uses Konami's derivative of Nintendo's Standard N-SPC driver (`NinSpcProfile::Konami`)
    // with Konami LZSS ROM compression and resident SFX pointer tables.
    {"konaminspc", "driver.title.konaminspc", AkaoVersion::NinSpcSpc700, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, false},  // SCIV 1991-10-31, TMNT IV 1992-07-24

    // THE LEGEND OF ZELDA: A LINK TO THE PAST (USA) — canonical 27-entry Standard N-SPC, 33 songs
    // across three IPL upload banks and 148 resident sound effects (`ninspc_alttp_rom`).
    {"alttp", "driver.title.alttp", AkaoVersion::NinSpcSpc700, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1991-11-21

    // KONAMI SNES V1-V6 (docs/252): Contra III (1992-02-28) and Castlevania: Dracula X (1995-07-21).
    // Konami's proprietary SPC700 driver with V1-V6 curve tables and resident SFX scanning.
    {"konamisnes", "driver.title.konamisnes", AkaoVersion::KonamiSnes, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, false},  // Contra III 1992-02-28, Dracula X 1995-07-21

    // SNESMOD (docs/254): Impulse Tracker modules converted to S-DSP SPCs by the extended SMCONV
    // lineage (module header at ARAM $1AC1, Super SNESMOD NoFX driver) and upstream SMCONV ($1A00).
    // Source-only: the pending output writer records the target until a native SPC encoder exists.
    {"snesmod", "driver.title.snesmod", AkaoVersion::SnesMod, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, false},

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
    // `akaoVersion` CARRIES `SnesV3` NOW, AND THAT IS A CHANGE THE USER ASKED FOR. It used to be
    // `Unknown`, with this reasoning: the field quoted VGMTrans's PlayStation-authored enum
    // (VERSION_1_0/3_1/3_2, naming FF7/FF8/FF9), FF5 is AKAO SNES V3 -- a different enum from a different
    // codebase (docs/44 §1) -- and writing `V3_1` here because the strings look similar would be a
    // category error that made "migrate the driver" a label change silently targeting the PlayStation
    // reverb. The reasoning was right and the conclusion was wrong: the fix is a SEPARATE ENUMERATOR for
    // the SNES series (see the enum's own comment), not a blank field. `Unknown` meant the New Song
    // dialog printed "unknown" against FF4, FF5 and FF6, and the Song List had to hardcode
    // "SNES AKAO V1/V3/V4" at each site -- which is exactly how an FF5 ROM came to read "SNES AKAO V1".
    // The user, 2026-10-14: "The akao version field needs to be updated for FF1/2/3/4/5/6/7."
    {"ff5", "driver.title.ff5", AkaoVersion::SnesV3, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1992-12-06

    // LUFIA & THE FORTRESS OF DOOM / LUFIA II — the Neverland SPC700 drivers (2026-11-11, docs/179).
    // One AkaoVersion for both (LufiaSnes); the rows sit apart because the registry is in release
    // order and the games shipped two years on either side of SMAS. `Current` for both: Lufia 1
    // plays its 35-snapshot corpus and Lufia II its 63 (docs/179 §9 verifies the playlist law).
    {"lufia1", "driver.title.lufia1", AkaoVersion::LufiaSnes, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1993-06-25

    // SUPER MARIO ALL-STARS (2026-10-25 audit round): the OTHER Nintendo N-SPC cartridge of the same
    // family — the SnesLab prototype variant's SMAS copy, an Earlier-dialect driver with its own
    // cartridge reader (`ninspc_smas_rom`). A row of its own because the id is what the Song List and
    // the Song Info card name: an All-Stars import is not a Super Mario World import. It has no writer
    // of its own yet; `kSourceOutputTargets` targets the family's Earlier writer (`smw`), which reads
    // the same dialect, rather than letting it fall to ff7.
    {"smas", "driver.title.smas", AkaoVersion::NinSpcSpc700, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false},  // released 1993-07-14

    // SEIKEN DENSETSU 2 — AKAO SNES V3-SD2 (2026-10-23, docs/133). `Current` because this build
    // imports and plays its retail `.spc` corpus end to end; its own `.spc` output writer is the
    // Phase C follow-up, registered as a PENDING stub so the same-id target rule resolves to "sd2"
    // rather than falling back to ff7 (the target policy: ff7 is never SD2's default). Hardware is
    // the SPC700's: eight voices, 64 KiB ARAM, eight tracks (the V3 header is eight pointers).
    {"sd2", "driver.title.sd2", AkaoVersion::SnesV3, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1993-08-06

    {"actraiser2", "driver.title.actraiser2", AkaoVersion::NinSpcSpc700, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1993-10-29

    // SUPER METROID — Nintendo R&D1's N-SPC "RD1" driver (2026-12-07). `Current` because this build
    // imports and plays the user's whole 36-snapshot corpus end to end: the reader is the existing
    // N-SPC one with an RD1 profile (`ninspc_spc.cpp`), so the hardware facts are the family's -
    // eight SPC700 voices, 64 KiB of ARAM, eight tracks (a section is eight pointers).
    //
    // `writesSpcSnapshot` IS FALSE AND THAT IS THE HONEST ANSWER: there is no RD1 output writer, so
    // this id is never an export target and the registry's fallback (the lowest target) is what an
    // export uses. The flag describes a writer's OUTPUT, not a row's ambition.
    {"supermetroid", "driver.title.supermetroid", AkaoVersion::NinSpcSpc700, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, false},  // released 1994-03-19

    // FF6 IS `Current` NOW, and the entry's numbers were already right for the same reason FF5's are:
    // eight SPC700 voices, 64 KiB of ARAM, and eight tracks because the V4 header is eight pointers.
    //
    // WHAT THIS STATUS UNBLOCKS is the same defect FF5's entry documents, and it would have been identical:
    // `runningDriver()` answers with the editing target unless the song's driver id is `Current`, so with
    // FF6 left `Future` an FF6 song's Song Info pane would have reported the PLAYSTATION's hardware --
    // "PS1 SPU", "ARAM PSX", a 512 KiB budget -- while the import itself worked. The import never depends
    // on this status, which is exactly how a wrong status sits unnoticed.
    //
    // `akaoVersion` CARRIES `SnesV4` for the reason FF5's entry now documents: the blank was the problem,
    // not the family distinction, and VGMTrans's SNES classification names FF6's generation V4 (docs/49
    // section 1). FF6 and FF5 keep their own enumerators, so a comparison across the two families is not
    // silently meaningful -- `akaoVersionFamily` is the predicate that says which family a value is in.
    {"ff6", "driver.title.ff6", AkaoVersion::SnesV4, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1994-04-02

    // MEGA MAN X2 — CAPCOM SNES "V3" (2026-12-07, docs/237). `Current`: the 32-snapshot corpus
    // imports with zero unknown events, the volume/pan curves and the 13-entry semitone pitch
    // table are byte-verbatim in the driver image, and the playback bridge lands on the S-DSP
    // engine. No `.spc` writer this round (source-only like N-SPC/Suzuki/Lufia), so
    // `writesSpcSnapshot` stays FALSE — the flag describes the writer's output, not the row's
    // ambition. Budget is the SPC700's: eight voices, 64 KiB ARAM, eight tracks (the V3 header
    // is eight pointers); allocation is 1:1 like every SNES family.
    {"mmx2", "driver.title.mmx2", AkaoVersion::CapcomSnesV3, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, false},  // released 1994-12-09 (JP)

    // MEGA MAN X — THE SAME CAPCOM V3 ENGINE, EARLIER (2026-12-12, docs/238). The note laws,
    // the 13-entry semitone table and the volume/pan curves are byte-identical to MMX2's; only
    // the ARAM addresses and the bank/block layout differ (header $0DB0, table $47AC, DIR $47).
    // `Current`: the 35-snapshot corpus beside the cartridge decodes 35/35, the 33 ROM blocks
    // decode identically to their snapshots, and the resident SFX bank lists 162 one-shots.
    // Source-only like MMX2, so `writesSpcSnapshot` stays false; budget is the SPC700's.
    {"mmx1", "driver.title.mmx1", AkaoVersion::CapcomSnesV3, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, false},  // released 1993-12-17 (JP)

    // CAPCOM SNES V3, THE ONE OUTPUT TARGET (2026-12-12, the owner's consolidation: "if Mega Man X 1 2
    // and 3 all use the same Capcom V3 sound engine, then ... only have one Capcom V3 sound engine
    // output"). The three games' input ids keep their own rows above; every one of them resolves to this
    // single target through `kSourceOutputTargets`. The writer is still the pending stub — the id exists
    // so the target picker shows one Capcom row instead of one per game, and no Capcom session can fall
    // back to ff7.
    {"capcomv3", "driver.title.capcomv3", AkaoVersion::CapcomSnesV3, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, false},

    {"lufia2", "driver.title.lufia2", AkaoVersion::LufiaSnes, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1995-02-24

    // CHRONO TRIGGER RUNS A REARRANGED COPY OF THE SAME AKAO SNES V4 DRIVER ("V4-CT", docs/94), and its own
    // output writer is now a first-class target rather than a second face of FF6's. The user's decision
    // (2026-10-20) was explicit: a written `.spc` runs the game's own unmodified driver, so CT's native
    // features — its pan effect, the twelve-entry `$F120` percussion kit, the driver-resident PWM instrument
    // 16, the `$1F00`/`$1F80` per-program tables — only exist under CT's driver; FF6's driver cannot express
    // them, and baking them into per-tick events is the memory-heavy path they rejected.
    //
    // IT IS A SEPARATE ROW, NOT A SECOND FF6 ENTRY, because the id is what the output registry resolves and
    // what the Song List names: a CT source must say "Chrono Trigger (V4-CT)" and target CT, while an FF6
    // source keeps its own row untouched. The hardware numbers are FF6's because the hardware is the same
    // SPC700: eight voices, 64 KiB of ARAM, and eight tracks (the V4 header is eight pointers).
    {"ct", "driver.title.ct", AkaoVersion::SnesV4, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1995-03-11

    // SUZUKI SNES FAMILY — Seiken Densetsu 3, Super Mario RPG, Bahamut Lagoon (2026-10-23,
    // docs/134). One decoder, three game ids because the id is what the Song List and the default
    // output target talk about. `Current` for sd3/smrpg (corpora present and playable); bahamut is
    // registered when its fixtures land. Pending writer stubs keep each game targeting itself.
    {"sd3", "driver.title.sd3", AkaoVersion::SuzukiSnes, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1995-09-30

    // RADICAL DREAMERS — AKAO SNES V4 with the `BSGAME` minor version (2026-10-24, docs/137). The id is
    // `rd` because that is the game's own music-system name in this build, in the Song List and in the
    // output-target rule: an RD session's default target is its OWN native `rd` writer, NOT ff7.
    //
    // WHY IT IS A SEPARATE ROW AND NOT A SECOND CT/FF6 ENTRY: BSGAME is a different V4 minor with its own
    // vcmd length table (the DT/BSGAME table), its own ARAM bases (header $2400, song $2424), its own
    // event map ($F4 Volume(Alternate), $F7 echo feedback, $F8 echo FIR, $F9/$FA CPU-controlled,
    // $FB/$FC percussion on/off, $FD/$FE unknown) and its own driver image. An `.spc` written for it runs
    // RD's unmodified driver only if the writer reproduces that profile, so the target must be its own row.
    // The hardware numbers are the SPC700's, like FF6's and CT's: eight voices, 64 KiB of ARAM, eight
    // tracks (the V4 header is eight pointers). `Current` because this round imports and plays its 24
    // snapshot fixtures and writes its own `.spc`.
    {"rd", "driver.title.rd", AkaoVersion::SnesV4, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1996-02-03

    {"smrpg", "driver.title.smrpg", AkaoVersion::SuzukiSnes, DriverStatus::Current,
     ChannelAllocation::OneToOne, {8, 64u * 1024u, 8}, false, false, false, false, true, true},  // released 1996-03-09

    // =============================================================================================
    // PLAYSTATION
    // =============================================================================================
    // FF7 IS THE BUILD'S DEFAULT DRIVER and the first PlayStation music system this build played.
    // 16 tracks is the in-game norm;
    // the end-credits theme uses 24, and the format's track mask is what bounds it — hence maxTracks
    // 24 rather than 16. `adsrReleaseAlternation` is true because the user named it for THIS driver
    // ("Tifa's Theme for example"), even though OneToOne is the norm.
    //
    // `legatoMode` is TRUE for FF7 and true only here: `0xD0 LegatoOn`/`0xD1 LegatoOff` are in its
    // VERSION_1_0 opcode table and the driver honours them (docs/10 §10.5.3). Every 2A03 import now
    // opens its converted tracks with it — see the long note on the field.
    {"ff7", "driver.title.ff7", AkaoVersion::V1_0, DriverStatus::Current,
     ChannelAllocation::OneToOneWithReleaseAlternation, {24, 512u * 1024u, 24}, true, true, true},
     // released 1997-01-31

    // XENOGEARS — SQUARE SMD/WDS (2026-10-21, docs/118). A source-and-playback system: its imported
    // songs are the FF7-shaped model from the moment they land, and its registered `xgpsx` output driver
    // (playback-only; native PSF export is a named refusal) now makes it target ITSELF rather than FF9.
    // `OneToOne` because the XG engine's model is one struct per track; the 25 measured tracks include a
    // conductor track, so a song's sounding tracks never exceed the SPU's 24 voices. The budget is the
    // PlayStation SPU's; maxTracks is the SMD header's own ceiling (25).
    {"xgpsx", "driver.title.xgpsx", AkaoVersion::SquareSmdWds, DriverStatus::Current,
     ChannelAllocation::OneToOne, {24, 512u * 1024u, 25}, false, false},  // released 1998-02-11

    // FINAL FANTASY TACTICS — THE SAME SMD/WDS ENGINE'S `dwds` BANK VARIANT (2026-11-30). One sequencer,
    // one sequence grammar and one dispatch table; only the sample bank differs (byte offsets and
    // per-byte ADSR fields). It gets its own row because the id names the game, which is what the Song
    // List, the target rule and the user's imports talk about. The source hardware is the same
    // PlayStation SPU; the track ceiling is the SMD header's own (the measured corpus tops out at 23, and
    // the engine's model ceiling is 25 like Xenogears').
    {"fftpsx", "driver.title.fftpsx", AkaoVersion::SquareSmdWds, DriverStatus::Current,
     ChannelAllocation::OneToOne, {24, 512u * 1024u, 25}, false, false},  // released 1997-06-20

    // THE PLAYSTATION NON-AKAO INPUT SYSTEMS (2026-10-20, docs/100-105). These are SOURCES, not output
    // formats: there is no Sony-libsnd writer and no TOSE writer, and their imported songs are the
    // FF7-shaped model from the moment they land. They are `Current` because this build now imports and
    // plays their retail corpora end to end (FF5PSX 56/56, Origins FF1 36/36, FF6PSX 85/85, CTPSX 75/75
    // in docs/103/100/101), and `runningDriver()`'s refusal of a non-Current row would otherwise report
    // the wrong hardware on a loaded song. Their row's allocation/budget describe the SOURCE hardware: a
    // PlayStation SPU with its 24 voices and 512 KiB, and the source's own track ceiling (Sony SEQ's 16
    // MIDI channels; the TOSE engine's per-song track count, up to 16 measured).
    //
    // THEY HAVE NO WRITER OF THEIR OWN, so the registry's fallback would target ff7. They are the one
    // exception: `kSourceOutputTargets` above names ff9 for all four, which is the user's default-target
    // instruction. `akaoVersion` is the non-AKAO enumerator pair, so every AKAO capability comparison
    // (legato, multisample) answers None by family and no claim leaks. The four sit at their own release
    // dates below and in the FF6 PSX/CT PSX order.
    {"ff5psx", "driver.title.ff5psx", AkaoVersion::SonySeqVab, DriverStatus::Current,
     ChannelAllocation::OneToOne, {24, 512u * 1024u, 16}, false, false},  // released 1998-03-19

    // PARASITE EVE — AKAO VERSION_2 (docs/235). Source-only PlayStation AKAO input driver (no `pe`
    // output writer). Uses dynamic voice allocation (`LowestPriority`) on the 24-voice / 512 KiB PS1 SPU,
    // and defaults to the `ff9` output target via `kSourceOutputTargets` (closest existing PS1
    // dynamic-allocation output driver).
    {"pe", "driver.title.pe", AkaoVersion::V2, DriverStatus::Current,
     ChannelAllocation::LowestPriority, {24, 512u * 1024u, 24}, false, false},  // released 1998-03-29

    // FF8 AND FF9 ARE THE MULTISAMPLE GENERATION, and that is the one capability row that separates them
    // from FF7: VERSION_3_x instruments carry several samples with key regions, so the high notes a
    // one-sample driver must bake a ProgramChange for are just notes there. Both rows are `Current` in BOTH
    // directions now: their input drivers cover their retail corpora (1,696 FF9 tracks, docs/71; the FF8
    // corpus, docs/63) and this round added their output writers — a converted song exports as a VERSION_3_1
    // MiniPSF or a self-contained VERSION_3_2 PSF, verified by exporting and re-importing the result
    // (docs/85). The Player's dynamic allocator is what their `LowestPriority` row selects.
    {"ff8", "driver.title.ff8", AkaoVersion::V3_1, DriverStatus::Current,
     ChannelAllocation::LowestPriority, {24, 512u * 1024u, 24}, true, false, false, true},  // released 1999-02-11

    {"ff6psx", "driver.title.ff6psx", AkaoVersion::ToseSntp, DriverStatus::Current,
     ChannelAllocation::OneToOne, {24, 512u * 1024u, 16}, false, false},  // released 1999-03-11

    {"ctpsx", "driver.title.ctpsx", AkaoVersion::ToseSntp, DriverStatus::Current,
     ChannelAllocation::OneToOne, {24, 512u * 1024u, 16}, false, false},  // released 1999-11-02

    {"ff9", "driver.title.ff9", AkaoVersion::V3_2, DriverStatus::Current,
     ChannelAllocation::LowestPriority, {24, 512u * 1024u, 24}, true, false, false, true},  // released 2000-07-07

    {"ff1psx", "driver.title.ff1psx", AkaoVersion::SonySeqVab, DriverStatus::Current,
     ChannelAllocation::OneToOne, {24, 512u * 1024u, 16}, false, false},  // Final Fantasy Origins, 2002-10-31

    // =============================================================================================
    // NINTENDO 64 — EAD AUDIOSEQ / MUSIC MACRO LANGUAGE (2026-11-08, docs/165-170)
    // =============================================================================================
    // ONE ROW, TWO GAMES, ONE DECODER: Super Mario 64 and Ocarina of Time / Majora's Mask run the same
    // Audioseq interpreter with different opcode tables (docs/167 section 167.2.2). The id names the
    // hardware, not a game, because the ABI is detected structurally from the set/ROM tables. Playback is
    // the PlayStation SPU model like every non-PSX source (the used VADPCM samples are transcoded to PSX
    // ADPCM and uploaded to SPU ARAM), so the budget carries the PSX playback figures — the NDS rows'
    // precedent; the source's own sample bytes are reported by the import's diagnostics.
    //
    // WHAT THE SOURCE ENGINE'S "CHANNELS" REALLY ARE (measured, docs/166 §4.1/§4.2/§4.4 and the game
    // session_config.c tables; docs/187): each sequence player has 16 channels x up to 4 layers, so a player
    // addresses 64 monophonic /virtual/ lanes, and the layer policy imports all of them (maxModelTracks 64).
    // The number of SIMULTANEOUS sounding notes is the engine's note pool: SM64's default audio spec is 16
    // notes, OoT/MM's is 24 (a few OoT specs 22/23/16). The sequence players differ too: 3 in SM64, 4 in
    // OoT, 5 in MM (gAudioSpecs). 16 here is therefore the SOURCE's per-player channel count and the N64
    // WRITER's track ceiling (its writer emits one channel + one layer per model track), NOT the import's
    // lane count — the Song Info row notes that difference rather than pretending 16 is a track total. The
    // engine mixes in software and feeds one stereo pair (2 hardware output channels), so this row is a
    // software-channel model (`driverChannelsAreSoftware`). No AKAO legato/multisample/priority mechanisms
    // exist, so those flags stay false. It is BOTH a source and a target (sequence writer + anchor
    // passthrough output drivers), so the same-id rule points an N64 session at its own writer.
    //
    // PROMOTED Future -> Current (2026-11-10, docs/171 §171.6): the condition this comment used to set —
    // "until the shipped open path plays a user ROM/extracted set end to end" — is met and measured. The
    // File and Open > Folder cards open SM64 ROMs and miniUSF folders, the set's bank is transcoded and
    // played (`n64_playback` real-render gate), the songs/effects lists are populated, and the N64 output
    // writer (sequence + anchor passthrough) is registered. Users asked for the N64 output driver on N64
    // sources ("output driver be the N64 output drivers for Mario World and Zelda 64"); with the row
    // Current, `outputTargetForSource("n64")` resolves to "n64" instead of falling back to ff7.
    {"n64", "driver.title.n64", AkaoVersion::N64Mml, DriverStatus::Current,
     ChannelAllocation::LowestPriority, {16, 512u * 1024u, 16}, false, false},  // hardware first released 1996-06-23
    // STAR WARS: ROGUE SQUADRON — Factor 5 MusyX. A source-only family: its canonical model targets
    // the SAME registered N64 output driver (id "n64", MML writer), so there is no second output row.
    // 32 SoundMacro channels, 20 synth voices in the Factor 5 RSP mixer, and no fixed sample-RAM
    // ceiling (samples stream from the cartridge). The 2 MiB budget is the whole sound-asset pool,
    // used only as the UI's informational source footprint.
    {"n64musyx", "driver.title.n64musyx", AkaoVersion::N64Mml, DriverStatus::Current,
     ChannelAllocation::LowestPriority, {32, 2u * 1024u * 1024u, 32}, false, false},  // 1998-12-02

    // =============================================================================================
    // PLAYSTATION 2
    // =============================================================================================
    // FINAL FANTASY X — SQUARE PS2 / SPU2 (2026-10-21, docs/122/123). The PSF2 input family's
    // catalogue row: PSF2 container, Square BGM + WD bank, id "ffx" (the game-style id the Song
    // List and the target tables talk about, like ff5psx/xgpsx above). NOT source-only — the
    // `ffx` PSF2 writer registered with the input, so the same-id rule routes an FFX import to
    // its own writer (the user's 2026-10-22 ruling: input and output drivers match; the
    // kSourceOutputTargets row below agrees for table-only readers). Allocation is dynamic (the
    // measured corpus reaches 37 tracks over up to 48 voices — docs/123 §123.6); the budget
    // states the PS2 hardware: 48 voices, 2 MB sample RAM (kPs2Profile), no fixed track ceiling.
    {"ffx", "driver.title.ffx", AkaoVersion::SquarePs2, DriverStatus::Current,
     ChannelAllocation::LowestPriority, {48, 2u * 1024u * 1024u, 0}, false, false},  // released 2001-07-19

    // =============================================================================================
    // NINTENDO GAMECUBE / WII
    // =============================================================================================
    // NINTENDO GAMECUBE / WII — JSYSTEM JAUDIO (2026-11-14, docs/194/195). `Current`: the codec, the hub
    // projection, the input driver and the new GC DSP playback engine are built (the GC SET export writer is
    // still a named refusal). The budget records only
    // what docs/195 establishes: 16 voices / 16 addressable tracks are the `[C]` claims (the AX voice count and
    // the BMS track id byte), and 0 sample bytes = UNMEASURED (the sanity check allows 0 for a Future row) - a
    // surface must print it as unknown, never borrow the PSX's 512 KiB.
    {"gc", "driver.title.gc", AkaoVersion::JAudio, DriverStatus::Current,
     ChannelAllocation::OneToOne, {16, 16u * 1024u * 1024u, 16}, false, false},  // GC 2001-09-14;
     // Twilight Princess 2006. Budget = the GameCube's 16 MiB ARAM, not a PlayStation figure.

    // =============================================================================================
    // NINTENDO DS
    // =============================================================================================
    // NINTENDO DS — NITRO 2SF / SDAT (2026-10-21, docs/121). Three rows for one decoder, the Sony/TOSE
    // precedent: the id names the GAME because that is what the Song List, the default output target and
    // the user's imports talk about; the decoder is shared and the game is decided structurally (the
    // SDAT's own SYMB sequence names and size, not the file name). A source-only system: the imported
    // song is the FF7-shaped model, so it targets the FF9 writer by default (`kSourceOutputTargets`).
    //
    // THE NUMBERS. `channels`/`maxTracks` are the DS's own: two ARM7 sound channels' worth of "players",
    // each player owning up to 16 fixed hardware channels — measured 16 tracks maximum over the three
    // sets, and the SSEQ track table IS the channel assignment, so the allocation is `OneToOne`. There
    // is no DS sample-RAM equivalent to report: a DS voice streams from main RAM, and this build
    // transcodes the used samples into a PlayStation-ADPCM bank that the existing Player uploads into
    // SPU ARAM. `aramBytes` is therefore the PLAYBACK budget the ARAM pane is a picture of (512 KiB of
    // PSX SPU RAM, which is what the numbers are), and the source's SDAT sample bytes are reported by
    // the import's diagnostics instead. Legato/multisample/priority flags are false: none of them is a
    // DS mechanism (the DS envelope is hardware ADSR per channel, and its "modulation" is a driver-
    // software LFO, docs/121 §4).
    {"ff3ds", "driver.title.ff3ds", AkaoVersion::NdsSdat, DriverStatus::Current,
     ChannelAllocation::OneToOne, {16, 512u * 1024u, 16}, false, false, false, false, false},  // released 2006-08-24

    {"ff4ds", "driver.title.ff4ds", AkaoVersion::NdsSdat, DriverStatus::Current,
     ChannelAllocation::OneToOne, {16, 512u * 1024u, 16}, false, false, false, false, false},  // released 2007-12-20

    {"ctds", "driver.title.ctds", AkaoVersion::NdsSdat, DriverStatus::Current,
     ChannelAllocation::OneToOne, {16, 512u * 1024u, 16}, false, false, false, false, false},  // released 2008-11-20

    // THE GENERAL NITRO ROW: a standard SDAT/SSEQ/SBNK archive whose game the build cannot identify from
    // its SYMB names. The format is fully supported (the decoder is structural), so refusing the file
    // would be a false refusal — the id is the fallback and the import's diagnostics say the game was not
    // identified. It exists so `runningDriver()` reports the NDS hardware instead of falling through to
    // FF7's PlayStation figures, exactly the reason the named rows exist.
    {"nds", "driver.title.nds", AkaoVersion::NdsSdat, DriverStatus::Current,
     ChannelAllocation::OneToOne, {16, 512u * 1024u, 16}, false, false, false, false, false},

    // =============================================================================================
    // PC — Impulse Tracker, a software mixer rather than console hardware
    // =============================================================================================
    // IMPULSE TRACKER (.it) — THE PC TRACKER LINE (2026-10-24, docs/138). The user's request: "we need to
    // start supporting impulse tracker files", with the requirements that it is an input AND output
    // driver, that it carries 64 tracks, that vibrato/tremolo LFOs are translated, that volume/pitch
    // envelopes are baked into the sequence, that every sample lands in the sample list and every
    // instrument that uses them in the instrument list, that per-note Velocity arrives for IT (the model's
    // per-note velocity extension, already implemented in `edit/effect_lanes.h`), and that it uses no
    // reverb.
    //
    // IT IS `Current` AND THE STATUS IS EARNED: this build has an input reader (`codec::it::readItFile` +
    // `codec::it::importIt`) and an output writer (`codec::it::writeItFile`), both registered through the
    // plugin contract below, and both verified against the user's own 469-module corpus and by
    // write -> read -> import round trips.
    //
    // WHY THE BUDGET IS PC / SOFTWARE-MIXED AND NOT THE PLAYSTATION'S. Impulse Tracker is a software
    // mixer with 64 tracker channels, up to 256 virtual voices, and no fixed sample-RAM limit (`aramBytes
    // = 0`), played through `SoftwareMixerRenderer` rather than the PS1 SPU.
    {"it", "driver.title.it", AkaoVersion::ImpulseTracker, DriverStatus::Current,
     ChannelAllocation::LowestPriority, {64, 0u, 64}, false, false, false, false, false},

    // =============================================================================================
    // SEGA GENESIS / MEGA DRIVE FAMILY
    // =============================================================================================
    // Three target rows, one renderer.  The VU budget is the hardware surface the user asked
    // for: Genesis = 6 YM2612 FM + 4 SN76489 PSG; Sega CD = those plus 8 RF5C164 PCM voices;
    // 32X = 6 FM + 4 PSG + 4 PWM stereo sample voices.  The ARAM figures are informational sound
    // memory, not a limit the renderer enforces (the engine keeps host-side PCM).
    {"genesis", "driver.title.genesis", AkaoVersion::Genesis, DriverStatus::Current,
     ChannelAllocation::OneToOne, {10, 8u * 1024u, 10}, false, true},
    {"segacd", "driver.title.segacd", AkaoVersion::Genesis, DriverStatus::Current,
     ChannelAllocation::OneToOne, {18, 64u * 1024u, 18}, false, true},
    {"genesis32x", "driver.title.genesis32x", AkaoVersion::Genesis, DriverStatus::Current,
     ChannelAllocation::OneToOne, {14, 8u * 1024u, 14}, false, true},
    {"segacd32x", "driver.title.segacd32x", AkaoVersion::Genesis, DriverStatus::Current,
     ChannelAllocation::OneToOne, {22, 64u * 1024u, 22}, false, true},
};

// =============================================================================
// SOFTWARE-MIXED CHANNELS vs HARDWARE VOICES
// =============================================================================
//
// WHICH DRIVERS OWN THEIR "CHANNELS" IN SOFTWARE, with only a stereo pair of hardware outputs. The console
// rows name hardware VOICES (the SPU's 24, the S-DSP's 8, the 2A03's 5); the N64's AudioSeq engine and
// Impulse Tracker both mix in software, so their channel count is a software-channel budget and the machine
// itself has two output channels. The user, 2026-11-12: *"technically the N64 has only 2 hardware output
// channels and everything's software processed so should we update that?"* — the UI's "16 hardware
// channels" was wrong on both halves of that sentence. This is a fact about the DRIVER's channel model, not
// about a song, and it lives here so every surface that prints it asks one question instead of writing an id
// list (the drift docs/177 measured).
[[nodiscard]] constexpr bool driverChannelsAreSoftware(const MusicSystemDriver& driver) noexcept {
  return driver.akaoVersion == AkaoVersion::N64Mml || driver.akaoVersion == AkaoVersion::ImpulseTracker;
}

// DOES THIS DRIVER'S FORMAT CARRY MULTI-SAMPLE, KEY-SPLIT INSTRUMENTS NATIVELY? This is the HUB'S
// capability question (used by the export multisample bake, the adaptation limits and the effects-
// destinations capability summary) - a different question from the AKAO-only
// `MusicSystemDriver::multisample` flag above, which says whether a PlayStation AKAO import may stop
// baking high-note ProgramChanges. The two agreed while FF8/FF9 were the only multi-sample formats; after
// the N64/IT/GC/FFX/DS imports they do not. ONE predicate now answers the hub question for both the hub
// and the instrument-capability table (instrument_standard.cpp's compile-time check), so a row cannot be
// "native multi-sample" in the capability summary and "BAKED" in the effects-destination table.
//
// The list is the formats whose instrument records really carry key zones: FF8/FF9 (V3 AKAO regions),
// FFX (WD regions), N64 (soundfont TunedSamples), GC/Wii JAS (IBNK regions), Impulse Tracker's keyboard
// map, and every Nintendo DS SBNK row (ff3ds/ff4ds/ctds/nds - the DS predicate used to answer true only
// for ff4ds and nds, a same-format disagreement). Aliases (z64/usf/wii/nitro/2sf/sf2/midi) are kept for
// callers that name a family rather than a catalogue row.
[[nodiscard]] constexpr bool driverSupportsNativeMultisample(std::string_view driverId) noexcept {
  if (driverId.empty()) return false;
  const auto lower = [](char c) constexpr {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
  };
  const auto same = [&](std::string_view word) constexpr {
    if (driverId.size() != word.size()) return false;
    for (std::size_t i = 0; i < word.size(); ++i) {
      if (lower(driverId[i]) != word[i]) return false;
    }
    return true;
  };
  const auto startsWith = [&](std::string_view prefix) constexpr {
    if (driverId.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
      if (lower(driverId[i]) != prefix[i]) return false;
    }
    return true;
  };
  if (same("ff4ds") || same("ff3ds") || same("ctds") || same("nds") || same("ds")) return true;
  return startsWith("ff8") || startsWith("ff9") || startsWith("ffx") || startsWith("n64") ||
         startsWith("z64") || startsWith("usf") || startsWith("oot") || startsWith("gc") ||
         startsWith("wii") || startsWith("jaudio") || startsWith("nitro") || startsWith("2sf") ||
         startsWith("sf2") || startsWith("midi") || startsWith("it");
}

// THE HARDWARE OUTPUT CHANNELS a driver's unit feeds. 2 for the software mixers above (one stereo pair);
// 0 for the console rows, where the number the UI quotes is a hardware VOICE count — calling that an output
// channel would be a different lie. A caller that prints "2 hardware output channels" asks this, never a
// literal.
[[nodiscard]] constexpr int driverHardwareOutputChannels(const MusicSystemDriver& driver) noexcept {
  return driverChannelsAreSoftware(driver) ? 2 : 0;
}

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
  // The PS2/SPU2 row (FFX) is a second PlayStation-class chip: 48 voices across two cores and 2 MB of
  // sample RAM. Its panes say "PS2" rather than "PSX" so a session on the ffx target is never mistaken
  // for a PS1 one. The budget cannot tell them apart (both clear the 512 KiB PSX floor the default
  // keys off), so the label keys off the format version.
  if (driver.akaoVersion == AkaoVersion::SquarePs2) return "PS2";
  if (driver.akaoVersion == AkaoVersion::N64Mml) return "N64";
  if (driver.akaoVersion == AkaoVersion::JAudio) return "GC";
  if (driver.akaoVersion == AkaoVersion::ImpulseTracker) return "PC";
  if (driver.id == "genesis") return "GENESIS";
  if (driver.id == "segacd") return "SEGA CD";
  if (driver.id == "genesis32x") return "32X";
  if (driver.id == "segacd32x") return "SCD+32X";
  return driver.budget.aramBytes >= 512u * 1024u ? "PSX" : "SNES/SFC";
}

// =============================================================================
// WHICH PLATFORM A DRIVER'S GAME SHIPPED ON — the word before the game in a picker
// =============================================================================
//
// The user, 2026-11-08: "it would be nice to have their system name before.. ie: SFC/SNES - Final
// Fantasy IV ... or PSX - Final Fantasy VII". So every picker's label is "<system> - <game title>", and
// this function is the system half. It is a fact about the GAME, not about the playback budget: an NDS
// import is PLAYED through this build's PlayStation SPU (its budget row says 512 KiB), but its game
// shipped on the DS, so this keys off the registered format instead of the budget the way
// `driverChipLabel` must for the ARAM pane.
//
// The names are hardware names, not prose: "PSX", "PS2", "NES", "NDS" and "PC" are the words this
// project already prints untranslated, and "SFC/SNES" is the user's own spelling in the request above.
// Empty means the row names no platform this build classifies; a picker then shows the title alone, and
// `allSystemsAreNamed` below makes a new unclassified row a build error rather than a silent drop of the
// prefix. Impulse Tracker is "PC" because it is a software mixer, not console hardware (docs/138).
[[nodiscard]] constexpr std::string_view driverSystemName(const MusicSystemDriver& driver) noexcept {
  switch (driver.akaoVersion) {
    case AkaoVersion::Nes2A03: return "NES";
    case AkaoVersion::JAudio: return "GC/Wii";
    case AkaoVersion::SnesV1:
    case AkaoVersion::SnesV2:
    case AkaoVersion::SnesV3:
    case AkaoVersion::SnesV4:
    case AkaoVersion::NinSpcSpc700:
    case AkaoVersion::SuzukiSnes:
    case AkaoVersion::LufiaSnes:
    case AkaoVersion::CapcomSnesV3:
    case AkaoVersion::KonamiSnes: return "SFC/SNES";
    case AkaoVersion::SnesMod: return "SFC/SNES";
    case AkaoVersion::V1_0:
    case AkaoVersion::V1_2:
    case AkaoVersion::V2:
    case AkaoVersion::V3_0:
    case AkaoVersion::V3_1:
    case AkaoVersion::V3_2:
    case AkaoVersion::SonySeqVab:
    case AkaoVersion::ToseSntp:
    case AkaoVersion::SquareSmdWds: return "PSX";
    case AkaoVersion::SquarePs2: return "PS2";
    case AkaoVersion::NdsSdat: return "NDS";
    case AkaoVersion::N64Mml: return "N64";
    case AkaoVersion::ImpulseTracker: return "PC";
    case AkaoVersion::Genesis: return "SEGA";
    case AkaoVersion::Unknown: break;
  }
  return {};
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

// THE DECLARED PLAYBACK UNIT FOR A DRIVER ID (the selected OUTPUT driver). An id with no catalogue row keeps
// the historical permissive answer — the PS1 profile — exactly as `driverSupportsReverb` keeps its historical
// default; a caller that cannot find a row is not a reason to fabricate a new machine. The declared-vs-running
// answer every playback surface reads is `runningPlaybackFor(...)` above.
[[nodiscard]] constexpr PlaybackProfile playbackProfileForDriver(std::string_view id) noexcept {
  const MusicSystemDriver* driver = driverById(id);
  return driver == nullptr ? kPsxSpuPlayback : playbackProfileForVersion(driver->akaoVersion);
}

// WHICH ENGINE A SESSION DECLARES (docs/189 189.14, P5 activation option b). The OUTPUT TARGET normally names the
// engine, because playback follows the selected output driver. A source family with its own machine but NO output
// writer of its own is the exception: an NES 2A03 document targets ff7 for EXPORT (there is no .spc writer for the
// 2A03), yet it must play on its own machine. So when the target declares no native engine of its own (the PS1 SPU
// fallback) and the SESSION'S SOURCE is a 2A03 family, the declared engine is the NES APU. One answer, read by the
// Playback build funnel AND by every declared-vs-running surface, so they cannot disagree.
[[nodiscard]] constexpr PlaybackProfile sessionPlaybackProfileFor(std::string_view targetDriverId,
                                                                 std::string_view sourceDriverId) noexcept {
  const PlaybackProfile target = playbackProfileForDriver(targetDriverId);
  if (target.engine != PlaybackEngine::PsxSpu) return target;
  const MusicSystemDriver* source = driverById(sourceDriverId);
  if (source != nullptr && source->akaoVersion == AkaoVersion::Nes2A03) return kNesApuPlayback;
  return target;
}
// =============================================================================
// WHICH DRIVERS ARE THE SNES WRITER FAMILY
// =============================================================================
//
// THE IDS THAT OWN AN SNES (.spc) OUTPUT WRITER: the AKAO SNES generations — "ff4" (V1), "ff5" (V3),
// "ff6" (V4), "ct" (Chrono Trigger's rearranged V4-CT — docs/94) and "rd" (Radical Dreamers' BSGAME
// minor — docs/137) — AND the non-AKAO SPC700 writers that produce the same snapshot container:
// "actraiser"/"actraiser2"/"smw" (N-SPC, docs/132) and "sd2"/"sd3"/"smrpg" (Suzuki, docs/133/134).
// MEASURED 2026-11-12 (the io-driver audit): the predicate still listed only the five AKAO ids, so
// `exportPsfWithOutputDriver`'s family test routed all six newer writers into the PSF path, where
// `writePsf` refuses an SpcSnapshot by name — an ActRaiser/SMW/SD2/SD3/SMRPG export was impossible
// from both the dialog and `--export-psf` ("no driver-base document was chosen" through the PSF base
// hunt). This predicate lives HERE, in the catalogue header, so the registry, the shell and the tests
// ask one question instead of each spelling an eleven-way `id == ...` chain; the shell's local
// predicate was the same list and drifted the moment `ct` was added (it compiled only because the two
// lists happened to be edited in separate places) — this widening is that drift, closed.
//
// IT IS NOT `akaoVersionFamily(...) == Snes`: the version family says which HARDWARE a generation
// runs on AND deliberately answers None for N-SPC/Suzuki (they are not AKAO, so no AKAO capability
// comparison may treat them as one), and several drivers (the PlayStation rows like
// "ff5psx"/"ff6psx") are PlayStation systems whose SOURCE is a SNES game — they must not be treated
// as SNES writers. The id is the writer's own identity, and every id here registers a writer whose
// `encode` returns `OutputForm::SpcSnapshot`.
//
// THE LIST IS DATA NOW (2026-11-12, docs/185 §185.7 G-2). It used to be an eleven-way id chain here, which
// meant a driver added through the plugin API could never be treated as an SPC writer without editing this
// header — the second-class treatment the driver kit's standards S-08 exists to make impossible. The fact is
// `MusicSystemDriver::writesSpcSnapshot`; this function is now the one place that asks the row, and the
// registry test pins that the flag and the predicate agree for every row. Keep this the only place — a
// second copy of this list is the drift docs/177 measured.
[[nodiscard]] constexpr bool isSnesWriterDriverId(std::string_view id) noexcept {
  for (const MusicSystemDriver& driver : drivers()) {
    if (driver.id == id) return driver.writesSpcSnapshot;
  }
  return false;
}

// The AKAO version's own name, for a provenance line in the UI. Untranslated, like an error code:
// "VERSION_1_0" identifies a format, and a translated format name helps nobody.
//
// THE SNES AND 2A03 NAMES CARRY THEIR HARDWARE because those generations are NOT PlayStation versions:
// the string the Song List and the Song Info badge show is "SNES AKAO V3" for FF5, and the codec, the
// tests and docs/44 all call it that. Before these cases existed the UI hardcoded those strings at each
// site, which is how an FF5 ROM came to display "SNES AKAO V1" in one of them.
[[nodiscard]] constexpr std::string_view akaoVersionName(AkaoVersion version) noexcept {
  switch (version) {
    case AkaoVersion::V1_0: return "VERSION_1_0";
    case AkaoVersion::V1_2: return "VERSION_1_2";
    case AkaoVersion::V2: return "VERSION_2";
    case AkaoVersion::V3_0: return "VERSION_3_0";
    case AkaoVersion::V3_1: return "VERSION_3_1";
    case AkaoVersion::V3_2: return "VERSION_3_2";
    case AkaoVersion::SnesV1: return "SNES AKAO V1";
    case AkaoVersion::SnesV2: return "SNES AKAO V2";
    case AkaoVersion::SnesV3: return "SNES AKAO V3";
    case AkaoVersion::SnesV4: return "SNES AKAO V4";
    case AkaoVersion::Nes2A03: return "NES 2A03";
    case AkaoVersion::SonySeqVab: return "SONY SEQ+VAB";
    case AkaoVersion::ToseSntp: return "TOSE SNTp";
    case AkaoVersion::SquareSmdWds: return "SQUARE SMD/WDS";
    case AkaoVersion::NdsSdat: return "NDS SDAT/SSEQ";
    case AkaoVersion::N64Mml: return "N64 MML (AUDIOSEQ)";
    case AkaoVersion::JAudio: return "GC/WII JAUDIO";
    case AkaoVersion::SquarePs2: return "SQUARE PS2 (FFX)";
    case AkaoVersion::NinSpcSpc700: return "NINTENDO SPC700 (N-SPC)";
    case AkaoVersion::SuzukiSnes: return "SUZUKI SPC700";
    case AkaoVersion::LufiaSnes: return "NEVERLAND SPC700";
    case AkaoVersion::CapcomSnesV3: return "CAPCOM SPC700 (V3)";
    case AkaoVersion::KonamiSnes: return "KONAMI SPC700";
    case AkaoVersion::SnesMod: return "SNESMOD";
    case AkaoVersion::Genesis: return "SEGA GENESIS / MEGA DRIVE";
    case AkaoVersion::ImpulseTracker: return "IMPULSE TRACKER IT2";
    case AkaoVersion::Unknown: break;
  }
  return "unknown";
}

// THE NAME AS THE UI PRINTS IT, prefix included — the function to use for a badge or a row value.
//
// WHY THERE ARE TWO NAMES. `akaoVersionName` is the bare identification ("VERSION_1_0", "SNES AKAO V3"),
// and it is what a status field or a log wants. A row in the Song Info card reads "AKAO VERSION_1_0" for
// the PlayStation generations, because the enum's own names there are bare; but the SNES names already
// carry their hardware ("SNES AKAO V3") and the 2A03 row is "NES 2A03", so prefixing THOSE produced the
// string this function exists to make impossible: the Song Info card read **"AKAO SNES AKAO V3"** over an
// FF5 import — a defect introduced while removing the hardcoded versions, caught by looking at the pane
// rather than by any test. Build the display text here, once, and let no caller concatenate a prefix.
[[nodiscard]] constexpr std::string_view akaoVersionDisplayName(AkaoVersion version) noexcept {
  switch (version) {
    case AkaoVersion::V1_0: return "AKAO VERSION_1_0";
    case AkaoVersion::V1_2: return "AKAO VERSION_1_2";
    case AkaoVersion::V2: return "AKAO VERSION_2";
    case AkaoVersion::V3_0: return "AKAO VERSION_3_0";
    case AkaoVersion::V3_1: return "AKAO VERSION_3_1";
    case AkaoVersion::V3_2: return "AKAO VERSION_3_2";
    case AkaoVersion::SnesV1: return "SNES AKAO V1";
    case AkaoVersion::SnesV2: return "SNES AKAO V2";
    case AkaoVersion::SnesV3: return "SNES AKAO V3";
    case AkaoVersion::SnesV4: return "SNES AKAO V4";
    case AkaoVersion::Nes2A03: return "NES 2A03";
    case AkaoVersion::SonySeqVab: return "SONY SEQ+VAB";
    case AkaoVersion::ToseSntp: return "TOSE SNTp";
    case AkaoVersion::SquareSmdWds: return "SQUARE SMD/WDS";
    case AkaoVersion::NdsSdat: return "NDS SDAT/SSEQ";
    case AkaoVersion::N64Mml: return "N64 MML (AUDIOSEQ)";
    case AkaoVersion::JAudio: return "GC/WII JAUDIO";
    case AkaoVersion::SquarePs2: return "SQUARE PS2 (FFX)";
    case AkaoVersion::NinSpcSpc700: return "NINTENDO SPC700 (N-SPC)";
    case AkaoVersion::SuzukiSnes: return "SUZUKI SPC700";
    case AkaoVersion::LufiaSnes: return "NEVERLAND SPC700";
    case AkaoVersion::CapcomSnesV3: return "CAPCOM SPC700 (V3)";
    case AkaoVersion::KonamiSnes: return "KONAMI SPC700";
    case AkaoVersion::SnesMod: return "SNESMOD";
    case AkaoVersion::Genesis: return "SEGA GENESIS / MEGA DRIVE";
    case AkaoVersion::ImpulseTracker: return "IMPULSE TRACKER IT2";
    case AkaoVersion::Unknown: break;
  }
  return "unknown";
}
// ---------------------------------------------------------------------------------------------
// THE SOURCE-ONLY PLAYSTATION SYSTEMS' DEFAULT OUTPUT TARGET (docs/86, docs/104 §6.3)
// ---------------------------------------------------------------------------------------------
//
// A driver with no writer of its own falls back to the LOWEST registered output target (ff7) so that a
// song always has something to play through. The four PlayStation input systems below are the exception
// the user asked for in so many words: "By default we are going to have it convert to the Final Fantasy
// IX Akao driver." The conversion is the point of importing them — FF9's V3_2 vocabulary can carry their
// notes, gates, loops, tuning and effects — so their default target is ff9, not the fallback.
// Xenogears is now its own registered playback-only output driver (`xgpsx`), so the same-id rule
// answers before this table; its row is kept explicit so table-only readers agree.
//
// It is a TABLE rather than a chain of `if`s so a future source-only system answers the same question in
// the same place, and it is data rather than a function call so `outputTargetForSource` can read it
// without the registry and the catalogue disagreeing. Empty target = "use the registry's fallback".
struct SourceOutputTarget {
  std::string_view sourceId;
  std::string_view targetId;
};

inline constexpr SourceOutputTarget kSourceOutputTargets[] = {
    {"ff5psx", "ff9"},  // Sony SEQ+VAB — FF5 PSX
    {"ff1psx", "ff9"},  // Sony SEQ+VAB — FF Origins FF1
    {"ff6psx", "ff9"},  // TOSE SNTp — FF6 PSX
    {"ctpsx", "ff9"},   // TOSE SNTp — Chrono Trigger PSX
    {"xgpsx", "xgpsx"}, // Square SMD/WDS — Xenogears: its own playback driver (export pending)
    {"fftpsx", "ff9"},  // Square SMD/WDS (`dwds` bank) — Final Fantasy Tactics
    {"pe", "ff9"},      // Parasite Eve (AKAO VERSION_2) — closest existing PS1 dynamic-allocation target
    {"ctds", "ff9"},    // Nitro 2SF/SDAT — Chrono Trigger DS
    {"ff3ds", "ff9"},   // Nitro 2SF/SDAT — Final Fantasy III DS
    {"ff4ds", "ff9"},   // Nitro 2SF/SDAT — Final Fantasy IV DS
    {"nds", "ff9"},     // Nitro 2SF/SDAT — a standard archive whose game is not identified
    {"gc", "gc"},       // Nintendo GameCube/Wii JAudio — its OWN playback engine (GcDspRenderer); the
                        // writer is a named refusal in this increment, so this row is about playback
    {"ffx", "ffx"},      // Square PS2 (FFX): its own PSF2 writer registered with the input
                        // (docs/122 §122.0); same-id answers first, this row makes table-only
                        // readers agree — input and output match by id (the user's 2026-10-22
                        // ruling: "Get the input and output drivers to match").
    // N-SPC TARGETS ITS OWN DRIVERS (the user's 2026-10-22 ruling, docs/132 §1): "input drivers
    // must target same output target if it exists (ie: ActRaiser N-SPC targets ActRaiser N-SPC
    // if there's an output with it). NOT FF7 by default." The registry's same-id rule answers
    // first; these rows exist so a table-only reader agrees.
    {"actraiser", "actraiser"},
    {"actraiser2", "actraiser2"},
    {"smw", "smw"},
    {"alttp", "alttp"},
    // All-Stars is the same Earlier dialect as Super Mario World, so the family's Earlier writer is
    // its target; it has no writer of its own (2026-10-25 audit round). Stated as data so an All-Stars
    // session can never silently fall back to ff7.
    {"smas", "smw"},
    // SD2 / SUZUKI TARGET THEIR OWN DRIVERS (docs/133/134 Target policy): the same-id rule answers
    // once the pending writer stub is registered; these rows keep a table-only reader in agreement
    // and make the "never ff7" contract data rather than a side effect of registration order.
    {"sd2", "sd2"},
    {"sd3", "sd3"},
    {"smrpg", "smrpg"},
    {"lufia1", "lufia1"},
    {"lufia2", "lufia2"},
    // RADICAL DREAMERS (docs/137): same-id already answers from the registered `rd` writer; the row
    // makes the "an RD session never falls back to ff7" contract visible as DATA in this table too.
    {"rd", "rd"},
    // IMPULSE TRACKER (docs/138): the user's "input / output driver" requirement. The same-id rule
    // answers from the registered `it` writer; the row states it as data as well, so an IT session can
    // never silently fall back to ff7 (which cannot express 64 tracks or IT's baked automation).
    {"it", "it"},
    // NINTENDO 64 (docs/165-170): the same-id rule answers from the registered sequence-writer/anchor
    // output drivers; this row keeps a table-only reader in agreement, so an N64 session can never fall
    // back to a PSX writer it was not imported for.
    {"n64", "n64"},
    {"n64musyx", "n64"},
    // CAPCOM SNES V3 (MMX1/MMX2/MMX3): ONE target for the family. The registry's same-id rule cannot
    // answer for `mmx1`/`mmx2` once the per-game output stubs are gone, so these rows are how a Capcom
    // session reaches the single `capcomv3` row instead of the ff7 fallback.
    {"mmx1", "capcomv3"},
    {"mmx2", "capcomv3"},
    // KONAMI SNES (docs/252): both Konami N-SPC and Konami proprietary SPC700 target their own
    // pending rows so no Konami session can fall back to ff7.
    {"konaminspc", "konaminspc"},
    {"konamisnes", "konamisnes"},
};

[[nodiscard]] constexpr std::string_view preferredOutputTargetForSource(
    std::string_view sourceId) noexcept {
  for (const SourceOutputTarget& row : kSourceOutputTargets) {
    if (row.sourceId == sourceId) return row.targetId;
  }
  return {};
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
    // An implementable hardware driver must have sample memory to play from; a software mixer (PC / IT)
    // has no fixed sample-RAM ceiling (`0`).
    if (driver.status == DriverStatus::Current && driver.akaoVersion != AkaoVersion::ImpulseTracker &&
        driver.budget.aramBytes == 0) {
      return false;
    }
  }
  return true;
}

// EVERY ROW NAMES THE PLATFORM ITS GAME SHIPPED ON, so no picker silently loses the "<system> - " prefix
// the user asked for. A row added with a format this table does not classify fails the build rather than
// dropping the system word from one list.
[[nodiscard]] constexpr bool allSystemsAreNamed() noexcept {
  for (const MusicSystemDriver& driver : drivers()) {
    if (driverSystemName(driver).empty()) return false;
  }
  return true;
}

// THE LIST IS GROUPED BY PLATFORM, so a row inserted into another family's run is a build error. Every
// picker shows this one order; an interleaved row would make the grouped labels read out of order
// ("PSX - ..." between two SFC/SNES rows). The release order INSIDE each group is data no compiler can
// check, so `tests/driver_registry.cpp` pins the expected id sequence.
[[nodiscard]] constexpr bool systemGroupsAreContiguous() noexcept {
  const auto all = drivers();
  for (std::size_t i = 0; i < all.size(); ++i) {
    for (std::size_t j = i + 1; j < all.size(); ++j) {
      if (driverSystemName(all[i]) != driverSystemName(all[j])) continue;
      for (std::size_t k = i + 1; k < j; ++k) {
        if (driverSystemName(all[k]) != driverSystemName(all[i])) return false;
      }
    }
  }
  return true;
}

// A DRIVER MAY ONLY CLAIM A LEGATO MODE WHERE THE FORMAT REALLY HAS ONE. This is the whole point of
// putting the flag on the registry rather than in the importer: the claim and its justification sit
// beside each other, and a row that asserts the capability without the basis is a build error.
//
// The basis is exactly "the format implicitly cuts the note, so there is something to suppress":
// `version < VERSION_3_0` (`tools/vgmref/vgmref_akao.py:363`). That comparison is only meaningful WITHIN
// the PlayStation family, so the family is asked first: the SNES generations are a different series
// entirely and `akao_snes_v1.cpp` records that the SNES line has no slur or legato command at all, while
// the three 2A03 rows are SOURCES rather than output formats. Both are refused here by family rather than
// by the accident that their enumerators happen to sort above VERSION_3_0 — which is what a bare `<`
// comparison would have relied on once those enumerators existed.
[[nodiscard]] constexpr bool legatoClaimsAreHonest() noexcept {
  for (const MusicSystemDriver& driver : drivers()) {
    if (!driver.legatoMode) continue;
    if (akaoVersionFamily(driver.akaoVersion) != AkaoVersionFamily::Ps1) return false;
    if (driver.akaoVersion >= AkaoVersion::V3_0) return false;
  }
  return true;
}

// AND THE CLAIM IS USED. A flag nothing reads is a comment with a type; this one is read by the 2A03
// import (`nes_to_akao.h`'s `NesTargetOptions`), and the driver this build plays must answer for it.
[[nodiscard]] constexpr bool theRunningDriverCanExpressLegato() noexcept {
  return defaultDriver().legatoMode;
}

// A DRIVER MAY ONLY CLAIM MULTISAMPLE WHERE THE FORMAT REALLY HAS IT, for the same reason as the legato
// check above: the claim and its justification sit together, and a wrong row is a build error rather
// than an import that silently stops baking the high samples it needs. The basis is the PlayStation
// format's VERSION_3_0 boundary — that is where instruments become multisample (the same generation
// whose note byte carries its own length, `tools/vgmref/vgmref_akao.py:341`). The SNES and 2A03 rows are
// different families and are refused by family, so the enumerator ordering cannot accidentally pass them.
[[nodiscard]] constexpr bool multisampleClaimsAreHonest() noexcept {
  for (const MusicSystemDriver& driver : drivers()) {
    if (!driver.multisample) continue;
    if (akaoVersionFamily(driver.akaoVersion) != AkaoVersionFamily::Ps1) return false;
    if (driver.akaoVersion < AkaoVersion::V3_0) return false;
  }
  return true;
}

// DOES THE DRIVER THIS BUILD PLAYS NEED THE HIGH SAMPLES BAKED INTO THE SEQUENCE? Today yes (FF7), and
// that is what the 2A03 import reads to decide whether to emit the octave-copy ProgramChanges. When an
// FF8/FF9 driver works, this flips and the importer must take the multisample path instead — the point
// of the flag, and the note docs/60 §5 keeps.
[[nodiscard]] constexpr bool theRunningDriverNeedsBakedHighSamples() noexcept {
  return !defaultDriver().multisample;
}

// A SOURCE-ONLY SYSTEM'S PREFERRED TARGET MUST NAME REAL ROWS. A typo here would silently restore the
// ff7 fallback for an import the user asked to default to FF9 — the kind of wrong that reads as a
// deliberate conversion afterwards. Both sides are checked, because a row renamed on one side and not
// the other is exactly how the fallback would go quiet.
[[nodiscard]] constexpr bool preferredTargetsAreKnown() noexcept {
  for (const SourceOutputTarget& row : kSourceOutputTargets) {
    if (row.sourceId.empty() || row.targetId.empty()) return false;
    if (driverById(row.sourceId) == nullptr) return false;
    if (driverById(row.targetId) == nullptr) return false;
  }
  return true;
}

}  // namespace detail

using detail::theRunningDriverNeedsBakedHighSamples;

static_assert(detail::idsAreUnique(), "two drivers share an id: driverById would silently hide one");
static_assert(detail::allTitlesAreKeys(), "every driver title must be a catalogue key (driver.*)");
static_assert(detail::budgetsAreSane(), "a driver has an impossible channel or memory budget");
static_assert(detail::allSystemsAreNamed(),
              "a driver row names no platform, so its picker label would lose the '<system> - ' prefix "
              "the user asked for: give `driverSystemName` a case for that format before adding the row");
static_assert(detail::systemGroupsAreContiguous(),
              "the driver registry's platform groups are interleaved: every picker shows kDrivers order, "
              "and a row of one system inside another system's run would read out of order");
static_assert(detail::legatoClaimsAreHonest(),
              "a driver claims a legato mode its format cannot have: legato suppresses the implicit "
              "`delta - 2` cut, which exists only below VERSION_3_0 (vgmref_akao.py:363), and the "
              "SNES V1 family has no such command at all (akao_snes_v1.cpp)");
static_assert(detail::theRunningDriverCanExpressLegato(),
              "the driver this build plays has no legato mode, so a 2A03 import cannot ask for the "
              "full written span; either give that driver the command or state the fallback "
              "explicitly at the import site");
static_assert(detail::multisampleClaimsAreHonest(),
              "a driver claims multisample instruments outside AKAO VERSION_3_0+ (FF8/FF9): below that "
              "boundary an instrument is ONE sample with one base-pitch root, and the 2A03 import would "
              "stop baking the high-note ProgramChanges it still needs (docs/60)");
static_assert(detail::theRunningDriverNeedsBakedHighSamples(),
              "the driver this build plays claims multisample support, so the 2A03 import's high-note "
              "path would stop baking; build the multisample side (docs/60 §5) in the same change");
static_assert(driverById(kDefaultDriverId) != nullptr, "kDefaultDriverId names no driver in the table");
static_assert(detail::preferredTargetsAreKnown(),
              "a source-only driver's preferred output target names no catalogue row; the conversion "
              "would silently fall back to ff7 (docs/104 \u00a76.3)");
static_assert(drivers().size() >= 6, "the user asked for FF1, FF2 and FF3 on the list as To-Dos");

}  // namespace akseq::config
