// Akao Sequencer — persisted settings.
//
// Without this, everything the app lets you choose is forgotten when it closes: the interface language,
// the tag code page (which is how a Western user reads a Japanese file's title at all), the folder,
// the song, the window and the pane layout. docs/07 §7.2 asks for the locale override to be
// "user-visible, persisted" and this is the second half of that.
//
// Three decisions worth stating, because each is a way a settings file goes wrong:
//
//   * TEXT, not binary. A user can read it, edit it, and put it in a bug report. A settings file the
//     app writes but nobody can inspect means a bad value can only be fixed by deleting the file.
//   * A MALFORMED LINE IS A DIAGNOSTIC, NOT A FAILURE. One unreadable line must not discard every other
//     setting, or a stray character resets the whole application.
//   * VALUES ARE VALIDATED, NOT TRUSTED. A hand-edited or truncated file can contain a window position
//     off every monitor or a zoom of zero. Clamping here means a corrupt settings file cannot produce a
//     window the user cannot reach to fix it.
//
// Parsing and formatting live in core with no platform dependency, so they are testable without a
// window; the host supplies the path.

#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "akseq/base/error.h"

namespace akseq::config {

// Each module names the shared result types rather than reaching into `base` at every use.
template <class T>
using Result = base::Result<T>;
using base::Code;
using base::Error;

// ...and the floor has to be a WIDTH AND A HEIGHT rule, not one number for both. The old single constant meant
// a 480-wide window was allowed if the saved height happened to be 480, which the layout cannot survive.
// A screen's usable rectangle, in the same coordinate space as the window's own geometry. A plain struct
// rather than a Qt type because this file must not know about Qt — the UI converts on the way in.
struct WindowRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

struct Settings {
  // "en" or "ja". Empty means the host default.
  std::string locale = "en";
  // "system", "shift-jis" or "utf-8" — how PSF tag bytes are interpreted (docs/07 §7.1).
  std::string tagCodePage = "system";
  // The folder last opened, so the app returns to the user's own collection.
  std::string songFolder;
  // Index of the song last shown, or -1.
  int lastSong = -1;

  // ---- THE METRONOME (the user, 2026-10-24) ----
  // The switch, the sound set ("nostalgic" for the FF5 WAVs, "beep" for the synthesised tones) and the count-in in
  // MEASURES. They live here rather than in the UI so a preference survives a launch like every other one.
  bool metronomeOn = false;
  std::string metronomeSounds = "nostalgic";
  int metronomeLeadIn = 0;

  // Window geometry. -1 means "no saved position", which is NOT the same as 0: 0 is a real screen
  // coordinate and treating it as absent would force the window to the default corner every launch.
  int windowX = -1;
  int windowY = -1;
  int windowW = 1440;
  int windowH = 900;
  bool windowMaximized = false;

  // IS A REMEMBERED RECTANGLE STILL REACHABLE? Pure geometry, so it is testable without a window — and it is
  // the fail-safe the user asked for: "if someone tries to open the app on a monitor that no longer exists",
  // the window must not open off-screen where it cannot be grabbed back.
  //
  // The caller supplies the screens' `availableGeometry` rectangles, because only the UI layer knows them;
  // this decides whether enough of the rectangle is inside one of them to be grabbable.
  // (declared outside this struct, below, because it needs no instance)

  // The pane divider, as a percentage of the pane area so it survives a different window size.
  int dividerPercent = 42;
  int dividerPercentRack = 25;
  // The label column's width in pixels: the divider the user drags between the track list and the timeline.
  // Spelled as a literal because `Settings` is declared before the bounds block below; the `static_assert`
  // beside that block keeps the two in step.
  int timelineOrigin = 236;
  int notationZoom = 0;  // 0 means "fit the pane"
  int arrangementZoom = 100;

  // THE TIMELINE VIEW, REMEMBERED ACROSS LAUNCHES.
  //
  // THE MODE AND THE NUMBER ARE TWO DIFFERENT THINGS, and conflating them caused a real defect. Storing only
  // "pixels per tick, 0 means fit" cannot express the difference between:
  //
  //   * the user has not chosen a zoom — a new song should FIT, whatever its length, and
  //   * the user chose 0.137 px/tick — a new song should OPEN AT THAT SCALE.
  //
  // With one number, the "remembered scale" was re-applied to every song loaded after the first, so switching
  // songs kept the previous song's scale instead of fitting the new one. The mode is what the user actually
  // chose; the number is only meaningful when the mode is Absolute.
  //
  // Horizontal is ONE mode and one number because there is one shared axis; the three verticals are three
  // multipliers, because the panes' vertical axes are channels, semitones and effect lanes and no single number
  // describes all three.
  bool timelineFit = true;
  double timelinePixelsPerTick = 0.0;
  double zoomArrangementV = 1.0;
  double zoomPianoRollV = 1.0;
  double zoomEffectRackV = 1.0;
  bool loop = true;

  // How loud the SPU reverb is, as a percentage of the level the driver's own 0xEA depth asks for.
  //
  // THIS EXISTS BECAUSE THE CORRECT VALUE IS AN INFERENCE, not a reading. docs/08 8.12 records that
  // the FF7 driver never writes the reverb output volume in the window the emulation can reach - it
  // configures the reverb when a song starts, and the driver idles before that - so the wet level is
  // built from 0xEA's observed 10240 treated as full wet. That is a guess, and the only instrument
  // that can settle it is a listener. Rather than pick a number and defend it, the number is editable.
  //
  // 100 is the current behaviour, so an existing settings file is unaffected.
  int reverbWet = 100;

  // THE MUSIC SYSTEM DRIVER, by its STABLE ID from `akseq::config::drivers()` - "ff7" for the driver
  // this build implements, and the ids of the ones that are on the roadmap.
  //
  // STORED AS AN ID AND NOT A NAME, because the name is a translated string: a settings file that held
  // "FINAL FANTASY VII" would stop matching the moment the interface switched to Japanese. The default
  // is the id of the current driver, and a file naming an driver this build does not have is left as it
  // is for the caller to resolve - core deliberately does not know the registry.
  std::string driver = "ff7";

  // -------------------------------------------------------------------------------------------
  // THE AUDIO OUTPUT, as the Preferences pane sets it.
  //
  // STORED AS IDS AND NUMBERS, NOT AS THE PANE'S ROWS. A device row is a string the OS supplies and a
  // rate is a number; storing the index of a combo box would select a different device the moment a
  // USB interface was unplugged and the list shifted. The ids are the ones
  // `akseq::audio::enumerateOutputDevices` returns and are stable for a given physical device.
  //
  // THE DEFAULTS ARE THE BEHAVIOUR BEFORE THIS PANE EXISTED: WASAPI, the system default endpoint,
  // 44 100 Hz (the SPU's own rate), 16 bits, the backend's default period, Normal quality. A user who
  // never opens Preferences gets exactly the stream they had.
  std::string audioDriver = "wasapi";  // "wasapi" | "asio"
  std::string audioDeviceId;           // empty = the system default output
  // 44100/48000/96000 from the pane's list, or 0 for "the ASIO driver's own rate" (the pane's
  // "Driver default (ASIO)" row). WASAPI treats 0 as 44100.
  int audioSampleRate = 44100;
  int audioBits = 16;          // 16 or 24
  int audioBufferFrames = 0;   // 32..2048, or 0 for "the backend chooses"
  std::string audioQuality = "normal";  // "normal" | "high"

  // MIDI ports, by the port's own name. Empty means "none". These are recorded so the pane reports
  // what the user chose; no input is routed until there is a use for it, and saying so is better
  // than pretending a port is live.
  std::string midiInput;
  std::string midiOutput;
  // ---- THE MIDI/SF2 EXPORT OPTIONS (docs/205) --------------------------------------------------------------
  // The pair is written from the central hub, and these choices decide how the hub's typed lanes become MIDI.
  // They live in the settings file because they are a preference (the same song exported twice should not
  // silently change shape), and each one names a real choice the user made on the export modal.
  //   midiSf2Vibrato     "modulation" (CC1 depth ramp, LFO rate baked in Hz) or "pitch_wheel" (the LFO sampled)
  //   midiSf2BendRange   the pitch-wheel range in semitones, sent as RPN 0 and used to scale every bend
  //   midiSf2SlursToWheel  a slur moves the sounding note's pitch instead of retriggering
  //   midiSf2SlidesToWheel pitch slides as pitch-wheel ramps
  //   midiSf2Envelopes   bake the hub ADSR lanes into the SF2 presets
  //   midiSf2Velocity    the hub's own velocity -> MIDI velocity (off writes a flat 100)
  //   midiSf2VolumeSlides  a level fade is written as CC11 expression rather than CC7 volume
  //   midiSf2GmEffects   the remaining lanes to their General MIDI controllers (reverb CC91, ...)
  //   midiSf2LoopMarkers loopStart/loopEnd marker events in the MIDI file
  //   midiSf2Consolidation  the MIDI track/channel layout: "off", "pack_idle", "match_volume_pan" or
  //                         "same_instrument" (off by default because the modes change the track layout)
  std::string midiSf2Vibrato = "modulation";
  double midiSf2BendRange = 12.0;
  bool midiSf2SlursToWheel = true;
  bool midiSf2SlidesToWheel = true;
  bool midiSf2Envelopes = true;
  bool midiSf2Velocity = true;
  bool midiSf2VolumeSlides = true;
  bool midiSf2GmEffects = true;
  bool midiSf2LoopMarkers = true;
  // MIDI track consolidation (the user's 2026-12-03 request): the 4-mode layout choice. The legacy boolean
  // `midiSf2ConsolidateInstruments` is still READ so an existing settings file keeps its choice, but it is never
  // written again.
  std::string midiSf2Consolidation = "off";
  // PERCUSSION ON MIDI CHANNEL 10 (the owner, 2026-12-01: "using channel 10 for drum mapping should be an optional
  // setting in the midi export modal, the problem is of course some games might use multiple drum maps"). Off keeps
  // each kit on its own track channel as a melodic preset, which is what a game with several drum maps needs.
  bool midiSf2PercussionDrumChannel = true;

  // -------------------------------------------------------------------------------------------
  // THE MCP SERVER (docs/47). The port is the only thing that varies: the transport binds loopback
  // only, deliberately, so the seam cannot be reached from another machine even if the port is
  // guessed. `mcpActive` is what the pane's switch sets, and it is applied at startup.
  bool mcpActive = false;
  int mcpPort = 0;  // 0 = the pane's default is not applied yet; 3456 is written when switched on

  // -------------------------------------------------------------------------------------------
  // THE VST BRIDGE. A PLACEHOLDER, recorded as settings so the pane's switch and its state survive a
  // restart. There is no bridge to connect to yet; the fields exist so that turning the switch on
  // now means the same thing it will mean when the bridge ships.
  bool vstBridgeEnabled = false;
  std::string vstBridgeInstallPath;  // where the bridge was installed, when there is one

  // -------------------------------------------------------------------------------------------
  // AUTOSAVE & PROJECT SAMPLE EMBEDDING.
  // -------------------------------------------------------------------------------------------
  bool autosaveEnabled = true;
  int autosaveIntervalMinutes = 10;
  bool projectEmbedSamples = true;

  // -------------------------------------------------------------------------------------------
  // RECENT HISTORY (up to kMaxRecentEntries = 10 entries each).
  // -------------------------------------------------------------------------------------------
  static constexpr std::size_t kMaxRecentEntries = 10;
  struct RecentSongEntry {
    std::string kind;        // "file" | "snes" | "nes" | "iso" | "n64" | "gc"
    int songIndex = -1;      // catalogue/table row inside container formats; -1 for standalone files
    std::string sourcePath;  // standalone file path or ROM / ISO / USF / GC container path
    std::string label;       // human-readable menu label
    // THE OPEN WAS A CHANNEL-GROUP OPEN (the 2026-12-07 "Open Group" recents report): the entry must
    // restore the consolidated group, not the single member document its `songIndex` names. A Mega Man
    // 9 group opened through `SEQ_STAGESELECT_S2` is listed as `SEQ_STAGESELECT` and clicking it must
    // load all four documents again; the same row opened individually stays a single-document entry.
    // Absent in settings written before the field existed, which parses as false.
    bool groupOpen = false;
  };
  std::vector<std::string> recentFiles;
  std::vector<std::string> recentFolders;
  std::vector<RecentSongEntry> recentSongs;

  // Lines that could not be understood, for a status line. Empty in the normal case.
  std::vector<std::string> diagnostics;
};

// Parse a settings document. Never fails: an empty or unreadable document yields defaults, and a
// malformed line is recorded in `diagnostics` and skipped.
[[nodiscard]] Settings parseSettings(std::string_view text);

// Format a settings document. Deterministic: the same settings always produce the same bytes, so a
// file that has not changed does not show up as a diff.
[[nodiscard]] std::string formatSettings(const Settings& settings);

// Load, returning defaults when the file does not exist - which is the normal first run and is not an
// error. Only a file that exists and cannot be read is a failure.
[[nodiscard]] Result<Settings> loadSettings(const std::filesystem::path& path);

// Write atomically: to a temporary beside the target, then renamed over it. A half-written settings
// file is worse than no settings file, because it loads as a mixture of old and new.
[[nodiscard]] Result<bool> saveSettings(const std::filesystem::path& path, const Settings& settings);

// Clamp every value into a range the app can actually use. Called by both parse and load, so a
// hand-edited file and a generated one are held to the same rules.
void clampSettings(Settings& settings) noexcept;

// The range the zoom fields are clamped to, exposed so a test can assert the boundary rather than
// repeat the numbers.
inline constexpr int kMinZoom = 5;
inline constexpr int kMaxZoom = 800;
inline constexpr int kMinDividerPercent = 5;
inline constexpr int kMaxDividerPercent = 95;

// THE TRACK LIST'S OWN WIDTH, IN PIXELS — the column the arrangement draws its label column in and the axis,
// the lanes and the piano roll all start at, so it is ONE number for all of them (docs/30's "the origin is one
// number, not three"). It used to be the compile-time `kTimelineOrigin = 236` with no way to change it, and the
// user: *"this divider between the timeline and the track list is still locked down, it needs to thicken up
// like the others are and allow me to move it (and when it moves the track name needs to expand). It also
// needs to be persistent."* The default is that same 236, so an untouched profile is unchanged, and the bounds
// are what "the track name needs to expand" can actually use: the row's own controls need about 190 px, and a
// column wider than half a large window would leave no timeline.
inline constexpr int kDefaultTimelineOrigin = 236;
inline constexpr int kMinTimelineOrigin = 32;
inline constexpr int kMaxTimelineOrigin = 480;
// `Settings::timelineOrigin` above uses the literal form of this default; if one moves, the other must.
static_assert(kDefaultTimelineOrigin == 236, "Settings::timelineOrigin's default must match this constant");

// THE ARRANGEMENT'S FLOOR, IN PIXELS — A PERCENTAGE ALONE CANNOT HOLD THE TRACK LIST ON SCREEN.
//
// The user, on a screenshot of the Sequencer view: *"the divider is too high so you can't see the track
// list."* `kMinDividerPercent` is 5, and 5% of a 1600-px window is 80 px, which is the arrangement's header
// and no rows: the pane that names every track was legal to squeeze out of existence. The rack two panes
// below already had a pixel floor for the same reason ("a tab strip that cannot be seen is indistinguishable
// from no rack"); the arrangement now has one too, and it is expressed in pixels because a share is exactly
// what failed. Four rows plus the header is enough to read the instrument names, which is what the pane is
// for. `applyStoredDivider` enforces it against whatever is stored, and the splitter is made
// non-collapsible so a drag cannot do it either.
inline constexpr int kMinArrangementHeightPx = 132;

// IS A REMEMBERED RECTANGLE STILL REACHABLE? A FREE FUNCTION, because it reads nothing from a `Settings` and
// a caller restoring geometry has no instance to call it on. Pure geometry, so it is testable without a window
// — and it is the fail-safe for "someone tries to open the app on a monitor that no longer exists".
//
// The caller supplies the screens' usable rectangles, because only the UI layer knows them; this decides
// whether enough of the rectangle is inside one of them to be grabbable.
[[nodiscard]] bool windowRectIsReachable(int x, int y, int w, int h,
                                         const std::vector<WindowRect>& screens) noexcept;

inline constexpr int kMinWindowWidth = 640;
inline constexpr int kMinWindowHeight = 480;
inline constexpr int kMaxWindowSize = 32768;
inline constexpr int kMinAutosaveMinutes = 1;
inline constexpr int kMaxAutosaveMinutes = 120;

}  // namespace akseq::config
