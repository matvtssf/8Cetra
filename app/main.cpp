// Cetra - Win32 shell.
//
// Named for the Ancients: the race in FF7 who sang to the Planet, which is the closest thing the game
// has to a musician. Chosen over "Materia" because materia is a generic Latin word and FF7 has dozens
// of them, so it named nothing in particular.
//
// The format underneath is AKAO, after Minoru Akao, who wrote the driver this reads.
//
// A thin native window over `akseq_core`: pick a song on the left, see its piano roll on the
// right, and watch a playhead move over it. All the geometry comes from
// `akseq::view::buildPianoRollLayout`, the same code that produces the SVG, so the two views
// cannot drift apart.
//
// Scope note: this is deliberately the smallest thing that is a real application. It has no audio
// yet (the SPU engine is still being finished), no editing, and no toolkit framework. The dossier's
// Flutter-vs-JUCE decision (OQ-1) is about the *editing* UI and still needs the Japanese IME test,
// so it is not pre-empted here. The core stays portable; only this directory is Win32.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

// windows.h defines min/max as macros, which breaks std::min/std::max/std::clamp in this file.
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/psf/psf_file.h"
#include "akseq/view/piano_roll.h"
#include "akseq/play/player.h"
#include "akseq/edit/modulation.h"
#include "akseq/edit/loop_regions.h"
#include "akseq/edit/slur_spans.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/song_edit.h"
#include "akseq/edit/undo.h"
#include "akseq/mml/mml.h"
#include "akseq/loc/loc.h"
#include "akseq/config/settings.h"
#include "akseq/config/instrument_names.h"
#include "akseq/config/instrument_model.h"
#include "akseq/config/driver.h"
#include "akseq/midi/midi_io.h"
#include "akseq/sf2/sf2_export.h"
#include "akseq/text/encoding.h"
#include "akseq/view/song_layout.h"

// The WASAPI backend is another workstream's; it is compiled in only when its target exists, so
// this file links either way. Without it the app still runs and drives the same Player silently,
// which keeps the playhead honest rather than inventing a timer of its own.
#ifdef AKSEQ_HAS_AUDIO
#include "akseq/audio/audio_output.h"
#endif

#include <windows.h>
// THE COMMON CONTROLS, for the New Song dialog's UPDOWN spinner - the platform's own typable value with
// up/down arrows, which is exactly the control the user described. The library is linked from here the
// same way winmm is, so the audio workstream's `app/CMakeLists.txt` stays untouched.
#include <commctrl.h>
#pragma comment(lib, "comctl32.lib")
#include <shobjidl.h>
// DEAD INCLUDE, LEFT IN PLACE. The keyboard's audition USED to write the note to a temporary WAV and
// play it with `PlaySound`; the comment at `auditionPianoKey` records why that was abandoned (it
// depended on `%TEMP%`, which came back "Permission denied", and played through a different mixer than
// the song). The audition now uses its own WASAPI output fed from a preallocated slot buffer, so
// nothing references winmm any more. It is kept rather than deleted because the `#pragma comment` was
// put here precisely to keep the audio workstream's `app/CMakeLists.txt` untouched, and removing a
// stray include is not worth reopening that file.
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using akseq::codec::akao::Sequence;
using akseq::view::PianoRollLayout;
using akseq::view::PianoRollOptions;

namespace {

constexpr int kSidebarWidth = 268;
// Each vertical tab is a full-width row. Tall enough to click, short enough that three of them cost
// less than the horizontal strip did in truncation alone.
constexpr int kSidebarTabHeight = 26;
// FIVE, and the count is a constant because `tabRect` is a fixed-size array indexed by a loop: the
// last tab used to write `tabRect[3]` past the end of a 4-element array, which corrupted the stack and
// looked like flakiness for a whole round. One number, used by the array, the strip and the layout.
constexpr int kSidebarTabCount = 5;
// Where the list starts: below the stacked tabs.
constexpr int kSidebarTabTop = 8 + kSidebarTabCount * kSidebarTabHeight + 4;
// The strip at the bottom of the sidebar holding the folder button.
constexpr int kFolderBarHeight = 34;
constexpr int kTitleHeight = 26;
constexpr int kRibbonHeight = 34;
// Title strip plus the transport ribbon, which sits at the top as specified.
constexpr int kHeaderHeight = kTitleHeight + kRibbonHeight;
constexpr int kTransportHeight = 34;
constexpr int kAxisWidth = 48;
// The rate the whole application runs at: the Player renders at it, the audio device is asked for it,
// and the WAV is written at it. THEY MUST AGREE - the SPU chip clocks its ADSR envelope and its noise
// step against the rate it is handed, so a Player rendering at one rate while the device consumes at
// another runs every envelope segment 8.81% slow (a 1 s decay becomes 1.088 s), silently.
//
// 48000, not the SPU's native 44100: shared-mode WASAPI mixes at the endpoint's rate, this machine's is
// 48000, and asking for 44100 makes the Windows engine convert - the path whose measured defect is
// written up in app/audio/wasapi_output.cpp. Asking for the rate the endpoint already runs at takes the
// no-conversion path, and the chip's own 48 kHz path (Gaussian interpolation, oversampling) is what the
// audio workstream measured at 122x realtime for one voice.
constexpr unsigned kSampleRate = 48000;
constexpr UINT_PTR kPlayTimer = 1;
constexpr int kPlayTimerMs = 16;
// The keyboard audition's own timer, and a SEPARATE ID from the play timer on purpose: the play timer
// is the song's clock and is killed on stop, and the audition has to be able to end on its own without
// touching it. 100 ms is 10 polls over a one-second note - enough to stop the device promptly without
// being a busy loop.
constexpr UINT_PTR kAuditionTimer = 2;
constexpr int kAuditionTimerMs = 100;

// Snapping for the playhead, at file scope so every seek can name it. The point of one enum and one
// seek function is that a new call site cannot forget to snap.
enum class SnapMode { Off, Beat, Measure };

struct AppState {
  fs::path folder;
  std::vector<fs::path> songs;
  int current = -1;

  Sequence seq;
  bool loaded = false;
  std::string loadError;

  PianoRollLayout layout;

  // Playback. The playhead and the transport both read the Player's own frame cursor, so what is
  // on screen is what is being rendered — not a parallel clock that drifts away from the audio.
  std::unique_ptr<akseq::play::Player> player;
  std::shared_ptr<const akseq::play::AkaoBank> bank;  // parsed once, reused across edits
  double ticksPerFrame = 0.0;  // legacy: no longer computed, see rebuildFromModel
  bool audioRunning = false;
  // Neutral until the device is actually tried. Saying "silent (no device backend)" here was
  // misleading: it claimed the machine had no audio before anything had been attempted.
  std::string audioStatus = "not started (press space)";
  std::string bankName = "preview";
  // The main window, so functions that do not take it as a parameter can still restart the play timer
  // after a rebuild. Loading a song and editing one both replace the Player, and both used to leave
  // playback stopped - which is indistinguishable from the load having failed.
  HWND window = nullptr;
  std::vector<std::int16_t> scratch;
#ifdef AKSEQ_HAS_AUDIO
  std::unique_ptr<akseq::audio::AudioOutput> output;
#endif

  // Editing. `flattened` is the program the song was decoded from and is kept because the export
  // needs it: the encoder preserves the bytes the model does not determine from exactly this image,
  // so an edit can never silently lose them.
  std::vector<std::uint8_t> flattened;
  fs::path sourcePath;
  std::string songTitle;     // the tag's `title`, DECODED for display
  std::string songTitleRaw;  // the same tag's bytes, so changing the code page needs no reload
  fs::path settingsPath;     // where settings were read from and will be written back to
  int startupSong = -1;      // the song to open at launch, from the settings
  double playbackSeconds = 0.0;  // the file's `length` tag; 0 means play the sequence to its end
  double fadeSeconds = 0.0;      // the file's `fade` tag
  int selectedTrack = -1;
  // The FF7 PC port's articulation names, read from names.json beside the bank (see scanSongs). Empty
  // until the user supplies them, in which case every label falls back to the number.
  akseq::config::InstrumentNames instrumentNames;
  std::string namesPath;
  // Mute and solo. Solo is expressed to the Player as "mute everything else" rather than as a second
  // mode, so the Player needs to know one thing and the two controls cannot disagree.
  //
  // SOLO IS A SET, NOT ONE TRACK. It was a single `int` until the user asked for "multiple tracks to be
  // solo'd on both the MML tab and the sequencer tab", and the shape of the field is the whole
  // difference: with one, every solo control had to CLEAR the previous one, so a second solo silently
  // un-soloed the first - which is not a limitation anyone chose, it was the data model showing through.
  // A mask makes "these tracks, and nothing else" representable, which is what a mixer means by solo.
  std::uint64_t mutedMask = 0;
  std::uint64_t soloMask = 0;
  // -1 means "no note selected", which is a real state and has to be representable: deleting a note
  // leaves nothing selected, and an unsigned sentinel would silently read as event 0 - the first
  // event of the track - so the next keystroke would edit something the user never pointed at.
  int selectedEvent = -1;
  bool dirty = false;
  // The reverb wet level, as a percentage of what the driver's 0xEA asks for. A setting because the
  // absolute value is an inference (docs/08 8.12), so the file is where it gets corrected.
  int reverbWet = 100;
  std::string statusMessage;
  // A notice raised BEFORE the first song loads, which `loadSong` must not wipe. The settings
  // diagnostics are the only thing here: they are known before any song is opened, and `loadSong`
  // clears `statusMessage` at startup, so putting them there meant they were never seen on screen.
  std::string startupNotice;
  RECT exportRect{};  // where the transport's Export button was drawn, so the click matches it
  RECT exportMidSf2Rect{};
  RECT importMidRect{};
  RECT undoRect{};
  RECT redoRect{};
  RECT playRect{};    // transport ribbon buttons
  RECT stopRect{};
  RECT meterRect{};   // clickable: the sequence's time signature
  RECT reverbRect{};  // clickable: bypass the SPU reverb
  bool reverbBypassed = false;
  RECT bpmRect{};     // clickable: the sequence's tempo
  RECT folderRect{};  // clickable: choose the song folder
  RECT newSongRect{}; // clickable: create a new song
  // The sidebar is TABBED. `sidebarTab` is the single source of truth for which one is showing, so the
  // drawing and the click handling cannot disagree about where a click lands - the same discipline the
  // note helpers follow, for the same reason.
  int sidebarTab = 0;  // 0 songs, 1 instruments, 2 sequencer, 3 MML, 4 samples
  // FOUR, not three. The MML tab made this a four-tab strip and the array was left at three, so the paint
  // wrote `tabRect[3]` PAST THE END of it - sixteen bytes of stack corruption, which is why the smoke test
  // began dying on a DIFFERENT STEP each run: 'transpose [ no note', then 'mute M', and it would have been
  // something else next. A fixed-size array indexed by a loop is not checked by the compiler, and a
  // corrupt stack does not fail where it is written.
  //
  // FIVE now that the Samples tab exists, and the loop is bounded by kSidebarTabCount rather than by a
  // literal, so the next tab cannot repeat the mistake.
  RECT tabRect[kSidebarTabCount]{};
  // Tab 2: which articulation is being inspected. The origin notes are a SECOND flat string map beside
  // names.json - the same shape, one string per articulation, read by the same tolerant reader - so an
  // origin is stored in a format that already exists and is already tested, rather than in a richer one
  // this project would have to get right.
  int instrumentSelected = 0;
  // --- THE INSTRUMENT / SAMPLE MODEL (docs/12-instrument-sample-model.md) -------------------------
  //
  // The application used to have ONE list of names, keyed by articulation index, and it showed them in
  // the track list and called them instruments. The model splits the two things apart:
  //
  //   Sample     - the bank's articulation PLUS the documentation the user asked for (source, GM patch)
  //   Instrument - the thing a ProgramChange selects, with its OWN name, source and GM patch, and a LIST
  //                of assigned sample ids (a list because FF8/FF9 need many-to-one)
  //
  // `names.json` still loads exactly as it did and each name is attached to the SAMPLE at that index, so
  // the migration loses nothing; each instrument then defaults to its single assigned sample's name, so
  // the track list keeps working before anyone edits anything.
  akseq::config::InstrumentModel instruments;
  std::string instrumentsPath;
  // The Samples tab's selection: a SAMPLE id. The Instruments tab's: a PROGRAM number. They are different
  // numbers about different things, which is the whole point of the split, so they are different fields.
  int sampleSelected = 0;
  int instrumentProgram = 0;
  // Which instrument field is being typed into: -1 none, 0 name, 1 source, 2 GM patch. The kind flag is a
  // click rather than a text field.
  int instrumentField = -1;
  std::string instrumentEntry;
  RECT instrumentFieldRect[3]{};
  RECT instrumentKindRect{};
  RECT instrumentSamplesRect{};  // the assigned-samples list, so a click can jump to a sample
  // WHICH FIELD OF THE SELECTED SAMPLE IS BEING TYPED INTO: -1 none, 0 its own NAME, 1 its SOURCE, 2 its
  // GM patch. Separate from `instrumentField` on purpose: an instrument's name and a sample's name are
  // different pieces of data about different objects, and one editor for both is the conflation
  // docs/12 exists to undo. Editing one must never move the other.
  int sampleField = -1;
  std::string sampleEntry;
  RECT sampleFieldRect[3]{};
  // --- THE KEYBOARD (the user asked for a piano that shows the assignment and sounds when clicked) ---
  // One rectangle per drawn key, stored as painted so the click lands on the key that is drawn, plus the
  // count so a rectangle left over from a different tab is never hit.
  static constexpr int kPianoKeysDrawn = 88;
  RECT pianoKeyRect[kPianoKeysDrawn]{};
  int pianoKeyCount = 0;
  // --- THE KEYBOARD'S AUDITION VOICE ---------------------------------------------------------------
  //
  // The rects, the pressed key, and the SLOT-BASED buffer the audition is played from. The buffer is
  // allocated ONCE (in `wWinMain`) and never resized, because the device thread reads it: nothing in a
  // render callback may allocate, and storage the callback can see must outlive every callback.
  int pianoPressedKey = -1;  // the key whose audition is the last one played, drawn as pressed
  // THE VELOCITY OF A CLICKED KEY, from WHERE on the key it was clicked: "velocity can be triggered
  // depending on height of key pressed (higher = lighter velocity)" (user). `pianoLastVelocity` is what
  // the pane reports so the gesture is learnable; `pianoVelocityTop`/`pianoVelocitySpan` are the key
  // row the paint recorded, so turning a y into a velocity is the same arithmetic the drawing used
  // rather than a second guess at it.
  int pianoLastVelocity = 127;
  int pianoVelocityTop = 0;
  int pianoVelocitySpan = 1;
  static constexpr int kAuditionSlots = 4;               // slots in rotation
  // ONE SECOND PER SLOT, which IS the note: `auditionPianoKey` renders 96 ticks of a one-note Sequence
  // that carries no Tempo event, so the Player's default tempo applies and 96 ticks at 48 ppqn is two
  // beats - one second at 48 kHz. Sizing it here rather than at the call site keeps the buffer, the
  // writer's slot arithmetic and the device thread's cursor all derived from one number.
  static constexpr int kAuditionSlotFrames = static_cast<int>(kSampleRate);
  std::vector<std::int16_t> auditionPcm;                 // kAuditionSlots * kAuditionSlotFrames * 2
  std::vector<std::int16_t> auditionScratch;             // UI thread only: one rendered note
  std::atomic<int> auditionSlot{0};                      // which slot the device thread should play
  std::atomic<int> auditionReaderSlot{0};                // which slot the device thread is on
  std::atomic<std::size_t> auditionFrames{0};            // stereo pairs in the active slot
  std::atomic<bool> auditionDone{true};                  // the active note has been consumed
  std::size_t auditionReadSlot = 0;                      // device thread only: its own cursor
  std::size_t auditionReadPos = 0;                       // device thread only
  std::atomic<bool> auditionAudioFailed{false};
  // The UI-side deadline for ending the audition, beside the `auditionDone` flag the device thread
  // sets. Belt as well as braces: a machine with no device never renders, so `auditionDone` is never
  // set and the timer would otherwise poll for ever.
  unsigned long long auditionStopAt = 0;
#ifdef AKSEQ_HAS_AUDIO
  std::unique_ptr<akseq::audio::AudioOutput> auditionOutput;
#endif
  // The sample whose properties the detail panel is showing, resolved once per paint: the selected sample
  // on the Samples tab, and the selected instrument's FIRST assigned sample on the Instruments tab.
  int panelSample = -1;
  // --- THE SAMPLE VIEW ---------------------------------------------------------------------------
  //
  // `waveZoom` is a PERCENT, like the notation's, and 0 means FIT - a real state, because "the whole
  // sample, whatever the pane is" is not a zoom level. The waveform opens FITTED (the user's words: a view
  // that opens zoomed into the first hundred bytes is not fitted) and zoom is clamped like the notation's.
  int waveZoom = 0;
  int waveFirst = 0;  // the first visible sample when zoomed; clamped by the paint, never trusted
  RECT waveZoomInRect{};
  RECT waveZoomOutRect{};
  RECT waveFitRect{};
  // The LOOP, in samples within `waveSamples`. -1 means the sample has none. `waveLoopRepeat` is the
  // ADPCM end block's repeat flag: set is an ENDLESS loop (flag byte 0x03), clear is a ONE-SHOT (0x01) -
  // the distinction the user asked to be able to see.
  int waveLoopStart = -1;
  int waveLoopEnd = -1;
  bool waveLoopRepeat = false;
  int waveStartOffset = -1;  // bytes from the sample section's base, i.e. where the sample begins in it
  // THE SAMPLE LIST INSIDE THE SAMPLE VIEW, as the paint laid it out. A click is turned into an id from
  // THESE rectangles, so the sample clicked is the sample drawn - and `sampleListFirst` is what makes a
  // list scrolled to follow its own selection hit-test correctly.
  RECT sampleListRect{};
  int sampleListFirst = 0;
  int sampleListRows = 0;
  int sampleListRowHeight = 16;
  // The envelope, sampled ONE 44.1 kHz SAMPLE AT A TIME from chip::spu::Envelope - the engine the audio
  // uses - rather than from a curve of our own. `envKeyOffAt` is the index the key-off was applied at.
  std::vector<std::int32_t> envCurve;
  std::size_t envKeyOffAt = 0;
  // The counted loop regions, one per LoopStart..LoopUntil pair, for the blocks drawn in the
  // arrangement pane. Recomputed wherever the model is, so an edit that moves a region moves its block.
  std::vector<akseq::edit::LoopRegion> loopRegions;
  struct RegionHit {
    RECT rect{};
    std::size_t index = 0;
  };
  std::vector<RegionHit> loopRegionHits;
  // Slur spans, drawn as a curve between the two notes a 0xCC connects. The model is shared with the
  // Player's rule through tests rather than through code - see slur_spans.h for why that is deliberate.
  std::vector<akseq::edit::SlurSpan> slurSpans;
  // The selected track's volume/expression breakpoints, for the effect lane in the piano roll. The
  // breakpoints are what the AUDIO uses - which they only became once the Volume cue was made to update
  // the sounding voice (docs/12 12.4). A lane drawn from a value the player ignores would be decoration.
  // Every effect this track uses, as breakpoints, for the stacked lanes in the piano roll.
  std::vector<akseq::edit::EffectLane> effectLanes;
  // WHICH EFFECT LANE IS EXPANDED, and the rectangles the paint produced for them. A collapsed lane is a
  // 34-pixel strip that shows the SHAPE of an effect; an expanded one is tall enough to read and drag
  // the values, because a lane you cannot edit is a picture of a feature rather than the feature.
  int expandedLane = -1;
  RECT effectLaneRect[8]{};
  // HOW MANY LANES THE LAST PAINT ACTUALLY DREW.
  //
  // This is the ONE bound the paint and the press path both use, and it exists because they used to
  // disagree: the paint clamped to `min(lanes, min(room, 8))` while the press path used `min(lanes, 8)`,
  // and no unpainted rectangle was ever cleared. So after the notation pane shrank - or after a switch to
  // a tab where the lanes are not drawn at all - a lane that was not on screen could still be clicked at
  // its old position, and the click did something the user could not see. Zeroed at the top of every
  // paint, so a tab that does not show lanes cannot answer a lane click.
  int effectLanePainted = 0;
  // The point being dragged, if any: which lane, which breakpoint, and where it started.
  int laneDragLane = -1;
  int laneDragPoint = -1;
  int laneDragStartValue = 0;
  int laneDragStartY = 0;
  // The handle rectangles the PAINT produced. A drag grabs from the same rectangle the user can see and
  // aim at, which is the rule the mute buttons and the gain sliders already follow.
  RECT laneHandleRect[8][64]{};
  int laneHandleCount[8]{};
  // The geometry of the open lane, so a drag can turn a y back into a value.
  double laneValuePeak[8]{};
  int lanePlotTop[8]{};
  int lanePlotBottom[8]{};

  // PER-NOTE VELOCITY, a MATERIA EXTENSION and not an AKAO feature.
  //
  // There is no velocity byte in the format - VGMTrans hard-codes 127 - so this is a side table keyed by
  // the note event's byte offset. It round-trips within this app's model and it is applied to playback by
  // rewriting the track's expression in a RENDER-ONLY copy of the sequence, never in the sequence itself:
  // the sequence is what gets exported, and an exported PSF must not gain events the format did not have.
  // The UI says so where the user meets it (the lane's own label).
  akseq::edit::NoteVelocities velocities;
  // The EFFECT RACK: one row per effect, at the transport. A click adds an effect, stops one with the
  // format's own off event, or switches it off in the VIEW where the format has no off event at all.
  // The rectangles are the ones the paint produced, so the thing clicked is the thing drawn.
  static constexpr int kRackRows = 8;
  RECT rackRowRect[kRackRows]{};
  int rackRowKind[kRackRows]{};
  int rackRowCount = 0;
  // View-level switches: an effect the user has switched off in the rack. Separate from the events,
  // because "I do not want to hear this now" is not the same edit as "change the music".
  bool rackViewOff[static_cast<int>(akseq::edit::EffectKind::Count)]{};
  // The REVERB BADGE: 0xC2/0xC3/0xEA summarised where the transport can see it, hit-tested like the
  // modulation badges already are.
  RECT reverbBadgeRect{};
  // The sidebar's CHANNEL LIST follows the patch that is sounding. The listbox's strings are baked once,
  // so what it currently says has to be remembered to notice when a 0xA1 changes one mid-song.
  std::vector<int> listSoundingPrograms;
  std::vector<bool> listMuted;
  // INSTRUMENT TAB: which ADSR field is being dragged or typed into. -1 means none, which is a real state:
  // a field index of 0 would silently mean "attack" for every stray keystroke.
  int adsrField = -1;
  int adsrDragStartY = 0;
  int adsrDragStartValue = 0;
  // The value the drag is SHOWING. The bank and the Player are only rebuilt on release: an edit per mouse
  // move would copy the whole sample bank and rebuild the player a hundred times a second, and the one
  // gesture that must feel immediate is the one that would not.
  int adsrDragValue = 0;
  bool adsrDragging = false;
  bool adsrTyping = false;
  std::string adsrEntry;
  RECT adsrFieldRect[8]{};  // the eight raw fields, of which four are drawn and editable
  RECT adsrWaveRect{};      // the waveform, so its robustness is about a rectangle that is really there
  // Stop and pause release the voices and let the reverb ring out, then finish. Stopping the device at
  // once truncated the tail, which is what made stop sound like a switch.
  bool ringingOut = false;
  // A STOP rewinds when its tail finishes; a PAUSE does not. They share the ring-out because both must
  // let the reverb decay, and differ only in what happens after.
  bool ringOutRewinds = false;
  // Where the music actually stopped, captured when a pause begins. The ring-out ADVANCES the render, so
  // resuming from the live position would resume from inside the reverb tail.
  double pauseTick = 0.0;
  unsigned long long ringOutDoneAt = 0;
  akseq::config::InstrumentNames origins;
  std::string originsPath;
  bool editingOrigin = false;
  std::string originEntry;
  RECT originRect{};
  // The decoded waveform of the selected articulation, cached and keyed by index: decoding a sample
  // every frame to draw a 200-pixel picture would be absurd, and the sample never changes.
  int waveFor = -1;
  std::vector<std::int16_t> waveSamples;
  RECT wavRect{};     // clickable: render the song to a WAV
  // Zoom buttons, one pair per pane. The keyboard has had Ctrl+- and Ctrl+= all along and nothing
  // said so; a control nobody can find is not a control.
  RECT arrZoomOut{}, arrZoomIn{}, notaZoomOut{}, notaZoomIn{};
  // The mixer, beside each channel number: volume 0..127 (as the song's own 0xA3 events are) and pan
  // 0..127 with 64 at centre (as its 0xAA events are, and 64 is by far the most common value). -1
  // means the song still decides. These live here rather than on the Player so they survive a rebuild.
  // NOT zero-initialised: 0 is a real volume and a real pan, so "the song decides" has to be a value
  // the user cannot dial in by accident. Set to -1 in WM_CREATE and on every load.
  int trackGain[64];
  int trackPan[64];
  // How much of the inferred vibrato/tremolo depth to apply, as a percentage. F4 cycles it. The
  // depths are the one inferred quantity in the player, and only listening can settle them, so it has
  // to be changeable while a song plays.
  int modulationScale = 100;
  RECT trackGainRect[64];   // what was drawn, so the click uses exactly that
  RECT trackPanRect[64];
  // Mute and solo were only ever a text prefix and a shade. The state existed and the click did not,
  // which is half a feature: a user cannot mute a track they cannot press.
  RECT trackMuteRect[64];
  RECT trackSoloRect[64];
  // The help overlay (F1). The controls that matter most are the readouts themselves - the BPM, the
  // meter, the ruler - and nothing in the app said so. A README is not where someone looks while
  // using the program.
  bool showHelp = false;
  // Inline tempo entry. A field you click and type into, rather than a modal dialog: a tempo is a
  // single number the user already has in mind, and a dialog for one number is more ceremony than
  // the edit.
  bool editingTempo = false;
  std::string tempoEntry;
  bool draggingPlayhead = false;
  // WHICH ruler the playhead drag started on. Both rulers seek now, and they map x to ticks by
  // completely different arithmetic - blocks versus notation pixels - so the move handler has to know
  // which one it is following. Without this, dragging along the arrangement ruler would be mapped
  // through the notation inverse and the playhead would jump somewhere unrelated.
  bool playheadDragIsNotation = true;
  // Pitch dragging. Vertical only, and that is not a shortcut: a note byte carries its own duration,
  // so moving a note ALONG the timeline would retime every later note in the track. Moving it in pitch
  // is a byte edit, and crossing an octave inserts and restores an octave event - which is what makes
  // this possible at all.
  bool draggingNote = false;
  int dragTrack = -1;
  int dragEvent = -1;
  int dragStartKey = 0;
  int dragStartY = 0;
  int dragSemitones = 0;  // pending, applied on release so a drag is ONE undo step
  // Duration dragging, on the note's right edge. The companion to the pitch drag: between them the
  // two things a note byte carries - its pitch class and its duration index - can both be changed by
  // direct manipulation.
  bool resizingNote = false;
  int resizeTrack = -1;
  int resizeEvent = -1;
  int resizeStartTick = 0;
  int resizeTicks = 0;  // pending, applied on release
  // Custom scrollbars, one per pane. Two independent scroll areas cannot share the window's own
  // scrollbar, so these are drawn rather than delegated to the system.
  RECT arrangementScrollBar{};
  RECT notationScrollBar{};
  RECT notationHScrollBar{};
  int scrollDragTarget = 0;   // 0 none, 1 arrangement, 2 notation, 3 notation horizontal
  int scrollDragStartY = 0;
  int scrollDragStartX = 0;
  int scrollDragStartScroll = 0;
  // Snapping for the playhead. Designed in rather than added later: every seek goes through one
  // function that applies it, so a snap cannot be forgotten at a new call site.
  SnapMode snapMode = SnapMode::Off;
  akseq::edit::UndoStack undo;

  int scrollX = 0;
  int scrollY = 0;

  // --- two-pane arrangement view (docs/09) ------------------------------------------------
  // The upper pane lists one row per channel with a zoomed-out region block; the lower pane draws
  // the selected region(s) in notation. Row selection is by TRACK INDEX, not by screen position, so
  // it survives scrolling and editing.
  akseq::view::SongLayout songLayout;
  // Where vibrato and tremolo are switched on and off, one span per stretch of a track that has one.
  // Derived from the model rather than from the player, and recomputed with the layout, so the badges
  // and the audio cannot disagree about where modulation is.
  std::vector<akseq::edit::ModulationSpan> modulation;
  // One entry per badge drawn, holding the rectangle that responds to a click and which span it is.
  // Written by the drawing code and read by the hit test, so what is on screen is what is clickable.
  struct ModulationBadge {
    RECT rect{};
    std::size_t span = 0;
    bool isEnd = false;  // true for the badge where it is switched OFF
  };
  std::vector<ModulationBadge> modulationBadges;
  // The modulation modal.
  //
  // Drawn as an overlay in this same window rather than as a second HWND. It has to block the
  // arrangement pane's own clicks to be modal at all, and consuming them in the existing mouse handler
  // is both less code and harder to get wrong than a nested message loop. The rectangles are written by
  // the drawing code and read by the click handler, so what is on screen is what responds.
  struct ModModal {
    bool open = false;
    std::size_t span = 0;
    RECT panel{};
    RECT shapeArea{};          // where the waveform is plotted
    // Four settings, each with a decrement and an increment. Order: delay, rate, shape, depth.
    static constexpr int kSettings = 4;
    RECT minus[kSettings]{};
    RECT plus[kSettings]{};
    RECT close{};
  };
  ModModal modModal;
  std::vector<bool> rowSelected;      // one per track; which regions the lower pane draws
  RECT arrangementPane{};             // written by paneRects(), read by drawing AND hit-testing
  RECT notationPane{};
  int dividerY = 0;                   // client y of the divider's top edge; 0 means "not placed yet"
  // The divider as a percentage of the pane area, which is what gets SAVED: a pixel offset would put
  // the split in a different musical place on a different-sized window.
  int dividerPercent = 42;
  bool draggingDivider = false;
  int arrangementScrollY = 0;
  int arrangementScrollX = 0;
  int arrangementZoom = 100;          // percent, the upper pane's own zoom
  int notationZoom = 0;               // percent; 0 means "fit the pane", resolved on first paint

  bool playing = false;
  double playTick = 0.0;

  HWND list = nullptr;

  // --- the MML tab (docs/14) ---------------------------------------------------------------------
  // The document and its token spans live in `g_mmlView`, next to the cache that owns them; these are
  // the parts of its PRESENTATION that are state rather than derivation.
  int mmlScrollLine = 0;      // first visible text line; the scrollbar and the wheel both move it
  int mmlScrollMax = 0;       // written on every paint, so the scrollbar cannot promise more rows
  int mmlVisibleRows = 0;
  bool mmlEditing = false;    // the Edit toggle: the pane shows the native editor instead of the view
  std::string mmlEditError;   // the last `fromMml` refusal, shown in the pane rather than swallowed
  // THE PANE STAYS THE SAME SHAPE WHILE YOU EDIT IT. The user: "it's really not great when someone
  // clicks Edit and the entire layout changes to a text file. If possible, it would be best to keep the
  // view exactly the same, and maybe put a red outline around the whole pane." So the EDIT CONTROL IS
  // GONE from this pane: the view keeps drawing its own characters, the outline turns red, and a caret
  // is drawn at `mmlCaret`. The one control that stays is the scrollbar, which is also part of the
  // view's own shape.
  HWND mmlScroll = nullptr;   // the vertical scrollbar, created with the window
  RECT mmlEditButton{};       // the Edit toggle, top right of the pane
  RECT mmlApplyButton{};      // Apply while editing
  RECT mmlCancelButton{};
  // THE CARET, as a byte offset into `MmlView::text`. -1 means "not placed", which is a real state:
  // a caret at 0 would put every keystroke at the start of the document.
  int mmlCaret = -1;
  // WHEN A PARSE FAILED, AND WHEN TO STOP FLASHING. The user asked for the outline to FLASH on a
  // refusal and for the bottom line to say "invalid MML", so the flash needs a clock rather than a
  // boolean: `mmlInvalidAt` is the tick the refusal happened at and the outline alternates until it
  // ages out. A boolean would either flash once or flash for ever.
  unsigned long long mmlInvalidAt = 0;
  bool mmlFlashOn = false;
  // The row rectangle of every `#track N` line the last paint drew, so a click on a header can be
  // turned into a track number. Written by the paint, read by the press - the rule the whole app uses.
  struct MmlTrackHeader {
    RECT rect{};
    int track = -1;  // 0-based, matching the model
  };
  std::vector<MmlTrackHeader> mmlTrackHeaders;
  // THE PLAYHEAD HIGHLIGHT IS THE ONLY ANIMATED THING ON THIS TAB, so the damage it needs is small.
  // `mmlHighlightRect` is the union of what the last paint highlighted, and the timer invalidates that
  // instead of the whole pane - see the note at that call site, which is the fix for the reported freeze.
  RECT mmlHighlightRect{};
  // WHERE THE CHARACTER GRID IS, as the paint laid it out. The press path turns a click into a line and
  // a column through THESE, never through its own copy of the geometry: this project has drawn one
  // rectangle and hit-tested another more than once, and a character cell is exactly the kind of small
  // offset that is invisible until a user clicks the wrong token.
  RECT mmlTextRect{};
  int mmlCellWidth = 7;
  int mmlLineHeight = 15;

  // --- the Song tab: the song's own identity, its driver and its hardware budget -----------------
  //
  // The user asked for both numbers on screen at once, because they are different numbers: "we need to
  // keep track of both the Track count, and the hardware channel count". `tracks` comes from the
  // sequence; the channel count and the memory budget come from the DRIVER (`config/driver.h`).
  std::string driverId = std::string(akseq::config::kDefaultDriverId);
  // WHAT THE DRIVER DROPDOWN IS SHOWING, or -1 for closed. The list is drawn in the parking area below
  // the panes, in the client area, so opening it never moves anything that is already on screen.
  int driverMenuOpen = -1;  // -1 closed, otherwise the index of the item under the pointer
  bool driverMenuShown = false;
  RECT driverDownRect{};   // the value button that opens the list
  RECT driverChangeRect{};
  RECT driverItemRect[8]{};
  int driverItemCount = 0;
  // The two editable fields on the right of the Song tab. Seeded from the tag and the file name, and
  // kept apart from them: the tag is the file's own word for the song and the field is the user's.
  std::string songTitleEdit;
  std::string songFileEdit;
  int songField = -1;  // -1 none, 0 title, 1 file name
  std::string songEntry;
  RECT songFieldRect[2]{};
  // AN ARAM METER IS A MEASUREMENT, NOT A PROMISE. The bank's sections are counted exactly, and the
  // sequence's own bytes are added, so the bar cannot claim a number nothing computed. A song over the
  // hardware's memory is REPORTED and never refused - the user's words: "We should not have limits
  // (everything should always play back), but we should show hardware limits at the very least."
  struct AramReading {
    std::uint64_t samples = 0;   // every collection's sample section
    std::uint64_t sequence = 0;  // the song's own decoded bytes
    std::uint64_t driver = 4096; // the driver's own resident code and tables: an ESTIMATE, marked as one
    std::uint64_t total = 0;
  };
  AramReading aram;
  // The paint's own timing, so a repaint storm is visible as a number rather than felt as a freeze.
  // Written by the paint; the Song tab shows it only when the debug badge is asked for.
  unsigned long long paintCount = 0;
  double lastPaintMs = 0.0;
};

AppState g_app;

// The tag code page.
//
// PSF tags are in the SYSTEM code page by default (docs/07 §7.1), and historically Japanese PSF files
// are Shift-JIS. On a Japanese Windows the system code page IS CP932 and everything lines up - but on a
// Western one it is CP1252, so a Japanese file's title comes out as mojibake even though the code is
// behaving exactly as the spec says. Measured while building this: a Shift-JIS `テスト` read through
// CP1252 renders as `ƒeƒXƒg`.
//
// So the code page has to be something the user can set, which is what docs/07 means by the override
// being "user-visible, persisted". The default is the system's, because that is correct for files that
// follow the spec on the machine that produced them.
enum class TagCodePage { System, ShiftJis, Utf8 };
TagCodePage g_tagCodePage = TagCodePage::System;

UINT tagCodePageId() {
  switch (g_tagCodePage) {
    case TagCodePage::ShiftJis:
      return 932;
    case TagCodePage::Utf8:
      return CP_UTF8;
    default:
      return CP_ACP;
  }
}

const char* tagCodePageName() {
  switch (g_tagCodePage) {
    case TagCodePage::ShiftJis:
      return "Shift-JIS (CP932)";
    case TagCodePage::Utf8:
      return "UTF-8";
    default:
      return "system default";
  }
}

// The host's system-code-page decoder (docs/07 §7.1). Core decides WHICH encoding applies and has no
// platform dependencies; this supplies the actual conversion.
// One place builds a Player, the layout and the arrangement from the model. loadSong calls it too,
// so a load and an edit cannot produce different players - which they did: the playback window was
// added to one path only, and the app honoured the `length` tag after an edit and ignored it on load.
void rebuildFromModel();

// The mask the Player should use: the tracks the user muted, plus - while anything is soloed - every
// track that is NOT soloed.
//
// `soloMask == 0` is "nothing is soloed", which is the state the mask says for itself: there is no
// separate flag to keep in step, and therefore no way for a stale one to leave a song silent.
[[nodiscard]] std::uint64_t effectiveMuteMask() {
  std::uint64_t mask = g_app.mutedMask;
  if (g_app.soloMask != 0) mask |= ~g_app.soloMask;
  return mask;
}

// One track's solo bit, for the three places that ask about it (the arrangement rows, the MML gutter and
// the keyboard shortcut) so none of them can spell the shift differently.
[[nodiscard]] bool isTrackSoloed(int track) {
  return track >= 0 && track < 64 && (g_app.soloMask & (std::uint64_t{1} << track)) != 0;
}

// Drop solo bits for tracks the song no longer has. A mask can hold a bit for any of 64 tracks while the
// song has fourteen, and a stale bit is not harmless: it mutes every track that IS in the song, so the
// song goes silent with no control on screen looking pressed.
void pruneSoloMask() {
  const std::size_t tracks = g_app.seq.tracks.size();
  for (int t = static_cast<int>(tracks); t < 64; ++t) {
    g_app.soloMask &= ~(std::uint64_t{1} << t);
  }
}

// Defined beside the channel list's own fill, below. Declared here because a MUTE changes what the list
// should say, and a mute must update it at once rather than at the next playback tick - the user reaches
// for mute while paused.
void refreshChannelListIfStale();

// Pushed to the Player rather than rebuilt. Rebuilding would restart the song, which is the one thing
// a mute must not do - the user reaches for it while listening.
void applyMute() {
  // PRUNED HERE, at the one place every mute and solo control funnels through. A solo bit for a track
  // the song does not have is not harmless: the mask mutes every track it DOES have, so the song goes
  // silent while no visible control looks pressed.
  pruneSoloMask();
  if (g_app.player) g_app.player->setMutedTracks(effectiveMuteMask());
  // The list shows the mute state as an "M " prefix, so it has to be told. This deliberately calls the
  // SAME comparison the playback tick uses rather than refilling the list: one place decides what a row
  // says, and a refill would lose the selection.
  refreshChannelListIfStale();
}

// WRITE A LANE POINT'S VALUE BACK TO THE OPERAND THAT PRODUCED IT.
//
// The operand layout differs per opcode and getting it wrong writes into a DIFFERENT field of the same
// event, which is the kind of corruption that looks like a music bug. So each case here is written from
// the operand counts the decoder already declares, and nothing is inferred.
//
// A COMBINED point is a 0xA3 Volume and a 0xA8 Expression on one tick - one point on the lane, two
// events in the sequence - and BOTH are written, because a lane that shows a number the audio does not
// use is worse than no lane at all.
bool writeEffectPointValue(int track, akseq::edit::EffectKind kind,
                           const akseq::edit::EffectPoint& point, int value) {
  if (track < 0 || static_cast<std::size_t>(track) >= g_app.seq.tracks.size()) return false;
  // VELOCITY IS NOT AN OPERAND. It has no byte to write, so it goes into the side table - and it is
  // clamped to 1..127 rather than 0..65535, because 0 is not a quiet note, it is a note that never
  // sounds, and the lane must not be able to set a value that reads as "deleted".
  if (kind == akseq::edit::EffectKind::Velocity) {
    if (point.offset == 0xFFFFFFFFu) return false;
    g_app.velocities.set(static_cast<std::uint8_t>(track), point.offset, value);
    return true;
  }
  const int clamped = std::clamp(value, 0, 65535);
  bool wrote = false;
  auto writeOne = [&](std::uint32_t offset, int operand) {
    if (offset == 0xFFFFFFFFu) return;
    for (auto& e : g_app.seq.tracks[track].events) {
      if (e.offset != offset) continue;
      switch (e.opcode) {
        case 0xEA:  // ReverbDepth, 16-bit little-endian
          e.raw[0] = static_cast<std::uint8_t>(operand & 0xFF);
          e.raw[1] = static_cast<std::uint8_t>((operand >> 8) & 0xFF);
          break;
        case 0xEB:  // ReverbDepthFade: its target is the second and third operands
          e.raw[1] = static_cast<std::uint8_t>(operand & 0xFF);
          e.raw[2] = static_cast<std::uint8_t>((operand >> 8) & 0xFF);
          break;
        case 0xAB:  // PanFade
        case 0xDD:  // VibratoDepthFade
        case 0xDE:  // TremoloDepthFade
          // The LENGTH is the first operand and the TARGET is the second, exactly as the player reads
          // them. Getting this order wrong is what made the first fade measurement rise instead of fall.
          e.raw[1] = static_cast<std::uint8_t>(std::clamp(operand, 0, 127) & 0x7F);
          break;
        default:  // the single-operand controllers
          e.operand = static_cast<std::uint8_t>(std::clamp(operand, 0, 255));
          break;
      }
      wrote = true;
      break;
    }
  };
  writeOne(point.offset, point.combined ? point.rawValue : clamped);
  if (point.combined) writeOne(point.secondaryOffset, point.secondaryRaw);
  return wrote;
}

// Recomputes just the lanes, for a drag. `rebuildFromModel` would restart the song on every mouse move,
// which is unusable for the one gesture where responsiveness IS the feature.
//
// THE ONE PLACE THAT REPLACES THE LANES, AND IT VOIDS THE HANDLE CACHE WITH THEM.
//
// `laneHandleRect`/`laneHandleCount` are written by the PAINT, and the press handler turns a handle
// index into `points[best]` - so a handle left over from a lane that has since lost points is an
// out-of-bounds read. That is not a theory. Measured: with the press handler reading `points[best]`
// unchecked, AddressSanitizer reported a **heap-buffer-overflow READ of 4 bytes**, located 4 bytes
// past an 80-byte `vector<akseq::edit::EffectPoint>` region, and a **heap-use-after-free** at the same
// line whose freed block had been a `vector<EffectPoint>` and then a `vector<GridLine>`. Both stacks
// ended at `windowProc app/main.cpp:4491`.
//
// The cache and the model must therefore be replaced together. Voiding the count here is what makes
// them agree by construction; the press path ALSO bounds `best` by the live point count, because a
// cache that is cleared in one place is not an invariant and the next edit could forget.
void refreshEffectLanes() {
  // The velocity table is passed in, so the lane exists and a drag in it edits the extension. A front end
  // that passed null would get no velocity lane at all rather than one full of fictional 127s.
  g_app.effectLanes = akseq::edit::effectLanes(
      g_app.seq, static_cast<std::uint8_t>(std::max(g_app.selectedTrack, 0)), &g_app.velocities);
  for (int i = 0; i < 8; ++i) g_app.laneHandleCount[i] = 0;}

// THE RENDER SEQUENCE. Velocity is applied to PLAYBACK by rewriting the track's expression in a copy -
// never in the model, because the model is what gets exported and a PSF must not gain events the format
// never had. A song with no velocity edits is copied through unchanged, so this costs nothing and changes
// nothing until the user actually drags a velocity.
//
// The Player's constructor copies what it needs into its cue list and holds no reference to the sequence,
// so the temporary this returns is safe to construct a Player from.
[[nodiscard]] Sequence playbackSequence() {
  if (g_app.velocities.empty()) return g_app.seq;
  return akseq::edit::expandVelocityForPlayback(g_app.seq, g_app.velocities);
}

// Pushed rather than rebuilt, for the same reason as the mute: a bypass must not restart the song.
void applyReverbBypass() {
  if (g_app.player) g_app.player->setReverbBypassed(g_app.reverbBypassed);
}

// The same for the mixer: the values live in AppState so they survive a rebuild, and are pushed to
// whatever Player currently exists.
void applyMixer() {
  if (!g_app.player) return;
  for (int t = 0; t < 64; ++t) {
    g_app.player->setTrackGain(t, g_app.trackGain[t]);
    g_app.player->setTrackPan(t, g_app.trackPan[t]);
  }
  g_app.player->setModulationScale(g_app.modulationScale);
}

std::string decodeSystemCodePage(std::string_view input) {
  if (input.empty()) return {};
  const UINT codePage = tagCodePageId();
  const DWORD flags = codePage == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0;
  const int wideCount =
      MultiByteToWideChar(codePage, flags, input.data(), static_cast<int>(input.size()), nullptr, 0);
  if (wideCount <= 0) return {};
  std::wstring wide(static_cast<std::size_t>(wideCount), L'\0');
  MultiByteToWideChar(codePage, flags, input.data(), static_cast<int>(input.size()), wide.data(),
                      wideCount);
  // Then wide -> UTF-8, so everything above this point deals in one encoding.
  const int utf8Count = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideCount, nullptr, 0, nullptr,
                                            nullptr);
  if (utf8Count <= 0) return {};
  std::string out(static_cast<std::size_t>(utf8Count), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideCount, out.data(), utf8Count, nullptr, nullptr);
  return out;
}

std::wstring toWide(const std::string& utf8) {
  if (utf8.empty()) return {};
  const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                         nullptr, 0);
  std::wstring out(static_cast<std::size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
  return out;
}

// "#RRGGBB" -> COLORREF (0x00BBGGRR). The palette is ours, so this cannot fail.
COLORREF parseColour(const char* hex) {
  auto hexDigit = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
  };
  const int r = hexDigit(hex[1]) * 16 + hexDigit(hex[2]);
  const int g = hexDigit(hex[3]) * 16 + hexDigit(hex[4]);
  const int b = hexDigit(hex[5]) * 16 + hexDigit(hex[6]);
  return RGB(r, g, b);
}

// Screen position of a layout coordinate, inside the NOTATION pane. One implementation, used by
// both drawing and hit testing, so a click can never disagree with what the user is looking at.
//
// The notation pane has its own zoom, applied here and nowhere else: the roll is authored at a fixed
// width, and the pane scales it. A zoom of 0 means "not chosen yet" and is resolved to fit by the
// paint, so a song opens showing all of itself rather than an arbitrary left-hand slice.
// WHAT COLOUR AN EFFECT IS, IN ONE PLACE.
//
// A lane and its badge have to agree about which effect is which, and the way two views stop agreeing is
// by each repeating the same literals. The vibrato and tremolo values are the ones the modulation badges
// already used; the rest are chosen to sit beside them.
COLORREF effectColour(akseq::edit::EffectKind kind) {
  switch (kind) {
    case akseq::edit::EffectKind::Volume:
      return RGB(150, 200, 255);
    case akseq::edit::EffectKind::Pan:
      return RGB(198, 150, 236);
    case akseq::edit::EffectKind::VibratoDepth:
      return RGB(150, 226, 170);
    case akseq::edit::EffectKind::TremoloDepth:
      return RGB(226, 176, 96);
    case akseq::edit::EffectKind::ReverbDepth:
      return RGB(120, 200, 232);
    case akseq::edit::EffectKind::SampleOffset:
      return RGB(230, 160, 200);
    case akseq::edit::EffectKind::Slur:
      return RGB(236, 180, 80);
    case akseq::edit::EffectKind::Legato:
      return RGB(235, 75, 90);
    case akseq::edit::EffectKind::PitchWheel:
      return RGB(40, 175, 245);
    case akseq::edit::EffectKind::Count:
      break;
  }
  return RGB(150, 200, 255);
}

// The modulation badges predate EffectKind and carry a bool, so the mapping lives here rather than being
// written out again at each of their call sites.
COLORREF modulationColour(bool isTremolo) {
  return effectColour(isTremolo ? akseq::edit::EffectKind::TremoloDepth
                                : akseq::edit::EffectKind::VibratoDepth);
}

int noteScreenX(int layoutX) {
  const int zoom = g_app.notationZoom > 0 ? g_app.notationZoom : 100;
  const int scaled = layoutX * zoom / 100;
  return g_app.notationPane.left + 12 + kAxisWidth + scaled - (g_app.layout.marginLeft * zoom / 100) -
         g_app.scrollX;
}
int noteScreenY(int layoutY) {
  return g_app.notationPane.top + layoutY - g_app.layout.marginTop - g_app.scrollY;
}

// Where each sample CAME FROM, as free text the user writes. Kept beside the names and in the same
// shape - a flat JSON object of one string per articulation - so one tolerant reader serves both files
// and an origin cannot be lost to a format this project has not written yet.
//
// Nothing parses the text. Its whole purpose is that the user knows the provenance of these samples and
// has nowhere to put it; a field that is only ever displayed should not pretend to be structured.
void loadOrigins() {
  g_app.origins = akseq::config::InstrumentNames{};
  g_app.originsPath = akseq::config::InstrumentNames::defaultPathFor(g_app.folder.string());
  const std::string::size_type slash = g_app.originsPath.find_last_of("/\\");
  if (slash != std::string::npos) {
    g_app.originsPath = g_app.originsPath.substr(0, slash + 1) + "origins.json";
  }
  g_app.origins.loadFile(g_app.originsPath);
}

// Written the moment an origin is committed, not on exit: the app writes settings only on a clean
// close, and a crash or a forced kill would otherwise discard text the user typed by hand. Names and
// origins are the user's own work and are the one thing here that cannot be regenerated.
void saveOrigins() {
  if (g_app.originsPath.empty()) return;
  std::string text = "{\n";
  bool first = true;
  for (int i = 0; i < 1024; ++i) {
    const std::string& origin = g_app.origins.find(i);
    if (origin.empty()) continue;
    if (!first) text += ",\n";
    first = false;
    std::string escaped;
    for (const char c : origin) {
      if (c == '"' || c == '\\') escaped.push_back('\\');
      if (c == '\n') {
        escaped += "\\n";
        continue;
      }
      escaped.push_back(c);
    }
    text += " \"" + std::to_string(i) + "\": \"" + escaped + "\"";
  }
  text += "\n}\n";
  std::ofstream out(g_app.originsPath, std::ios::binary | std::ios::trunc);
  if (out) out << text;
}

// Decode the selected articulation's raw sample to PCM, once per selection.
//
// This is the SAME data the songs play - the bank's own SPU ADPCM through the core's decoder - not a
// re-render and not an approximation, so what is drawn is what the hardware would fetch. The sample
// runs from spuStart to spuLoop, which is its attack and body; the loop that follows is deliberately
// not drawn, because a waveform view of a sustaining loop says nothing the first pass does not.
// Declared before its use inside `buildWaveform`: the curve is rebuilt on its own whenever an ADSR field
// is edited, but a sample change has to rebuild it too.
void buildEnvelopeCurve();
void buildEnvelopeCurveFor(const std::array<std::uint8_t, 8>& fields);

void buildWaveform() {
  g_app.waveSamples.clear();
  g_app.envCurve.clear();
  g_app.waveLoopStart = -1;
  g_app.waveLoopEnd = -1;
  g_app.waveLoopRepeat = false;
  g_app.waveStartOffset = -1;
  // THE SAMPLE THE PANEL RESOLVED, not a tab's selection: the Instruments tab shows an instrument, and the
  // sound it makes belongs to its first assigned sample. `panelSample` is written by the paint, which is
  // where that resolution lives, so the waveform and the panel cannot disagree about which sample is on
  // screen.
  g_app.waveFor = g_app.panelSample;
  if (!g_app.bank || g_app.bank->empty()) return;
  const int count = static_cast<int>(g_app.bank->articulationCount());
  if (g_app.panelSample < 0 || g_app.panelSample >= count) return;
  const auto& art = g_app.bank->articulations[static_cast<std::size_t>(g_app.panelSample)];
  const auto* coll = g_app.bank->collectionForArticulation(static_cast<std::size_t>(g_app.panelSample));
  const std::uint8_t* sampleData = coll ? coll->samples.data() : g_app.bank->samples.data();
  const std::size_t sampleSize = coll ? coll->samples.size() : g_app.bank->samples.size();
  const std::uint32_t spuDest = coll ? coll->spuDest : g_app.bank->spuDest;

  if (sampleData == nullptr || sampleSize == 0 || art.spuStart < spuDest) return;
  const std::size_t offset = art.spuStart - spuDest;
  if (offset >= sampleSize) return;
  g_app.waveStartOffset = static_cast<int>(offset);

  // THE WHOLE SAMPLE, not spuStart..spuLoop. The loop is a small part of a sample and the user asked for
  // the whole thing fitted by default; the sample's end is the next articulation's start when one begins
  // after this one, and the end of the section otherwise. Taking spuLoop as the end (which this did) drew
  // only the attack and made every loop invisible.
  std::size_t end = sampleSize;
  if (coll != nullptr) {
    for (std::size_t i = 0; i < coll->articulations.size(); ++i) {
      const auto& other = coll->articulations[i];
      if (other.spuStart <= art.spuStart || other.spuStart < coll->spuDest) continue;
      const std::size_t candidate = other.spuStart - coll->spuDest;
      if (candidate < end) end = candidate;
    }
  } else {
    for (std::size_t i = 0; i < g_app.bank->articulations.size(); ++i) {
      if (static_cast<int>(i) == g_app.panelSample) continue;
      const auto& other = g_app.bank->articulations[i];
      if (other.spuStart <= art.spuStart || other.spuStart < g_app.bank->spuDest) continue;
      const std::size_t candidate = other.spuStart - g_app.bank->spuDest;
      if (candidate < end) end = candidate;
    }
  }

  // Decode block by block, and read the LOOP FLAGS from the blocks as they go past.
  akseq::chip::spu::History history;
  std::size_t pos = offset;
  for (; pos + akseq::chip::spu::kBlockBytes <= end && g_app.waveSamples.size() < 4000000;
       pos += akseq::chip::spu::kBlockBytes) {
    akseq::chip::spu::Block block;
    akseq::chip::spu::decodeBlock(sampleData + pos, block, history);
    for (const std::int16_t value : block.samples) g_app.waveSamples.push_back(value);
    if (block.loopEnd) {
      // The first end-flagged block at or after the loop start is the loop's end. Everything after it is
      // the sample's tail, which is what an ENDLESS loop never plays.
      g_app.waveLoopEnd = static_cast<int>(g_app.waveSamples.size());
      g_app.waveLoopRepeat = block.loopRepeat;
      break;
    }
  }
  if (g_app.waveLoopEnd >= 0) {
    // The loop BEGIN is the record's loop address, converted from bytes to samples. The per-block
    // loop-START bit is never set in this bank, so this is the only source there is.
    const std::size_t loopBytes = art.spuLoop >= art.spuStart ? art.spuLoop - art.spuStart : 0;
    const int loopSample =
        static_cast<int>(loopBytes / akseq::chip::spu::kBlockBytes * akseq::chip::spu::kSamplesPerBlock);
    g_app.waveLoopStart = std::clamp(loopSample, 0, g_app.waveLoopEnd);
  }

  // THE ENVELOPE CURVE, TICKED OUT OF THE CHIP'S OWN ENGINE.
  buildEnvelopeCurve();
}

// THE ENVELOPE GRAPH'S CURVE, AND WHY IT IS ITS OWN FUNCTION.
//
// `art.adsr` is the composed EnvelopeRegister the voice is configured with, so this graph cannot disagree
// with the audio: it IS the envelope generator, run for one second keyed on and one second released at
// 44.1 kHz. A hand-drawn attack/decay/sustain sketch would be a second implementation of the rate
// equations, and a graph that disagrees with the engine it is drawn from is worse than no graph.
//
// IT USED TO LIVE INSIDE `buildWaveform`, AND THAT WAS THE BUG. `buildWaveform` is called when the
// SELECTED SAMPLE changes (`waveFor != panelSample`), and an ADSR edit changes neither: it rewrites the
// articulation's fields, recomposes the register and rebuilds the Player. So the graph kept drawing the
// curve of the envelope as it was when the sample was first shown, and turning Attack from 4 to 60 moved
// the number, changed the sound, and left the picture identical - the user's exact words were "The
// Envelope does not update when ADSR is played with". A control whose only visible effect is a digit is
// the failure this project keeps meeting, so the curve now has its own entry point and every writer of
// `art.adsr` calls it.
void buildEnvelopeCurve() {
  g_app.envCurve.clear();
  g_app.envKeyOffAt = 0;
  if (!g_app.bank || g_app.bank->articulations.empty()) return;
  const int count = static_cast<int>(g_app.bank->articulationCount());
  if (g_app.panelSample < 0 || g_app.panelSample >= count) return;
  const auto& art = g_app.bank->articulations[static_cast<std::size_t>(g_app.panelSample)];
  buildEnvelopeCurveFor(art.adsrFields);
}

// The same curve for a register built from `fields` - which is what lets the graph follow a knob WHILE it
// is being dragged. The drag deliberately does not write to the bank until the button comes up (one copy
// of the bank and one Player rebuild per gesture, not one per pixel), so without this the picture would
// lag the number by the whole gesture.
void buildEnvelopeCurveFor(const std::array<std::uint8_t, 8>& fields) {
  g_app.envCurve.clear();
  g_app.envKeyOffAt = 0;
  akseq::chip::spu::Envelope env;
  env.configure(akseq::play::adsrFromFields(fields.data()));
  env.keyOn();
  constexpr int kOnSamples = 44100;
  constexpr int kOffSamples = 44100;
  g_app.envCurve.reserve(kOnSamples + kOffSamples);
  for (int i = 0; i < kOnSamples; ++i) {
    g_app.envCurve.push_back(env.level);
    env.tick();
  }
  g_app.envKeyOffAt = g_app.envCurve.size();
  env.keyOff();
  for (int i = 0; i < kOffSamples; ++i) {
    g_app.envCurve.push_back(env.level);
    env.tick();
  }
}

// Commit the origin field and write the file immediately.
//
// Written on commit rather than on exit, for the same reason the settings are not relied on: the app
// writes those only after a CLEAN close, so a crash or a forced kill would discard text the user typed
// by hand. This is the one thing in the app that cannot be regenerated from anything.
void commitOriginEntry() {
  g_app.editingOrigin = false;
  g_app.origins.set(g_app.panelSample, g_app.originEntry);
  g_app.originEntry.clear();
  saveOrigins();
}

// The instrument's own fields are committed here, but the manifest writer, the status line and the list
// refresh are all defined further down (model block, transport, sidebar). Declared rather than reordered,
// because moving the manifest writer up would put the bank/model block above the bank it describes.
bool saveInstrumentModel();
void showStatus(std::string text);
void refreshSidebarList();
// The Song tab's two fields, defined with the other field committers below `cancelSampleField`.
void commitSongField();
void cancelSongField();
// The ARAM reading, defined beside the MML pane helpers. Declared because the Song tab's paint reads it
// and the measurement belongs with the model rather than with the drawing.
[[nodiscard]] AppState::AramReading readAram();

// Commit one of the INSTRUMENT's own fields and write the manifest straight away.
//
// The GM patch is clamped to the General MIDI range, and EMPTY means -1 - "not assigned" - rather than 0,
// because 0 is a real patch (Acoustic Grand Piano). That is the model's own reason for a -1 default and it
// is why this cannot just be `atoi` into an int.
void commitInstrumentField() {
  const int field = g_app.instrumentField;
  g_app.instrumentField = -1;
  if (field < 0 || g_app.instrumentProgram < 0 ||
      g_app.instrumentProgram >= static_cast<int>(g_app.instruments.instruments.size())) {
    g_app.instrumentEntry.clear();
    return;
  }
  auto& instrument = g_app.instruments.instruments[static_cast<std::size_t>(g_app.instrumentProgram)];
  switch (field) {
    case 0: instrument.name = g_app.instrumentEntry; break;
    case 1: instrument.source = g_app.instrumentEntry; break;
    case 2:
      instrument.generalMidiPatch = g_app.instrumentEntry.empty()
                                        ? -1
                                        : std::clamp(std::atoi(g_app.instrumentEntry.c_str()), 0, 127);
      break;
    default: break;
  }
  g_app.instrumentEntry.clear();
  showStatus(saveInstrumentModel() ? ("manifest written to " + g_app.instrumentsPath)
                                   : std::string("the instrument manifest could not be written"));
  // The list shows the instrument's name, so a committed name has to reach it.
  refreshSidebarList();
}

void cancelInstrumentField() {
  g_app.instrumentField = -1;
  g_app.instrumentEntry.clear();
  showStatus("instrument field abandoned");
}

// COMMIT ONE OF THE SAMPLE'S OWN FIELDS - its name, its source, or its GM patch.
//
// This exists as its own function, next to the instrument's, because they write DIFFERENT OBJECTS. The
// user's request was explicit: "I'd like to be able to update the instrument names (and have the
// instrument names be independent of what the sample names are)". Two editors, two objects, two
// manifest sections - and neither can move the other.
//
// The GM patch follows the same rule as the instrument's: EMPTY MEANS -1, "not assigned", because 0 is a
// real patch (Acoustic Grand Piano) and defaulting to it would claim every undocumented sample is a piano.
void commitSampleField() {
  const int field = g_app.sampleField;
  g_app.sampleField = -1;
  const int id = g_app.panelSample;
  if (field < 0 || id < 0 || g_app.instruments.empty()) {
    g_app.sampleEntry.clear();
    return;
  }
  akseq::config::Sample* sample = g_app.instruments.sampleById(id);
  if (sample == nullptr) {
    g_app.sampleEntry.clear();
    return;
  }
  switch (field) {
    case 0: sample->name = g_app.sampleEntry; break;
    case 1: sample->source = g_app.sampleEntry; break;
    case 2:
      sample->generalMidiPatch = g_app.sampleEntry.empty()
                                     ? -1
                                     : std::clamp(std::atoi(g_app.sampleEntry.c_str()), 0, 127);
      break;
    default: break;
  }
  g_app.sampleEntry.clear();
  showStatus(saveInstrumentModel() ? ("manifest written to " + g_app.instrumentsPath)
                                   : std::string("the instrument manifest could not be written"));
  // The Samples list shows this name, so a committed name has to reach it at once.
  refreshSidebarList();
}

void cancelSampleField() {
  g_app.sampleField = -1;
  g_app.sampleEntry.clear();
  showStatus("sample field abandoned");
}

// --- the Song tab's own two fields -----------------------------------------------------------------
//
// THE TITLE AND THE FILE NAME. The title is the user's word for the song and the file name is what an
// export will write - which is why the user asked for the second one at all: "This field needs to be
// editable as in the future when we export, the filename...".
//
// NEITHER IS A PSF TAG YET. The tag in the loaded file is the file's own title and is left alone; these
// two are the document's name inside this application, which is what makes editing the file name a
// meaningful thing to do before an export exists to use it. Written down plainly here because the
// alternative - silently rewriting a loaded file's tag - would be an edit to someone else's file.
//
// A FILE NAME CANNOT BE EMPTY after a commit: an empty name would make the export write to the folder
// itself. An empty entry is refused and the previous name stays.
void commitSongField() {
  const int field = g_app.songField;
  g_app.songField = -1;
  const std::string entry = g_app.songEntry;
  g_app.songEntry.clear();
  if (field < 0) return;
  if (entry.empty()) {
    showStatus("the name cannot be empty, so it is unchanged");
    InvalidateRect(g_app.window, nullptr, FALSE);
    return;
  }
  if (field == 0) {
    g_app.songTitleEdit = entry;
    showStatus("song title: " + entry);
  } else {
    g_app.songFileEdit = entry;
    showStatus("export file name: " + entry);
  }
  InvalidateRect(g_app.window, nullptr, FALSE);
}

void cancelSongField() {
  g_app.songField = -1;
  g_app.songEntry.clear();
  showStatus("song field abandoned");
  InvalidateRect(g_app.window, nullptr, FALSE);
}

// --- the instrument / sample model, and its sidecar -----------------------------------------------
//
// The model itself lives in core (instrument_model.h) and is gated by tests/instrument_model.cpp; what
// belongs to the APP is when it is built from the bank and where the user's edits are kept.
//
// PERSISTENCE IS CORE'S `writeManifest`/`parseManifest` (instrument_model.h), which the model's own test
// gates: `key=value` lines, versioned, tolerant of unknown sections, and writing only the fields that
// differ from their defaults. The app's job is just the FILE - beside `names.json`, because the sample
// data belongs to the bank rather than to one song.

// Defined near the transport, below; declared here because building the model reports what it read.
void showStatus(std::string text);

// Where the manifest lives: beside the bank, the same rule names.json follows.
[[nodiscard]] std::string instrumentModelPathFor(const std::string& bankDir) {
  const std::string names = akseq::config::InstrumentNames::defaultPathFor(bankDir);
  const std::size_t slash = names.find_last_of("\\/");
  if (slash == std::string::npos) return "instruments.txt";
  return names.substr(0, slash + 1) + "instruments.txt";
}

[[nodiscard]] std::string instrumentJsonPathFor(const std::string& bankDir) {
  const std::string names = akseq::config::InstrumentNames::defaultPathFor(bankDir);
  const std::size_t slash = names.find_last_of("\\/");
  if (slash == std::string::npos) return "instruments.json";
  return names.substr(0, slash + 1) + "instruments.json";
}

// The user's edits, written when they are committed rather than at exit: this is hand-authored data and a
// crash must not discard it (the same rule the origin field follows).
bool saveInstrumentModel() {
  if (g_app.instrumentsPath.empty() || g_app.instruments.empty()) return false;
  std::ofstream out(g_app.instrumentsPath, std::ios::binary | std::ios::trunc);
  if (out) {
    out << akseq::config::writeManifest(g_app.instruments);
  }
  const std::string jsonPath = instrumentJsonPathFor(g_app.folder.string());
  std::ofstream outJson(jsonPath, std::ios::binary | std::ios::trunc);
  if (outJson) {
    outJson << akseq::config::writeInstrumentJson(g_app.instruments);
  }
  return (out && out.good()) || (outJson && outJson.good());
}

// BUILD THE MODEL: migrate names.json onto the samples, then OVERLAY the user's manifest on top. The order
// matters and is the model's own contract: parseManifest leaves fields it does not mention untouched, so
// an old manifest keeps the names.json names for everything it never spoke about.
void buildInstrumentModel() {
  const std::size_t count = g_app.bank ? g_app.bank->articulationCount() : 0;
  g_app.instruments = akseq::config::modelFromBank(count, g_app.instrumentNames);
  // The bank's own numbers are REPORTED in the sample record, so a view can show them without the bank.
  if (g_app.bank) {
    for (std::size_t i = 0; i < g_app.instruments.samples.size() && i < count; ++i) {
      const auto& art = g_app.bank->articulations[i];
      auto& sample = g_app.instruments.samples[i];
      sample.spuStart = art.spuStart;
      sample.spuLoop = art.spuLoop;
      sample.unityKey = art.unityKey;
      sample.fineTuneCents = art.fineTuneCents;
    }
  }

  // Load instruments.json if present
  const std::string jsonPath = instrumentJsonPathFor(g_app.folder.string());
  std::ifstream inJson(jsonPath, std::ios::binary);
  if (inJson) {
    std::string text((std::istreambuf_iterator<char>(inJson)), std::istreambuf_iterator<char>());
    std::string error;
    akseq::config::loadInstrumentJson(text, g_app.instruments, &error);
  }

  g_app.instrumentsPath = instrumentModelPathFor(g_app.folder.string());
  std::ifstream in(g_app.instrumentsPath, std::ios::binary);
  if (in) {
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string error;
    if (!akseq::config::parseManifest(text, g_app.instruments, &error)) {
      // A manifest this build cannot read is REPORTED and otherwise ignored: the app opens the song with
      // the names.json migration rather than refusing to start over documentation.
      showStatus("instrument manifest ignored: " + error);
    } else if (!text.empty()) {
      showStatus("instrument manifest read from " + g_app.instrumentsPath);
    }
  }
}

// The sample the Instruments tab is showing: the selected instrument's FIRST assigned sample. -1 when it
// has none, which is a real state (a program may select an instrument nothing is assigned to) and must not
// silently become sample 0.
[[nodiscard]] int firstSampleOfProgram(int program) {
  const akseq::config::Instrument* instrument = g_app.instruments.instrumentForProgram(program);
  if (instrument == nullptr || instrument->samples.empty()) return -1;
  return instrument->samples.front();
}

// The name to show for a program in the track list: the INSTRUMENT's own name, never a sample's.
[[nodiscard]] std::string instrumentLabelForProgram(int program) {
  if (g_app.instruments.empty()) {
    // Before a bank has been parsed there is no model; the old flat map is the honest fallback rather
    // than an empty list, and it is what the app showed before this existed.
    return g_app.instrumentNames.find(program);
  }
  return g_app.instruments.labelForProgram(program);
}

void scanSongs() {
  g_app.songs.clear();
  std::error_code ec;
  if (!fs::is_directory(g_app.folder, ec)) return;
  for (const auto& entry : fs::directory_iterator(g_app.folder, ec)) {
    if (!entry.is_regular_file()) continue;
    if (entry.path().extension() == ".minipsf") g_app.songs.push_back(entry.path());
  }
  std::sort(g_app.songs.begin(), g_app.songs.end());
  // The articulation names the user transcribed from the 1998 PC port, read from the BANK's own
  // directory. They describe that bank, so a different folder gets different names - and a folder with
  // no names.json simply shows numbers, as every build did before this existed. A failure here is not
  // worth a status line: the file is optional by design and 62 of the 93 articulations are unnamed.
  g_app.instrumentNames = akseq::config::InstrumentNames{};
  const std::string namesPath =
      akseq::config::InstrumentNames::defaultPathFor(g_app.folder.string());
  if (g_app.instrumentNames.loadFile(namesPath)) {
    g_app.namesPath = namesPath;
  } else {
    g_app.namesPath.clear();
  }
  loadOrigins();
}

#ifdef AKSEQ_HAS_AUDIO
// Called on the device thread. Must not allocate or lock — it only calls into the Player.
void audioRenderThunk(void* user, std::int16_t* out, std::size_t frames) {
  auto* player = static_cast<akseq::play::Player*>(user);
  if (player != nullptr) player->render(out, frames);
}

// The KEYBOARD AUDITION's callback, on the same rules as `audioRenderThunk` above: no allocation, no
// locking, and exactly `frames * 2` samples written every time (a short write is a dropout, because the
// device has already been told how much it is getting).
//
// It serves from the preallocated slot buffer using the protocol documented at `auditionPianoKey`: the
// writer publishes a slot number and a frame count and never picks a slot the reader has reported being
// on, so this side only has to notice that the published slot changed, move its cursor, and copy. It
// never looks at anything the writer is touching.
//
// `AppState` is reached through `user` rather than the global so this reads like the song's thunk does.
void auditionRenderThunk(void* user, std::int16_t* out, std::size_t frames) {
  auto* app = static_cast<AppState*>(user);
  if (app == nullptr || out == nullptr) return;

  const int target = app->auditionSlot.load(std::memory_order_acquire);
  if (target != static_cast<int>(app->auditionReadSlot)) {
    app->auditionReadSlot = static_cast<std::size_t>(target);
    app->auditionReadPos = 0;
    // Report the slot only AFTER the cursor has moved: the writer treats this as "do not write here",
    // and reporting it first would leave a window in which it could pick the slot this callback is
    // about to read.
    app->auditionReaderSlot.store(target, std::memory_order_release);
  }

  // `auditionPcm` is allocated once in `wWinMain` and never resized, which is what makes reading
  // `data()` from this thread legal — the same argument the song's `scratch` buffer rests on.
  const std::size_t pairs = app->auditionFrames.load(std::memory_order_acquire);
  const std::size_t left = pairs > app->auditionReadPos ? pairs - app->auditionReadPos : 0;
  const std::size_t give = left < frames ? left : frames;

  std::int16_t* destination = out;
  if (give > 0) {
    const std::int16_t* source =
        app->auditionPcm.data() +
        app->auditionReadSlot * static_cast<std::size_t>(AppState::kAuditionSlotFrames) * 2 +
        app->auditionReadPos * 2;
    destination = std::copy(source, source + give * 2, out);
  }
  if (give < frames) std::fill(destination, out + frames * 2, static_cast<std::int16_t>(0));
  app->auditionReadPos += give;
  // The note is spent. The UI's timer sees this and stops the device; the flag is set here rather than
  // there because only the reader knows the slot has actually been played out.
  if (app->auditionReadPos >= pairs) app->auditionDone.store(true, std::memory_order_release);
}
#endif

// --- the song list, subclassed --------------------------------------------------------------
//
// Clicking a song in the left-hand list changed the listbox's SELECTION but did not change the song.
// Reported twice, and dismissed the first time as a harness limitation - the diagnosis then was that
// the audio was the problem, and loading was verified through a posted WM_COMMAND, which is exactly
// the path a real click does not take.
//
// Instrumenting the control settled it. A subclass that logs every message it receives showed the
// click arriving with sane coordinates, so the control was never the problem; what did not happen was
// the load. Rather than work out why a stock LBN_SELCHANGE was not reaching the handler, the index is
// now taken from the CLICK POSITION and the song loaded here.
//
// That is the more robust arrangement anyway: it derives the item from the pixel the user pressed,
// instead of trusting a notification to arrive and a control to have already moved its own selection.
// This project has been bitten repeatedly by two places that must agree - and "the listbox's selected
// row" and "the song the app has open" are exactly that pair.
//
// Declared here because the subclass loads a song directly, and loadSong is defined later.
bool loadSong(int index);

// --- the MML view: the document, its token spans, and its line starts, CACHED ------------------
//
// WHY A CACHE AND NOT A CALL PER PAINT. `mml::toMml` builds a few hundred kilobytes for a full song
// (101 The Prelude is ~250 KB), and this tab repaints on the play timer while a song plays - so
// regenerating it every frame would stall the UI to draw text that has not changed. Only the
// HIGHLIGHT depends on the playhead, and that is a scan over the spans.
//
// THE CACHE IS INVALIDATED EXPLICITLY, wherever the model changes, rather than keyed on a cheap
// signature: a same-length edit - a pitch, a volume, a pan - changes the text without changing any
// count, so a signature of sizes would serve stale text after exactly the edits this tab exists for.
// `mml::toMml` fills the spans from the same pass that writes the text, which is what keeps the
// highlight from being a second opinion about where a token is.
struct MmlView {
  std::string text;
  std::vector<akseq::mml::MmlTokenSpan> spans;
  std::vector<std::size_t> lineStarts;  // byte offset of each line, ascending
};

MmlView g_mmlView;

void invalidateMmlView() {
  g_mmlView.text.clear();
  g_mmlView.spans.clear();
  g_mmlView.lineStarts.clear();
}

const MmlView& mmlView() {
  if (!g_mmlView.text.empty() || g_app.seq.tracks.empty()) return g_mmlView;
  g_mmlView.text = akseq::mml::toMml(g_app.seq, &g_mmlView.spans);
  g_mmlView.lineStarts.push_back(0);
  for (std::size_t i = 0; i < g_mmlView.text.size(); ++i) {
    if (g_mmlView.text[i] == '\n') g_mmlView.lineStarts.push_back(i + 1);
  }
  return g_mmlView;
}

// The line index a byte offset falls on, or -1 when the offset is past the end.
int lineOfOffset(const MmlView& view, std::size_t offset) {
  if (view.lineStarts.empty() || offset >= view.text.size()) return -1;
  const auto it = std::upper_bound(view.lineStarts.begin(), view.lineStarts.end(), offset);
  return static_cast<int>(it - view.lineStarts.begin()) - 1;
}

// =================================================================================================
// THE MML PANE'S EDITOR IS THE VIEW ITSELF.
//
// The user: "it's really not great when someone clicks Edit and the entire layout changes to a text
// file. If possible, it would be best to keep the view exactly the same, and maybe put a red outline
// around the whole pane, to signify that you can edit things. If someone is editing something and it
// doesn't parse correctly, maybe make the outline of the pane flash and a status message at the bottom
// state 'invalid MML'."
//
// So there is no EDIT control any more. The pane draws the same characters in the same font at the same
// positions whether it is editing or not, and editing changes exactly three things: the outline turns
// red, a caret is drawn, and keystrokes are accepted. That is a smaller surface than the old design and
// it is the one the user asked for.
//
// WHY IT ALSO FIXES HALF OF THE FREEZE. The old editor was a real multiline EDIT control sized over the
// pane; on the tab's own repaint the parent redrew its own text UNDER a child window that had to
// repaint itself, and the text was handed to the control as a fresh string every time it was opened.
// Measured (`scratch/bin/diag_mml_edit_cost.exe`): SetWindowTextW on such a control costs 40 ms at
// 65 KB and 155 ms at 262 KB - a stall on a pane whose document is generated, not loaded.
// =================================================================================================

// WHERE A CHARACTER OF THE VIEW SITS, in text-row terms: a line index and a column, both from the
// document's own line table. The caret, a click and the highlight all go through this pair, so the
// three cannot disagree about where a character is.
struct MmlCell {
  int line = -1;
  int column = -1;
};

[[nodiscard]] MmlCell mmlCellOfOffset(const MmlView& view, std::size_t offset) {
  MmlCell cell;
  if (view.lineStarts.empty()) return cell;
  cell.line = lineOfOffset(view, offset);
  if (cell.line < 0) return cell;
  cell.column = static_cast<int>(offset - view.lineStarts[static_cast<std::size_t>(cell.line)]);
  return cell;
}

// THE `#track N` HEADERS, as track numbers, straight from the document. The header lines are the only
// lines the token emitter writes that begin with `#track`, and the number after it is the track the
// block belongs to - so the pane can turn a click on a header into a channel gesture without a second
// model of where the tracks are (the user's request: "The #track headers can be treated like channels").
[[nodiscard]] int mmlTrackOfLine(const MmlView& view, int line) {
  if (line < 0 || static_cast<std::size_t>(line + 1) >= view.lineStarts.size()) return -1;
  const std::size_t begin = view.lineStarts[static_cast<std::size_t>(line)];
  const std::size_t end = view.lineStarts[static_cast<std::size_t>(line) + 1];
  if (end <= begin) return -1;
  const std::string lineText = view.text.substr(begin, end - begin);
  if (lineText.compare(0, 6, "#track") != 0) return -1;
  const std::size_t firstDigit = lineText.find_first_of("0123456789");
  if (firstDigit == std::string::npos) return -1;
  const long number = std::strtol(lineText.c_str() + firstDigit, nullptr, 10);
  const int track = static_cast<int>(number) - 1;  // the document is 1-based, the model is not
  if (track < 0 || track >= static_cast<int>(g_app.seq.tracks.size())) return -1;
  return track;
}

// THE TICK A DOCUMENT POSITION SEEKS TO, or -1 when no token covers it.
//
// A token is the thing that HAS a tick, and the spans tile each track from its first event to the next
// token's first event - so the last token of a track has an end but the next token never comes. A click
// past the final token therefore has no tick to seek to, and says so rather than guessing.
[[nodiscard]] std::int32_t mmlTickAtOffset(const MmlView& view, std::size_t offset) {
  std::int32_t best = -1;
  for (const akseq::mml::MmlTokenSpan& span : view.spans) {
    if (offset >= span.begin && offset <= span.end) return span.startTick;
    if (offset < span.begin) break;  // spans are in document order
    best = span.endTick;
  }
  return best >= 0 ? best : -1;
}

// Validate the document AS IT IS NOW and adopt it only when it is exactly the model.
//
// `fromMml` refuses anything that moves a byte, so "valid" here means "this text still describes this
// song" - which is what makes live validation honest rather than decorative. Returns the model on
// success and leaves `g_app.mmlEditError` set on refusal.
void mmlValidateInPlace() {
  const MmlView& view = mmlView();
  if (view.text.empty()) return;
  auto parsed = akseq::mml::fromMml(view.text, g_app.seq, g_app.flattened);
  if (!parsed.ok()) {
    g_app.mmlEditError = std::string(akseq::base::codeName(parsed.error.code)) + ": " +
                         parsed.error.detail;
    // THE FLASH IS DATED, NOT TOGGLED. The paint alternates the outline from this tick, so a refusal
    // that is still on screen keeps saying so without a second timer.
    g_app.mmlInvalidAt = GetTickCount64();
    g_app.mmlFlashOn = true;
    showStatus(akseq::loc::tr("mml.invalid"));
    InvalidateRect(g_app.window, nullptr, FALSE);
    return;
  }
  g_app.mmlEditError.clear();
  g_app.mmlInvalidAt = 0;
  g_app.undo.commit(g_app.seq, "mml edit", g_app.velocities);
  g_app.seq = std::move(parsed.value);
  invalidateMmlView();
  rebuildFromModel();
  InvalidateRect(g_app.window, nullptr, FALSE);
}

// Turn the pane into the editor. NOTHING MOVES: the same document, the same scroll position, the same
// font, the same rectangles. The caret is placed at the start of the first token so a keystroke has
// somewhere to go, and the outline is what says the pane is live.
void enterMmlEdit() {
  if (g_app.seq.tracks.empty()) return;
  const MmlView& view = mmlView();
  if (view.text.empty()) return;
  g_app.mmlEditing = true;
  g_app.mmlEditError.clear();
  g_app.mmlInvalidAt = 0;
  if (g_app.mmlCaret < 0 || static_cast<std::size_t>(g_app.mmlCaret) > view.text.size()) {
    g_app.mmlCaret = view.spans.empty() ? 0 : static_cast<int>(view.spans.front().begin);
  }
  showStatus(akseq::loc::tr("mml.editing"));
  InvalidateRect(g_app.window, nullptr, FALSE);
}

void leaveMmlEdit() {
  g_app.mmlEditing = false;
  g_app.mmlEditError.clear();
  g_app.mmlInvalidAt = 0;
  // The caret is DROPPED rather than kept: a caret nothing draws is a keystroke that goes somewhere
  // invisible the next time the pane is opened.
  g_app.mmlCaret = -1;
  InvalidateRect(g_app.window, nullptr, FALSE);
}

// THE DOCUMENT IS THE MODEL'S VIEW, SO EDITING IT MEANS PATCHING THE TEXT *AND* ITS TOKEN SPANS.
//
// `toMml` produces the text and the spans in ONE pass, which is what keeps the highlight from being a
// second opinion about where a token is. A keystroke changes the text without changing the model, so
// the spans have to be shifted by the same delta - and the tick each span carries has to stay with it,
// because the tick is a fact about the MUSIC and the offsets are facts about the TEXT.
//
// The two things are recovered separately, both from the text itself:
//   * the SPANS, by re-walking the document the way `toMml` walks it - for each `#track N` line, the
//     non-blank characters of that track's block are exactly the token printed at the matching index,
//     because the text between two tokens is always whitespace the emitter wrote;
//   * the TICKS, by taking the one thing the ORIGINAL document still owns: the order of its ticks. A
//     change can move characters, but not the sequence of tick values a track's tokens carry, so the
//     original run is re-paired with the new extents in order.
//
// A structural edit is refused by `fromMml` before this every time - inserting a token moves a byte and
// that is what the width rule forbids - so this only ever shifts positions. The fallback when the two
// disagree is to drop the highlight rather than draw a wrong one.
bool mmlPatchText(int caret, char insert, bool isInsert) {
  MmlView& view = g_mmlView;
  if (view.text.empty()) return false;
  if (caret < 0 || static_cast<std::size_t>(caret) > view.text.size()) return false;

  // The original ticks per track, in document order.
  std::vector<std::vector<std::int32_t>> ticksPerTrack(g_app.seq.tracks.size());
  for (const akseq::mml::MmlTokenSpan& span : view.spans) {
    if (span.track < 0 || span.track >= static_cast<int>(ticksPerTrack.size())) continue;
    ticksPerTrack[static_cast<std::size_t>(span.track)].push_back(span.startTick);
  }

  if (isInsert) {
    view.text.insert(view.text.begin() + caret, insert);
  } else {
    view.text.erase(view.text.begin() + caret);
  }
  view.lineStarts.clear();
  view.lineStarts.push_back(0);
  for (std::size_t i = 0; i < view.text.size(); ++i) {
    if (view.text[i] == '\n') view.lineStarts.push_back(i + 1);
  }

  std::vector<akseq::mml::MmlTokenSpan> spans;
  std::vector<std::size_t> tokensSeen(g_app.seq.tracks.size(), 0);
  int track = -1;
  std::size_t lineBegin = 0;
  while (lineBegin < view.text.size()) {
    std::size_t lineEnd = view.text.find('\n', lineBegin);
    if (lineEnd == std::string::npos) lineEnd = view.text.size();
    const std::string_view line(view.text.data() + lineBegin, lineEnd - lineBegin);
    if (line.size() >= 6 && line.compare(0, 6, "#track") == 0) {
      const std::size_t digit = line.find_first_of("0123456789");
      track = digit == std::string_view::npos
                  ? -1
                  : static_cast<int>(std::strtol(line.data() + digit, nullptr, 10)) - 1;
      if (track >= 0 && track < static_cast<int>(tokensSeen.size())) {
        tokensSeen[static_cast<std::size_t>(track)] = 0;
      }
      lineBegin = lineEnd + 1;
      // The block runs until the next `#track` line.
      while (lineBegin < view.text.size()) {
        std::size_t blockEnd = view.text.find('\n', lineBegin);
        if (blockEnd == std::string::npos) blockEnd = view.text.size();
        const std::string_view candidate(view.text.data() + lineBegin, blockEnd - lineBegin);
        if (candidate.size() >= 6 && candidate.compare(0, 6, "#track") == 0) break;
        std::size_t at = 0;
        while (at < candidate.size()) {
          if (candidate[at] == ' ' || candidate[at] == '\t') {
            ++at;
            continue;
          }
          std::size_t stop = at;
          while (stop < candidate.size() && candidate[stop] != ' ' && candidate[stop] != '\t') ++stop;
          if (track >= 0 && track < static_cast<int>(ticksPerTrack.size())) {
            const auto& ticks = ticksPerTrack[static_cast<std::size_t>(track)];
            std::size_t& index = tokensSeen[static_cast<std::size_t>(track)];
            // The tick this token carries comes from the track's own run, in order. Once the run is
            // exhausted the token has no tick, and it is dropped rather than given a made-up one.
            if (index < ticks.size()) {
              akseq::mml::MmlTokenSpan span;
              span.track = track;
              span.startTick = ticks[index];
              span.endTick = span.startTick + 1;
              span.begin = lineBegin + at;
              span.end = lineBegin + stop;
              spans.push_back(span);
            }
            ++index;
          }
          at = stop;
        }
        lineBegin = blockEnd + 1;
      }
      continue;
    }
    lineBegin = lineEnd + 1;
  }

  // The end tick rule `toMml` uses: a token is current until a LATER tick appears in its own track.
  for (std::size_t i = 0; i < spans.size(); ++i) {
    std::int32_t boundary = g_app.seq.tracks[static_cast<std::size_t>(spans[i].track)].endTick;
    for (std::size_t j = i + 1; j < spans.size(); ++j) {
      if (spans[j].track != spans[i].track) continue;
      if (spans[j].startTick > spans[i].startTick) {
        boundary = spans[j].startTick;
        break;
      }
    }
    spans[i].endTick = boundary > spans[i].startTick ? boundary : spans[i].startTick + 1;
  }
  view.spans = std::move(spans);
  g_app.mmlCaret = isInsert ? caret + 1 : caret;
  return true;
}

// --- the ARAM reading ------------------------------------------------------------------------------
//
// "We need to have an ARAM meter that shows track memory usage. Very important for song playback. We
// should not have limits (everything should always play back), but we should show hardware limits at
// the very least." (user)
//
// WHAT IS MEASURED AND WHAT IS ESTIMATED, because a meter that mixes the two silently is a meter that
// lies:
//   * the SAMPLE figure is exact - it is the sum of every collection's own section, the bytes that are
//     copied into sound RAM (`AkaoSampleCollection::sampleSize`), and it is what actually occupies ARAM;
//   * the SEQUENCE figure is exact too - the decoded event bytes the song carries;
//   * the DRIVER figure is an ESTIMATE and is labelled as one on screen. The FF7 driver's own resident
//     code and tables are not in the PSF body this application reads (they live in the game's EXE), so
//     inventing a precise number would be worse than saying "estimate". 4 KiB is one page, which is the
//     granularity a real driver's scratch and voice tables occupy.
[[nodiscard]] AppState::AramReading readAram() {
  AppState::AramReading reading;
  if (g_app.bank) {
    for (const auto& collection : g_app.bank->collections) {
      reading.samples += collection.sampleSize;
    }
    // A bank with no collections vector (an older path, or a hand-built bank) still has its primary
    // section, and reporting zero for it would claim the samples are free.
    if (reading.samples == 0) reading.samples = g_app.bank->sampleSize;
  }
  // The song's own bytes: every operand and opcode of every event the decoder produced. This is the
  // part of the sequence that has to be resident, and it is the number that grows with a longer song.
  std::uint64_t events = 0;
  for (const auto& track : g_app.seq.tracks) {
    for (const auto& event : track.events) {
      events += 1 + event.operandBytes;
    }
  }
  reading.sequence = events;
  reading.total = reading.samples + reading.sequence + reading.driver;
  return reading;
}


WNDPROC g_listOldProc = nullptr;

LRESULT CALLBACK listProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  if (message == WM_LBUTTONDOWN) {
    const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
    const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
    const LRESULT hit = SendMessageW(hwnd, LB_ITEMFROMPOINT, 0, MAKELPARAM(x, y));
    const int item = static_cast<int>(LOWORD(hit));
    if (HIWORD(hit) == 0 && item >= 0) {
      if (g_app.sidebarTab == 1) {
        // The INSTRUMENTS tab: the selection is a PROGRAM, and the panel resolves it to that instrument's
        // first assigned sample for the waveform. A program with no sample assigned is a real state, so the
        // panel simply says so rather than showing sample 0.
        if (item < static_cast<int>(g_app.instruments.instruments.size())) {
          SendMessageW(hwnd, LB_SETCURSEL, item, 0);
          g_app.instrumentProgram = item;
          g_app.panelSample = firstSampleOfProgram(item);
          buildWaveform();
          if (g_app.window != nullptr) InvalidateRect(g_app.window, nullptr, FALSE);
        }
      } else if (g_app.sidebarTab == 4) {
        // The SAMPLES tab: the selection is a SAMPLE id, which is what the panel and the waveform describe.
        if (item < static_cast<int>(g_app.instruments.samples.size())) {
          SendMessageW(hwnd, LB_SETCURSEL, item, 0);
          g_app.sampleSelected = item;
          g_app.panelSample = item;
          buildWaveform();
          if (g_app.window != nullptr) InvalidateRect(g_app.window, nullptr, FALSE);
        }
      } else if (g_app.sidebarTab == 2) {
        // Tab 3: the channel list is a view of the arrangement, so a click selects that track.
        if (item < static_cast<int>(g_app.seq.tracks.size())) {
          g_app.selectedTrack = item;
          SendMessageW(hwnd, LB_SETCURSEL, item, 0);
          if (g_app.window != nullptr) InvalidateRect(g_app.window, nullptr, FALSE);
        }
      } else if (item < static_cast<int>(g_app.songs.size())) {
        SendMessageW(hwnd, LB_SETCURSEL, item, 0);
        loadSong(item);
        if (g_app.window != nullptr) InvalidateRect(g_app.window, nullptr, FALSE);
      }
    }
  }

  if (g_listOldProc != nullptr) {
    return CallWindowProcW(g_listOldProc, hwnd, message, wParam, lParam);
  }
  return DefWindowProcW(hwnd, message, wParam, lParam);
}

bool startAudio() {
#ifdef AKSEQ_HAS_AUDIO
  if (g_app.player == nullptr) return false;
  if (g_app.output == nullptr) g_app.output = akseq::audio::createAudioOutput();
  if (g_app.output == nullptr) {
    g_app.audioStatus = "silent (no device backend)";
    return false;
  }
  akseq::audio::AudioOutputDesc desc;
  // THE DEVICE IS ASKED FOR THE RATE THE PLAYER RENDERS AT. It used to be left at the struct's default
  // (44100) while the Player was also built with a default (44100), so the two happened to agree; the
  // moment either one moved, the envelopes would have run 8.81% slow with nothing to show for it. One
  // constant, given to both, so they cannot disagree.
  desc.sampleRate = kSampleRate;
  if (!g_app.output->start(desc, &audioRenderThunk, g_app.player.get())) {
    g_app.audioStatus = "silent: " + g_app.output->lastError();
    g_app.audioRunning = false;
    return false;
  }
  g_app.audioRunning = true;
  {
    char status[96];
    std::snprintf(status, sizeof(status), "WASAPI %u Hz stereo", kSampleRate);
    g_app.audioStatus = status;
  }
  return true;
#else
  g_app.audioStatus = "silent (no device backend)";
  return false;
#endif
}

void stopAudio() {
#ifdef AKSEQ_HAS_AUDIO
  // ASKED UNCONDITIONALLY. This used to be guarded on `g_app.audioRunning`, which is the app's BELIEF
  // about the device - and the two can disagree (a failed start, a device lost mid-stream), in which case
  // a device thread was left running with a pointer to a Player the app was about to destroy. stop() is
  // idempotent (it returns at once when there is nothing to stop), so the belief is not worth keeping.
  if (g_app.output != nullptr) g_app.output->stop();
#endif
  g_app.audioRunning = false;
}

// Defined below, next to the pane geometry it belongs to; declared here because loading a song has
// to build the arrangement as well as the piano roll.
void rebuildArrangement(const std::string& title);

bool loadSong(int index) {
  if (index < 0 || index >= static_cast<int>(g_app.songs.size())) return false;
  g_app.loaded = false;
  g_app.loadError.clear();
  g_app.seq = Sequence{};
  g_app.layout = PianoRollLayout{};

  const fs::path& file = g_app.songs[static_cast<std::size_t>(index)];
  auto chain = akseq::psf::loadChain(file);
  if (!chain.ok()) {
    g_app.loadError = std::string("chain: ") + akseq::base::codeName(chain.error.code);
    return false;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    g_app.loadError = "flatten: " + program.error.detail;
    return false;
  }
  auto decoded = akseq::codec::akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    g_app.loadError = std::string("decode: ") + akseq::base::codeName(decoded.error.code) + ": " +
                      decoded.error.detail;
    return false;
  }

  g_app.seq = std::move(decoded.value);
  // The MML document is derived from THIS sequence, so it is stale the moment the song changes.
  invalidateMmlView();
  // The song's own title, if it declares one. Tag TEXT is not UTF-8 by default: the PSF spec says the
  // system code page unless the file carries `utf8=1`, and historical files are Shift-JIS. Reading
  // those bytes as UTF-8 is what produced mojibake, so the decision goes through akseq::text.
  //
  // Measured: all 90 files in the FF7 fixture set have zero bytes >= 0x80 in their tags, so this path
  // is exercised by files the user may obtain later rather than by their current set.
  g_app.songTitle.clear();
  g_app.songTitleRaw.clear();
  g_app.playbackSeconds = 0.0;
  g_app.fadeSeconds = 0.0;
  {
    const auto& tags = chain.value.back().tags;
    if (auto tag = tags.find("title"); tag && !tag->empty()) {
      g_app.songTitleRaw = *tag;
      g_app.songTitle = akseq::text::toUtf8(*tag, akseq::text::tagEncoding(tags.declaresUtf8));
    }
    // The file's own playback window. All 90 songs in the fixture set declare `length` and 80 declare
    // `fade`, and ignoring them played a looping song for ever instead of ending the way the file
    // says. A tag that cannot be parsed is left as "no window" rather than becoming zero seconds,
    // because zero is a meaningful answer and would be a lie.
    if (auto tag = tags.find("length"); tag) {
      if (const auto seconds = akseq::psf::parseTagSeconds(*tag)) g_app.playbackSeconds = *seconds;
    }
    if (auto tag = tags.find("fade"); tag) {
      if (const auto seconds = akseq::psf::parseTagSeconds(*tag)) g_app.fadeSeconds = *seconds;
    }
  }

  PianoRollOptions options;
  options.title = file.filename().string();
  g_app.layout = akseq::view::buildPianoRollLayout(g_app.seq, options);
  // Build the arrangement too, and select an initial region. Without this the upper pane has no rows
  // and the lower pane has no selected track, so both panes come up empty - which is what the first
  // run of the split view looked like.
  g_app.rowSelected.clear();
  g_app.selectedTrack = -1;
  g_app.notationZoom = 0;  // fit the new song's pane on first paint
  rebuildArrangement(file.filename().string());

  // The device is stopped and restarted inside rebuildFromModel, which is the one place a Player is
  // built, and playback is preserved there too. Clearing `playing` here as well would hide from that
  // function whether the song had been playing - which is exactly what it needs to know, and exactly
  // what went wrong the first time this was written.
  if (!g_app.bank) {
    if (auto found = akseq::play::AkaoBank::find(program.value.image)) {
      g_app.bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*found));
    }
  }
  // THE MODEL IS BUILT WHEN THE BANK IS, and only then: `names.json` is loaded by scanSongs and the bank
  // by the line above, so this is the first moment both exist. Rebuilding it anywhere else would throw
  // away every source/GM/kind the user had typed.
  buildInstrumentModel();

  g_app.current = index;
  g_app.sourcePath = file;
  // A new song starts with its own mix: the faders are per track, and carrying one song's settings
  // onto another would silently alter music the user never touched. The same goes for MUTE - and that
  // one is worse than it looks, because a muted channel is not obviously muted: the song simply plays
  // with a part missing, which reads as the song being broken.
  for (int t = 0; t < 64; ++t) {
    g_app.trackGain[t] = -1;
    g_app.trackPan[t] = -1;
  }
  g_app.mutedMask = 0;
  g_app.soloMask = 0;
  g_app.flattened = program.value.image;  // kept for the export's overlay
  g_app.selectedTrack = -1;
  g_app.statusMessage.clear();
  g_app.undo.reset(g_app.seq, g_app.velocities);  // the loaded song is the furthest back undo can go
  g_app.scrollX = 0;
  g_app.scrollY = 0;
  g_app.playTick = 0.0;
  g_app.loaded = true;

  // ONE place builds a Player, and this is it.
  //
  // loadSong used to construct one directly with its own copy of the options, and the two sites
  // drifted: the playback window was added to rebuildFromModel only, so the app honoured the `length`
  // tag after any edit and ignored it on load. A duplicated initialiser does not stay equal to its
  // original, and the symptom was a transport reading 02:34 for a song that declares 4:19.
  rebuildFromModel();
  // THE SONG TAB'S TWO FIELDS ARE SEEDED FROM THE FILE: the title from the tag (the file's own word for
  // the song) and the file name from the file's name, without its extension - that is the name an export
  // would write, so it starts as the name it was read from.
  g_app.songTitleEdit = g_app.songTitle.empty() ? file.filename().string() : g_app.songTitle;
  g_app.songFileEdit = file.stem().string() + ".minipsf";
  g_app.songField = -1;
  g_app.songEntry.clear();
  g_app.driverMenuOpen = -1;
  // The ARAM meter is measured, not guessed, and it is measured HERE because this is the one place the
  // bank and the sequence are both final.
  g_app.aram = readAram();
  g_app.dirty = false;  // a freshly loaded song has no edits to export
  return true;
}

int visibleRollWidth(HWND hwnd) {
  RECT rc{};
  GetClientRect(hwnd, &rc);
  return std::max<int>(static_cast<int>(rc.right) - kSidebarWidth - 24, 100);
}

int visibleRollHeight(HWND hwnd) {
  RECT rc{};
  GetClientRect(hwnd, &rc);
  return std::max<int>(static_cast<int>(rc.bottom) - kHeaderHeight - kTransportHeight, 80);
}

void clampScroll(HWND hwnd) {
  const int maxX = std::max(0, g_app.layout.rollWidth - visibleRollWidth(hwnd));
  const int maxY = std::max(0, g_app.layout.rollHeight - visibleRollHeight(hwnd));
  g_app.scrollX = std::clamp(g_app.scrollX, 0, maxX);
  g_app.scrollY = std::clamp(g_app.scrollY, 0, maxY);
}

// The song list fills the sidebar, and only the PANES are invalidated at animation rate.
//
// Repainting the whole window every frame meant the parent's double-buffered BitBlt painted over the
// list box 60 times a second, which is what made the song list flicker and become unusable. Two
// fixes: WS_CLIPCHILDREN on the main window so the parent's DC excludes its children at all, and
// invalidating only the region that actually changes.
void layoutSidebar(HWND hwnd) {
  if (g_app.list == nullptr) return;
  RECT rc{};
  GetClientRect(hwnd, &rc);
  const int bottom =
      std::max(static_cast<int>(rc.bottom) - kTransportHeight - 8 - kFolderBarHeight, 60);

  if (g_app.sidebarTab == 0) {
    // THE SONGS TAB: the FOLDER BUTTON, NEW SONG and the file list, all in the SIDEBAR COLUMN - and the
    // song's own detail pane then has the whole body.
    //
    // The list and the buttons used to share the body with the detail pane, which left the detail pane
    // half a window wide and the two buttons floating above it. The list belongs in the column with the
    // tabs that choose it; the detail pane is a form, and a form wants sheetWidth.
    ShowWindow(g_app.list, SW_SHOW);
    const int buttonTop = kHeaderHeight + 8;
    g_app.folderRect = RECT{12, buttonTop, 12 + 150, buttonTop + 28};
    g_app.newSongRect = RECT{12 + 156, buttonTop, kSidebarWidth - 12, buttonTop + 28};
    const int listTop = buttonTop + 28 + 10;
    const int listHeight = std::min(std::max(bottom - listTop, 60), 300);
    SetWindowPos(g_app.list, nullptr, 12, listTop, kSidebarWidth - 24, listHeight,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    return;
  }

  // Any other tab: the button is not ours to draw, and an EMPTY-INVERTED rectangle cannot be hit. A
  // {0,0,0,0} one would be, by a click at the origin.
  g_app.folderRect = RECT{0, 0, -1, -1};
  g_app.newSongRect = RECT{0, 0, -1, -1};

  if (g_app.sidebarTab == 1 || g_app.sidebarTab == 4) {
    // ONE COLUMN: THE LIST IN THE SIDEBAR, THE VIEW IN THE BODY.
    //
    // This used to be a two-pane split - the list in the left half of the body and the panel in the right
    // half - which left the waveform in a cramped column and was not what the user asked for. The list
    // belongs in the sidebar with the tabs that choose it, and the instrument view then has the whole body
    // as one column, which is what the waveform needs.
    ShowWindow(g_app.list, SW_SHOW);
    const int listTop = kSidebarTabTop;
    const int listHeight = std::max(bottom - listTop - 8, 80);
    SetWindowPos(g_app.list, nullptr, 12, listTop, kSidebarWidth - 24, listHeight,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    return;
  }

  // SEQUENCER has NO list. The arrangement pane already puts every channel on its own row with its
  // number, name, volume and pan - so a second numbered list of the same tracks in the column was pure
  // duplication, and the user asked for it to go. The tab strip stays, because that is how you leave.
  ShowWindow(g_app.list, SW_HIDE);
}

void invalidatePanes(HWND hwnd) {
  RECT rc{};
  GetClientRect(hwnd, &rc);
  RECT panes{kSidebarWidth, 0, rc.right, rc.bottom};
  InvalidateRect(hwnd, &panes, FALSE);
}

// The UI face. Latin faces carry no CJK glyphs at all (docs/07 §7.5), so the Japanese locale asks
// for a Japanese face rather than leaving GDI's font linking to guess: metrics and rendering differ
// between Yu Gothic, Meiryo and MS Gothic, and a guessed fallback makes layout unpredictable.
const wchar_t* uiFace() {
  return akseq::loc::locale() == akseq::loc::Locale::Japanese ? L"Meiryo UI" : L"Segoe UI";
}

// --- where settings live ----------------------------------------------------------------
//
// %APPDATA% first, because that is where a Windows application's settings belong, with a fallback
// beside the executable. The fallback is not decoration: a portable install has no business writing to
// the user profile, and a confined or read-only environment cannot - and a settings feature that
// silently fails to save is worse than none, because it looks like it worked.
fs::path executableDirectory() {
  wchar_t buffer[MAX_PATH] = {};
  const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
  if (length == 0) return fs::current_path();
  return fs::path(std::wstring(buffer, length)).parent_path();
}

fs::path preferredSettingsPath() {
  // The wide API rather than getenv, so a profile path with non-ASCII characters in it does not
  // depend on the process code page.
  wchar_t appData[MAX_PATH] = {};
  const DWORD length = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
  if (length > 0 && length < MAX_PATH) {
    const fs::path current = fs::path(appData) / "Cetra" / "settings.txt";
    // THE APP WAS CALLED "Akao Sequencer" WHEN THIS PATH WAS CHOSEN, and settings files already exist
    // under that directory. Moving to the new name must not silently discard them: on a machine where
    // the new path does not exist yet and the old one does, the OLD file is the user's settings and is
    // returned so it keeps being read AND written. A fresh install has neither, gets the new path, and
    // never sees the old name. Checked with `exists` on a directory the process owns, so an error here
    // degrades to the new path rather than throwing.
    std::error_code ec;
    if (!fs::exists(current, ec)) {
      const fs::path legacy = fs::path(appData) / "AkaoSequencer" / "settings.txt";
      if (fs::exists(legacy, ec)) return legacy;
    }
    return current;
  }
  return executableDirectory() / "akseq-settings.txt";
}

fs::path fallbackSettingsPath() { return executableDirectory() / "akseq-settings.txt"; }

const char* tagCodePageSettingName() {
  switch (g_tagCodePage) {
    case TagCodePage::ShiftJis:
      return "shift-jis";
    case TagCodePage::Utf8:
      return "utf-8";
    default:
      return "system";
  }
}

void applyTagCodePageSetting(const std::string& name) {
  if (name == "shift-jis") {
    g_tagCodePage = TagCodePage::ShiftJis;
  } else if (name == "utf-8") {
    g_tagCodePage = TagCodePage::Utf8;
  } else {
    g_tagCodePage = TagCodePage::System;
  }
}

// Read the settings, preferring the first path and falling back to the second when the first holds no
// file at all. A file that EXISTS but cannot be read is reported rather than silently replaced.
akseq::config::Settings readStartupSettings(HWND* /*unused*/, fs::path& chosen) {
  chosen = preferredSettingsPath();
  auto loaded = akseq::config::loadSettings(chosen);
  if (loaded.ok()) {
    std::error_code ec;
    if (std::filesystem::exists(chosen, ec)) return loaded.value;
  }
  const fs::path fallback = fallbackSettingsPath();
  auto second = akseq::config::loadSettings(fallback);
  if (second.ok()) {
    std::error_code ec;
    if (std::filesystem::exists(fallback, ec)) {
      chosen = fallback;
      return second.value;
    }
  }
  return akseq::config::Settings{};
}

// Write the settings, falling back to the executable's directory when the preferred path cannot be
// written. Returns the path actually used, so the app can say where its settings went.
fs::path writeSettings(const akseq::config::Settings& settings) {
  const fs::path preferred = preferredSettingsPath();
  if (akseq::config::saveSettings(preferred, settings).ok()) return preferred;
  const fs::path fallback = fallbackSettingsPath();
  if (akseq::config::saveSettings(fallback, settings).ok()) return fallback;
  return {};
}

// Snapshot the live state as settings. Called on exit, which is the one moment the values are final.
akseq::config::Settings currentSettings(HWND hwnd) {
  akseq::config::Settings s;
  s.locale = akseq::loc::localeName(akseq::loc::locale());
  s.tagCodePage = tagCodePageSettingName();
  s.songFolder = g_app.folder.string();
  s.lastSong = g_app.current;
  s.notationZoom = g_app.notationZoom;
  s.arrangementZoom = g_app.arrangementZoom;
  if (g_app.player) s.loop = g_app.player->looping();
  s.reverbWet = g_app.reverbWet;
  s.driver = g_app.driverId;

  // The NORMAL placement, not the current rectangle: saving a maximized window's rect would restore
  // it maximized-sized but un-maximized, which is how a window ends up larger than the screen.
  WINDOWPLACEMENT placement{};
  placement.length = sizeof(placement);
  if (GetWindowPlacement(hwnd, &placement)) {
    s.windowMaximized = placement.showCmd == SW_SHOWMAXIMIZED;
    const RECT& r = placement.rcNormalPosition;
    s.windowX = r.left;
    s.windowY = r.top;
    s.windowW = r.right - r.left;
    s.windowH = r.bottom - r.top;
  }

  // The divider as a percentage, so it means the same musical position in a different window size.
  RECT rc{};
  if (GetClientRect(hwnd, &rc)) {
    const int top = kHeaderHeight;
    const int bottom = static_cast<int>(rc.bottom) - kTransportHeight;
    if (bottom > top) {
      s.dividerPercent = std::clamp((g_app.dividerY - top) * 100 / (bottom - top),
                                    akseq::config::kMinDividerPercent,
                                    akseq::config::kMaxDividerPercent);
    }
  }
  return s;
}

// A native folder picker.
//
// The app could only be pointed at a collection by a command-line argument, and settings could
// remember a folder but nothing could CHANGE one - so a user with their music somewhere else had no
// way in. That is the difference between a demo and something someone can actually open.
std::optional<fs::path> pickFolder(HWND owner) {
  IFileOpenDialog* dialog = nullptr;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&dialog)))) {
    return std::nullopt;
  }
  std::optional<fs::path> chosen;
  DWORD options = 0;
  if (SUCCEEDED(dialog->GetOptions(&options))) {
    // FOS_FORCEFILESYSTEM so the result is a real path rather than a virtual shell item: a library
    // view or a search result has no directory to scan.
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
  }
  if (SUCCEEDED(dialog->Show(owner))) {
    IShellItem* item = nullptr;
    if (SUCCEEDED(dialog->GetResult(&item))) {
      PWSTR path = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        chosen = fs::path(path);
        CoTaskMemFree(path);
      }
      item->Release();
    }
  }
  dialog->Release();
  return chosen;
}

void showStatus(std::string text) { g_app.statusMessage = std::move(text); }

// A scrollbar: a track with a thumb whose length is the visible fraction and whose position is the
// scroll fraction. Drawn rather than delegated because there are two independent scroll areas.
// Returns the thumb rectangle so the caller can store it for hit-testing — the same discipline as
// the buttons: what is drawn is what is clicked.
RECT drawScrollBar(HDC target, const RECT& track, int viewport, int content, int offset,
                   bool horizontal) {
  HBRUSH tb = CreateSolidBrush(RGB(26, 29, 37));
  FillRect(target, &track, tb);
  DeleteObject(tb);

  const int span = horizontal ? (track.right - track.left) : (track.bottom - track.top);
  if (content <= viewport || span <= 0) {
    RECT thumb = track;
    return thumb;  // nothing to scroll: the thumb fills the track and drags do nothing
  }
  int thumbLength = static_cast<int>(static_cast<long long>(span) * viewport / content);
  if (thumbLength < 24) thumbLength = 24;
  if (thumbLength > span) thumbLength = span;
  const int maxOffset = content - viewport;
  const int travel = span - thumbLength;
  const int pos = maxOffset > 0 ? static_cast<int>(static_cast<long long>(travel) * offset / maxOffset)
                                : 0;

  RECT thumb{};
  if (horizontal) {
    thumb = RECT{track.left + pos, track.top + 2, track.left + pos + thumbLength, track.bottom - 2};
  } else {
    thumb = RECT{track.left + 2, track.top + pos, track.right - 2, track.top + pos + thumbLength};
  }
  HBRUSH hb = CreateSolidBrush(RGB(84, 94, 116));
  FillRect(target, &thumb, hb);
  DeleteObject(hb);
  return thumb;
}

// Pointer position -> scroll offset, with the thumb centred under the cursor. Used for both
// click-to-jump and dragging, so the two cannot disagree about where a given pixel scrolls to.
int scrollFromPointer(int pointer, int trackStart, int trackSpan, int viewport, int content) {
  if (content <= viewport || trackSpan <= 0) return 0;
  int thumbLength = static_cast<int>(static_cast<long long>(trackSpan) * viewport / content);
  if (thumbLength < 24) thumbLength = 24;
  if (thumbLength > trackSpan) thumbLength = trackSpan;
  const int travel = trackSpan - thumbLength;
  const int maxOffset = content - viewport;
  const int pos = std::clamp(pointer - trackStart - thumbLength / 2, 0, travel);
  return travel > 0 ? static_cast<int>(static_cast<long long>(pos) * maxOffset / travel) : 0;
}

// --- two-pane geometry (docs/09) ---------------------------------------------------------
//
// One function computes the panes, and both drawing and hit-testing call it. That is deliberate:
// the divider, the row rectangles and the click handlers must agree to the pixel, and the way that
// goes wrong is by computing the split twice with slightly different arithmetic.
constexpr int kScrollBarThickness = 11;
constexpr int kDividerHeight = 6;
constexpr int kMinPaneHeight = 90;
constexpr int kArrangementRulerHeight = 22;
// The notation pane's own seek ruler. Clicking or dragging in it moves the playhead, which is what
// "the indicator line should be clickable to change position" needs in order to be discoverable
// rather than a puzzle about which pixels count.
constexpr int kNotationRulerHeight = 16;
// THE EFFECT RACK'S BAND, at the foot of the notation pane and above its horizontal scrollbar.
//
// It is declared here because TWO places have to agree about it: the rack is painted at the very end (so
// nothing paints over it), and the effect-lane stack is painted inside the pane earlier - so unless the
// lane stack RESERVES this band, the rack covers the bottom lane. The first build did exactly that: the
// "Volume" lane's label was half hidden behind the strip and the scrollbar's top edge was painted over.
constexpr int kRackStripHeight = 17;
constexpr int kRackStripGap = 3;

struct Panes {
  RECT arrangement;
  RECT divider;
  RECT notation;
};

Panes paneRects(HWND hwnd) {
  RECT rc{};
  GetClientRect(hwnd, &rc);
  const int top = kHeaderHeight;
  const int bottom = rc.bottom - kTransportHeight;

  int split = g_app.dividerY;
  if (split == 0) split = top + (bottom - top) * g_app.dividerPercent / 100;
  const int low = top + kMinPaneHeight;
  const int high = bottom - kDividerHeight - kMinPaneHeight;
  if (high > low) split = std::clamp(split, low, high);
  g_app.dividerY = split;  // write back, so dragging cannot push the split out of range

  Panes panes;
  panes.arrangement = RECT{kSidebarWidth, top, rc.right, split};
  panes.divider = RECT{kSidebarWidth, split, rc.right, split + kDividerHeight};
  panes.notation = RECT{kSidebarWidth, split + kDividerHeight, rc.right, bottom};
  // Cached so the click handlers and the note helpers use exactly the rectangles that were drawn.
  g_app.arrangementPane = panes.arrangement;
  g_app.notationPane = panes.notation;
  return panes;
}

// Rebuild the arrangement layout and keep the row selection sane. Selection is by track index, so a
// rebuilt layout cannot invalidate it; only a different song can, and that clears it.
void rebuildArrangement(const std::string& title) {
  akseq::view::SongLayoutOptions options;
  options.blockWidth = std::max(320, 1400);
  // Wider than the 92 the channel number alone needed, because the row label now carries the
  // instrument's NAME from the user's names.json as well. The mixer bars keep to the right of the
  // name, so the column is number, name, volume, pan - left to right, in the order they are read.
  options.labelWidth = 240;
  g_app.songLayout = akseq::view::buildSongLayout(g_app.seq, options);
  // Modulation spans come from the same model the layout did, in the same place, so an edit that moves
  // a 0xB4 moves its badge with it rather than leaving a stale marker behind.
  g_app.modulation = akseq::edit::modulationSpans(g_app.seq);
  // The counted loop regions, from the same model and in the same place: an edit that moves a 0xC8
  // moves its block, and neither can go stale against the other.
  g_app.loopRegions = akseq::edit::loopRegions(g_app.seq);
  g_app.slurSpans = akseq::edit::slurSpans(g_app.seq);
  // Through the ONE function that replaces the lanes, so the handle rectangles the press path indexes
  // are voided with the model they were drawn from. An assignment here instead of a call is exactly the
  // second writer this project keeps finding: the two agree until somebody edits one of them.
  refreshEffectLanes();
  if (g_app.rowSelected.size() != g_app.seq.tracks.size()) {
    g_app.rowSelected.assign(g_app.seq.tracks.size(), false);
    // Open on the first track that actually has notes: opening on an empty channel would make the
    // lower pane look broken on a song whose first track is silent.
    for (std::size_t i = 0; i < g_app.seq.tracks.size(); ++i) {
      if (!g_app.seq.tracks[i].events.empty()) {
        g_app.rowSelected[i] = true;
        g_app.selectedTrack = static_cast<int>(i);
        break;
      }
    }
  }
  (void)title;
}

std::size_t selectedTrackCount() {
  std::size_t n = 0;
  for (bool on : g_app.rowSelected) {
    if (on) ++n;
  }
  return n;
}

bool isTrackSelected(std::size_t track) {
  return track < g_app.rowSelected.size() && g_app.rowSelected[track];
}

// Where a track row is drawn, and which row a client y is in — the two directions of ONE mapping,
// in one place. The classic failure of a list like this is a click selecting a different row than
// the one drawn under it, and the way that happens is by deriving the arithmetic twice.
int arrangementRowScreenY(const akseq::view::TrackRow& row) {
  return g_app.arrangementPane.top + kArrangementRulerHeight +
         (row.y - g_app.songLayout.rulerHeight) - g_app.arrangementScrollY;
}

int arrangementRowAt(int clientY) {
  const int layoutY =
      clientY - g_app.arrangementPane.top - kArrangementRulerHeight +
      g_app.arrangementScrollY + g_app.songLayout.rulerHeight;
  return akseq::view::trackRowAt(g_app.songLayout, layoutY);
}

// The INVERSE of noteScreenX: which tick is at this x in the notation pane. Written next to its
// partner and derived from it, because a seek that lands somewhere other than where the user clicked
// is exactly the bug that comes from doing this arithmetic twice.
int tickAtNotationX(int x) {
  const int zoom = g_app.notationZoom > 0 ? g_app.notationZoom : 100;
  const int base = g_app.notationPane.left + 12 + kAxisWidth;
  const int scaled = x - base + (g_app.layout.marginLeft * zoom / 100) + g_app.scrollX;
  const int layoutX = scaled * 100 / zoom;
  const double ticksToPixels =
      g_app.layout.lastTick > 0
          ? static_cast<double>(g_app.layout.rollWidth) / static_cast<double>(g_app.layout.lastTick)
          : 0.0;
  if (ticksToPixels <= 0.0) return 0;
  const int tick =
      static_cast<int>((static_cast<double>(layoutX - g_app.layout.marginLeft)) / ticksToPixels);
  return std::max(tick, 0);
}

// The arrangement pane's inverse: where a client x falls in ticks.
//
// The forward mapping, `arrX`, lives inside the arrangement draw function as a lambda and cannot be
// reached from a click handler, so the arithmetic is derived a second time from the same inputs -
// labelWidth, arrangementZoom, arrangementScrollX, blockWidth. That is the same discipline the note
// helpers use, and it exists because drawing and hit-testing disagreeing is this project's most
// reliable source of "the control is there but does nothing".
//
// `arrX` takes a BLOCK-space x, which is what the modulation badges pass as `tick / lastTick *
// blockWidth`; the inverse therefore divides by blockWidth and multiplies by lastTick.
int tickAtArrangementX(int x) {
  const RECT arr = g_app.arrangementPane;
  const int blockLeft = arr.left + g_app.songLayout.labelWidth + 6;
  const int avail = std::max(static_cast<int>(arr.right - blockLeft - 10), 40);
  const int blockW = std::max(g_app.songLayout.blockWidth, 1);
  const double scale = (static_cast<double>(avail) * g_app.arrangementZoom / 100.0) / blockW;
  if (scale <= 0.0) return 0;
  const double blockX = (static_cast<double>(x - blockLeft) + g_app.arrangementScrollX) / scale;
  if (blockX <= 0.0) return 0;
  const double tick =
      blockX / blockW * std::max(static_cast<double>(g_app.layout.lastTick), 0.0);
  return std::max(static_cast<int>(tick), 0);
}

// Rebuild everything that depends on the model. Split from the undo bookkeeping so undoing can
// reuse it without recording a new history entry (which would make undo itself undoable, forever).
void rebuildFromModel() {
  // THE MML VIEW IS DERIVED FROM THE MODEL, so it dies with the model. Invalidated here rather than
  // from a size signature on the sequence: a same-length edit - a pitch, a volume - changes the text
  // without changing a single count.
  invalidateMmlView();
  // Keep the audio device alive across a rebuild.
  //
  // Replacing the Player means stopping the device first, because its render callback holds a pointer
  // to the Player. It was stopped and NEVER STARTED AGAIN - so the first song opened had sound and
  // every song after it was silent. Pressing Space still advanced the playhead, because the
  // no-device fallback advances the real Player without producing output, so the song looked loaded
  // and simply made no noise. That is exactly the report "only 101 The Prelude plays".
  //
  // Every edit had the same fault, because this is the one place a Player is built.
  //
  // Playback is also PRESERVED across the rebuild, from the same position. Stopping the music when
  // the user edits a note or picks another song is the other half of "it did not load": the app went
  // quiet, and quiet is what a failed load sounds like.
  const bool wasRunning = g_app.audioRunning;
  const bool wasPlaying = g_app.playing;
  const double resumeTick = g_app.playTick;
  // THE PLAYER THE DEVICE WAS POINTED AT OUTLIVES THE DEVICE POINTER.
  //
  // `stopAudio()` removes the render callback before it waits (see WasapiOutput::stop), so nothing can
  // reach `retired` once it has returned. Holding it until the END of this function is the second half of
  // that guarantee, and it is what the AddressSanitizer report proved was missing: the device thread was
  // inside Player::render writing to a Player that the assignment below had just freed. Two mechanisms,
  // because "the callback is cleared first" and "the object is not freed yet" are both one edit away from
  // being wrong and neither is visible in a stack trace that has already lost the race.
  std::unique_ptr<akseq::play::Player> retired = std::move(g_app.player);
  stopAudio();
  g_app.playing = false;
  akseq::play::PlayerOptions playOptions;
  // THE PLAYER RENDERS AT THE RATE THE DEVICE DELIVERS. This was left at PlayerOptions' default while
  // the device was also defaulted, so they agreed by accident; the chip clocks its envelope and noise
  // against this number, so a mismatch is an 8.81% error in every envelope segment rather than a
  // detune. One constant, given to both, in the two places that must agree.
  playOptions.sampleRate = kSampleRate;
  playOptions.bank = g_app.bank;
  // The drum kits (0xEC) live in the sequence overlay, not the sample bank, so the player needs the
  // image it was decoded from as well.
  playOptions.image = g_app.flattened;
  // The playback window the file declares, so the song ends the way its own tags say it should.
  playOptions.playbackSeconds = g_app.playbackSeconds;
  playOptions.fadeSeconds = g_app.fadeSeconds;
  // The user's reverb level, which is a setting because the correct absolute value is an inference.
  playOptions.reverbWetPercent = g_app.reverbWet;
  g_app.player = std::make_unique<akseq::play::Player>(playbackSequence(), playOptions);
  g_app.bankName = g_app.player->bankName();
  // Mute and solo are per-song state on the Player, not construction options, so they have to be
  // reapplied to a Player that was just rebuilt - otherwise editing a note would unmute everything.
  // The mixer is the same.
  applyMute();
  applyMixer();
  g_app.scratch.assign(4096, 0);
  PianoRollOptions options;
  options.title = g_app.sourcePath.filename().string();
  g_app.layout = akseq::view::buildPianoRollLayout(g_app.seq, options);
  rebuildArrangement(g_app.sourcePath.filename().string());
  // Put the device back, pointed at the new Player, and put the playhead back where it was if the
  // song was playing. Without this the app plays exactly one song per launch and is silent for every
  // other one, which reads as the song failing to load.
  if (wasPlaying) {
    g_app.player->seekToTick(static_cast<std::int32_t>(resumeTick));
    g_app.playing = true;
    startAudio();
    if (g_app.window != nullptr) SetTimer(g_app.window, kPlayTimer, kPlayTimerMs, nullptr);
  } else if (wasRunning) {
    startAudio();
  }
  // The retired Player is released HERE, explicitly, after the device has been re-pointed at the new one
  // and restarted - see the comment where it is taken. Explicit rather than "at the end of the scope" so
  // that the point of release is a statement someone reading this function can see.
  retired.reset();
  g_app.dirty = true;
}

void applyModelChange(const char* label) {
  // `dirty` is set by rebuildFromModel, which this calls - so there is deliberately NO assignment
  // here. One was added here once, on the belief that this path left the song unmarked; it did not,
  // and the duplicate is exactly the mistake this round was hunting for. See docs/11 11.13.
  rebuildFromModel();
  g_app.undo.commit(g_app.seq, label, g_app.velocities);
}

bool setLoopCountOnModel(const akseq::edit::LoopRegion& region, int count) {
  if (!akseq::edit::setLoopCount(g_app.seq, region, count)) return false;
  applyModelChange("loop count");
  return true;
}

// A length-changing edit: a note inserted or removed moves every byte after it, so the shifts that
// describe those moves are committed WITH the state. Keeping them out would let undo restore a
// sequence while leaving the current shifts in place, and the next export would read preserved bytes
// from wherever the shift left that address - a silent corruption of exactly the bytes nobody models.
void applyLengthChangingEdit(const char* label, const std::vector<akseq::edit::Shift>& added) {
  std::vector<akseq::edit::Shift> all = g_app.undo.shifts();
  all.insert(all.end(), added.begin(), added.end());
  rebuildFromModel();
  g_app.undo.commit(g_app.seq, std::move(all), label, g_app.velocities);
}

// --- the effect rack's actions ---------------------------------------------------------------------
//
// The rack is the transport's list of the effects a track can have, with each row able to ADD one, STOP
// one, or switch one off for the view. ADD and STOP are EVENT EDITS - the format's own on/off opcodes
// written at the playhead - so they round-trip through the export and appear in the lanes; the view
// switch is deliberately NOT an edit, because "I do not want to hear this right now" is a different
// statement from "change the music", and conflating them would make an audition destroy a song.
//
// Where the format has no off event at all (a volume or a pan is an absolute level, not a switch), the
// row says so instead of inventing one. That is the same honesty the velocity lane's label carries.

// Where an event inserted "at the playhead" goes: immediately before the first event at or after the
// playhead's tick, so it is in force from there. The end of the track when nothing follows - a control
// event carries no timing of its own, so it takes the tick of whatever it precedes.
[[nodiscard]] std::size_t eventIndexAtTick(std::size_t track, double tick) {
  if (track >= g_app.seq.tracks.size()) return 0;
  const auto& events = g_app.seq.tracks[track].events;
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].tick >= static_cast<std::int32_t>(tick)) return i;
  }
  return events.size();
}

bool rackWriteEffectEvents(akseq::edit::EffectKind kind, bool on) {
  const int track = std::max(g_app.selectedTrack, 0);
  if (track >= static_cast<int>(g_app.seq.tracks.size())) {
    showStatus("select a channel first");
    return false;
  }
  // SampleOffset is 0xF2, and 0xF2 IS a program change: its operand is the articulation. The rack has
  // to name the program the track is already on, or "start at the loop point" silently becomes "switch
  // this track to articulation 0" - which is what it wrote while the operand was a literal zero.
  const int program = akseq::edit::programInForce(
      g_app.seq, static_cast<std::uint8_t>(track), static_cast<std::int32_t>(g_app.playTick));
  const std::vector<akseq::edit::EffectEvent> events =
      on ? akseq::edit::effectOnEvents(kind, program) : akseq::edit::effectOffEvents(kind, program);
  if (events.empty()) {
    showStatus(on ? "this effect cannot be added here: the format has no single event that adds it"
                  : "this effect has no off event - an absolute level is not a switch");
    return false;
  }
  std::vector<akseq::edit::Shift> shifts;
  std::size_t index = eventIndexAtTick(static_cast<std::size_t>(track), g_app.playTick);
  for (const auto& event : events) {
    const std::span<const std::uint8_t> operands(event.operands, event.count);
    // Through the ONE insert primitive, so the shift bookkeeping (which the export reads to move the
    // preserved bytes with the sequence) is done in one place.
    auto inserted = akseq::edit::insertControlEventBytes(
        g_app.seq, static_cast<std::size_t>(track), index, event.opcode, operands, event.mnemonic,
        &shifts);
    if (!inserted.ok()) {
      showStatus(std::string("the effect was not written: ") + inserted.error.detail);
      return false;
    }
    ++index;  // keep the listed order: 0xBC before 0xBD, 0xC2 before 0xEA
  }
  applyLengthChangingEdit(on ? "add an effect" : "stop an effect", shifts);
  return true;
}

// The reverb's SETTINGS for a track, read from the events rather than tracked anywhere: the depth the
// last 0xEA/0xEB left in force, and whether the last 0xC2/0xC3 left the effect on. The badge and the
// reverb lane are then two views of one number, which is the property this project keeps having to
// re-learn.
[[nodiscard]] int reverbDepthOfTrack(int track) {
  if (track < 0 || static_cast<std::size_t>(track) >= g_app.seq.tracks.size()) return 0;
  int depth = 0;
  for (const auto& e : g_app.seq.tracks[static_cast<std::size_t>(track)].events) {
    if (e.opcode == 0xEA) {
      depth = static_cast<int>(e.raw[0]) | (static_cast<int>(e.raw[1]) << 8);
    } else if (e.opcode == 0xEB) {
      depth = static_cast<int>(e.raw[1]) | (static_cast<int>(e.raw[2]) << 8);
    } else if (e.opcode == 0xC3) {
      depth = 0;
    }
  }
  return depth;
}

[[nodiscard]] bool reverbOnOfTrack(int track) {
  if (track < 0 || static_cast<std::size_t>(track) >= g_app.seq.tracks.size()) return false;
  bool on = false;
  for (const auto& e : g_app.seq.tracks[static_cast<std::size_t>(track)].events) {
    if (e.opcode == 0xC2) on = true;
    if (e.opcode == 0xC3) on = false;
  }
  return on;
}

// --- the instrument tab's editable ADSR fields ----------------------------------------------------
//
// The eight raw fields an articulation carries, and the range each one can take. The ranges are the SPU
// register's own bit widths from akseq/chip/spu_adsr.h: attack 5-bit shift + 2-bit step packed into a
// rate byte (0..127), decay a 4-bit shift (0..15), sustain level 4 bits (0..15), sustain shift 5 bits,
// release 5 bits (0..31), and the three MODE bytes are the one-bit exponential/direction flags.
//
// These are the numbers the reference implementation composes the 32-bit register from, so editing one
// here is editing what the envelope generator is given - not a picture of it.
struct AdsrFieldInfo {
  const char* label;
  int maxValue;
};
constexpr AdsrFieldInfo kAdsrFields[8] = {
    {"A", 127},  // attack rate
    {"D", 15},   // decay rate
    {"S", 15},   // sustain level
    {"s", 127},  // sustain rate
    {"R", 31},   // release rate
    {"a", 1},    // attack mode
    {"u", 1},    // sustain mode
    {"r", 1},    // release mode
};
// The four a musician reaches for, and where they live in the array above.
constexpr int kAdsrShown[4] = {0, 1, 2, 4};

// WRITE ONE FIELD, and make it audible.
//
// The bank is held as `shared_ptr<const AkaoBank>` everywhere it is read - the Player included - so an
// edit makes a NEW image rather than mutating one that is being read. The Player holds the previous
// image, which is why rebuilding is what turns the edit into sound; `rebuildFromModel` preserves the
// playback position across that, so auditioning a decay does not restart the song.
//
// `dirty` is restored, not set: an articulation's envelope is the BANK's data, not this song's, so
// editing it must not arm the PSF export with an unedited song.
void applyAdsrEdit(int fieldIndex, int value) {
  if (!g_app.bank || g_app.bank->articulations.empty()) {
    showStatus("no instrument bank is loaded");
    return;
  }
  if (fieldIndex < 0 || fieldIndex >= 8) return;
  // The ADSR belongs to the SAMPLE the panel resolved, so an edit on the Instruments tab changes the
  // envelope of that instrument's first assigned sample rather than of whatever index happened to be
  // selected in another tab - which is a number about a different thing.
  const int selected = std::clamp(g_app.panelSample, 0,
                                  static_cast<int>(g_app.bank->articulationCount()) - 1);
  const int clamped = std::clamp(value, 0, kAdsrFields[fieldIndex].maxValue);
  auto edited = std::make_shared<akseq::play::AkaoBank>(*g_app.bank);
  auto& art = edited->articulations[static_cast<std::size_t>(selected)];
  if (art.adsrFields[fieldIndex] == static_cast<std::uint8_t>(clamped)) return;
  art.adsrFields[fieldIndex] = static_cast<std::uint8_t>(clamped);
  // The composed register is regenerated from the fields in the one place that owns that arithmetic, so
  // the byte the editor shows and the envelope the voice gets cannot describe different envelopes.
  art.adsr = akseq::play::adsrFromFields(art.adsrFields.data());
  g_app.bank = edited;
  // THE GRAPH MOVES WITH THE KNOB. This is the whole point of drawing the chip's own arithmetic: an
  // envelope picture that only changes when the SELECTED SAMPLE changes is a picture of the wrong thing,
  // and the user reported exactly that. Rebuilt here, after the bank is replaced, from the same
  // `adsrFromFields` the voice is given.
  buildEnvelopeCurve();
  const bool wasDirty = g_app.dirty;
  rebuildFromModel();
  g_app.dirty = wasDirty;
  char buffer[192];
  std::snprintf(buffer, sizeof(buffer), "%d: %s = %d (of %d) - the envelope is live now",
                selected, kAdsrFields[fieldIndex].label, clamped,
                kAdsrFields[fieldIndex].maxValue);
  showStatus(buffer);
}

// ONE CLICK ON A ROW. Add / stop / view-off, decided by what the model says is in force - so the same
// row cannot mean two things depending on what the user last did.
void rackActivateRow(int row) {
  if (row < 0 || row >= g_app.rackRowCount) return;
  const auto kind = static_cast<akseq::edit::EffectKind>(g_app.rackRowKind[row]);
  const int kindIndex = static_cast<int>(kind);
  // A row that is switched off IN THE VIEW switches back on first: otherwise the next click would stop an
  // effect that is already hidden and the row could only ever move one way.
  if (g_app.rackViewOff[kindIndex]) {
    g_app.rackViewOff[kindIndex] = false;
    if (kind == akseq::edit::EffectKind::ReverbDepth) {
      g_app.reverbBypassed = false;
      applyReverbBypass();
    }
    showStatus(std::string(akseq::edit::effectKindName(kind)) + " shown again");
    return;
  }
  const auto rows = akseq::edit::effectRack(
      g_app.seq, static_cast<std::uint8_t>(std::max(g_app.selectedTrack, 0)), &g_app.velocities);
  bool inUse = false;
  bool on = false;
  for (const auto& entry : rows) {
    if (entry.kind == kind) {
      inUse = entry.inUse;
      on = entry.on;
    }
  }
  if (kind == akseq::edit::EffectKind::Velocity) {
    showStatus("velocity is Cetra's own, not AKAO's: drag a note in the velocity lane to set one");
    return;
  }
  if (!inUse || !on) {
    if (rackWriteEffectEvents(kind, true)) {
      showStatus(std::string("added ") + akseq::edit::effectKindName(kind) + " at the playhead");
    }
    return;
  }
  // In force. STOP it where the format has an off event; otherwise this becomes a VIEW switch, and says
  // so rather than pretending to have edited the music.
  if (!akseq::edit::effectOffEvents(kind).empty()) {
    if (rackWriteEffectEvents(kind, false)) {
      showStatus(std::string("stopped ") + akseq::edit::effectKindName(kind) + " at the playhead");
    }
    return;
  }
  bool& off = g_app.rackViewOff[kindIndex];
  off = !off;
  if (kind == akseq::edit::EffectKind::ReverbDepth) {
    // Reverb has a real bypass in the Player, so the view switch is also audible - which is what makes it
    // a control rather than a shade.
    g_app.reverbBypassed = off;
    applyReverbBypass();
  }
  showStatus(off ? std::string(akseq::edit::effectKindName(kind)) +
                       " hidden in the view (the events are untouched)"
                 : std::string(akseq::edit::effectKindName(kind)) + " shown again");
}

// Insert or remove a note at the selection.
//
// Both go through the subdivide/merge operations in akseq::edit, so neither retimes the track. The
// key is taken from the selected note rather than asked for, which makes "duplicate this note's
// pitch next to it" one keystroke; [ and ] already move pitch.
void editNoteAtSelection(bool insert) {
  if (!g_app.loaded || g_app.selectedTrack < 0 || g_app.selectedEvent < 0) {
    showStatus(akseq::loc::tr("status.note.clickfirst"));
    return;
  }
  const auto track = static_cast<std::size_t>(g_app.selectedTrack);
  const auto event = static_cast<std::size_t>(g_app.selectedEvent);
  if (event >= g_app.seq.tracks[track].events.size()) return;

  if (insert) {
    const auto& at = g_app.seq.tracks[track].events[event];
    const int key = at.key >= 0 ? at.key : 0;
    // Split the SELECTED note, not the one before it. Taking the time from the previous event only
    // works when that event happens to be a note - and in a real track it is often a volume, pan or
    // octave change, so "insert a note here" would mostly refuse. Halving the note the user pointed
    // at is both the operation they meant and one that can almost always be done.
    if (event + 1 > g_app.seq.tracks[track].events.size()) {
      showStatus(akseq::loc::tr("status.insert.nothing"));
      return;
    }
    std::vector<akseq::edit::Shift> added;
    auto result = akseq::edit::insertNote(g_app.seq, track, event + 1, key, &added);
    if (!result.ok()) {
      showStatus(akseq::loc::tr("status.insert.refused", {{"detail", result.error.detail}}));
      return;
    }
    applyLengthChangingEdit("insert note", added);
    char buffer[224];
    std::snprintf(buffer, sizeof(buffer),
                  "inserted key %d at tick %d: split the selected note's %d ticks into %d + %d",
                  key, g_app.seq.tracks[track].events[event + 1].tick,
                  result.value.predecessorTicksBefore, result.value.predecessorTicksAfter,
                  result.value.insertedTicks);
    showStatus(buffer);
    g_app.selectedEvent = static_cast<int>(event) + 1;  // the new note is the selection now
    return;
  }

  std::vector<akseq::edit::Shift> added;
  auto result = akseq::edit::deleteNote(g_app.seq, track, event, &added);
  if (!result.ok()) {
    showStatus(akseq::loc::tr("status.delete.refused", {{"detail", result.error.detail}}));
    return;
  }
  applyLengthChangingEdit("delete note", added);
  char buffer[192];
  std::snprintf(buffer, sizeof(buffer),
                "removed the note at tick %d: its %d ticks went to the note before it (%d -> %d)",
                result.value.predecessorTicksBefore, result.value.insertedTicks,
                result.value.predecessorTicksBefore, result.value.predecessorTicksAfter);
  showStatus(buffer);
  g_app.selectedEvent = -1;
}

// Point the app at a different collection.
//
// The chosen folder is saved immediately rather than at exit: it is the kind of choice a user makes
// once and expects to stick, and losing it to a crash would be worse than losing an edit, which is at
// least visible on screen.
// ONE list box, three tabs, and one place that fills it.
//
// Every path that changes the tab comes through here, and nothing else calls LB_ADDSTRING. That is
// what keeps the strip, the selection and the click handling from drifting apart - the failure this
// project has hit most often is a control that is drawn in one place and tested for in another.
//
// The tab NUMBER and the content are deliberately in the same function: a tab that exists in the strip
// but has no content is invisible, and content with no tab is unreachable.
// Declared here, defined beside the live refresh below: one statement of what a channel row says, used
// by the initial fill AND by the per-tick refresh.
[[nodiscard]] std::string channelListLabel(std::size_t t);

void refreshSidebarList() {
  if (g_app.list == nullptr) return;
  SendMessageW(g_app.list, LB_RESETCONTENT, 0, 0);

  if (g_app.sidebarTab == 1) {
    // THE INSTRUMENTS. Every PROGRAM the AKAO format can select, under the INSTRUMENT's own name - which
    // is the change docs/12 exists for: this list used to be the bank's articulations with the SAMPLE
    // names on them, and the thing a ProgramChange selects had no name anywhere.
    //
    // All 128, not just the bank's 93: a sequence may select any program, and the model's own comment says
    // why an absent record is indistinguishable from a silent one.
    for (std::size_t i = 0; i < g_app.instruments.instruments.size(); ++i) {
      const auto& instrument = g_app.instruments.instruments[i];
      const std::string name = instrument.name.empty()
                                   ? g_app.instruments.labelForProgram(instrument.program)
                                   : instrument.name;
      char text[192];
      std::snprintf(text, sizeof(text), "%3d  %s%s", instrument.program, name.c_str(),
                    instrument.kind == akseq::config::InstrumentKind::Drum ? "  [drum]" : "");
      const std::wstring wide = toWide(text);
      SendMessageW(g_app.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wide.c_str()));
    }
    g_app.instrumentProgram =
        std::clamp(g_app.instrumentProgram, 0, std::max(static_cast<int>(g_app.instruments.instruments.size()) - 1, 0));
    SendMessageW(g_app.list, LB_SETCURSEL, g_app.instrumentProgram, 0);
    return;
  }

  if (g_app.sidebarTab == 4) {
    // THE SAMPLES: the bank's articulations, which is where the names from names.json now live - "all the
    // instrument names we're using will need to be moved to the samples tab".
    for (std::size_t i = 0; i < g_app.instruments.samples.size(); ++i) {
      const auto& sample = g_app.instruments.samples[i];
      char text[192];
      std::snprintf(text, sizeof(text), "%3d  %s  %u..%u", sample.id,
                    g_app.instruments.labelForSample(sample.id).c_str(),
                    static_cast<unsigned>(sample.spuStart), static_cast<unsigned>(sample.spuLoop));
      const std::wstring wide = toWide(text);
      SendMessageW(g_app.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wide.c_str()));
    }
    g_app.sampleSelected = std::clamp(
        g_app.sampleSelected, 0, std::max(static_cast<int>(g_app.instruments.samples.size()) - 1, 0));
    SendMessageW(g_app.list, LB_SETCURSEL, g_app.sampleSelected, 0);
    return;
  }

  if (g_app.sidebarTab == 2) {
    // The song's own channels: what each one is, and its mute state. The arrangement pane already shows
    // these horizontally against time; this is the same information as a plain list, which is what the
    // left column is for.
    //
    // The label comes from channelListLabel, which the live refresh uses too: one statement of what a row
    // says, so a patch change cannot make the list and the arrangement disagree.
    g_app.listSoundingPrograms.assign(g_app.seq.tracks.size(), -1);
    g_app.listMuted.assign(g_app.seq.tracks.size(), false);
    for (std::size_t t = 0; t < g_app.seq.tracks.size(); ++t) {
      const std::wstring wide = toWide(channelListLabel(t));
      SendMessageW(g_app.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wide.c_str()));
      if (g_app.player != nullptr) {
        g_app.listSoundingPrograms[t] = g_app.player->soundingProgramOfTrack(t);
        g_app.listMuted[t] = g_app.player->isTrackMuted(t);
      }
    }
    if (g_app.selectedTrack >= 0 &&
        g_app.selectedTrack < static_cast<int>(g_app.seq.tracks.size())) {
      SendMessageW(g_app.list, LB_SETCURSEL, g_app.selectedTrack, 0);
    }
    return;
  }
  g_app.listSoundingPrograms.clear();
  g_app.listMuted.clear();

  for (const fs::path& song : g_app.songs) {
    const std::wstring name = toWide(song.filename().string());
    SendMessageW(g_app.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
  }
  if (g_app.current >= 0 && g_app.current < static_cast<int>(g_app.songs.size())) {
    SendMessageW(g_app.list, LB_SETCURSEL, g_app.current, 0);
  }
}

// One channel row's text, in ONE place: the initial fill and the live refresh both call this, so the
// list cannot say two different things about the same track.
[[nodiscard]] std::string channelListLabel(std::size_t t) {
  char text[32];
  std::snprintf(text, sizeof(text), "%2zu", t + 1);
  std::string label = text;
  if (g_app.player != nullptr) {
    // THE INSTRUMENT'S NAME, not the sample's. The program a track is SOUNDING selects an instrument, and
    // the model owns that name; showing the sample name here was the conflation docs/12 exists to undo.
    const std::string named =
        instrumentLabelForProgram(static_cast<int>(g_app.player->soundingProgramOfTrack(t)));
    if (!named.empty()) label += "  " + named;
    if (g_app.player->isTrackMuted(t)) label = "M  " + label;
  }
  return label;
}

// THE CHANNEL LIST FOLLOWS THE PATCH.
//
// `refreshSidebarList` fills the tab-3 rows once, with LB_ADDSTRING, so their strings are BAKED and a
// track's instrument name was whatever it was when the tab was opened. 0xA1 ProgramChange fires 1635
// times across the FF7 set, so a track changing instrument mid-song is the common case rather than the
// odd one - and the arrangement rows already read `soundingProgramOfTrack`, which makes a stale list the
// only place the app disagrees with itself about what a channel is playing.
//
// Called from the playback timer. It compares what the list is SHOWING against what the player now
// reports and rewrites only the rows that changed, so a tick that changes nothing touches nothing. The
// strings are rewritten in place rather than the whole list refilled: LB_RESETCONTENT every tick would
// lose the selection and flicker.
void refreshChannelListIfStale() {
  if (g_app.list == nullptr || g_app.sidebarTab != 2 || g_app.player == nullptr) return;
  const std::size_t count = g_app.seq.tracks.size();
  // Not built for this song yet: the fill is what establishes the baseline, and guessing one here would
  // rewrite rows against a list that does not exist.
  if (g_app.listSoundingPrograms.size() != count || g_app.listMuted.size() != count) return;

  for (std::size_t t = 0; t < count; ++t) {
    const int program = g_app.player->soundingProgramOfTrack(t);
    const bool muted = g_app.player->isTrackMuted(t);
    if (g_app.listSoundingPrograms[t] == program && g_app.listMuted[t] == muted) continue;
    g_app.listSoundingPrograms[t] = program;
    g_app.listMuted[t] = muted;
    // LB_SETCURSEL does not notify, so rewriting a row cannot be mistaken for the user clicking one.
    const LRESULT selected = SendMessageW(g_app.list, LB_GETCURSEL, 0, 0);
    if (SendMessageW(g_app.list, LB_DELETESTRING, t, 0) == LB_ERR) continue;
    const std::wstring wide = toWide(channelListLabel(t));
    SendMessageW(g_app.list, LB_INSERTSTRING, t, reinterpret_cast<LPARAM>(wide.c_str()));
    if (selected != LB_ERR) SendMessageW(g_app.list, LB_SETCURSEL, selected, 0);
  }
}

void chooseFolder(HWND hwnd) {
  if (g_app.list == nullptr) return;
  const auto chosen = pickFolder(hwnd);
  if (!chosen) {
    showStatus(akseq::loc::tr("status.folder.unchanged"));
    return;
  }
  g_app.folder = *chosen;
  scanSongs();
  loadOrigins();
  refreshSidebarList();
  g_app.current = -1;
  g_app.loaded = false;
  if (!g_app.songs.empty()) {
    SendMessageW(g_app.list, LB_SETCURSEL, 0, 0);
    loadSong(0);
  }
  (void)writeSettings(currentSettings(hwnd));
  char buffer[320];
  std::snprintf(buffer, sizeof(buffer), "%zu song(s) in %s", g_app.songs.size(),
                g_app.folder.string().c_str());
  showStatus(buffer);
  InvalidateRect(hwnd, nullptr, FALSE);
}

// THE SAME RENDER THE MONITOR PATH MAKES, INCLUDING MUTE AND SOLO.
//
// `akseq::play::renderPcm` builds a fresh Player and hands it no mask, so the WAV was ALWAYS the full mix:
// soloing a track and exporting gave every track back, and muting one and exporting gave it back too. The
// handover's own instructions tell the user to "solo the melody track in Cetra, export or record it and
// measure that", and this is why that would have failed - the app's export was a second, silently
// divergent interpretation of the very thing the user was listening to, which is exactly what this
// function's comment below warns about.
//
// So the export constructs the Player the same way `rebuildFromModel` does and pushes the same live state
// the monitor path pushes: the mute/solo mask, the mixer, the modulation scale and the reverb bypass.
// Nothing about the render itself is copied - it is the same `Player::render`.
[[nodiscard]] std::vector<std::int16_t> renderForExport(const akseq::play::PlayerOptions& options) {
  akseq::play::Player player(playbackSequence(), options);
  player.setMutedTracks(effectiveMuteMask());
  for (int t = 0; t < 64; ++t) {
    player.setTrackGain(t, g_app.trackGain[t]);
    player.setTrackPan(t, g_app.trackPan[t]);
  }
  player.setModulationScale(g_app.modulationScale);
  player.setReverbBypassed(g_app.reverbBypassed);
  // The frame count `renderPcm` uses, kept identical on purpose: the export must end where the song says
  // it ends, with the same short tail for the release.
  const double seconds = std::max(0.0, player.totalSeconds());
  const std::size_t frames = static_cast<std::size_t>(seconds * options.sampleRate) +
                             static_cast<std::size_t>(options.sampleRate) / 10;
  std::vector<std::int16_t> pcm(frames * 2, 0);
  if (frames > 0) player.render(pcm.data(), frames);
  return pcm;
}

// Render the song to a WAV beside its source.
//
// The core already does this — `psfinfo --render` uses the same two functions — and a four-minute song
// takes 0.27 s, so it runs on the UI thread without a freeze worth avoiding a thread for.
//
// It uses the SAME PlayerOptions the live playback uses, including the file's own length and fade, so
// the file contains the tempo map, the sample bank and the ending the user just heard. An export that
// differed from playback would be worse than no export: it would be a second, silently divergent
// interpretation of the same song.
void exportWav() {
  if (!g_app.loaded) {
    showStatus(akseq::loc::tr("status.wav.nothing"));
    return;
  }
  const fs::path out =
      g_app.sourcePath.parent_path() / (g_app.sourcePath.stem().string() + ".wav");
  akseq::play::PlayerOptions options;
  options.sampleRate = kSampleRate;
  options.bank = g_app.bank;
  options.image = g_app.flattened;
  options.playbackSeconds = g_app.playbackSeconds;
  options.fadeSeconds = g_app.fadeSeconds;
  options.reverbWetPercent = g_app.reverbWet;

  // A generous ceiling, so the Player's own end decides: its declared window when the file has one,
  // and the sequence's end when it does not.
  //
  // THROUGH playbackSequence(), so a velocity drag is in the WAV as well as in the monitor path. An
  // export that did not match what the user just heard would be the second, silently divergent
  // interpretation this function's own comment warns about.
  const std::vector<std::int16_t> pcm = renderForExport(options);
  if (pcm.empty() || !akseq::play::writeWav(out.string(), pcm, kSampleRate)) {
    showStatus(akseq::loc::tr("status.wav.failed", {{"file", out.filename().string()}}));
    return;
  }
  const double seconds =
      static_cast<double>(pcm.size() / 2) / static_cast<double>(kSampleRate);
  char size[32];
  std::snprintf(size, sizeof(size), "%.1f", static_cast<double>(pcm.size() * 2) / (1024.0 * 1024.0));
  char length[32];
  std::snprintf(length, sizeof(length), "%d:%04.1f", static_cast<int>(seconds) / 60,
                seconds - 60.0 * (static_cast<int>(seconds) / 60));
  showStatus(akseq::loc::tr("status.wav.wrote",
                            {{"file", out.filename().string()}, {"size", size}, {"length", length}}));
}

std::optional<fs::path> pickOpenMidi(HWND owner) {
  IFileOpenDialog* dialog = nullptr;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&dialog)))) {
    return std::nullopt;
  }
  std::optional<fs::path> chosen;
  COMDLG_FILTERSPEC filter[] = {
      {L"MIDI files (*.mid;*.midi)", L"*.mid;*.midi"},
      {L"All files (*.*)", L"*.*"}};
  dialog->SetFileTypes(2, filter);
  dialog->SetDefaultExtension(L"mid");
  if (SUCCEEDED(dialog->Show(owner))) {
    IShellItem* item = nullptr;
    if (SUCCEEDED(dialog->GetResult(&item))) {
      PWSTR path = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        chosen = fs::path(path);
        CoTaskMemFree(path);
      }
      item->Release();
    }
  }
  dialog->Release();
  return chosen;
}

std::optional<fs::path> pickSaveMidi(HWND owner, const wchar_t* defaultName) {
  IFileSaveDialog* dialog = nullptr;
  if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&dialog)))) {
    return std::nullopt;
  }
  std::optional<fs::path> chosen;
  COMDLG_FILTERSPEC filter[] = {
      {L"MIDI files (*.mid)", L"*.mid"},
      {L"All files (*.*)", L"*.*"}};
  dialog->SetFileTypes(2, filter);
  dialog->SetDefaultExtension(L"mid");
  if (defaultName != nullptr && *defaultName != L'\0') {
    dialog->SetFileName(defaultName);
  }
  if (SUCCEEDED(dialog->Show(owner))) {
    IShellItem* item = nullptr;
    if (SUCCEEDED(dialog->GetResult(&item))) {
      PWSTR path = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        chosen = fs::path(path);
        CoTaskMemFree(path);
      }
      item->Release();
    }
  }
  dialog->Release();
  return chosen;
}

void exportMidSf2(HWND owner) {
  if (!g_app.loaded) {
    showStatus("Nothing to export: load or create a song first");
    return;
  }
  const std::wstring defaultName =
      toWide((g_app.sourcePath.empty() ? "song" : g_app.sourcePath.stem().string()) + ".mid");
  auto chosen = pickSaveMidi(owner, defaultName.c_str());
  if (!chosen) {
    showStatus("Export cancelled");
    return;
  }
  fs::path midPath = *chosen;
  if (midPath.extension().empty()) midPath.replace_extension(".mid");
  fs::path sf2Path = midPath;
  sf2Path.replace_extension(".sf2");

  std::string err;
  if (!akseq::midi::exportMidi(midPath.string(), g_app.seq, g_app.instruments, &g_app.velocities, &err)) {
    showStatus("Export MID failed: " + err);
    return;
  }
  if (g_app.bank) {
    if (!akseq::sf2::exportSf2(sf2Path.string(), *g_app.bank, g_app.instruments, &err)) {
      showStatus("Exported MID, but SF2 failed: " + err);
      return;
    }
    showStatus("Exported " + midPath.filename().string() + " and " + sf2Path.filename().string());
  } else {
    showStatus("Exported " + midPath.filename().string() + " (no bank loaded for SF2)");
  }
}

void importMidi(HWND owner) {
  auto chosen = pickOpenMidi(owner);
  if (!chosen) {
    showStatus("Import cancelled");
    return;
  }

  if (!g_app.bank) {
    for (const auto& songPath : g_app.songs) {
      if (auto chain = akseq::psf::loadChain(songPath); chain.ok()) {
        if (auto prog = akseq::psf::flatten(chain.value); prog.ok()) {
          if (auto found = akseq::play::AkaoBank::find(prog.value.image)) {
            g_app.bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*found));
            break;
          }
        }
      }
    }
  }
  buildInstrumentModel();

  std::string err;
  akseq::codec::akao::Sequence importedSeq;
  if (!akseq::midi::importMidi(chosen->string(), importedSeq, g_app.instruments, &err)) {
    showStatus("MIDI import failed: " + err);
    return;
  }

  g_app.seq = std::move(importedSeq);
  g_app.songTitle = chosen->stem().string();
  g_app.songTitleRaw = chosen->stem().string();
  g_app.sourcePath = *chosen;
  g_app.current = -1;
  g_app.loaded = true;
  g_app.dirty = true;
  g_app.playbackSeconds = 0.0;
  g_app.fadeSeconds = 0.0;
  for (int t = 0; t < 64; ++t) {
    g_app.trackGain[t] = -1;
    g_app.trackPan[t] = -1;
  }
  g_app.mutedMask = 0;
  g_app.soloMask = 0;
  g_app.selectedTrack = 0;
  g_app.scrollX = 0;
  g_app.scrollY = 0;
  g_app.playTick = 0.0;

  PianoRollOptions options;
  options.title = g_app.songTitle;
  g_app.layout = akseq::view::buildPianoRollLayout(g_app.seq, options);
  rebuildArrangement(g_app.songTitle);
  rebuildFromModel();
  g_app.undo.reset(g_app.seq, g_app.velocities);
  showStatus("Imported MIDI: " + chosen->filename().string() + " (" +
             std::to_string(g_app.seq.noteCount) + " notes)");
}

// THE NEW SONG DIALOG.
//
// The user asked for two things here: the driver list (already present) and a CHANNEL COUNT the user can
// type with up/down arrows - "when someone clicks 'New Song', they can choose a channel count with a
// typable value and up/down arrow".
//
// THE COUNT IS TRACKS, NOT CHANNELS, and the label says so. A song with more tracks than the driver has
// voices still plays, because the driver allocates; the two numbers are different things and the Song
// tab shows both.
//
// The list is DRIVEN BY THE REGISTRY (`akseq::config::drivers()`), not by a literal array in this
// dialog: the dialog used to carry its own copy of the driver names, which is how a list of "available
// drivers" drifts from the list the rest of the application believes in. The registry's first entry is
// the one this build implements, and every other entry says what it is.
struct NewSongDialogState {
  HWND combo = nullptr;
  HWND tracks = nullptr;   // the typable count: an EDIT with an UPDOWN spinner beside it
  HWND spin = nullptr;
  int selectedTracks = 16;
  bool selected = false;
};

static LRESULT CALLBACK NewSongDlgProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  NewSongDialogState* state =
      reinterpret_cast<NewSongDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_CREATE: {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
      state = reinterpret_cast<NewSongDialogState*>(cs->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));

      HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));

      HWND lbl = CreateWindowExW(0, L"STATIC", L"Output music system driver:",
                                 WS_CHILD | WS_VISIBLE | SS_LEFT, 20, 14, 360, 20,
                                 hwnd, nullptr, cs->hInstance, nullptr);
      SendMessageW(lbl, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);

      HWND combo = CreateWindowExW(
          0, L"COMBOBOX", L"",
          WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP | CBS_DROPDOWNLIST, 20, 36, 380, 220,
          hwnd, reinterpret_cast<HMENU>(101), cs->hInstance, nullptr);
      SendMessageW(combo, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
      state->combo = combo;
      // EVERY DRIVER IN THE REGISTRY, with its status beside it, and the CURRENT one preselected. The
      // dialog does not decide what is playable: it shows what the registry says and refuses the rest.
      int currentIndex = 0;
      const auto all = akseq::config::drivers();
      for (std::size_t i = 0; i < all.size(); ++i) {
        std::wstring text = toWide(std::string(akseq::loc::tr(all[i].title)));
        text += L"   ";
        text += toWide(std::string(akseq::loc::tr(akseq::config::driverStatusKey(all[i].status))));
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
        if (all[i].status == akseq::config::DriverStatus::Current) currentIndex = static_cast<int>(i);
      }
      SendMessageW(combo, CB_SETCURSEL, currentIndex, 0);

      HWND countLabel = CreateWindowExW(0, L"STATIC", L"Track count:", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                        20, 74, 120, 20, hwnd, nullptr, cs->hInstance, nullptr);
      SendMessageW(countLabel, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);

      HWND tracks = CreateWindowExW(
          WS_EX_CLIENTEDGE, L"EDIT", L"16",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER | ES_LEFT | ES_AUTOHSCROLL, 142, 72, 70, 24,
          hwnd, reinterpret_cast<HMENU>(102), cs->hInstance, nullptr);
      SendMessageW(tracks, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
      state->tracks = tracks;

      // THE UP/DOWN ARROWS. The user asked for "a typable value and up/down arrow", and this is the
      // platform's own spinner: the edit stays typeable and the arrows step it, so neither gesture is
      // taken away by the other. The range is the format's own - a track count is bounded by the AKAO
      // track-allocation mask, and 64 is a generous ceiling that no real song approaches.
      HWND spin = CreateWindowExW(0, UPDOWN_CLASSW, L"",
                                  WS_CHILD | WS_VISIBLE | UDS_ALIGNRIGHT | UDS_ARROWKEYS |
                                      UDS_SETBUDDYINT | UDS_NOTHOUSANDS,
                                  0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(103), cs->hInstance,
                                  nullptr);
      SendMessageW(spin, UDM_SETBUDDY, reinterpret_cast<WPARAM>(tracks), 0);
      SendMessageW(spin, UDM_SETRANGE32, 1, 64);
      SendMessageW(spin, UDM_SETPOS32, 0, 16);
      state->spin = spin;

      HWND note = CreateWindowExW(
          0, L"STATIC",
          L"Tracks are the song's own parts. The driver's voice count is a hardware limit and is shown "
          L"on the Song tab.",
          WS_CHILD | WS_VISIBLE | SS_LEFT, 20, 100, 380, 34, hwnd, nullptr, cs->hInstance, nullptr);
      SendMessageW(note, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);

      HWND btnOk = CreateWindowExW(
          0, L"BUTTON", L"OK", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
          215, 140, 85, 26, hwnd, reinterpret_cast<HMENU>(IDOK), cs->hInstance, nullptr);
      SendMessageW(btnOk, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);

      HWND btnCancel = CreateWindowExW(
          0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          315, 140, 85, 26, hwnd, reinterpret_cast<HMENU>(IDCANCEL), cs->hInstance, nullptr);
      SendMessageW(btnCancel, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
      SetFocus(tracks);
      return 0;
    }
    case WM_COMMAND: {
      int id = LOWORD(wParam);
      if (id == IDOK) {
        const int sel = static_cast<int>(SendMessageW(state->combo, CB_GETCURSEL, 0, 0));
        const auto all = akseq::config::drivers();
        if (sel < 0 || sel >= static_cast<int>(all.size())) return 0;
        if (all[static_cast<std::size_t>(sel)].status != akseq::config::DriverStatus::Current) {
          // A DRIVER THAT IS NOT IMPLEMENTED IS REFUSED WITH A REASON, from the registry's own status -
          // never silently accepted as if it worked.
          const std::string message =
              std::string(akseq::loc::tr(all[static_cast<std::size_t>(sel)].title)) + " is " +
              std::string(akseq::loc::tr(
                  akseq::config::driverStatusKey(all[static_cast<std::size_t>(sel)].status))) +
              ".\nOnly " + std::string(akseq::loc::tr(akseq::config::defaultDriver().title)) +
              " is currently available.";
          MessageBoxW(hwnd, toWide(message).c_str(), L"Music System Driver",
                      MB_OK | MB_ICONINFORMATION);
          return 0;
        }
        BOOL translated = FALSE;
        const UINT value = GetDlgItemInt(hwnd, 102, &translated, FALSE);
        state->selectedTracks = translated ? std::clamp(static_cast<int>(value), 1, 64) : 16;
        state->selected = true;
        DestroyWindow(hwnd);
        return 0;
      }
      if (id == IDCANCEL) {
        DestroyWindow(hwnd);
        return 0;
      }
      break;
    }
    case WM_CLOSE:
      DestroyWindow(hwnd);
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}
void createNewSong(int trackCount) {
  g_app.seq = akseq::codec::akao::Sequence{};
  g_app.seq.ppqn = akseq::codec::akao::kPpqn;
  g_app.seq.reverbType = 1;  // Studio Small (standard FF7 reverb preset)
  // THE COUNT COMES FROM THE DIALOG, and it is the SONG's part count rather than the driver's voice
  // count - the two are different numbers and the Song tab shows both. Clamped rather than
  // trusted: a dialog is not the only thing that can call this.
  g_app.seq.tracks.resize(static_cast<std::size_t>(std::clamp(trackCount, 1, 64)));

  // Initialize track 0 with default tempo (120 BPM)
  akseq::codec::akao::Event tempo;
  tempo.tick = 0;
  tempo.opcode = 0xE8;
  tempo.category = akseq::codec::akao::Category::Tempo;
  tempo.mnemonic = "Tempo";
  std::uint16_t period = 25800;  // 120 bpm
  tempo.raw = {static_cast<std::uint8_t>(period & 0xFF),
               static_cast<std::uint8_t>((period >> 8) & 0xFF), 0};
  g_app.seq.tracks[0].events.push_back(tempo);

  // Enable reverb on track 0 (0xC2 ReverbOn + 0xEA ReverbDepth 10240)
  akseq::codec::akao::Event revOn;
  revOn.tick = 0;
  revOn.opcode = 0xC2;
  revOn.category = akseq::codec::akao::Category::Control;
  revOn.mnemonic = "ReverbOn";
  g_app.seq.tracks[0].events.push_back(revOn);

  akseq::codec::akao::Event revDepth;
  revDepth.tick = 0;
  revDepth.opcode = 0xEA;
  revDepth.category = akseq::codec::akao::Category::Control;
  revDepth.mnemonic = "ReverbDepth";
  revDepth.operand = 10240;
  revDepth.raw = {0x00, 0x28, 0};
  g_app.seq.tracks[0].events.push_back(revDepth);

  // Initialize track 0 with default piano program (regular piano #52)
  akseq::codec::akao::Event pc;
  pc.tick = 0;
  pc.opcode = 0xA1;
  pc.category = akseq::codec::akao::Category::Control;
  pc.mnemonic = "ProgramChange";
  int defaultPiano = 52;
  if (const auto* inst = g_app.instruments.instrumentForGm(0, 0)) {
    defaultPiano = inst->program;
  }
  pc.operand = defaultPiano;
  pc.raw[0] = static_cast<std::uint8_t>(defaultPiano & 0xFF);
  g_app.seq.tracks[0].events.push_back(pc);

  // Ensure bank is loaded if not already
  if (!g_app.bank) {
    for (const auto& songPath : g_app.songs) {
      if (auto chain = akseq::psf::loadChain(songPath); chain.ok()) {
        if (auto prog = akseq::psf::flatten(chain.value); prog.ok()) {
          if (auto found = akseq::play::AkaoBank::find(prog.value.image)) {
            g_app.bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*found));
            break;
          }
        }
      }
    }
  }

  buildInstrumentModel();

  // A NEW SONG'S NAME IS TRANSLATED, and the two fields are seeded from it - the title the user sees and
  // the file name an export would write, which start as the same word with the extension the format
  // uses. The tag and the file name stay SEPARATE fields because they are separate facts.
  const std::string newName = akseq::loc::tr("song.new.name");
  g_app.songTitle = newName;
  g_app.songTitleRaw = newName;
  g_app.songTitleEdit = newName;
  g_app.songFileEdit = newName + ".minipsf";
  g_app.songField = -1;
  g_app.songEntry.clear();
  g_app.driverMenuOpen = -1;
  g_app.playbackSeconds = 180.0;
  g_app.fadeSeconds = 10.0;
  g_app.current = -1;
  g_app.sourcePath = g_app.folder / toWide(g_app.songFileEdit);

  for (int t = 0; t < 64; ++t) {
    g_app.trackGain[t] = -1;
    g_app.trackPan[t] = -1;
  }
  g_app.mutedMask = 0;
  g_app.soloMask = 0;
  g_app.selectedTrack = 0;
  g_app.loaded = true;
  g_app.dirty = false;
  g_app.scrollX = 0;
  g_app.scrollY = 0;
  g_app.playTick = 0.0;

  PianoRollOptions options;
  options.title = "New Song";
  g_app.layout = akseq::view::buildPianoRollLayout(g_app.seq, options);
  rebuildArrangement("New Song");
  rebuildFromModel();
  g_app.undo.reset(g_app.seq, g_app.velocities);
  showStatus("Created new song (Final Fantasy VII driver)");
  InvalidateRect(g_app.window, nullptr, FALSE);
}

void onNewSong(HWND owner) {
  static bool registered = false;
  static const wchar_t* kClassName = L"AkaoNewSongDlg";
  HINSTANCE hInst = GetModuleHandleW(nullptr);
  if (!registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = NewSongDlgProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kClassName;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    registered = true;
  }

  RECT rcOwner{};
  GetWindowRect(owner, &rcOwner);
  const int w = 440;
  // TALL ENOUGH FOR ITS OWN CONTENT. The dialog gained a track-count row and a note about what a track
  // is; a dialog sized for the controls it used to have is how a control ends up half off the bottom.
  const int h = 220;
  const int x = rcOwner.left + (rcOwner.right - rcOwner.left - w) / 2;
  const int y = rcOwner.top + (rcOwner.bottom - rcOwner.top - h) / 2;

  NewSongDialogState state;
  HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, kClassName, L"New Song - Music System Driver",
                             WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                             x, y, w, h, owner, nullptr, hInst, &state);
  if (!dlg) return;

  EnableWindow(owner, FALSE);
  SetWindowPos(dlg, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);

  MSG msg;
  while (IsWindow(dlg) && GetMessageW(&msg, nullptr, 0, 0)) {
    if (IsDialogMessageW(dlg, &msg)) continue;
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  EnableWindow(owner, TRUE);
  SetActiveWindow(owner);
  SetFocus(owner);

  if (state.selected) {
    createNewSong(state.selectedTracks);
  }
}

void undoEdit() {
  if (!g_app.loaded) return;
  const auto* state = g_app.undo.undo();
  if (state == nullptr) {
    showStatus(akseq::loc::tr("status.undo.none"));
    return;
  }
  g_app.seq = *state;
  // THE VELOCITY TABLE COMES BACK WITH THE SEQUENCE. It is not part of the model (AKAO has no velocity
  // byte), so a stack that restored only the sequence would make an undo of a velocity drag change
  // nothing at all - the button would look broken, which is a worse failure than refusing the edit.
  g_app.velocities = g_app.undo.velocities();
  rebuildFromModel();
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "undid %s  (%zu step(s) left)",
                g_app.undo.label().empty() ? "the edit" : g_app.undo.label().c_str(),
                g_app.undo.undoDepth());
  showStatus(buffer);
}

void redoEdit() {
  if (!g_app.loaded) return;
  const auto* state = g_app.undo.redo();
  if (state == nullptr) {
    showStatus(akseq::loc::tr("status.redo.none"));
    return;
  }
  g_app.seq = *state;
  g_app.velocities = g_app.undo.velocities();
  rebuildFromModel();
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "redid %s  (%zu step(s) forward)",
                g_app.undo.label().empty() ? "the edit" : g_app.undo.label().c_str(),
                g_app.undo.redoDepth());
  showStatus(buffer);
}

// How close to a note's right edge a press counts as grabbing the edge rather than the note.
constexpr int kResizeHandle = 5;

// Begin a duration resize, if the press landed on the SELECTED note's right edge. Returns true when it
// did, in which case the pitch drag must not also start.
bool startNoteResize(int screenX, int screenY) {
  g_app.resizingNote = false;
  // Search for an EDGE, not for the note the picker would snap to.
  //
  // The first version checked the picked note's right edge, and that is wrong on a dense row: the
  // picker snaps within 10 px while the handle is 5, so a press on a note's edge can select its
  // NEIGHBOUR and then refuse the resize. Measured: clicking at x=1238 selected a note whose right
  // edge was 1247, nine pixels away. An edge zone that loses to the body is not an edge zone.
  const akseq::view::NoteRect* best = nullptr;
  int bestDistance = kResizeHandle + 1;
  for (const auto& n : g_app.layout.notes) {
    if (!isTrackSelected(n.track)) continue;
    const int right = noteScreenX(n.x) + std::max(n.w, 2);
    const int top = noteScreenY(n.y);
    const int height = std::max(n.h, 2);
    if (screenY < top || screenY >= top + height) continue;
    const int distance = std::abs(screenX - right);
    if (distance <= kResizeHandle && distance < bestDistance) {
      bestDistance = distance;
      best = &n;
    }
  }
  if (best == nullptr) return false;
  if (best->track >= g_app.seq.tracks.size() ||
      best->eventIndex >= g_app.seq.tracks[best->track].events.size()) {
    return false;
  }
  if (g_app.seq.tracks[best->track].events[best->eventIndex].category !=
      akseq::codec::akao::Category::Note) {
    return false;
  }
  // Grabbing the edge selects the note too, so the resize and the selection cannot disagree.
  g_app.selectedTrack = static_cast<int>(best->track);
  g_app.selectedEvent = static_cast<int>(best->eventIndex);
  g_app.resizingNote = true;
  g_app.resizeTrack = static_cast<int>(best->track);
  g_app.resizeEvent = static_cast<int>(best->eventIndex);
  g_app.resizeStartTick = g_app.seq.tracks[best->track].events[best->eventIndex].tick;
  g_app.resizeTicks = g_app.seq.tracks[best->track].events[best->eventIndex].duration;
  return true;
}

// Begin a pitch drag, if the click landed on a note.
void startNoteDrag(int screenY) {
  g_app.draggingNote = false;
  g_app.dragSemitones = 0;
  if (g_app.selectedTrack < 0 || g_app.selectedEvent < 0) return;
  const auto track = static_cast<std::size_t>(g_app.selectedTrack);
  const auto event = static_cast<std::size_t>(g_app.selectedEvent);
  if (track >= g_app.seq.tracks.size() || event >= g_app.seq.tracks[track].events.size()) return;
  const auto& e = g_app.seq.tracks[track].events[event];
  if (e.category != akseq::codec::akao::Category::Note || e.key < 0) return;
  g_app.draggingNote = true;
  g_app.dragTrack = static_cast<int>(track);
  g_app.dragEvent = static_cast<int>(event);
  g_app.dragStartKey = e.key;
  g_app.dragStartY = screenY;
}

void pickNote(int screenX, int screenY) {
  if (!g_app.loaded) return;
  g_app.selectedTrack = -1;

  // A note is 2-14 pixels tall, so demanding the cursor be inside it makes selection feel broken.
  // Search backwards (later notes are drawn on top) for an exact hit, and otherwise take the
  // nearest note within a small radius — the snap an editor is expected to have.
  constexpr int kSnapX = 10;
  constexpr int kSnapY = 8;
  int bestDistance = 1 << 30;
  const akseq::view::NoteRect* best = nullptr;

  for (std::size_t i = g_app.layout.notes.size(); i-- > 0;) {
    const auto& n = g_app.layout.notes[i];
    const int x = noteScreenX(n.x);
    const int y = noteScreenY(n.y);
    const int w = std::max(n.w, 3);
    const int h = std::max(n.h, 3);

    if (screenX >= x && screenX < x + w && screenY >= y && screenY < y + h) {
      best = &n;
      bestDistance = 0;
      break;
    }
    const int dx = screenX < x ? x - screenX : (screenX >= x + w ? screenX - (x + w) : 0);
    const int dy = screenY < y ? y - screenY : (screenY >= y + h ? screenY - (y + h) : 0);
    if (dx <= kSnapX && dy <= kSnapY) {
      const int distance = dx * dx + dy * dy;
      if (distance < bestDistance) {
        bestDistance = distance;
        best = &n;
      }
    }
  }

  if (best == nullptr) {
    showStatus(akseq::loc::tr("status.selected.none"));
    return;
  }
  g_app.selectedTrack = static_cast<int>(best->track);
  g_app.selectedEvent = static_cast<int>(best->eventIndex);
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "selected track %d, note %d (key %d, tick %u)%s",
                g_app.selectedTrack, g_app.selectedEvent, best->key, best->tick,
                bestDistance == 0 ? "" : " [snapped]");
  showStatus(buffer);
}

void transposeSelection(int semitones, bool wholeSong) {
  if (!g_app.loaded) return;

  if (wholeSong) {
    std::size_t skipped = 0;
    const std::size_t moved = akseq::edit::transposeAll(g_app.seq, semitones, &skipped);
    if (moved == 0) {
      showStatus(akseq::loc::tr("status.transpose.nothing"));
      return;
    }
    applyModelChange("transpose");
    char buffer[192];
    std::snprintf(buffer, sizeof(buffer), "song %+d: %zu note(s) moved, %zu skipped (would leave "
                                          "their octave)",
                  semitones, moved, skipped);
    showStatus(buffer);
    return;
  }

  if (g_app.selectedTrack < 0 || g_app.selectedEvent < 0) {
    // BOTH have to be checked. `selectedTrack` alone is not enough: deleting a note sets
    // selectedEvent to -1 while leaving the track selected, so transposing after a delete read
    // events[-1] - an out-of-bounds read on a std::vector. It did not crash in a Release build,
    // which is exactly what undefined behaviour looks like; a Debug build's iterator checking would
    // have asserted.
    showStatus(akseq::loc::tr("status.transpose.clickfirst"));
    return;
  }
  const auto track = static_cast<std::size_t>(g_app.selectedTrack);
  const int currentKey = g_app.seq.tracks[track].events[g_app.selectedEvent].key;
  // Across octaves. A note byte only names a pitch class, so `setNoteKey` refuses once the move leaves
  // the note's octave - which the user meets the first time they drag a line a few semitones. This
  // inserts an octave change and restores it afterwards, which is safe because ONLY note, tie and rest
  // bytes advance the tick, so no other event moves in time.
  std::vector<akseq::edit::Shift> added;
  auto changed = akseq::edit::setNoteKeyAcrossOctaves(g_app.seq, track, g_app.selectedEvent,
                                                     currentKey + semitones, &added);
  if (!changed.ok()) {
    showStatus(akseq::loc::tr("status.move.refused", {{"detail", changed.error.detail}}));
    return;
  }
  if (added.empty()) {
    applyModelChange("note");
  } else {
    applyLengthChangingEdit("note", added);
  }
  // The edit may have moved the note's index by inserting events before it.
  g_app.selectedEvent = static_cast<int>(changed.value.eventIndex);
  char buffer[192];
  std::snprintf(buffer, sizeof(buffer), "note %d: key %d -> %d%s", g_app.selectedEvent,
                changed.value.keyBefore, changed.value.keyAfter,
                added.empty() ? "" : " (octave change inserted and restored)");
  showStatus(buffer);
}

// Write the edited song out. Beside the source, because a MiniPSF's `_lib` tag names a file that
// must sit next to it — writing it elsewhere produces a file that looks fine and will not load.
void exportEdited() {
  if (!g_app.loaded) return;
  if (!g_app.dirty) {
    showStatus(akseq::loc::tr("status.export.nothing"));
    return;
  }
  const fs::path out = g_app.sourcePath.parent_path() /
                       (g_app.sourcePath.stem().string() + "_edited.minipsf");
  auto report = akseq::edit::exportSong(g_app.sourcePath, g_app.seq, g_app.flattened, out,
                                        g_app.undo.shifts());
  if (!report.ok()) {
    showStatus(akseq::loc::tr("status.export.failed", {{"detail", report.error.detail}}));
    return;
  }
  char buffer[256];
  std::snprintf(buffer, sizeof(buffer), "wrote %s (%zu bytes, %d%% from the model)",
                out.filename().string().c_str(), report.value.bytesWritten,
                report.value.eventCoveragePercent);
  showStatus(buffer);
  g_app.dirty = false;
}

// --- the instrument detail panel (the Instruments tab) --------------------------------------------
//
// WHAT AN INSTRUMENT HAS THAT A SAMPLE DOES NOT: its own NAME (the user's word for the thing a
// ProgramChange selects), the SOURCE it was transcribed from, the GENERAL MIDI patch it corresponds to,
// its melodic/drum KIND, and the SAMPLES assigned to it. That is exactly what the user asked for, and it
// is drawn from the model rather than from names.json, which only ever described samples.
//
// THE KIND FLAG IS THREE FACTS, NOT ONE (docs/12 7.2): `kind` here is the user's editable label,
// `observedDrumUse` is evidence derived from the loaded songs, and a track's 0xEC/0xED is runtime state
// that is never overridden by either. Where the label and the evidence disagree the label WINS and the
// disagreement is SHOWN - the app must not silently relabel an instrument the user classified.
// =================================================================================================
// THE INSTRUMENT AND SAMPLE TABS - the user's redesign, in one place.
//
// Their words, and what each one turned into here:
//
//   "I'm seeing a ton of stuff on screen and none of it is making sense... make the interface a bit
//    more coherent"                     -> titled PANES with a reading order, not a list of readouts.
//   "the sample view is nice but it should be the very top and meta data below"
//                                       -> the waveform pane comes FIRST, its numbers BELOW it.
//   "ADSR should not be lines, they should be knobs"
//                                       -> four round KNOBS, dragged or typed into.
//   "we should have a piano here that can show the samples assigned (and play when someone clicks them)"
//                                       -> the KEYBOARD pane: a real 88-key piano, each key labelled with
//                                          the assigned sample that serves it, and audible when clicked.
//   "I'd like to be able to update the instrument names (and have the instrument names be independent of
//    what the sample names are)"        -> TWO separately labelled name fields, one per tab, each writing
//                                          its own object; neither touches the other.
//
// The model underneath is unchanged: `Sample` and `Instrument` are different objects, and the UI now
// reads that way too (docs/12).
// =================================================================================================

// --- titled panes ---------------------------------------------------------------------------------
//
// ONE rule for every block on these tabs, so the eye can find the start of each group: a bordered panel
// with its own heading strip. Before this the tab was a single column of readouts drawn straight onto the
// background, which is what "a ton of stuff and none of it makes sense" describes.
constexpr int kPaneHeadingHeight = 17;

[[nodiscard]] int drawPane(HDC target, const RECT& pane, const char* headingKey, COLORREF accent) {
  HBRUSH body = CreateSolidBrush(RGB(24, 27, 34));
  FillRect(target, &pane, body);
  DeleteObject(body);
  HBRUSH rim = CreateSolidBrush(RGB(46, 54, 70));
  FrameRect(target, &pane, rim);
  DeleteObject(rim);
  RECT strip{pane.left + 1, pane.top + 1, pane.right - 1, pane.top + kPaneHeadingHeight};
  HBRUSH stripBrush = CreateSolidBrush(RGB(33, 38, 50));
  FillRect(target, &strip, stripBrush);
  DeleteObject(stripBrush);
  HFONT font = CreateFontW(-12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                           uiFace());
  HGDIOBJ old = SelectObject(target, font);
  SetTextColor(target, accent);
  RECT title{strip.left + 7, strip.top, strip.right - 7, strip.bottom};
  DrawTextW(target, toWide(akseq::loc::tr(headingKey)).c_str(), -1, &title,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  SelectObject(target, old);
  DeleteObject(font);
  return static_cast<int>(pane.top) + kPaneHeadingHeight + 6;
}

// A section label INSIDE a pane - one step quieter than the pane heading, so the two levels read apart.
void drawSubHeading(HDC target, int x, int y, int right, const char* text) {
  SetTextColor(target, RGB(122, 134, 158));
  RECT r{x, y, right, y + 14};
  DrawTextW(target, toWide(text).c_str(), -1, &r, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
}

// --- General MIDI patch names ---------------------------------------------------------------------
//
// These are the names of a FIXED published standard (General MIDI Level 1), like the opcode mnemonics
// already in this codebase, so they are not translated: a Japanese user looking for patch 73 is looking
// for "Flute". They exist because the user's mandate is to "link these instruments to general midi patch
// numbers", and a bare number does not tell anyone whether it is right.
const char* const kGmPatchNames[128] = {
    "Acoustic Grand Piano", "Bright Acoustic Piano", "Electric Grand Piano", "Honky-tonk Piano",
    "Electric Piano 1", "Electric Piano 2", "Harpsichord", "Clavinet", "Celesta", "Glockenspiel",
    "Music Box", "Vibraphone", "Marimba", "Xylophone", "Tubular Bells", "Dulcimer", "Drawbar Organ",
    "Percussive Organ", "Rock Organ", "Church Organ", "Reed Organ", "Accordion", "Harmonica",
    "Tango Accordion", "Acoustic Guitar (nylon)", "Acoustic Guitar (steel)", "Electric Guitar (jazz)",
    "Electric Guitar (clean)", "Electric Guitar (muted)", "Overdriven Guitar", "Distortion Guitar",
    "Guitar Harmonics", "Acoustic Bass", "Electric Bass (finger)", "Electric Bass (pick)",
    "Fretless Bass", "Slap Bass 1", "Slap Bass 2", "Synth Bass 1", "Synth Bass 2", "Violin", "Viola",
    "Cello", "Contrabass", "Tremolo Strings", "Pizzicato Strings", "Orchestral Harp", "Timpani",
    "String Ensemble 1", "String Ensemble 2", "SynthStrings 1", "SynthStrings 2", "Choir Aahs",
    "Voice Oohs", "Synth Voice", "Orchestra Hit", "Trumpet", "Trombone", "Tuba", "Muted Trumpet",
    "French Horn", "Brass Section", "SynthBrass 1", "SynthBrass 2", "Soprano Sax", "Alto Sax",
    "Tenor Sax", "Baritone Sax", "Oboe", "English Horn", "Bassoon", "Clarinet", "Piccolo", "Flute",
    "Recorder", "Pan Flute", "Blown Bottle", "Shakuhachi", "Whistle", "Ocarina", "Lead 1 (square)",
    "Lead 2 (sawtooth)", "Lead 3 (calliope)", "Lead 4 (chiff)", "Lead 5 (charang)", "Lead 6 (voice)",
    "Lead 7 (fifths)", "Lead 8 (bass + lead)", "Pad 1 (new age)", "Pad 2 (warm)", "Pad 3 (polysynth)",
    "Pad 4 (choir)", "Pad 5 (bowed)", "Pad 6 (metallic)", "Pad 7 (halo)", "Pad 8 (sweep)",
    "FX 1 (rain)", "FX 2 (soundtrack)", "FX 3 (crystal)", "FX 4 (atmosphere)", "FX 5 (brightness)",
    "FX 6 (goblins)", "FX 7 (echoes)", "FX 8 (sci-fi)", "Sitar", "Banjo", "Shamisen", "Koto",
    "Kalimba", "Bagpipe", "Fiddle", "Shanai", "Tinkle Bell", "Agogo", "Steel Drums", "Woodblock",
    "Taiko Drum", "Melodic Tom", "Synth Drum", "Reverse Cymbal", "Guitar Fret Noise", "Breath Noise",
    "Seashore", "Bird Tweet", "Telephone Ring", "Helicopter", "Applause", "Gunshot"};

// A GM PATCH IS SHOWN WITH ITS NAME, AND -1 IS SHOWN AS NOTHING AT ALL.
//
// The model defaults `generalMidiPatch` to -1 for "not assigned", and 0 is a REAL patch (Acoustic Grand
// Piano). Rendering -1 as 0 would silently claim every undocumented instrument is a piano; rendering an
// unset field as "0" is exactly the confusion the user asked us to remove.
[[nodiscard]] std::string gmPatchText(int patch, bool includeName) {
  if (patch < 0) return {};
  if (patch > 127) return std::to_string(patch);
  if (!includeName) return std::to_string(patch);
  return std::to_string(patch) + "  " + kGmPatchNames[patch];
}

// --- knobs ----------------------------------------------------------------------------------------
//
// A KNOB, NOT A LINE. The previous control was a filled rectangle with a bar along the bottom, which the
// user read - correctly - as a slider, and said so: "ADSR should not be lines, they should be knobs."
//
// The gesture is unchanged (vertical drag, half a unit per pixel, plus typing a number and the up/down
// keys), because that part worked and a knob is a knob: what the value IS has not changed, only how it is
// shown and grabbed.
//
// NO LABEL AND NO FRAME. The label is drawn by the CALLER in the row above - the user asked for the ADSR
// letters above the knobs - and the squares that used to sit around every knob are gone: "There are
// squares around the knobs, let's lose those." What remains is the dial, its ring of ticks, its needle,
// its hub and its value, all inside the box the caller gives, so the box IS the clickable rectangle.
void drawKnob(HDC target, const RECT& box, int value, int maxValue, bool active, bool typing,
              const std::string& entry) {
  const int cx = (box.left + box.right) / 2;
  const int radius = std::max(std::min((static_cast<int>(box.right) - static_cast<int>(box.left)) / 2 - 2,
                                       22),
                              8);
  // The dial sits at the top of the box and the value fills the row beneath it, so the caller's rectangle
  // is exactly what the press path tests and the knob is exactly what is drawn in it.
  const int cy = box.top + radius + 3;
  const int ticks = 11;
  for (int i = 0; i < ticks; ++i) {
    const double fraction = static_cast<double>(i) / static_cast<double>(ticks - 1);
    const double a = (135.0 + 270.0 * fraction) * 3.14159265358979323846 / 180.0;
    const int x0 = cx + static_cast<int>(std::lround(std::cos(a) * (radius + 3)));
    const int y0 = cy + static_cast<int>(std::lround(std::sin(a) * (radius + 3)));
    const int x1 = cx + static_cast<int>(std::lround(std::cos(a) * (radius + 6)));
    const int y1 = cy + static_cast<int>(std::lround(std::sin(a) * (radius + 6)));
    const bool lit = fraction <= static_cast<double>(value) /
                                     static_cast<double>(maxValue > 0 ? maxValue : 1);
    HPEN tick = CreatePen(PS_SOLID, 2,
                          lit ? (active ? RGB(255, 226, 150) : RGB(126, 186, 255)) : RGB(58, 66, 84));
    HGDIOBJ old = SelectObject(target, tick);
    MoveToEx(target, x0, y0, nullptr);
    LineTo(target, x1, y1);
    SelectObject(target, old);
    DeleteObject(tick);
  }

  HBRUSH face = CreateSolidBrush(active ? RGB(72, 88, 120) : RGB(44, 50, 66));
  HGDIOBJ oldBrush = SelectObject(target, face);
  HGDIOBJ oldPen = SelectObject(target, GetStockObject(NULL_PEN));
  Ellipse(target, cx - radius, cy - radius, cx + radius + 1, cy + radius + 1);
  SelectObject(target, oldBrush);
  SelectObject(target, oldPen);
  DeleteObject(face);
  HBRUSH ring = CreateSolidBrush(active ? RGB(196, 212, 244) : RGB(104, 116, 140));
  RECT rim{cx - radius, cy - radius, cx + radius + 1, cy + radius + 1};
  FrameRect(target, &rim, ring);
  DeleteObject(ring);

  const double span = static_cast<double>(maxValue > 0 ? value : 0) /
                      static_cast<double>(maxValue > 0 ? maxValue : 1);
  const double angle = (135.0 + 270.0 * std::clamp(span, 0.0, 1.0)) * 3.14159265358979323846 / 180.0;
  const int tipX = cx + static_cast<int>(std::lround(std::cos(angle) * (radius - 3)));
  const int tipY = cy + static_cast<int>(std::lround(std::sin(angle) * (radius - 3)));
  HPEN needle = CreatePen(PS_SOLID, 3, active ? RGB(255, 236, 170) : RGB(190, 220, 255));
  HGDIOBJ oldNeedle = SelectObject(target, needle);
  MoveToEx(target, cx, cy, nullptr);
  LineTo(target, tipX, tipY);
  SelectObject(target, oldNeedle);
  DeleteObject(needle);
  HBRUSH hub = CreateSolidBrush(active ? RGB(255, 236, 170) : RGB(190, 220, 255));
  RECT hubRect{cx - 2, cy - 2, cx + 3, cy + 3};
  FillRect(target, &hubRect, hub);
  DeleteObject(hub);

  char text[48];
  if (typing) {
    std::snprintf(text, sizeof(text), "%s", entry.c_str());
  } else {
    std::snprintf(text, sizeof(text), "%d", value);
  }
  SetTextColor(target, active ? RGB(255, 236, 186) : RGB(198, 210, 232));
  RECT valueRect{box.left, cy + radius + 3, box.right, box.bottom};
  DrawTextW(target, toWide(text).c_str(), -1, &valueRect, DT_CENTER | DT_SINGLELINE | DT_TOP);
}

// --- the keyboard ---------------------------------------------------------------------------------
//
// "we should have a piano here that can show the samples assigned (and play when someone clicks them)"
//
// 88 keys, A0..C8 (MIDI 21..108): a real piano's range, and the range this collection's music lives in.
// EVERY KEY IS ANSWERED FOR: the key is tinted by the sample that serves it, and the serving sample's own
// key is marked and labelled. A key that serves nothing is left plain and says so when clicked, which is
// the honest answer for an instrument with no sample assigned.
constexpr int kPianoFirstKey = 21;
// A real piano's range, and the sheetWidth of the rectangle array the paint fills. One number for both, so the
// loop that draws the keys and the array that stores them cannot disagree.
constexpr int kPianoKeyCount = 88;
// The array that stores the drawn keys lives on AppState, which is declared above this constant and so
// cannot name it. The two numbers are tied here rather than trusted to stay equal.
static_assert(AppState::kPianoKeysDrawn == kPianoKeyCount,
              "the stored-key array and the keyboard layout must be the same size");

[[nodiscard]] bool isBlackKey(int key) noexcept {
  switch (key % 12) {
    case 1: case 3: case 6: case 8: case 10: return true;
    default: return false;
  }
}

// "C4", "F#3": the note-name shorthand of a fixed musical system, so - like the GM patch names - it is
// not translated. Middle C is C4 (MIDI 60), which is what every DAW shows.
[[nodiscard]] std::string pianoNoteName(int key) {
  static const char* const names[12] = {"C",  "C#", "D",  "D#", "E",  "F",
                                        "F#", "G",  "G#", "A",  "A#", "B"};
  const int octave = key / 12 - 1;
  return std::string(names[((key % 12) + 12) % 12]) + std::to_string(octave);
}

// WHICH SAMPLE A KEY PLAYS. For FF4-7 an instrument assigns ONE sample and every key transposes it, so
// this is that sample. Where several are assigned (FF8/FF9) the nearest sample by its own unity key
// serves the key - the rule a multisample has always used, and the reason the model carries `unityKey`.
[[nodiscard]] int sampleForPianoKey(int program, int key) {
  if (g_app.instruments.empty()) {
    return firstSampleOfProgram(program) >= 0 ? 1 : -1;  // the pre-model fallback: any sample will do
  }
  const akseq::config::Instrument* instrument = g_app.instruments.instrumentForProgram(program);
  if (instrument == nullptr || instrument->samples.empty()) return -1;
  int best = -1;
  int bestDistance = 1 << 30;
  for (const int id : instrument->samples) {
    const akseq::config::Sample* sample = g_app.instruments.sampleById(id);
    const int unity = sample != nullptr ? sample->unityKey : 72;
    const int distance = std::abs(unity - key);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = id;
    }
  }
  return best;
}

// PLAY ONE KEY, THROUGH THE SAME ENGINE THAT PLAYS THE SONG.
//
// The note is not synthesised here: a one-note sequence is built and handed to a real `Player` with the
// real bank, so what the keyboard sounds is the sample, pitch and envelope the song would use - including
// the ADSR the knobs just changed.
//
// THE RENDER PLAYS THROUGH THE APPLICATION'S OWN AUDIO DEVICE, on a second output of its own. The first
// version wrote the note to a temporary WAV and played it with `PlaySound`, and that was wrong twice:
//   * it depended on the filesystem. Measured here: `%TEMP%` came back "Permission denied", so every key
//     click reported "the audition could not be written" and NOTHING PLAYED. A control that says nothing
//     when clicked is the exact failure the user is reporting - and a locked-down machine (a work
//     profile, an AppContainer) would fail the same way for a real user.
//   * it played through a different mixer than the song, so the keyboard could not be trusted to sound
//     like the thing it is auditioning.
//
// WHY A SECOND OUTPUT RATHER THAN THE SONG'S: the song's stream holds a pointer to the song's Player (see
// `audioRenderThunk`), and repointing it - or rebuilding that Player to hold a second sequence - is the
// class of change that cost this project a use-after-free. A separate output, fed from a PREALLOCATED
// buffer that is never resized and never freed, cannot touch the song at all.
//
// THE HANDOFF IS SLOT-BASED, and every rule here exists so that no thread reads a slot while it is being
// written:
//   * the buffer is allocated ONCE and divided into `kAuditionSlots` fixed slots;
//   * the device thread reads only the slot the atomic `auditionSlot` names, and keeps its own cursor;
//   * the writer picks a slot that is neither the active one nor the one the device thread last reported,
//     so it can never write what is being read.
void auditionPianoKey(int program, int key, int velocity) {
  if (!g_app.bank || g_app.bank->empty()) {
    showStatus(akseq::loc::tr("keyboard.nobank"));
    return;
  }
  const int sample = sampleForPianoKey(program, key);
  if (sample < 0) {
    showStatus(akseq::loc::tr("keyboard.nosample"));
    return;
  }
  const std::string noteName = pianoNoteName(key);
  const std::string sampleName = g_app.instruments.empty()
                                     ? g_app.instrumentNames.find(sample)
                                     : g_app.instruments.labelForSample(sample);
  // THE VELOCITY THE CLICK ASKED FOR, clamped to what a note can be. 0 is not a quiet note in this
  // model, it is a note that does not sound, so the floor is 1 - the same rule the velocity lane uses.
  velocity = std::clamp(velocity, akseq::edit::NoteVelocities::kMin,
                        akseq::edit::NoteVelocities::kMax);
  g_app.pianoLastVelocity = velocity;

  // A ONE-NOTE SEQUENCE: select the sample, then play the key. `0xA1` is the ProgramChange the cue builder
  // turns into CueKind::Program, and its operand IS the articulation index - so asking for the sample by
  // number is asking for exactly that sample.
  Sequence one;
  one.ppqn = akseq::codec::akao::kPpqn;
  akseq::codec::akao::Track track;
  track.offset = 0;
  akseq::codec::akao::Event programEvent;
  programEvent.offset = 0;
  programEvent.opcode = 0xA1;
  programEvent.operandBytes = 1;
  programEvent.raw[0] = static_cast<std::uint8_t>(sample & 0x7F);
  programEvent.category = akseq::codec::akao::Category::Control;
  programEvent.mnemonic = "ProgramChange";
  programEvent.tick = 0;
  programEvent.operand = sample;
  track.events.push_back(programEvent);

  akseq::codec::akao::Event note;
  note.offset = 1;
  note.opcode = 0x80;  // a Note event; the player reads the CATEGORY, key and duration, not the opcode
  note.category = akseq::codec::akao::Category::Note;
  note.mnemonic = "Note";
  note.tick = 0;
  note.key = key;
  note.duration = 96;  // 48 ppqn: two beats, so a slow attack is audible
  track.events.push_back(note);
  akseq::codec::akao::Event end;
  end.offset = 2;
  end.opcode = 0xFF;
  end.category = akseq::codec::akao::Category::End;
  end.mnemonic = "End";
  end.tick = 96;
  track.events.push_back(end);
  track.endTick = 96;
  track.reachedEnd = true;
  one.tracks.push_back(std::move(track));

  // THE VELOCITY IS APPLIED THE SAME WAY THE SEQUENCER'S VELOCITY LANE APPLIES IT, through the one
  // function that owns that arithmetic - so a key clicked quietly here sounds the same as a note dragged
  // quiet in the lane. The sequence handed to the Player is the RENDER-ONLY expansion; `one` itself is
  // never touched, and nothing here is ever exported.
  akseq::edit::NoteVelocities auditionVelocity;
  Sequence toPlay = one;
  if (velocity != akseq::edit::NoteVelocities::kDefault) {
    auditionVelocity.set(0, 1, velocity);  // note event offset 1: see `note.offset` above
    toPlay = akseq::edit::expandVelocityForPlayback(one, auditionVelocity);
  }

  akseq::play::PlayerOptions options;
  options.sampleRate = kSampleRate;
  options.bank = g_app.bank;
  options.image = g_app.flattened;
  options.loop = false;
  akseq::play::Player player(toPlay, options);
  const std::size_t rendered = AppState::kAuditionSlotFrames;
  g_app.auditionScratch.assign(rendered * 2, 0);
  player.render(g_app.auditionScratch.data(), rendered);

  g_app.pianoPressedKey = key;
  showStatus(sampleName.empty()
                 ? akseq::loc::tr("keyboard.play.unnamed",
                                  {{"key", noteName}, {"sample", std::to_string(sample)}})
                 : akseq::loc::tr("keyboard.play",
                                  {{"key", noteName}, {"sample", sampleName}}));

#ifdef AKSEQ_HAS_AUDIO
  if (g_app.auditionPcm.size() < static_cast<std::size_t>(AppState::kAuditionSlots) * AppState::kAuditionSlotFrames * 2) {
    showStatus(akseq::loc::tr("keyboard.nodevice", {{"why", "no audition buffer"}}));
    return;
  }
  // A SLOT THE READER CANNOT BE IN: neither the published one nor the one the device thread last reported.
  const int active = g_app.auditionSlot.load(std::memory_order_acquire);
  const int readerSlot = g_app.auditionReaderSlot.load(std::memory_order_acquire);
  int slot = -1;
  for (int step = 1; step <= AppState::kAuditionSlots; ++step) {
    const int candidate = (active + step) % AppState::kAuditionSlots;
    if (candidate != readerSlot) {
      slot = candidate;
      break;
    }
  }
  if (slot < 0) return;
  std::int16_t* destination =
      g_app.auditionPcm.data() + static_cast<std::size_t>(slot) * AppState::kAuditionSlotFrames * 2;
  std::copy(g_app.auditionScratch.begin(),
            g_app.auditionScratch.begin() + static_cast<std::ptrdiff_t>(rendered * 2), destination);
  g_app.auditionFrames.store(rendered, std::memory_order_release);
  // Cleared and dated BEFORE the slot is published, so a timer that fires between these lines cannot
  // stop a note that has not started: the reader only sets the flag once it has played the slot out.
  g_app.auditionDone.store(false, std::memory_order_release);
  g_app.auditionStopAt = GetTickCount64() + 2000;
  g_app.auditionSlot.store(slot, std::memory_order_release);
  if (g_app.auditionOutput == nullptr) {
    g_app.auditionOutput = akseq::audio::createAudioOutput();
  }
  if (g_app.auditionOutput != nullptr && !g_app.auditionOutput->isRunning()) {
    akseq::audio::AudioOutputDesc desc;
    desc.sampleRate = kSampleRate;
    desc.channels = 2;
    if (!g_app.auditionOutput->start(desc, &auditionRenderThunk, &g_app)) {
      showStatus(akseq::loc::tr("keyboard.nodevice", {{"why", g_app.auditionOutput->lastError()}}));
    }
  }
  // Stop the stream once the note has been consumed, so the device is not held open silently.
  if (g_app.window != nullptr) SetTimer(g_app.window, kAuditionTimer, 200, nullptr);
#else
  showStatus(akseq::loc::tr("keyboard.nodevice", {{"why", "built without an audio backend"}}));
#endif
}

// THE KEYBOARD PANE. Drawn, hit-tested and played from one description of the keyboard, so the key a
// click lands on is the key that is drawn.
//
// THE USER'S THREE COMPLAINTS ABOUT IT, and what each became:
//
//   "Fix the keyboard (it's broken it doesn't look like a keyboard. The black keys are extending to the
//    bottom..."  -> every key now ends at the SAME baseline, which is what makes a keyboard a keyboard.
//    The white keys are one long row and the black keys are SHORTER, drawn over the top of it.
//
//   "...and I'm not sure what the green lines are."  -> they were gone before this round; nothing here
//    draws a line on a key. What is left on a key is its sample NUMBER.
//
//   "If they're velocity, then velocity can be triggered depending on height of key pressed (higher =
//    lighter velocity)."  -> the click's HEIGHT is the velocity, and the readout says the number. See
//    `velocityAtKeyY`.
//
// AND THE ASSIGNMENT IS A NUMBER. For FF7 one sample serves the whole keyboard, so a coloured band per
// key was a legend for a fact that never varied; the user asked for the number instead: "The sample list
// will show the number of the highlighted sample, the keys on the keyboard will show that number for
// which keys the sample is assigned to."
//
// WHICH SAMPLE A KEY PLAYS IS THE MODEL'S ANSWER, not this function's: `sampleForPianoKey` resolves the
// instrument's assigned samples and picks the nearest by its own unity key, which is the rule a
// multisample has always used. FF4-7's one-to-one assignment makes that the single sample for every key.
int drawKeyboardPane(HDC target, const RECT& pane, int program) {
  int y = drawPane(target, pane, "pane.keyboard", RGB(226, 214, 170));
  const int left = pane.left + 10;
  const int right = pane.right - 10;
  const akseq::config::Instrument* instrument = g_app.instruments.instrumentForProgram(program);
  const bool drum = instrument != nullptr && instrument->kind == akseq::config::InstrumentKind::Drum;
  const bool hasSamples = instrument != nullptr && !instrument->samples.empty();

  // THE KEYS, ALL ENDING ON ONE BASELINE.
  const int keyTop = y + 2;
  const int keyHeight = 86;                     // the white keys: the full depth of the keyboard
  const int blackHeight = keyHeight * 62 / 100;  // the black keys: SHORTER, sitting on the white keys
  const int baseline = keyTop + keyHeight;
  const int gridTop = keyTop + keyHeight + 6;   // the assignment row, below the keys
  const int gridHeight = 18;
  const int sheetWidth = std::max(right - left, 1);
  // The key row, recorded for the click-to-velocity mapping: a y inside it becomes a velocity in the
  // press path, from the SAME geometry the keys are drawn with.
  g_app.pianoVelocityTop = keyTop;
  g_app.pianoVelocitySpan = keyHeight;

  // The white keys first, edge to edge, so there is never a gap between two of them.
  g_app.pianoKeyCount = 0;
  for (int i = 0; i < kPianoKeyCount; ++i) {
    const int key = kPianoFirstKey + i;
    if (isBlackKey(key)) continue;
    const int x0 = left + sheetWidth * i / kPianoKeyCount;
    const int x1 = std::max(left + sheetWidth * (i + 1) / kPianoKeyCount, x0 + 1);
    RECT box{x0, keyTop, x1, baseline};
    g_app.pianoKeyRect[i] = box;
    COLORREF face = key == g_app.pianoPressedKey ? RGB(255, 224, 150) : RGB(226, 230, 238);
    HBRUSH brush = CreateSolidBrush(face);
    FillRect(target, &box, brush);
    DeleteObject(brush);
    HBRUSH edge = CreateSolidBrush(RGB(96, 102, 116));
    FrameRect(target, &box, edge);
    DeleteObject(edge);
  }
  // Then the black keys OVER them, which is the order a real keyboard is stacked in - and the reason a
  // click on a black key must be tested before the white key underneath it.
  for (int i = 0; i < kPianoKeyCount; ++i) {
    const int key = kPianoFirstKey + i;
    if (!isBlackKey(key)) continue;
    const int x0 = left + sheetWidth * i / kPianoKeyCount;
    const int x1 = std::max(left + sheetWidth * (i + 1) / kPianoKeyCount, x0 + 1);
    RECT box{x0, keyTop, x1, keyTop + blackHeight};
    g_app.pianoKeyRect[i] = box;
    COLORREF face = key == g_app.pianoPressedKey ? RGB(180, 140, 60) : RGB(24, 26, 32);
    HBRUSH brush = CreateSolidBrush(face);
    FillRect(target, &box, brush);
    DeleteObject(brush);
    HBRUSH edge = CreateSolidBrush(RGB(10, 12, 16));
    FrameRect(target, &box, edge);
    DeleteObject(edge);
  }
  g_app.pianoKeyCount = kPianoKeyCount;

  // C is labelled in every octave, so the user can find a register without counting keys.
  for (int i = 0; i < kPianoKeyCount; ++i) {
    const int key = kPianoFirstKey + i;
    if (key % 12 != 0 || isBlackKey(key)) continue;
    const RECT& box = g_app.pianoKeyRect[i];
    SetTextColor(target, RGB(60, 66, 80));
    RECT label{box.left, baseline - 16, box.right, baseline - 2};
    char text[8];
    std::snprintf(text, sizeof(text), "C%d", key / 12 - 1);
    DrawTextW(target, toWide(text).c_str(), -1, &label, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
  }

  // THE ASSIGNMENT ROW: the sample NUMBER under each key it serves, which is exactly what the user asked
  // for. A number rather than a colour, because the number is the thing the sample list shows too.
  {
    RECT strip{left, gridTop, right, gridTop + gridHeight};
    HBRUSH sb = CreateSolidBrush(RGB(18, 21, 28));
    FillRect(target, &strip, sb);
    DeleteObject(sb);
    HBRUSH sr = CreateSolidBrush(RGB(40, 47, 61));
    FrameRect(target, &strip, sr);
    DeleteObject(sr);
    if (hasSamples) {
      for (int i = 0; i < kPianoKeyCount; ++i) {
        const int key = kPianoFirstKey + i;
        // A BLACK KEY HAS NO CELL OF ITS OWN: its sample is the one its white neighbours take, and
        // drawing the same number three times inside one octave is noise rather than information.
        if (isBlackKey(key)) continue;
        const int serving = sampleForPianoKey(program, key);
        const int x0 = left + sheetWidth * i / kPianoKeyCount;
        const int x1 = std::max(left + sheetWidth * (i + 1) / kPianoKeyCount, x0 + 1);
        if (serving < 0) continue;
        char text[12];
        std::snprintf(text, sizeof(text), "%d", serving);
        // The sample the panel is showing is emphasised, so the list and the keyboard agree about which
        // one is being read.
        SetTextColor(target, serving == g_app.panelSample ? RGB(255, 226, 150) : RGB(150, 190, 240));
        RECT cell{x0, gridTop, x1, gridTop + gridHeight};
        DrawTextW(target, toWide(text).c_str(), -1, &cell,
                  DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        // And the numbers are separated, so a five-digit run of adjacent samples is still readable.
        RECT sep{x1 - 1, gridTop + 3, x1, gridTop + gridHeight - 3};
        HBRUSH sb2 = CreateSolidBrush(RGB(40, 47, 61));
        FillRect(target, &sep, sb2);
        DeleteObject(sb2);
      }
    }
  }

  // THE READOUT: what the keyboard is showing, and what a click will do - including the velocity, which
  // is why the line exists: a control whose gesture is invisible is a control nobody uses.
  y = gridTop + gridHeight + 4;
  std::string line;
  if (instrument == nullptr) {
    line = akseq::loc::tr("instrument.nomodel");
  } else if (!hasSamples) {
    line = akseq::loc::tr("keyboard.noassign");
  } else if (drum) {
    // FF7 reaches a kit through the sequence's 0xEC, not through the bank, so the honest statement is
    // where the kit lives rather than an invented key map.
    line = akseq::loc::tr("keyboard.drum", {{"count", std::to_string(instrument->samples.size())}});
  } else {
    line = akseq::loc::tr("keyboard.hint", {{"count", std::to_string(instrument->samples.size())}});
  }
  SetTextColor(target, RGB(150, 162, 186));
  RECT readout{left, y, right, y + 15};
  DrawTextW(target, toWide(line).c_str(), -1, &readout,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  y += 16;

  // THE VELOCITY LINE, and it reports the value a click at the LAST pressed height would give - so the
  // gesture can be learned by doing rather than by being told. "higher = lighter velocity" (user).
  if (hasSamples) {
    SetTextColor(target, RGB(126, 138, 162));
    RECT v{left, y, right, y + 15};
    DrawTextW(target,
              toWide(akseq::loc::tr("keyboard.velocity",
                                    {{"velocity", std::to_string(g_app.pianoLastVelocity)}})).c_str(),
              -1, &v, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    y += 16;
  }
  // The driver's own channel rule, stated where the samples are: "in this driver each track sounds on
  // its own channel" is the explanation the user asked for beside the assignment.
  SetTextColor(target, RGB(122, 134, 158));
  RECT rule{left, y, right, y + 15};
  DrawTextW(target, toWide(akseq::loc::tr("keyboard.one.to.one")).c_str(), -1, &rule,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  return y + 17;
}

// THE ENVELOPE GRAPH, drawn from the values the CHIP'S OWN ENGINE produced.
//
// `curve` is not a formula and not a sketch: it is `chip::spu::Envelope` - the generator the audio uses -
// loaded with this articulation's register, ticked one 44.1 kHz sample at a time, keyed off part way
// through. So the graph cannot disagree with the sound, which is the only property that makes such a graph
// worth drawing at all (a hand-drawn ADSR curve would be a second implementation of the rate equations and
// would eventually be believed over the engine).
//
// The sustain LEVEL is drawn as a reference line because it is a level and not a time, and the key-off
// point is marked because the release is the part of the envelope a musician actually judges.
void drawEnvelopeGraph(HDC target, const RECT& box, const std::vector<std::int32_t>& curve,
                       std::size_t keyOffAt, int sustainLevel) {
  HBRUSH bg = CreateSolidBrush(RGB(16, 18, 24));
  FillRect(target, &box, bg);
  DeleteObject(bg);
  HBRUSH edge = CreateSolidBrush(RGB(46, 54, 70));
  FrameRect(target, &box, edge);
  DeleteObject(edge);

  const int sheetWidth = static_cast<int>(box.right) - static_cast<int>(box.left);
  const int height = static_cast<int>(box.bottom) - static_cast<int>(box.top);
  if (sheetWidth <= 4 || height <= 4 || curve.empty()) {
    SetTextColor(target, RGB(108, 116, 134));
    RECT none = box;
    DrawTextW(target, toWide(akseq::loc::tr("instrument.env.none")).c_str(), -1, &none,
              DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    return;
  }

  // The sustain level the register asks for, as the same fraction the envelope will settle at.
  const int sustainY =
      box.bottom - 2 - static_cast<int>(static_cast<double>(std::min(sustainLevel, 0x7FFF)) /
                                        static_cast<double>(akseq::chip::spu::kEnvelopeMax) *
                                        (height - 6));
  HBRUSH guide = CreateSolidBrush(RGB(52, 60, 78));
  RECT sustain{box.left + 1, sustainY, box.right - 1, sustainY + 1};
  FillRect(target, &sustain, guide);
  DeleteObject(guide);

  // One column per pixel, taking the value at the START of that column's slice: the envelope is
  // monotonic within a segment, so the first sample describes the segment's shape without the smear a
  // min/max envelope would give.
  HBRUSH ink = CreateSolidBrush(RGB(150, 210, 160));
  for (int c = 0; c < sheetWidth; ++c) {
    const std::size_t at = curve.size() * static_cast<std::size_t>(c) / static_cast<std::size_t>(sheetWidth);
    if (at >= curve.size()) break;
    const int level = static_cast<int>(std::clamp(curve[at], 0, akseq::chip::spu::kEnvelopeMax));
    const int py = box.bottom - 2 - level * (height - 6) / akseq::chip::spu::kEnvelopeMax;
    RECT dot{box.left + c, py, box.left + c + 1, py + 2};
    FillRect(target, &dot, ink);
  }
  DeleteObject(ink);

  if (keyOffAt > 0 && keyOffAt < curve.size()) {
    const int kx = box.left + static_cast<int>(static_cast<long long>(keyOffAt) * sheetWidth /
                                               static_cast<long long>(curve.size()));
    HBRUSH key = CreateSolidBrush(RGB(255, 140, 140));
    RECT line{kx, box.top + 1, kx + 1, box.bottom - 1};
    FillRect(target, &line, key);
    DeleteObject(key);
  }
  SetTextColor(target, RGB(120, 132, 156));
  RECT label{box.left + 3, box.top + 1, box.right - 3, box.top + 13};
  DrawTextW(target, toWide(akseq::loc::tr("instrument.env.caption")).c_str(), -1, &label,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
}

// =================================================================================================
// THE PANES OF THE INSTRUMENT AND SAMPLE TABS
//
// Reading order, top to bottom, and the same order on both tabs so the eye learns it once:
//
//   Instruments tab only:  INSTRUMENT   - which instrument, its own name, source, GM patch, kind, samples
//   SAMPLE VIEW            - the waveform FIRST (the user likes it), its addresses and loop BELOW it
//   ENVELOPE               - four knobs, and the graph of what those knobs are doing
//   KEYBOARD               - the samples assigned to keys, and a click that plays them
//   SAMPLE DETAILS         - the sample's own name, source, GM patch, pitch and length, as text fields
// =================================================================================================

// --- the sample view ------------------------------------------------------------------------------
//
// THE USER'S RESTRUCTURE, in their words:
//
//   "There's a sample list on the left column, I'm wondering if it's better to put it in the Sample View.
//    Reduce the Sample View to be a much smaller waveform view to the right column of that pane, then the
//    left column can be the samples listed, highlighted samples can be the sample used in the instrument."
//
//   "The sample list will show the number of the highlighted sample, the keys on the keyboard will show
//    that number for which keys the sample is assigned to."
//
//   "Sample Details needs to go. It's basically just a repeat of what's in the Samples tab."
//
// So the pane is TWO COLUMNS:
//
//   LEFT   the bank's samples, listed in full, with the number the keyboard shows; a click selects one.
//          Below the list, the selected sample's own NAME / SOURCE / GM fields - which is what the
//          removed SAMPLE DETAILS pane used to hold, kept because they are the user's documentation and
//          they belong beside the list they describe.
//   RIGHT  a smaller waveform, with its loop markers and zoom controls, and the addresses under it.
//
// WHICH IS SELECTED IS THE MODEL'S ANSWER, not a second selection: `g_app.sampleSelected` is what the
// sidebar's list and this pane's list both set, so the keyboard's emphasised number, the waveform and
// the fields can never describe three different samples.
int drawSampleViewPane(HDC target, const RECT& pane, int selected,
                       const akseq::play::AkaoArticulation& art) {
  int y = drawPane(target, pane, "pane.sample", RGB(150, 210, 240));
  const int left = pane.left + 10;
  const int right = pane.right - 10;
  const int bottom = pane.bottom - 8;

  // THE HEADINGS ABOVE BOTH COLUMNS: which sample is being shown, and what it is called.
  const std::string sampleLabel = g_app.instruments.empty()
                                      ? g_app.instrumentNames.find(selected)
                                      : g_app.instruments.labelForSample(selected);
  char head[192];
  std::snprintf(head, sizeof(head), "%s %d  %s", akseq::loc::tr("instrument.sample").c_str(), selected,
                sampleLabel.empty() ? akseq::loc::tr("instrument.unnamed").c_str()
                                    : sampleLabel.c_str());
  SetTextColor(target, sampleLabel.empty() ? RGB(148, 156, 174) : RGB(232, 214, 168));
  RECT hr{left, y, right, y + 16};
  DrawTextW(target, toWide(head).c_str(), -1, &hr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  y += 18;

  // --- the two columns -------------------------------------------------------------------------
  const int gap = 10;
  const int totalWidth = std::max(right - left, 120);
  const int listW = std::clamp(totalWidth * 42 / 100, 200, totalWidth - 220);
  const int waveLeft = left + listW + gap;

  // ================= LEFT COLUMN: THE SAMPLES, THEN THE SELECTED ONE'S FIELDS =================
  const int fieldsH = 3 * (14 + 22) + 6;  // name, source and GM patch, each with its own label row
  RECT list{pane.left + 4, y, left + listW, bottom - fieldsH - 8};
  if (list.bottom > list.top) {
    HBRUSH lb = CreateSolidBrush(RGB(17, 20, 26));
    FillRect(target, &list, lb);
    DeleteObject(lb);
    HBRUSH lr = CreateSolidBrush(RGB(46, 54, 70));
    FrameRect(target, &list, lr);
    DeleteObject(lr);

    drawSubHeading(target, list.left + 6, list.top + 2, list.right - 6,
                   akseq::loc::tr("pane.samples").c_str());
    const int rowTop = list.top + 18;
    const int rowH = 16;
    const int rows = std::max((static_cast<int>(list.bottom) - rowTop - 2) / rowH, 1);
    const int count = g_app.instruments.empty()
                          ? static_cast<int>(g_app.bank ? g_app.bank->articulationCount() : 0)
                          : static_cast<int>(g_app.instruments.samples.size());
    // THE LIST SCROLLS WITH THE SELECTION, so a sample reached from the sidebar's own list is VISIBLE
    // here too - a list that does not follow its own selection is a list nobody trusts.
    int first = 0;
    if (selected >= 0 && selected >= rows) first = selected - rows + 1;
    g_app.sampleListFirst = first;
    g_app.sampleListRows = rows;
    g_app.sampleListRect = RECT{list.left + 1, rowTop, list.right - 1, list.bottom - 1};
    g_app.sampleListRowHeight = rowH;
    for (int row = 0; row < rows; ++row) {
      const int id = first + row;
      if (id >= count) break;
      const std::string name = g_app.bank && id < static_cast<int>(g_app.bank->articulationCount())
                                   ? g_app.instruments.labelForSample(id)
                                   : std::string();
      RECT item{list.left + 1, rowTop + row * rowH, list.right - 1, rowTop + (row + 1) * rowH};
      if (id == selected) {
        HBRUSH sel = CreateSolidBrush(RGB(44, 58, 82));
        FillRect(target, &item, sel);
        DeleteObject(sel);
      }
      // THE NUMBER FIRST, because it is the number the keyboard shows.
      char text[192];
      std::snprintf(text, sizeof(text), "%3d  %s", id, name.c_str());
      SetTextColor(target, id == selected ? RGB(255, 226, 150) : RGB(190, 200, 218));
      RECT cell = item;
      cell.left += 6;
      DrawTextW(target, toWide(text).c_str(), -1, &cell,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }
    if (first + rows < count) {
      char more[96];
      std::snprintf(more, sizeof(more), "%s",
                    akseq::loc::tr("sample.list.more",
                                   {{"hidden", std::to_string(count - first - rows)}}).c_str());
      SetTextColor(target, RGB(120, 132, 156));
      RECT r{list.left + 6, list.bottom - 15, list.right - 6, list.bottom - 1};
      DrawTextW(target, toWide(more).c_str(), -1, &r,
                DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }
  }

  // --- the selected sample's own fields, which the removed SAMPLE DETAILS pane used to hold -------
  {
    const int fieldLeft = left;
    const int fieldW = std::max(listW - 4, 140);
    const char* const labels[3] = {"instrument.samplename", "instrument.source", "instrument.gmpatch"};
    const akseq::config::Sample* sample =
        g_app.instruments.empty() ? nullptr : g_app.instruments.sampleById(selected);
    const std::string values[3] = {
        sample != nullptr ? sample->name : std::string(),
        sample != nullptr ? sample->source : std::string(),
        sample != nullptr ? gmPatchText(sample->generalMidiPatch, false) : std::string(),
    };
    int fy = bottom - fieldsH - 2;
    for (int field = 0; field < 3; ++field) {
      RECT label{fieldLeft, fy, fieldLeft + fieldW, fy + 14};
      SetTextColor(target, RGB(122, 134, 158));
      DrawTextW(target, toWide(akseq::loc::tr(labels[field])).c_str(), -1, &label,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
      RECT box{fieldLeft, fy + 14, fieldLeft + fieldW, fy + 14 + 22};
      g_app.sampleFieldRect[field] = box;
      const bool active = g_app.sampleField == field;
      HBRUSH bg = CreateSolidBrush(active ? RGB(52, 62, 84) : RGB(20, 23, 30));
      FillRect(target, &box, bg);
      DeleteObject(bg);
      HBRUSH rim = CreateSolidBrush(active ? RGB(120, 210, 160) : RGB(48, 56, 72));
      FrameRect(target, &box, rim);
      DeleteObject(rim);
      std::string shown =
          (active && !g_app.sampleEntry.empty()) ? g_app.sampleEntry
          : values[field].empty()                ? std::string("-")
                                                 : values[field];
      if (active) shown += "|";
      SetTextColor(target, active ? RGB(255, 226, 150) : RGB(198, 208, 226));
      RECT fr = box;
      fr.left += 5;
      DrawTextW(target, toWide(shown).c_str(), -1, &fr,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
      fy += 14 + 22 + 2;
    }
  }

  // ================= RIGHT COLUMN: THE SMALLER WAVEFORM =================
  const int waveRight = right;
  // The two readout lines reserve their space first, so the waveform is sized by what is left.
  const int readoutHeight = 17 * 2;
  RECT wave{waveLeft, y, waveRight, std::max(static_cast<int>(pane.bottom) - 8 - readoutHeight, y + 40)};
  if (wave.right < wave.left) wave.right = wave.left;
  if (wave.bottom < wave.top) wave.bottom = wave.top;
  g_app.adsrWaveRect = wave;
  HBRUSH wb = CreateSolidBrush(RGB(14, 16, 21));
  FillRect(target, &wave, wb);
  DeleteObject(wb);
  const int columns = std::max(static_cast<int>(wave.right) - static_cast<int>(wave.left), 0);
  const int rows = std::max(static_cast<int>(wave.bottom) - static_cast<int>(wave.top), 0);
  const std::size_t total = g_app.waveSamples.size();

  std::size_t first = 0;
  std::size_t visible = total;
  if (g_app.waveZoom > 0 && total > 0) {
    const std::size_t wanted = std::max<std::size_t>(
        32, total * 100 / static_cast<std::size_t>(std::max(g_app.waveZoom, 1)));
    visible = std::min(wanted, total);
    const std::size_t maxFirst = total > visible ? total - visible : 0;
    first = std::min(static_cast<std::size_t>(std::max(g_app.waveFirst, 0)), maxFirst);
    g_app.waveFirst = static_cast<int>(first);
  } else {
    g_app.waveFirst = 0;
  }

  if (columns > 0 && rows > 0 && total > 0 && visible > 0) {
    int peak = 1;
    for (const std::int16_t value : g_app.waveSamples) {
      const int magnitude = value < 0 ? -static_cast<int>(value) : static_cast<int>(value);
      if (magnitude > peak) peak = magnitude;
    }
    const double centre = (wave.top + wave.bottom) * 0.5;
    const double half = (wave.bottom - wave.top) * 0.5 - 2.0;
    auto columnOf = [&](std::size_t sample) -> int {
      if (visible == 0) return static_cast<int>(wave.left);
      return static_cast<int>(wave.left) +
             static_cast<int>((sample - first) * static_cast<std::size_t>(columns) / visible);
    };
    auto drawMarker = [&](std::size_t sample, COLORREF colour, const char* label) {
      const int x = columnOf(sample);
      if (x < wave.left || x > wave.right) return;
      HBRUSH marker = CreateSolidBrush(colour);
      RECT line{x, wave.top, x + 1, wave.bottom};
      FillRect(target, &line, marker);
      DeleteObject(marker);
      SetTextColor(target, colour);
      RECT lr{x + 2, wave.top + 1, x + 76, wave.top + 14};
      DrawTextW(target, toWide(label).c_str(), -1, &lr,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    };

    // The loop body first, as a shade, so the waveform is drawn over it.
    if (g_app.waveLoopEnd > 0 && g_app.waveLoopEnd > g_app.waveLoopStart) {
      const int loopFrom =
          std::max(columnOf(static_cast<std::size_t>(g_app.waveLoopStart)), static_cast<int>(wave.left));
      const int loopTo =
          std::min(columnOf(static_cast<std::size_t>(g_app.waveLoopEnd)), static_cast<int>(wave.right));
      if (loopTo > loopFrom) {
        RECT loopBody{loopFrom, wave.top, loopTo, wave.bottom};
        HBRUSH shade = CreateSolidBrush(RGB(26, 34, 48));
        FillRect(target, &loopBody, shade);
        DeleteObject(shade);
      }
    }

    HBRUSH grid = CreateSolidBrush(RGB(34, 40, 52));
    RECT zero{wave.left, static_cast<int>(centre), wave.right, static_cast<int>(centre) + 1};
    FillRect(target, &zero, grid);
    DeleteObject(grid);
    HBRUSH ink = CreateSolidBrush(RGB(126, 186, 255));
    for (int c = 0; c < columns; ++c) {
      const std::size_t from =
          first + visible * static_cast<std::size_t>(c) / static_cast<std::size_t>(columns);
      const std::size_t to = std::max<std::size_t>(
          from + 1,
          first + visible * static_cast<std::size_t>(c + 1) / static_cast<std::size_t>(columns));
      std::int16_t lo = 32767;
      std::int16_t hi = -32768;
      for (std::size_t i = from; i < to && i < total; ++i) {
        lo = std::min(lo, g_app.waveSamples[i]);
        hi = std::max(hi, g_app.waveSamples[i]);
      }
      if (lo > hi) continue;
      const int y0 = static_cast<int>(centre - half * hi / peak);
      const int y1 = static_cast<int>(centre - half * lo / peak);
      RECT column{wave.left + c,
                  std::clamp(std::min(y0, y1), static_cast<int>(wave.top), static_cast<int>(wave.bottom)),
                  wave.left + c + 1,
                  std::clamp(std::max(y0, y1) + 1, static_cast<int>(wave.top),
                             static_cast<int>(wave.bottom))};
      if (column.bottom <= column.top) column.bottom = column.top + 1;
      FillRect(target, &column, ink);
    }
    DeleteObject(ink);

    drawMarker(0, RGB(226, 176, 96), akseq::loc::tr("instrument.marker.start").c_str());
    if (g_app.waveLoopStart >= 0) {
      drawMarker(static_cast<std::size_t>(g_app.waveLoopStart), RGB(120, 230, 160),
                 akseq::loc::tr("instrument.marker.loopstart").c_str());
    }
    if (g_app.waveLoopEnd >= 0) {
      drawMarker(static_cast<std::size_t>(g_app.waveLoopEnd), RGB(255, 140, 140),
                 akseq::loc::tr("instrument.marker.loopend").c_str());
    }

    char readout[192];
    std::snprintf(readout, sizeof(readout), "%s %zu..%zu %s  %s %d%%  peak %d",
                  akseq::loc::tr("instrument.view").c_str(), first, first + visible,
                  akseq::loc::tr("instrument.samples.of").c_str(),
                  akseq::loc::tr("instrument.zoom").c_str(), g_app.waveZoom, peak);
    SetTextColor(target, RGB(120, 132, 156));
    RECT ro{wave.left + 4, wave.bottom - 15, wave.right - 190, wave.bottom - 2};
    DrawTextW(target, toWide(readout).c_str(), -1, &ro,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  } else if (total == 0) {
    SetTextColor(target, RGB(108, 116, 134));
    DrawTextW(target, toWide(akseq::loc::tr("instrument.nosample")).c_str(), -1, &wave,
              DT_CENTER | DT_SINGLELINE | DT_VCENTER);
  }

  // THE ZOOM CONTROLS, in the corner of the waveform itself and laid out right to left like the
  // transport's buttons. Ctrl+wheel does the same thing and follows the app's existing convention;
  // these exist so the control is discoverable without knowing the convention.
  {
    HGDIOBJ f = SelectObject(target, GetStockObject(DEFAULT_GUI_FONT));
    const int bw = 30;
    const int bh = 16;
    const int by = wave.top + 2;
    int zright = static_cast<int>(wave.right) - 4;
    auto zoomButton = [&](const wchar_t* glyph, RECT& store) {
      store = RECT{zright - bw, by, zright, by + bh};
      HBRUSH b = CreateSolidBrush(RGB(40, 46, 60));
      FillRect(target, &store, b);
      DeleteObject(b);
      SetTextColor(target, RGB(200, 212, 234));
      RECT t = store;
      DrawTextW(target, glyph, -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      zright -= bw + 2;
    };
    zoomButton(toWide(akseq::loc::tr("instrument.zoom.in")).c_str(), g_app.waveZoomInRect);
    zoomButton(toWide(akseq::loc::tr("instrument.zoom.out")).c_str(), g_app.waveZoomOutRect);
    zoomButton(toWide(akseq::loc::tr("instrument.zoom.fit")).c_str(), g_app.waveFitRect);
    SelectObject(target, f);
  }

  // --- AND NOW THE METADATA, BELOW THE PICTURE ----------------------------------------------------
  y = wave.bottom + 4;
  const char* const kind = g_app.waveLoopEnd < 0
                               ? "instrument.loop.none"
                               : (g_app.waveLoopRepeat ? "instrument.loop.endless"
                                                       : "instrument.loop.oneshot");
  char info[256];
  std::snprintf(info, sizeof(info), "%s %u (+0x%X)   %s %u..%u   %s   %zu %s",
                akseq::loc::tr("instrument.start").c_str(), static_cast<unsigned>(art.spuStart),
                static_cast<unsigned>(std::max(g_app.waveStartOffset, 0)),
                akseq::loc::tr("instrument.loop").c_str(), static_cast<unsigned>(art.spuLoop),
                static_cast<unsigned>(art.spuLoop + static_cast<std::uint32_t>(
                                                         std::max(g_app.waveLoopEnd, 0) / 28 * 16)),
                akseq::loc::tr(kind).c_str(), g_app.waveSamples.size(),
                akseq::loc::tr("instrument.samples.count").c_str());
  SetTextColor(target, g_app.waveLoopEnd >= 0 ? RGB(196, 216, 240) : RGB(150, 158, 176));
  RECT ir{waveLeft, y, waveRight, y + 16};
  DrawTextW(target, toWide(info).c_str(), -1, &ir, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  y += 17;

  char pitch[192];
  std::snprintf(pitch, sizeof(pitch), "%s %d    %s %+d ct",
                akseq::loc::tr("instrument.unity").c_str(), art.unityKey,
                akseq::loc::tr("instrument.finetune").c_str(), art.fineTuneCents);
  SetTextColor(target, RGB(150, 158, 176));
  RECT pr{waveLeft, y, waveRight, y + 16};
  DrawTextW(target, toWide(pitch).c_str(), -1, &pr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  return y + 17;
}
// --- the envelope ---------------------------------------------------------------------------------
//
// FOUR KNOBS AND THE GRAPH OF WHAT THEY DO. The graph is the chip's own envelope generator run for this
// register (see `buildEnvelopeCurve`), so the picture cannot disagree with the sound - and it is rebuilt
// on every knob move, including mid-drag, which is the defect the user reported: "The Envelope does not
// update when ADSR is played with".
//
// THE USER'S THREE CHANGES, all of them about the arrangement rather than the values:
//   * "You do have an ADSR label under the value. How about we put the ADSR labels above the knobs?"
//     -> the letter is drawn in its own row ABOVE each knob, and the knob draws only its value.
//   * "There are squares around the knobs, let's lose those." -> the frame is gone; the knob's own ring
//     of ticks is what shows its range.
//   * "Reduce the ADSR envelope view on the right and let's keep some open space for other options we
//     need to put here." -> the graph takes a bounded share of the sheetWidth and the room to its right is
//     given to the sample's own raw fields, which had no home after SAMPLE DETAILS was removed.
int drawEnvelopePane(HDC target, const RECT& pane, const akseq::play::AkaoArticulation& art) {
  int y = drawPane(target, pane, "pane.envelope", RGB(180, 226, 186));
  const int left = pane.left + 10;
  const int right = pane.right - 10;
  const int labelH = 14;
  const int knobW = 58;
  const int knobH = 72;
  const int knobTop = y + labelH;  // the LABEL ROW is above the dial, not below the value

  for (int i = 0; i < 4; ++i) {
    const int fieldIndex = kAdsrShown[i];
    const bool draggingThis = g_app.adsrDragging && g_app.adsrField == fieldIndex;
    const int value = draggingThis ? g_app.adsrDragValue
                                   : art.adsrFields[static_cast<std::size_t>(fieldIndex)];
    const int maxValue = std::max(kAdsrFields[fieldIndex].maxValue, 1);
    const int x = left + i * (knobW + 6);
    // THE LABEL, above its knob. The four letters are the fixed musical shorthand of the envelope
    // stages, so - like GM patch names and note names - they are not translated.
    SetTextColor(target, g_app.adsrField == fieldIndex ? RGB(226, 240, 210) : RGB(126, 160, 136));
    RECT label{x, y, x + knobW, y + labelH};
    DrawTextW(target, toWide(kAdsrFields[fieldIndex].label).c_str(), -1, &label,
              DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    RECT box{x, knobTop, x + knobW, knobTop + knobH};
    g_app.adsrFieldRect[i] = box;
    const bool active = g_app.adsrField == fieldIndex;
    const bool typing = g_app.adsrTyping && g_app.adsrField == fieldIndex;
    drawKnob(target, box, value, maxValue, active, typing, g_app.adsrEntry);
  }

  // THE GRAPH, REDUCED: a bounded share of the sheetWidth rather than everything right of the knobs. The
  // envelope's shape reads perfectly well at 320 pixels, and the user asked for room for other options.
  const int knobsRight = left + 4 * (knobW + 6);
  const int graphLeft = knobsRight + 10;
  const int graphW = std::min(320, std::max(right - graphLeft - 220, 0));
  if (graphW > 80) {
    RECT graph{graphLeft, y + labelH, graphLeft + graphW, y + labelH + knobH};
    drawEnvelopeGraph(target, graph, g_app.envCurve, g_app.envKeyOffAt,
                      akseq::chip::spu::sustainLevelOf(art.adsr.sustainLevel));
  }
  // AND THE OPEN SPACE THE USER ASKED TO KEEP, used for the raw fields the graph is composed from. They
  // are the numbers a musician checks when the shape looks wrong, and after SAMPLE DETAILS was removed
  // there was nowhere left that said them.
  {
    const int infoLeft = graphLeft + graphW + 12;
    if (right - infoLeft > 120) {
      int infoY = y + labelH + 2;
      const auto infoLine = [&](const std::string& text, COLORREF colour) {
        SetTextColor(target, colour);
        RECT r{infoLeft, infoY, right, infoY + 15};
        DrawTextW(target, toWide(text).c_str(), -1, &r,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        infoY += 16;
      };
      char raw[160];
      std::snprintf(raw, sizeof(raw), "%s %d %d %d %d %d",
                    akseq::loc::tr("instrument.adsrraw").c_str(), art.adsrFields[0],
                    art.adsrFields[1], art.adsrFields[2], art.adsrFields[3], art.adsrFields[4]);
      infoLine(raw, RGB(150, 168, 190));
      char pitch[160];
      std::snprintf(pitch, sizeof(pitch), "%s %d   %s %+d ct",
                    akseq::loc::tr("instrument.unity").c_str(), art.unityKey,
                    akseq::loc::tr("instrument.finetune").c_str(), art.fineTuneCents);
      infoLine(pitch, RGB(150, 168, 190));
      // The driver's own channel rule, which is the explanation the user asked for and which belongs
      // beside the ADSR: the priority effect exists precisely so a RELEASE can ring out.
      const akseq::config::MusicSystemDriver* driver =
          akseq::config::driverById(g_app.driverId);
      if (driver != nullptr && right - infoLeft > 200) {
        SetTextColor(target, RGB(126, 138, 162));
        RECT r{infoLeft, infoY, right, infoY + 15};
        DrawTextW(target, toWide(akseq::loc::tr("keyboard.one.to.one")).c_str(), -1, &r,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
      }
    }
  }
  SetTextColor(target, RGB(122, 134, 158));
  RECT hint{left, knobTop + knobH + 1, right, knobTop + knobH + 15};
  DrawTextW(target, toWide(akseq::loc::tr("instrument.knob.hint")).c_str(), -1, &hint,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  return y;
}

// --- the sample's own details: REMOVED -------------------------------------------------------------
//
// "Sample Details needs to go. It's basically just a repeat of what's in the Samples tab." (user)
//
// The pane is gone in full, and every field it carried survived elsewhere: the NAME, SOURCE and GM patch
// are the three fields beside the sample list in the SAMPLE VIEW - they are documentation about a sample,
// so they belong with the list of samples - and the addresses, unity key and length are the readouts
// under the waveform. The one thing that followed them nowhere, the retired `origins.json` note, was
// already retired by the model, which puts a source on the SAMPLE itself.
//
// `pane.details` is left in the catalogue rather than deleted: a key removed from en.txt and ja.txt
// together is a translation nobody can reuse if the pane ever returns, and the coverage test only
// requires the two files to agree with each other.
// --- the instrument itself -------------------------------------------------------------------------
//
// THE USER'S LAYOUT, and it is a two-column form rather than three rows:
//
//   "Instrument name / source / GM patch should be on the left side of the pane, on the right side, put
//    the 'Kind' and its switch there. change the label from 'Kind' to 'Type' (type makes more sense).
//    Remove the 'Assigned Samples' section from here because we're going to put it in the keyboard /
//    sample details section."
//
// So: NAME, SOURCE and GM patch down the left; TYPE and what the loaded songs observed about it on the
// right. The assigned-samples list is GONE from this pane - the samples are named in the SAMPLES list
// beside the waveform in the pane below, and the keyboard shows which number serves which key, which is
// where an assignment is actually read.
//
// The Type switch is still the user's LABEL and not the sequence's runtime state: `observedDrumUse` is
// evidence and is shown beside it, and where the two disagree the label wins (docs/12 7.2).
int drawInstrumentPane(HDC target, const RECT& pane) {
  int y = drawPane(target, pane, "pane.instrument", RGB(232, 214, 168));
  const akseq::config::Instrument* instrument =
      g_app.instruments.instrumentForProgram(g_app.instrumentProgram);
  const int left = pane.left + 10;
  const int right = pane.right - 10;
  const int totalWidth = right - left;
  char head[192];
  std::snprintf(head, sizeof(head), "%s %d   %s", akseq::loc::tr("instrument.program").c_str(),
                g_app.instrumentProgram, akseq::loc::tr("instrument.hint").c_str());
  SetTextColor(target, RGB(150, 162, 186));
  RECT hr{left, y - 2, right, y + 12};
  DrawTextW(target, toWide(head).c_str(), -1, &hr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  y += 14;
  if (instrument == nullptr) {
    SetTextColor(target, RGB(140, 148, 166));
    RECT none{left, y, right, y + 18};
    DrawTextW(target, toWide(akseq::loc::tr("instrument.nomodel")).c_str(), -1, &none,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    return y + 18;
  }

  const int rowH = 22;
  // THE RIGHT COLUMN IS A FIXED WIDTH so the left column's fields have a predictable share - a form
  // whose fields jump about when a translation changes length is the "I don't know where anything is"
  // the user complained about the first time these fields were laid out.
  const int rightW = std::min(std::max(totalWidth / 3, 240), 360);
  const int colGap = 14;
  const int leftW = std::max(totalWidth - rightW - colGap, 140);
  const int rightX = left + leftW + colGap;

  const char* const labels[3] = {"instrument.name", "instrument.source", "instrument.gmpatch"};
  const std::string values[3] = {
      instrument->name,
      instrument->source,
      instrument->generalMidiPatch >= 0 ? std::to_string(instrument->generalMidiPatch) : std::string(),
  };
  const auto drawField = [&](int field, const RECT& box, const std::string& value) {
    drawSubHeading(target, box.left, box.top - 14, box.right, akseq::loc::tr(labels[field]).c_str());
    g_app.instrumentFieldRect[field] = box;  // stored as painted, so the click uses what was drawn
    const bool active = g_app.instrumentField == field;
    HBRUSH bg = CreateSolidBrush(active ? RGB(52, 62, 84) : RGB(20, 23, 30));
    FillRect(target, &box, bg);
    DeleteObject(bg);
    HBRUSH rim = CreateSolidBrush(active ? RGB(255, 214, 120) : RGB(48, 56, 72));
    FrameRect(target, &box, rim);
    DeleteObject(rim);
    std::string shown =
        (active && !g_app.instrumentEntry.empty()) ? g_app.instrumentEntry
        : value.empty()                            ? std::string("-")
                                                   : value;
    if (active) shown += "|";
    SetTextColor(target, active ? RGB(255, 226, 150) : RGB(198, 208, 226));
    RECT fr = box;
    fr.left += 5;
    DrawTextW(target, toWide(shown).c_str(), -1, &fr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  };

  // THE LEFT COLUMN: name, GM patch on the first row, then the source across the column.
  int fieldY = y;
  {
    const int gmW = std::min(std::max(leftW / 3, 90), 150);
    const int nameW = std::max(leftW - gmW - 8, 80);
    drawField(0, RECT{left, fieldY + 14, left + nameW, fieldY + 14 + rowH}, values[0]);
    drawField(2, RECT{left + nameW + 8, fieldY + 14, left + leftW, fieldY + 14 + rowH}, values[2]);
  }
  fieldY += 14 + rowH + 22;
  drawField(1, RECT{left, fieldY + 14, left + leftW, fieldY + 14 + rowH}, values[1]);

  // THE RIGHT COLUMN: the TYPE switch, the evidence beside it, and the GM patch's own name - which is
  // what turns "58" into something a musician can check.
  {
    int typeY = y;
    const bool drum = instrument->kind == akseq::config::InstrumentKind::Drum;
    // "change the label from 'Kind' to 'Type'" - the catalogue key is unchanged and only its text moved,
    // so a translation cannot be orphaned by the rename.
    drawSubHeading(target, rightX, typeY, rightX + rightW, akseq::loc::tr("instrument.kind").c_str());
    const int w = std::min(std::max(rightW / 2, 110), 150);
    g_app.instrumentKindRect = RECT{rightX, typeY + 14, rightX + w, typeY + 14 + rowH};
    HBRUSH kb = CreateSolidBrush(drum ? RGB(150, 86, 56) : RGB(44, 70, 58));
    FillRect(target, &g_app.instrumentKindRect, kb);
    DeleteObject(kb);
    HBRUSH kr = CreateSolidBrush(RGB(96, 108, 132));
    FrameRect(target, &g_app.instrumentKindRect, kr);
    DeleteObject(kr);
    SetTextColor(target, RGB(240, 240, 240));
    RECT kt = g_app.instrumentKindRect;
    DrawTextW(target,
              toWide(akseq::loc::tr(drum ? "instrument.kind.drum" : "instrument.kind.melodic")).c_str(),
              -1, &kt, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    std::string evidence = instrument->observedDrumUse ? akseq::loc::tr("instrument.observed.drum")
                                                       : akseq::loc::tr("instrument.observed.none");
    if (instrument->observedDrumUse && !drum) evidence += "  " + akseq::loc::tr("instrument.disagree");
    SetTextColor(target, instrument->observedDrumUse ? RGB(226, 176, 96) : RGB(120, 130, 150));
    RECT er{rightX + w + 8, typeY + 14, rightX + rightW, typeY + 14 + rowH};
    DrawTextW(target, toWide(evidence).c_str(), -1, &er,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    typeY += 14 + rowH + 10;

    // The GM patch's NAME, and an honest statement when it is unset. A bare number does not tell anyone
    // whether it is right, which is why this line exists at all.
    SetTextColor(target, instrument->generalMidiPatch >= 0 ? RGB(198, 208, 226) : RGB(128, 138, 158));
    RECT gm{rightX, typeY, rightX + rightW, typeY + 16};
    DrawTextW(target,
              toWide(instrument->generalMidiPatch >= 0
                         ? gmPatchText(instrument->generalMidiPatch, true)
                         : akseq::loc::tr("instrument.gm.unset")).c_str(),
              -1, &gm, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    typeY += 18;

    // AND WHERE THE SAMPLES WENT, said rather than left as an absence: the user asked for the section to
    // be removed from here, and a pointer is kinder than a hole.
    SetTextColor(target, RGB(122, 134, 158));
    RECT moved{rightX, typeY, rightX + rightW, typeY + 16};
    DrawTextW(target, toWide(akseq::loc::tr("sample.list.hint")).c_str(), -1, &moved,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  }
  // The assigned-samples rectangle is explicitly emptied: the section is gone, and a stale rectangle
  // would be a click target for something that is not drawn.
  g_app.instrumentSamplesRect = RECT{0, 0, -1, -1};
  return std::max(fieldY + 14 + rowH + 6, y + 90);
}

void drawApp(HWND hwnd, HDC target) {
  RECT rc{};
  GetClientRect(hwnd, &rc);
  const int width = rc.right;
  const int height = rc.bottom;

  // Nothing has been painted yet, INCLUDING the effect lanes - which are only drawn on the Sequencer tab.
  // A lane rectangle left over from a previous paint is a click target for something that is not there, so
  // the count starts at zero and the lane loop raises it when it really draws them.
  g_app.effectLanePainted = 0;
  // The same rule for the keyboard: it is only drawn on the Instruments and Samples tabs, so its key count
  // is zeroed here and raised by `drawKeyboardPane`. Without this a click where a key used to be - on a
  // tab that does not draw a keyboard at all - would play a note out of empty space.
  g_app.pianoKeyCount = 0;

  // --- sidebar ---------------------------------------------------------------
  RECT sidebar{0, 0, kSidebarWidth, height};
  HBRUSH sidebarBrush = CreateSolidBrush(RGB(22, 24, 30));
  FillRect(target, &sidebar, sidebarBrush);
  DeleteObject(sidebarBrush);

  RECT body{kSidebarWidth, 0, width, height};
  HBRUSH bodyBrush = CreateSolidBrush(RGB(18, 20, 26));
  FillRect(target, &body, bodyBrush);
  DeleteObject(bodyBrush);

  // --- title strip ----------------------------------------------------------
  RECT header{kSidebarWidth, 0, width, kHeaderHeight};
  HBRUSH headerBrush = CreateSolidBrush(RGB(28, 32, 42));
  FillRect(target, &header, headerBrush);
  DeleteObject(headerBrush);

  SetBkMode(target, TRANSPARENT);
  SetTextColor(target, RGB(242, 244, 248));

  HFONT titleFont = CreateFontW(-17, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH, uiFace());
  HGDIOBJ oldFont = SelectObject(target, titleFont);

  // The song's own title when it has one, the file name otherwise. A PSF tag beats a file name for
  // the same reason it exists: someone wrote it deliberately.
  const std::string title =
      g_app.current >= 0
          ? (!g_app.songTitle.empty()
                 ? g_app.songTitle
                 : g_app.songs[static_cast<std::size_t>(g_app.current)].filename().string())
          : std::string("Cetra");
  const std::wstring wideTitle = toWide(title);
  RECT titleRect{kSidebarWidth + 14, 3, width - 12, kTitleHeight};
  DrawTextW(target, wideTitle.c_str(), -1, &titleRect, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);

  SelectObject(target, oldFont);
  DeleteObject(titleFont);

  HFONT smallFont = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH, uiFace());
  oldFont = SelectObject(target, smallFont);

  // --- transport ribbon (docs/09 9.8) ---------------------------------------
  //
  // At the top, as specified. It carries the controls and the sequence's OWN tempo and meter, which
  // the format declares rather than us inferring: 0xE8 for the tempo and 0xFD for the meter, whose
  // denominator is (ppqn * 4) / ticksPerBeat.
  {
    RECT ribbon{kSidebarWidth, kTitleHeight, width, kHeaderHeight};
    HBRUSH ribbonBrush = CreateSolidBrush(RGB(34, 39, 51));
    FillRect(target, &ribbon, ribbonBrush);
    DeleteObject(ribbonBrush);

    const int buttonH = 22;
    const int buttonY = kTitleHeight + (kRibbonHeight - buttonH) / 2;
    int cursorX = kSidebarWidth + 12;

    auto drawTransportButton = [&](int w, bool enabled) -> RECT {
      RECT r{cursorX, buttonY, cursorX + w, buttonY + buttonH};
      HBRUSH b = CreateSolidBrush(enabled ? RGB(58, 68, 90) : RGB(40, 45, 56));
      FillRect(target, &r, b);
      DeleteObject(b);
      cursorX += w + 6;
      return r;
    };

    // Play / pause: a triangle when stopped, two bars when playing. Drawn rather than a glyph
    // because a missing font character turns a transport into a box.
    g_app.playRect = drawTransportButton(34, true);
    {
      HBRUSH ink = CreateSolidBrush(g_app.playing ? RGB(255, 176, 96) : RGB(150, 226, 170));
      const int cx = (g_app.playRect.left + g_app.playRect.right) / 2;
      const int cy = (g_app.playRect.top + g_app.playRect.bottom) / 2;
      if (g_app.playing) {
        RECT a{cx - 5, cy - 6, cx - 2, cy + 6};
        RECT b{cx + 2, cy - 6, cx + 5, cy + 6};
        FillRect(target, &a, ink);
        FillRect(target, &b, ink);
      } else {
        POINT tri[3] = {{cx - 4, cy - 6}, {cx - 4, cy + 6}, {cx + 6, cy}};
        HGDIOBJ pen = SelectObject(target, GetStockObject(NULL_PEN));
        HGDIOBJ brush = SelectObject(target, ink);
        Polygon(target, tri, 3);
        SelectObject(target, brush);
        SelectObject(target, pen);
      }
      DeleteObject(ink);
    }

    // Stop: a square, and it rewinds — "stop" that only pauses is a pause button with two names.
    g_app.stopRect = drawTransportButton(30, g_app.loaded);
    {
      HBRUSH ink = CreateSolidBrush(RGB(220, 128, 128));
      const int cx = (g_app.stopRect.left + g_app.stopRect.right) / 2;
      const int cy = (g_app.stopRect.top + g_app.stopRect.bottom) / 2;
      RECT sq{cx - 5, cy - 5, cx + 5, cy + 5};
      FillRect(target, &sq, ink);
      DeleteObject(ink);
    }

    // Through the tempo map, so the elapsed time is right in a song that changes tempo rather than
    // merely proportional to the tick count.
    const double seconds =
        g_app.player ? g_app.player->secondsAtTick(static_cast<std::int32_t>(g_app.playTick)) : 0.0;
    const double totalSeconds = g_app.player ? g_app.player->totalSeconds() : 0.0;

    char elapsedText[32];
    char totalText[32];
    std::snprintf(elapsedText, sizeof(elapsedText), "%02d:%05.2f",
                  static_cast<int>(seconds) / 60, seconds - 60.0 * (static_cast<int>(seconds) / 60));
    std::snprintf(totalText, sizeof(totalText), "%02d:%05.2f",
                  static_cast<int>(totalSeconds) / 60,
                  totalSeconds - 60.0 * (static_cast<int>(totalSeconds) / 60));
    char tickText[32];
    char lastText[32];
    std::snprintf(tickText, sizeof(tickText), "%llu",
                  static_cast<unsigned long long>(g_app.playTick));
    std::snprintf(lastText, sizeof(lastText), "%llu",
                  static_cast<unsigned long long>(g_app.layout.lastTick));
    char bpmText[32];
    std::snprintf(bpmText, sizeof(bpmText), "%.2f",
                  g_app.player ? g_app.player->bpmAtTick(static_cast<std::int32_t>(g_app.playTick))
                               : 0.0);

    // Composed from whole catalog entries rather than one format string, because Japanese word order
    // differs: each field is its own sentence with its own named placeholders, and the spacing is
    // layout rather than text (docs/07 7.3, "no sentence concatenation").
    //
    // The tempo is drawn in its OWN rectangle so it can be clicked and typed into. Sharing a
    // rectangle with the position readout would have meant guessing where inside it the tempo sits,
    // which is the kind of estimate that drifts the moment a translation changes length.
    const std::string positionAndTick =
        akseq::loc::tr("transport.position", {{"elapsed", elapsedText}, {"total", totalText}}) +
        "    " + akseq::loc::tr("transport.tick", {{"tick", tickText}, {"last", lastText}});
    SetTextColor(target, RGB(226, 232, 242));
    RECT readoutRect{cursorX, kTitleHeight, cursorX + 350, kHeaderHeight};
    DrawTextW(target, toWide(positionAndTick).c_str(), -1, &readoutRect,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    cursorX += 354;

    // The tempo, editable. While it is being typed the field shows the entry instead of the playing
    // value, so there is no ambiguity about whether a keystroke was accepted.
    {
      const std::string shown =
          g_app.editingTempo
              ? (g_app.tempoEntry + "_")
              : akseq::loc::tr("transport.bpm", {{"value", bpmText}});
      g_app.bpmRect = RECT{cursorX - 4, kTitleHeight + 4, cursorX + 96, kHeaderHeight - 4};
      if (g_app.editingTempo) {
        HBRUSH b = CreateSolidBrush(RGB(58, 68, 90));
        FillRect(target, &g_app.bpmRect, b);
        DeleteObject(b);
      }
      SetTextColor(target, g_app.editingTempo ? RGB(255, 226, 150) : RGB(196, 206, 224));
      RECT bpmDraw{cursorX, kTitleHeight, cursorX + 96, kHeaderHeight};
      DrawTextW(target, toWide(shown).c_str(), -1, &bpmDraw, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
      cursorX += 100;
    }

    // Meter, from the sequence's own 0xFD. Numerator is beatsPerMeasure; the denominator is the
    // reference implementation's (ppqn * 4) / ticksPerBeat.
    std::string meter = akseq::loc::tr("transport.meter.none");
    if (g_app.loaded && g_app.songLayout.firstTicksPerBeat > 0) {
      const int denom = (g_app.seq.ppqn * 4) / g_app.songLayout.firstTicksPerBeat;
      char meterText[32];
      std::snprintf(meterText, sizeof(meterText), "%d/%d", g_app.songLayout.firstBeatsPerMeasure,
                    denom);
      meter = meterText;
    }
    SetTextColor(target, RGB(168, 210, 176));
    g_app.meterRect = RECT{cursorX, kTitleHeight, cursorX + 70, kHeaderHeight};
    RECT meterRect = g_app.meterRect;
    DrawTextW(target, toWide(meter).c_str(), -1, &meterRect, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    cursorX += 74;

    // The reverb button's RECTANGLE is computed here, with the other header readouts, but it is DRAWN
    // at the very end of the paint. The header's right-hand side is covered by the Songs tab's detail
    // panel, which paints after this block - so a button drawn here exists and cannot be seen. The
    // rectangle still has to be set here because this is where the other header rects are set.
    {
      RECT whole{};
      GetClientRect(hwnd, &whole);
      g_app.reverbRect =
          RECT{whole.right - 14 - 96, kTitleHeight + 3, whole.right - 14, kHeaderHeight - 3};
    }

    if (g_app.player && g_app.player->hasLoop()) {
      const std::string loopText = akseq::loc::tr(g_app.player->looping() ? "transport.loop.on"
                                                                          : "transport.loop.off");
      SetTextColor(target, g_app.player->looping() ? RGB(226, 196, 140) : RGB(126, 134, 152));
      RECT loopRect{cursorX, kTitleHeight, cursorX + 110, kHeaderHeight};
      DrawTextW(target, toWide(loopText).c_str(), -1, &loopRect,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER);
      cursorX += 114;
    }

    const char* snapKey = g_app.snapMode == SnapMode::Off     ? "transport.snap.off"
                          : g_app.snapMode == SnapMode::Beat ? "transport.snap.beat"
                                                             : "transport.snap.measure";
    const std::string snapText = akseq::loc::tr(snapKey);
    SetTextColor(target, g_app.snapMode == SnapMode::Off ? RGB(126, 134, 152) : RGB(180, 196, 226));
    RECT snapRect{cursorX, kTitleHeight, cursorX + 110, kHeaderHeight};
    DrawTextW(target, toWide(snapText).c_str(), -1, &snapRect,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    // The SELECTED track's instrument: its number, and the FF7 PC port's own name for it where the
    // user has supplied one. This is the only place the app says what a track is playing at all, and
    // before instrument_names existed there was nowhere it could have said it.
    //
    // Number first and name second, deliberately, so the field reads the same whether or not a name
    // exists - and so it needs no translated sentence around it (docs/07 7.3 forbids composing one).
    // Dimmed when the name is missing, which makes the difference between "named Brass" and "not named
    // yet" visible without a second label.
    if (g_app.selectedTrack >= 0 && g_app.player != nullptr) {
      const int articulation = static_cast<int>(
          g_app.player->soundingProgramOfTrack(static_cast<std::size_t>(g_app.selectedTrack)));
      const std::string& named = g_app.instrumentNames.find(articulation);
      const std::string shown =
          named.empty() ? std::to_string(articulation)
                        : std::to_string(articulation) + "  " + named;
      SetTextColor(target, named.empty() ? RGB(126, 134, 152) : RGB(226, 210, 170));
      RECT instRect{cursorX + 114, kTitleHeight, cursorX + 330, kHeaderHeight};
      DrawTextW(target, toWide(shown).c_str(), -1, &instRect,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }
  }

  // NOTE: the "nothing is loaded" message is drawn at the END of this function, not here.
  //
  // It used to be here, immediately below the header - and the arrangement pane's background was
  // filled afterwards, straight over it. A file that failed to load therefore produced a completely
  // blank application with no explanation of why, which reads as the app being broken rather than the
  // file. Drawing last is the whole fix.

  // --- the Song tab ----------------------------------------------------------------------
  //
  // A GRID, NOT A COLUMN OF READOUTS. The user: "The song tab needs to be formatted better, most values
  // need their own designated spaces." So every value here is drawn in a rectangle the layout owns, with
  // its own label above it, and the fields that can be typed into are drawn from the SAME rectangles the
  // press path tests.
  //
  // THE RIGHT PANE IS THE WHOLE BODY. Before this it started at the horizontal midpoint, because a list
  // and a panel were sharing the body; the list belongs to the sidebar, so half the window was being
  // reserved for nothing and the song's own fields were squeezed into the other half.
  //
  // AND THE THREE NUMBERS THE USER ASKED TO SEE TOGETHER, because they are three different numbers:
  //   TRACKS         - the song's own part count, chosen when a song is created, unbounded by hardware;
  //   CHANNELS       - how many the DRIVER can sound at once (24 for PSF, 8 for the SPC export to come);
  //   ARAM           - the sample memory the bank occupies, against the hardware's own budget.
  if (g_app.sidebarTab == 0) {
    RECT sheet{};
    GetClientRect(g_app.window != nullptr ? g_app.window : hwnd, &sheet);
    const int left = kSidebarWidth + 14;
    const int right = static_cast<int>(sheet.right) - 14;
    const int top = kHeaderHeight + 10;
    const int bottom = static_cast<int>(sheet.bottom) - kTransportHeight - 12;
    // `sheetWidth`, not `width`: this function already has a `width` (the client width) and a second
    // one here is the shadowing /W4 reports - and the class of warning that has caught two real bugs in
    // this file already.
    const int sheetWidth = std::max(right - left, 120);

    // --- the left column: the folder and the songs it chooses --------------------------------
    // The listbox is a real child control whose rectangle `layoutSidebar` sets; the two buttons beside
    // it are drawn from rectangles set THERE too, so this cannot drift from where a click lands.
    {
      HBRUSH fb = CreateSolidBrush(RGB(44, 48, 62));
      FillRect(target, &g_app.folderRect, fb);
      DeleteObject(fb);
      SetTextColor(target, RGB(196, 206, 224));
      RECT lr{g_app.folderRect.left + 10, g_app.folderRect.top, g_app.folderRect.right - 8,
              g_app.folderRect.bottom};
      DrawTextW(target, toWide(akseq::loc::tr("action.folder")).c_str(), -1, &lr,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }
    {
      HBRUSH nb = CreateSolidBrush(RGB(44, 62, 84));
      FillRect(target, &g_app.newSongRect, nb);
      DeleteObject(nb);
      SetTextColor(target, RGB(206, 224, 250));
      RECT lr{g_app.newSongRect.left + 4, g_app.newSongRect.top, g_app.newSongRect.right - 4,
              g_app.newSongRect.bottom};
      DrawTextW(target, toWide(akseq::loc::tr("action.newSong")).c_str(), -1, &lr,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }

    // --- the right pane: the song's identity, its driver and its hardware budget --------------
    RECT panel{left, top, right, bottom};
    HBRUSH pb = CreateSolidBrush(RGB(26, 29, 37));
    FillRect(target, &panel, pb);
    DeleteObject(pb);
    HBRUSH rim = CreateSolidBrush(RGB(46, 54, 70));
    FrameRect(target, &panel, rim);
    DeleteObject(rim);

    const int pad = 12;
    int y = panel.top + 10;
    // A SECTION HEADING, one rule for the whole pane so the eye learns it once.
    const auto section = [&](const char* key) {
      SetTextColor(target, RGB(122, 138, 170));
      RECT r{panel.left + pad, y, panel.right - pad, y + 14};
      DrawTextW(target, toWide(akseq::loc::tr(key)).c_str(), -1, &r,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
      y += 16;
      RECT rule{panel.left + pad, y, panel.right - pad, y + 1};
      HBRUSH rb = CreateSolidBrush(RGB(40, 47, 61));
      FillRect(target, &rule, rb);
      DeleteObject(rb);
      y += 8;
    };
    // A LABELLED FIELD, drawn from the rectangle the press path will use.
    const auto field = [&](RECT& store, int fieldX, int fieldW, const char* labelKey,
                           const std::string& value, bool active) {
      RECT label{fieldX, y, fieldX + fieldW, y + 14};
      SetTextColor(target, RGB(126, 138, 162));
      DrawTextW(target, toWide(akseq::loc::tr(labelKey)).c_str(), -1, &label,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
      store = RECT{fieldX, y + 15, fieldX + fieldW, y + 15 + 22};
      HBRUSH bg = CreateSolidBrush(active ? RGB(52, 62, 84) : RGB(20, 23, 30));
      FillRect(target, &store, bg);
      DeleteObject(bg);
      HBRUSH box = CreateSolidBrush(active ? RGB(255, 214, 120) : RGB(48, 56, 72));
      FrameRect(target, &store, box);
      DeleteObject(box);
      std::string shown = value.empty() ? std::string("-") : value;
      if (active) shown += "|";
      SetTextColor(target, active ? RGB(255, 226, 150) : RGB(198, 208, 226));
      RECT fr = store;
      fr.left += 5;
      DrawTextW(target, toWide(shown).c_str(), -1, &fr,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    };
    // A READ-ONLY VALUE with its own label, which is what "each value needs its own space" means.
    const auto readout = [&](int x, int w, const char* labelKey, const std::string& value,
                             COLORREF colour) {
      RECT label{x, y, x + w, y + 14};
      SetTextColor(target, RGB(126, 138, 162));
      DrawTextW(target, toWide(akseq::loc::tr(labelKey)).c_str(), -1, &label,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
      SetTextColor(target, colour);
      RECT valueRect{x, y + 15, x + w, y + 15 + 20};
      DrawTextW(target, toWide(value).c_str(), -1, &valueRect,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    };

    if (!g_app.loaded) {
      SetTextColor(target, RGB(120, 128, 145));
      RECT none{panel.left + pad, y + 6, panel.right - pad, y + 26};
      DrawTextW(target, toWide(akseq::loc::tr("song.nothing")).c_str(), -1, &none,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    } else {
      const akseq::config::MusicSystemDriver* driver =
          akseq::config::driverById(g_app.driverId);
      // AN UNKNOWN DRIVER IS A REAL STATE and is said so rather than silently becoming FF7: a settings
      // file written by a later build can name a driver this one does not have.
      const akseq::config::MusicSystemDriver fallback = akseq::config::defaultDriver();
      const akseq::config::MusicSystemDriver& shown = driver != nullptr ? *driver : fallback;

      // ---- SONG: the title and the file name an export will write ----
      section("song.section.identity");
      {
        const int w = std::max((sheetWidth - pad * 2 - 12) / 2, 120);
        field(g_app.songFieldRect[0], panel.left + pad, w, "song.title", g_app.songTitleEdit,
              g_app.songField == 0);
        field(g_app.songFieldRect[1], panel.left + pad + w + 12, w, "song.filename",
              g_app.songFileEdit, g_app.songField == 1);
        y += 15 + 22 + 12;
      }
      // The file the song came from, so the two names can never be confused for one another.
      readout(panel.left + pad, sheetWidth - pad * 2, "song.bank",
              g_app.sourcePath.filename().string() + "   (" + g_app.bankName + ")", RGB(150, 158, 176));
      y += 15 + 20 + 12;

      // ---- DRIVER: the label and the value, the drop-down list and the Change button ----
      section("song.section.driver");
      {
        const int labelW = 96;
        RECT labelRect{panel.left + pad, y, panel.left + pad + labelW, y + 22};
        SetTextColor(target, RGB(126, 138, 162));
        DrawTextW(target, toWide(akseq::loc::tr("driver.label")).c_str(), -1, &labelRect,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        const int valueX = panel.left + pad + labelW + 8;
        const int valueW = std::min(std::max(sheetWidth / 3, 200), 340);
        g_app.driverDownRect = RECT{valueX, y, valueX + valueW, y + 22};
        HBRUSH vb = CreateSolidBrush(RGB(24, 32, 46));
        FillRect(target, &g_app.driverDownRect, vb);
        DeleteObject(vb);
        HBRUSH vr = CreateSolidBrush(RGB(58, 72, 96));
        FrameRect(target, &g_app.driverDownRect, vr);
        DeleteObject(vr);
        // The driver's name, its status and its AKAO version - a value, not just a name, because
        // "FINAL FANTASY VII" alone would not say whether it is playable.
        const std::string value = std::string(akseq::loc::tr(shown.title)) + "   [" +
                                  akseq::loc::tr(akseq::config::driverStatusKey(shown.status)) + "]";
        SetTextColor(target, shown.status == akseq::config::DriverStatus::Current ? RGB(180, 226, 186)
                                                                                 : RGB(226, 176, 96));
        RECT valueText = g_app.driverDownRect;
        valueText.left += 6;
        valueText.right -= 20;
        DrawTextW(target, toWide(value).c_str(), -1, &valueText,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        // The chevron, so the value reads as a control rather than a readout.
        SetTextColor(target, RGB(150, 162, 186));
        RECT chevron{g_app.driverDownRect.right - 18, g_app.driverDownRect.top,
                     g_app.driverDownRect.right - 2, g_app.driverDownRect.bottom};
        DrawTextW(target, L"\x25BC", -1, &chevron, DT_CENTER | DT_SINGLELINE | DT_VCENTER);

        // THE CHANGE BUTTON, beside the drop-down, as the user asked. A PLACEHOLDER: it says what
        // migration would be rather than pretending to do it, because a migration rewrites a song for
        // another driver's opcode set and no such rewrite exists yet.
        g_app.driverChangeRect =
            RECT{g_app.driverDownRect.right + 8, y, g_app.driverDownRect.right + 8 + 92, y + 22};
        HBRUSH cb = CreateSolidBrush(RGB(44, 48, 62));
        FillRect(target, &g_app.driverChangeRect, cb);
        DeleteObject(cb);
        SetTextColor(target, RGB(196, 206, 224));
        RECT ct = g_app.driverChangeRect;
        DrawTextW(target, toWide(akseq::loc::tr("driver.change")).c_str(), -1, &ct,
                  DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

        // The AKAO version and the channel-allocation rule, on the row below the control: this is the
        // explanation the user asked for - "we need to explain that channels are typically mapped 1 to
        // 1 in this driver" - and the FF8/FF9 rule is stated for the drivers that use it.
        y += 26;
        const std::string version =
            std::string(akseq::loc::tr("driver.version",
                                       {{"version", std::string(akseq::config::akaoVersionDisplayName(
                                                        shown.akaoVersion))}}));
        SetTextColor(target, RGB(150, 162, 186));
        RECT vr2{panel.left + pad, y, panel.left + pad + 190, y + 16};
        DrawTextW(target, toWide(version).c_str(), -1, &vr2,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        SetTextColor(target, RGB(196, 216, 240));
        RECT ar{panel.left + pad + 196, y, panel.right - pad, y + 16};
        DrawTextW(target, toWide(akseq::loc::tr(
                                akseq::config::channelAllocationKey(shown.allocation))).c_str(),
                  -1, &ar, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        y += 18;

        // AND THE CHANNEL-PRIORITY EFFECT, stated as missing rather than implied to work. The user:
        // "This needs implementation as well. It needs to be added as an effect."
        if (shown.channelPriorityEffect) {
          SetTextColor(target, RGB(255, 200, 120));
          RECT todo{panel.left + pad, y, panel.right - pad, y + 16};
          DrawTextW(target, toWide(akseq::loc::tr("driver.priority.todo")).c_str(), -1, &todo,
                    DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
          y += 18;
        }
        y += 8;
      }

      // ---- MEMORY: the three counts and the ARAM meter ----
      section("song.section.memory");
      {
        const int colW = std::max((sheetWidth - pad * 2 - 24) / 3, 110);
        const int usedChannels = static_cast<int>(g_app.seq.tracks.size());
        readout(panel.left + pad, colW, "driver.score.tracks",
                std::to_string(usedChannels), RGB(198, 208, 226));
        readout(panel.left + pad + colW + 12, colW, "driver.score.channels",
                std::to_string(shown.budget.channels) +
                    (shown.budget.channels > 0 && usedChannels > shown.budget.channels
                         ? std::string("   (") +
                               akseq::loc::tr("song.channels.of",
                                              {{"count", std::to_string(shown.budget.channels)}}) +
                               ")"
                         : std::string()),
                usedChannels > shown.budget.channels ? RGB(255, 200, 120) : RGB(168, 210, 176));
        readout(panel.left + pad + 2 * (colW + 12), colW, "driver.score.aram",
                std::to_string(g_app.aram.total / 1024) + " KiB",
                RGB(198, 208, 226));
        y += 15 + 20 + 10;

        // THE ARAM METER ITSELF. A bar rather than a number alone, because the question a musician asks
        // is "how full is it", and a bar answers that before the digits are read.
        const int meterTop = y;
        RECT meter{panel.left + pad, meterTop, panel.right - pad, meterTop + 18};
        HBRUSH mb = CreateSolidBrush(RGB(16, 19, 25));
        FillRect(target, &meter, mb);
        DeleteObject(mb);
        const std::uint64_t capacity = std::max<std::uint64_t>(shown.budget.aramBytes, 1);
        const double fraction = std::min(1.0, static_cast<double>(g_app.aram.total) /
                                                  static_cast<double>(capacity));
        if (fraction > 0.0) {
          RECT filled = meter;
          filled.right = filled.left +
                         static_cast<LONG>(fraction * static_cast<double>(meter.right - meter.left));
          const bool over = g_app.aram.total > shown.budget.aramBytes;
          HBRUSH fb = CreateSolidBrush(over ? RGB(198, 96, 72) : RGB(64, 138, 104));
          FillRect(target, &filled, fb);
          DeleteObject(fb);
        }
        HBRUSH mr = CreateSolidBrush(RGB(52, 62, 80));
        FrameRect(target, &meter, mr);
        DeleteObject(mr);
        SetTextColor(target, RGB(226, 232, 242));
        RECT mt = meter;
        mt.left += 6;
        char reading[128];
        std::snprintf(reading, sizeof(reading), "%s %llu KiB  /  %s %llu KiB",
                      akseq::loc::tr("song.aram.used").c_str(),
                      static_cast<unsigned long long>(g_app.aram.total / 1024),
                      akseq::loc::tr("song.aram.total").c_str(),
                      static_cast<unsigned long long>(shown.budget.aramBytes / 1024));
        DrawTextW(target, toWide(reading).c_str(), -1, &mt,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        y += 22;

        // WHAT THE NUMBER IS MADE OF, and the honest note that the sample figure is the bank's own
        // sections while the driver figure is an estimate.
        char breakdown[192];
        std::snprintf(breakdown, sizeof(breakdown),
                      "%s %llu KiB    %s %llu KiB (est.)    %s %llu KiB",
                      akseq::loc::tr("song.bank").c_str(),
                      static_cast<unsigned long long>(g_app.aram.samples / 1024),
                      akseq::loc::tr("driver.label").c_str(),
                      static_cast<unsigned long long>(g_app.aram.driver / 1024),
                      akseq::loc::tr("song.opcodes").c_str(),
                      static_cast<unsigned long long>(g_app.aram.sequence / 1024));
        SetTextColor(target, RGB(140, 150, 170));
        RECT br{panel.left + pad, y, panel.right - pad, y + 16};
        DrawTextW(target, toWide(breakdown).c_str(), -1, &br,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        y += 18;

        // NO LIMITS, ONLY LIMITS SHOWN. The user: "We should not have limits (everything should always
        // play back), but we should show hardware limits at the very least."
        const bool overMemory = g_app.aram.total > shown.budget.aramBytes;
        SetTextColor(target, overMemory ? RGB(255, 200, 120) : RGB(150, 168, 190));
        const std::string note =
            overMemory ? akseq::loc::tr("song.aram.over",
                                        {{"over", std::to_string((g_app.aram.total -
                                                                  shown.budget.aramBytes) / 1024) +
                                                      " KiB"}})
                       : akseq::loc::tr("song.aram.fit");
        RECT nr{panel.left + pad, y, panel.right - pad, y + 16};
        DrawTextW(target, toWide(note).c_str(), -1, &nr,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        y += 18;
        // The two export ceilings the user named, as their own line.
        SetTextColor(target, RGB(126, 138, 162));
        RECT lr2{panel.left + pad, y, panel.right - pad, y + 16};
        DrawTextW(target, toWide(akseq::loc::tr("driver.limit.channels")).c_str(), -1, &lr2,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        y += 18;
        RECT lr3{panel.left + pad, y, panel.right - pad, y + 16};
        DrawTextW(target, toWide(akseq::loc::tr("driver.limit.aram")).c_str(), -1, &lr3,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        y += 22;
      }

      // ---- the song's own derived facts, each in its own space ----
      if (g_app.player != nullptr) {
        const int colW = std::max((sheetWidth - pad * 2 - 24) / 3, 110);
        char lengthText[64];
        std::snprintf(lengthText, sizeof(lengthText), "%.2f s", g_app.player->totalSeconds());
        readout(panel.left + pad, colW, "transport.position", lengthText, RGB(196, 206, 224));
        char bpmText[32];
        std::snprintf(bpmText, sizeof(bpmText), "%.2f", g_app.player->bpmAtTick(0));
        readout(panel.left + pad + colW + 12, colW, "transport.bpm", bpmText, RGB(196, 206, 224));
        // The loop, or an honest statement that there is none.
        std::string loopText;
        if (g_app.player->hasLoop()) {
          char buffer[96];
          std::snprintf(buffer, sizeof(buffer), "%d..%d (%llu)", g_app.player->loopStartTick(),
                        g_app.player->loopEndTick(),
                        static_cast<unsigned long long>(g_app.player->loopCount()));
          loopText = buffer;
        } else {
          loopText = akseq::loc::tr("transport.loop.none");
        }
        readout(panel.left + pad + 2 * (colW + 12), colW, "instrument.loop", loopText,
                RGB(226, 196, 140));
        y += 15 + 20 + 8;
      }
      SetTextColor(target, RGB(126, 134, 152));
      RECT state{panel.left + pad, y, panel.right - pad, y + 16};
      DrawTextW(target,
                toWide(akseq::loc::tr(g_app.dirty ? "status.edited" : "status.clean")).c_str(), -1,
                &state, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }

    // ---- THE DRIVER DROP-DOWN, drawn LAST and over everything ----
    //
    // The list opens where the pane has room rather than moving anything: the user asked for a
    // drop-down, and a drop-down that reflows the pane it belongs to is not one. Each item is a
    // rectangle the press path tests, so the driver clicked is the driver drawn.
    g_app.driverItemCount = 0;
    if (g_app.driverMenuOpen >= 0) {
      const auto all = akseq::config::drivers();
      const int itemH = 22;
      const int menuW = std::min(std::max(sheetWidth / 2, 260), 420);
      const int menuX = panel.left + pad;
      const int menuTop = g_app.driverDownRect.bottom + 2;
      const int menuH = static_cast<int>(all.size()) * itemH + 4;
      RECT menu{menuX, menuTop, menuX + menuW, menuTop + menuH};
      if (menu.bottom > panel.bottom) menu.bottom = panel.bottom;
      HBRUSH mbg = CreateSolidBrush(RGB(30, 34, 44));
      FillRect(target, &menu, mbg);
      DeleteObject(mbg);
      HBRUSH mr2 = CreateSolidBrush(RGB(96, 116, 156));
      FrameRect(target, &menu, mr2);
      DeleteObject(mr2);
      for (std::size_t i = 0; i < all.size(); ++i) {
        RECT item{menu.left + 2, menu.top + 2 + static_cast<int>(i) * itemH, menu.right - 2,
                  menu.top + 2 + static_cast<int>(i + 1) * itemH};
        if (item.bottom > menu.bottom) break;
        g_app.driverItemRect[i] = item;
        ++g_app.driverItemCount;
        const bool current = all[i].id == g_app.driverId;
        if (current) {
          HBRUSH sel = CreateSolidBrush(RGB(44, 58, 82));
          FillRect(target, &item, sel);
          DeleteObject(sel);
        }
        SetTextColor(target, all[i].status == akseq::config::DriverStatus::Current ? RGB(180, 226, 186)
                                                                                  : RGB(206, 214, 230));
        RECT label = item;
        label.left += 8;
        std::string text = std::string(akseq::loc::tr(all[i].title)) + "   " +
                           std::string(akseq::loc::tr(akseq::config::driverStatusKey(all[i].status)));
        RECT valueText = label;
        DrawTextW(target, toWide(text).c_str(), -1, &valueText,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
      }
    }
  }
  // --- instrument / sample detail (the Instruments and Samples tabs) ---------
  //
  // THE USER'S READING ORDER, which is not the order this pane had:
  //
  //   "Move Envelope pane to the top."                     -> ENVELOPE is FIRST on both tabs.
  //   "keyboard pane up before sample view."               -> KEYBOARD, then SAMPLE VIEW.
  //   "Sample Details needs to go. It's basically just a
  //    repeat of what's in the Samples tab."               -> the SAMPLE DETAILS pane is REMOVED.
  //
  // So the order is ENVELOPE, [INSTRUMENT], KEYBOARD, SAMPLE VIEW, and the two things the removed pane
  // carried - the sample's own NAME/SOURCE/GM fields - are what the SAMPLE VIEW's left column now holds
  // beside the list they belong to.
  if (g_app.sidebarTab == 1 || g_app.sidebarTab == 4) {
    // `panelBounds`, not `rc`: the compiler flagged a second `rc` here as hiding the one above, and the
    // sibling of that warning - a `body` hiding another `body` - turned out to be a fill painting over
    // this panel. A warning that names something you just added is a bug report, not housekeeping.
    RECT panelBounds{};
    GetClientRect(g_app.window != nullptr ? g_app.window : hwnd, &panelBounds);
    const int bottom = std::max(
        static_cast<int>(panelBounds.bottom) - kTransportHeight - 8 - kFolderBarHeight, 60);
    // ONE COLUMN: the list lives in the sidebar (layoutSidebar) and the instrument view owns the body.
    RECT panel{kSidebarWidth + 8, kHeaderHeight + 8, static_cast<int>(panelBounds.right) - 10,
               bottom - 4};
    HBRUSH pb = CreateSolidBrush(RGB(26, 29, 37));
    FillRect(target, &panel, pb);
    DeleteObject(pb);

    const int count = g_app.bank ? static_cast<int>(g_app.bank->articulationCount()) : 0;
    // WHAT THE PANEL IS SHOWING. Samples tab: the selected SAMPLE. Instruments tab: the selected
    // instrument's FIRST assigned sample, because the sound belongs to a sample and an instrument selects
    // one (docs/12). -1 means "no sample assigned", which is a real state for a program whose instrument
    // has none - and it must not silently become sample 0.
    g_app.panelSample =
        g_app.sidebarTab == 4
            ? (g_app.sampleSelected >= 0 && g_app.sampleSelected < count ? g_app.sampleSelected : -1)
            : firstSampleOfProgram(g_app.instrumentProgram);
    const int selected = g_app.panelSample;
    // --- THE PANES: ALLOCATED FROM THE BOTTOM, DRAWN FROM THE TOP ---------------------------------
    //
    // The SAMPLE VIEW takes whatever height is left, and it is measured FIRST so a tall sample list can
    // never push the metadata off the bottom of the tab.
    const int kPaneGap = 6;
    // THE HEIGHTS ARE MEASURED FROM THE CONTENT, not guessed. The envelope pane is taller because its
    // labels moved ABOVE the knobs (the user asked for both), and the instrument pane is taller because
    // its fields are stacked in a column rather than crowded three to a row.
    const int instrumentHeight = g_app.sidebarTab == 1 ? 190 : 0;
    const int envelopeHeight = 132;
    const int keyboardHeight = 172;
    const int fixed = instrumentHeight + envelopeHeight + keyboardHeight +
                      kPaneGap * (g_app.sidebarTab == 1 ? 3 : 2);
    const int available = static_cast<int>(panel.bottom) - static_cast<int>(panel.top);
    const int viewHeight = std::clamp(available - fixed, 150, std::max(available, 150));

    int y = panel.top;
    // ENVELOPE FIRST, on both tabs: "Move Envelope pane to the top."
    if (count > 0 && selected >= 0) {
      const auto& art = g_app.bank->articulations[static_cast<std::size_t>(selected)];
      // The waveform is decoded for the sample the panel resolved, BEFORE any pane draws it.
      if (g_app.waveFor != selected) buildWaveform();

      {
        const RECT pane{panel.left, y, panel.right, y + envelopeHeight};
        drawEnvelopePane(target, pane, art);
        y = static_cast<int>(pane.bottom) + kPaneGap;
      }
      if (g_app.sidebarTab == 1) {
        const RECT pane{panel.left, y, panel.right, y + instrumentHeight};
        drawInstrumentPane(target, pane);
        y = static_cast<int>(pane.bottom) + kPaneGap;
      }
      {
        const RECT pane{panel.left, y, panel.right, y + keyboardHeight};
        drawKeyboardPane(target, pane, g_app.instrumentProgram);
        y = static_cast<int>(pane.bottom) + kPaneGap;
      }
      {
        const RECT pane{panel.left, y, panel.right, y + viewHeight};
        drawSampleViewPane(target, pane, selected, art);
        y = static_cast<int>(pane.bottom);
      }
      (void)y;
    }
  }

  // --- sidebar tabs ---------------------------------------------------------
  //
  // VERTICAL, stacked down the column rather than three-across. Three-across gave each label 85 pixels
  // and truncated "INSTRUMENTS" to "INSTRUME...", which is what a horizontal strip costs in a 268px
  // column; stacked, every label has the full width. The strip IS the heading - a separate title above
  // it would take a row to say what the selected tab already says.
  {
    static const char* const kTabKeys[kSidebarTabCount] = {
        "app.songs", "app.tab.instruments", "app.tab.sequencer", "app.tab.mml", "app.tab.samples"};
    for (int i = 0; i < kSidebarTabCount; ++i) {
      RECT r{6, 8 + i * kSidebarTabHeight, kSidebarWidth - 6,
             8 + i * kSidebarTabHeight + kSidebarTabHeight - 2};
      g_app.tabRect[i] = r;
      const bool active = g_app.sidebarTab == i;
      HBRUSH b = CreateSolidBrush(active ? RGB(46, 56, 76) : RGB(28, 31, 40));
      FillRect(target, &r, b);
      DeleteObject(b);
      if (active) {
        // A bar on the leading edge, so the selected tab is identifiable by shape and not only by a
        // shade - the same reason the mute/solo markers are a prefix rather than a colour.
        RECT mark{r.left, r.top, r.left + 3, r.bottom};
        HBRUSH mb = CreateSolidBrush(RGB(126, 186, 255));
        FillRect(target, &mark, mb);
        DeleteObject(mb);
      }
      SetTextColor(target, active ? RGB(232, 238, 248) : RGB(132, 140, 158));
      RECT text{r.left + 12, r.top, r.right - 8, r.bottom};
      DrawTextW(target, toWide(akseq::loc::tr(kTabKeys[i])).c_str(), -1, &text,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }
  }

  // The folder button is NOT drawn here any more: it belongs on the Song list tab, beside the songs it
  // chooses, and layoutSidebar gives it a rectangle only while that tab is showing. Drawing it in the
  // sidebar put it as far from the songs as the column allows, on every tab.
  SelectObject(target, oldFont);
  DeleteObject(smallFont);

  // Nothing is loaded: say why, and return. Drawn HERE and not at the end of the function, because
  // this return is above the pane and transport drawing and everything after it is unreachable.
  //
  // It has been in both wrong places: first just below the header, where the arrangement pane's
  // background painted over it, and then at the end of the function, which this return makes
  // unreachable. Both produced a blank application for a file that will not load, which reads as the
  // app being broken rather than the file - and "it did nothing" has to look different from "it
  // failed and said so".
  if (!g_app.loaded) {
    RECT area{kSidebarWidth, kHeaderHeight, width, height - kTransportHeight};
    HBRUSH shade = CreateSolidBrush(RGB(24, 27, 34));
    FillRect(target, &area, shade);
    DeleteObject(shade);

    const std::string message =
        !g_app.loadError.empty()
            ? akseq::loc::tr("status.load.failed", {{"detail", g_app.loadError}})
            : akseq::loc::tr("status.empty", {{"count", std::to_string(g_app.songs.size())},
                                              {"folder", g_app.folder.string()}});
    HGDIOBJ messageFont = SelectObject(target, GetStockObject(DEFAULT_GUI_FONT));
    SetTextColor(target, g_app.loadError.empty() ? RGB(139, 147, 163) : RGB(232, 168, 168));
    RECT messageRect{kSidebarWidth + 24, kHeaderHeight + 20, width - 24, kHeaderHeight + 42};
    DrawTextW(target, toWide(message).c_str(), -1, &messageRect,
              DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(target, messageFont);
    return;
  }

  // --- the MML tab (docs/14) -------------------------------------------------------------------
  //
  // THE SAME VIEW, EDITING OR NOT. The user: "it would be best to keep the view exactly the same, and
  // maybe put a red outline around the whole pane, to signify that you can edit things." So the pane
  // has ONE drawing path: the same characters, the same font, the same scroll position, the same
  // token highlight. `g_app.mmlEditing` changes the outline's colour, draws a caret, and routes
  // keystrokes into the document - nothing else.
  //
  // AND THREE GESTURES THE USER ASKED FOR:
  //   * a click in the document seeks playback to that token's tick;
  //   * a click on a `#track N` header mutes or unmutes that track;
  //   * a middle click on it SOLOS it, and a right click unmutes everything.
  // All four are drawn from rectangles the paint produced, so what responds to a click is what is on
  // screen - the rule the rest of this application already follows.
  if (g_app.sidebarTab == 3) {
    RECT pane{};
    GetClientRect(g_app.window != nullptr ? g_app.window : hwnd, &pane);
    // `mmlBody`, NOT `body`: this function already has a `body` (the panel background) and the note
    // elsewhere in it records that a `body` hiding another `body` has cost this project a fill
    // painting over the wrong rectangle before.
    RECT mmlBody{kSidebarWidth + 24, kHeaderHeight + 24, pane.right - 24, pane.bottom - 24};
    // A STATE LINE AT THE FOOT, which is where a refusal is stated. It is outside the body so the
    // outline can flash around a pane whose geometry never changes.
    const int kMmlStatusHeight = 20;
    RECT mmlStatus{mmlBody.left, mmlBody.bottom, mmlBody.right, mmlBody.bottom + kMmlStatusHeight};
    mmlBody.bottom -= kMmlStatusHeight;
    if (mmlBody.right > mmlBody.left && mmlBody.bottom > mmlBody.top) {
      const MmlView& view = mmlView();

      // THE OUTLINE. Red while editing, and it ALTERNATES once a parse has been refused - the flash
      // the user asked for. `mmlFlashOn` is derived from the clock rather than stored, so a refusal
      // that is still on screen keeps flashing without a second timer and cannot get stuck on.
      const bool invalid = !g_app.mmlEditError.empty();
      if (invalid) g_app.mmlFlashOn = ((GetTickCount64() - g_app.mmlInvalidAt) / 250) % 2 == 0;
      const COLORREF outline = g_app.mmlEditing ? (invalid && !g_app.mmlFlashOn ? RGB(120, 30, 30)
                                                                            : RGB(226, 72, 72))
                                                : RGB(46, 54, 70);
      HBRUSH mmlBg = CreateSolidBrush(RGB(21, 24, 31));
      FillRect(target, &mmlBody, mmlBg);
      DeleteObject(mmlBg);
      SetBkMode(target, TRANSPARENT);
      {
        HBRUSH rim = CreateSolidBrush(outline);
        FrameRect(target, &mmlBody, rim);
        if (g_app.mmlEditing) {
          // TWO PIXELS WHILE EDITING. A one-pixel frame in a dark pane is a shade, and the whole point
          // of the outline is that it is unmistakable.
          RECT inner{mmlBody.left + 1, mmlBody.top + 1, mmlBody.right - 1, mmlBody.bottom - 1};
          FrameRect(target, &inner, rim);
        }
        DeleteObject(rim);
      }

      // A BUTTON ROW AT THE TOP OF THE PANE, the only thing above the text. `Edit` turns the pane into
      // the editor; while editing, `Apply` commits and `Cancel` abandons. Laid out and hit-tested from
      // the same rectangles, so a click cannot land somewhere the paint did not draw.
      const int kMmlButtonH = 24;
      const int kMmlButtonW = 78;
      const auto button = [&](RECT& out, int rightEdge, const char* key, bool emphasised) {
        out = RECT{rightEdge - kMmlButtonW, mmlBody.top + 2, rightEdge, mmlBody.top + kMmlButtonH - 2};
        HBRUSH fill = CreateSolidBrush(emphasised ? RGB(58, 74, 104) : RGB(38, 43, 55));
        FillRect(target, &out, fill);
        DeleteObject(fill);
        SetTextColor(target, emphasised ? RGB(226, 232, 242) : RGB(176, 186, 204));
        RECT label = out;
        DrawTextW(target, toWide(akseq::loc::tr(key)).c_str(), -1, &label,
                  DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        return out.left - 8;
      };
      if (g_app.mmlEditing) {
        int edge = mmlBody.right - 4;
        edge = button(g_app.mmlCancelButton, edge, "mml.cancel", false);
        edge = button(g_app.mmlApplyButton, edge, "mml.apply", true);
        g_app.mmlEditButton = RECT{0, 0, 0, 0};
      } else {
        RECT discard{};
        g_app.mmlEditButton = RECT{0, 0, 0, 0};
        button(discard, mmlBody.right - 4, "mml.edit", false);
        g_app.mmlEditButton = discard;
        g_app.mmlApplyButton = RECT{0, 0, 0, 0};
        g_app.mmlCancelButton = RECT{0, 0, 0, 0};
      }

      // The state line. It says what the pane is doing, and on a refusal it says so in the user's
      // language - "invalid MML" is the user's own wording, and the core's own detail follows it
      // because "invalid" alone does not say which token.
      {
        HBRUSH bar = CreateSolidBrush(RGB(26, 29, 37));
        FillRect(target, &mmlStatus, bar);
        DeleteObject(bar);
        std::string message;
        COLORREF colour = RGB(122, 134, 158);
        if (g_app.mmlEditing && !g_app.mmlEditError.empty()) {
          message = akseq::loc::tr("mml.invalid");
          if (!g_app.mmlEditError.empty()) message += "  -  " + g_app.mmlEditError;
          colour = RGB(255, 150, 150);
        } else if (g_app.mmlEditing) {
          message = akseq::loc::tr("mml.editing");
          colour = RGB(255, 190, 150);
        } else if (!view.text.empty()) {
          // THE GUTTER'S LEGEND, followed by the hint. The letters beside each `#track` line are a
          // control's state, and a control whose notation is not written down anywhere is a puzzle -
          // the same reason the transport's readouts are labelled rather than coloured.
          message = akseq::loc::tr("mml.state.legend") + "      " +
                    akseq::loc::tr("mml.edit.hint");
        }
        if (!message.empty()) {
          SetTextColor(target, colour);
          RECT lineRect{mmlStatus.left + 2, mmlStatus.top, mmlStatus.right - 2, mmlStatus.bottom};
          DrawTextW(target, toWide(message).c_str(), -1, &lineRect,
                    DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        }
      }

      g_app.mmlTrackHeaders.clear();
      g_app.mmlHighlightRect = RECT{0, 0, 0, 0};
      if (view.text.empty()) {
        if (g_app.mmlScroll != nullptr) ShowWindow(g_app.mmlScroll, SW_HIDE);
        SetTextColor(target, RGB(150, 158, 176));
        RECT emptyRect{mmlBody.left + 8, mmlBody.top + kMmlButtonH + 6, mmlBody.right,
                       mmlBody.bottom};
        DrawTextW(target, toWide(akseq::loc::tr("mml.nosong")).c_str(), -1, &emptyRect,
                  DT_LEFT | DT_TOP | DT_WORDBREAK | DT_END_ELLIPSIS);
      } else {
        HFONT mmlFont = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                    OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                    FIXED_PITCH, L"Consolas");
        HGDIOBJ previousFont = SelectObject(target, mmlFont);
        TEXTMETRICW metrics{};
        GetTextMetricsW(target, &metrics);
        const int cellW = metrics.tmAveCharWidth > 0 ? metrics.tmAveCharWidth : 7;
        const int lineH = metrics.tmHeight + 1;

        const int textTop = mmlBody.top + kMmlButtonH + 4;
        const std::size_t totalLines = view.lineStarts.size() > 0 ? view.lineStarts.size() - 1 : 0;
        const int visible = static_cast<int>((mmlBody.bottom - textTop) / lineH);
        g_app.mmlVisibleRows = visible;
        g_app.mmlScrollMax =
            totalLines > static_cast<std::size_t>(visible) ? static_cast<int>(totalLines) - visible : 0;
        if (g_app.mmlScrollLine > g_app.mmlScrollMax) g_app.mmlScrollLine = g_app.mmlScrollMax;
        if (g_app.mmlScrollLine < 0) g_app.mmlScrollLine = 0;

        // THE SCROLLBAR, a real control beside the text. Its page is the visible rows and its range is
        // every row, so dragging it and the wheel move the same number. It stays while EDITING: it is
        // part of the view's shape, and taking it away is the layout change the user objected to.
        if (g_app.mmlScroll != nullptr) {
          SCROLLINFO si{};
          si.cbSize = sizeof(si);
          si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
          si.nMin = 0;
          si.nMax = totalLines > 0 ? static_cast<int>(totalLines) - 1 : 0;
          si.nPage = static_cast<UINT>(visible > 0 ? visible : 1);
          si.nPos = g_app.mmlScrollLine;
          SetScrollInfo(g_app.mmlScroll, SB_CTL, &si, TRUE);
          if (g_app.mmlScrollMax > 0) {
            SetWindowPos(g_app.mmlScroll, HWND_TOP, mmlBody.right - 18, textTop, 14,
                         mmlBody.bottom - textTop - 2, SWP_SHOWWINDOW | SWP_NOACTIVATE);
          } else {
            ShowWindow(g_app.mmlScroll, SW_HIDE);
          }
        }
        const int textRight = mmlBody.right - (g_app.mmlScrollMax > 0 ? 22 : 8);
        // THE STATE GUTTER IS PART OF THE LAYOUT, NOT AN OVERLAY. The document's first character is
        // drawn at `mmlTextLeft`, and every column calculation - the highlight bars, the caret and the
        // click-to-seek hit test - comes from that one number, so a click lands on the character it is
        // over.
        //
        // THE WIDTH DOES NOT DEPEND ON EDITING, deliberately. The arrows in the gutter are hidden while
        // editing (see the drawing block), but the COLUMN stays: the user's complaint about this pane
        // was that pressing Edit changed the layout, and a text column that jumps 23 pixels sideways is
        // exactly that complaint, made again by a different control.
        constexpr int kMmlGutterWidth = 23;
        const int mmlTextLeft = mmlBody.left + 4 + kMmlGutterWidth;
        const int mmlVisibleLeft = mmlBody.left + 3;
        // The character grid, RECORDED WHERE IT IS LAID OUT so the press path cannot disagree with it.
        g_app.mmlTextRect = RECT{mmlTextLeft, textTop, textRight, mmlBody.bottom};
        g_app.mmlCellWidth = cellW;
        g_app.mmlLineHeight = lineH;

        // WHICH TOKENS ARE CURRENT. `playTick` is the app's own playhead, the same number the transport
        // readout and the piano roll use - so the highlight stops moving when playback does.
        const std::int32_t tick = static_cast<std::int32_t>(g_app.playTick);
        const auto rowOf = [&](std::size_t begin) {
          const int line = lineOfOffset(view, begin);
          return line < 0 ? -1 : line - g_app.mmlScrollLine;
        };
        bool haveHighlight = false;
        for (const akseq::mml::MmlTokenSpan& span : view.spans) {
          if (tick < span.startTick || tick >= span.endTick) continue;
          const int row = rowOf(span.begin);
          if (row < 0 || row >= visible) continue;
          const std::size_t lineIndex = static_cast<std::size_t>(row + g_app.mmlScrollLine);
          // A token never spans two lines: the emitter wraps BETWEEN tokens, never inside one. The
          // clamp is belt to that brace, so a future wrap change cannot paint a rectangle off the pane.
          const std::size_t lineEnd = view.lineStarts[lineIndex + 1];
          const std::size_t stop =
              span.end < lineEnd ? span.end : (lineEnd > span.begin ? lineEnd - 1 : span.begin);
          if (stop <= span.begin) continue;
          const std::size_t col = span.begin - view.lineStarts[lineIndex];
          // Bright enough to be seen at a glance against the pane (21,24,31) WITHOUT becoming a second
          // colour scheme: the token's own text is drawn on top in the same light grey, so the bar
          // reads as "this is where the playhead is" rather than as a different kind of token.
          RECT bar{mmlTextLeft + static_cast<int>(col) * cellW, textTop + row * lineH,
                   mmlTextLeft + static_cast<int>(col + (stop - span.begin)) * cellW,
                   textTop + (row + 1) * lineH};
          HBRUSH lit = CreateSolidBrush(RGB(64, 92, 138));
          FillRect(target, &bar, lit);
          DeleteObject(lit);
          if (!haveHighlight) {
            g_app.mmlHighlightRect = bar;
            haveHighlight = true;
          } else {
            g_app.mmlHighlightRect.left = std::min<LONG>(g_app.mmlHighlightRect.left, bar.left);
            g_app.mmlHighlightRect.top = std::min<LONG>(g_app.mmlHighlightRect.top, bar.top);
            g_app.mmlHighlightRect.right = std::max<LONG>(g_app.mmlHighlightRect.right, bar.right);
            g_app.mmlHighlightRect.bottom = std::max<LONG>(g_app.mmlHighlightRect.bottom, bar.bottom);
          }
        }

        // THE TEXT AFTER THE BARS, so a highlight never covers the token it is highlighting. Only the
        // visible rows are touched: a full song is a few thousand lines and drawing them all to clip
        // them away is what the scrollbar exists to avoid.
        for (int row = 0; row < visible; ++row) {
          const std::size_t line = static_cast<std::size_t>(row + g_app.mmlScrollLine);
          if (line + 1 >= view.lineStarts.size()) break;
          const std::size_t begin = view.lineStarts[line];
          std::size_t end = view.lineStarts[line + 1];
          if (end > begin && view.text[end - 1] == '\n') --end;
          const int y = textTop + row * lineH;

          // A `#track N` HEADER IS A CHANNEL CONTROL. Its row is recorded with the track it names, so
          // the press path turns a click into a mute or a solo - and the row is drawn a shade brighter,
          // which is what tells the user it is a control rather than text.
          //
          // THE RECTANGLE SPANS THE WHOLE ROW, gutter to text edge. A rectangle covering only the text
          // leaves a strip that looks like part of the control and is not, so a press aimed at the row's
          // leading edge did nothing at all - the "control that is there but does nothing" failure this
          // project keeps meeting.
          const int headerTrack = mmlTrackOfLine(view, static_cast<int>(line));
          if (headerTrack >= 0) {
            RECT headRect{mmlVisibleLeft, y, textRight, y + lineH};
            HBRUSH headBrush = CreateSolidBrush(RGB(30, 36, 48));
            FillRect(target, &headRect, headBrush);
            DeleteObject(headBrush);
            AppState::MmlTrackHeader entry;
            entry.rect = headRect;
            entry.track = headerTrack;
            g_app.mmlTrackHeaders.push_back(entry);
          }

          RECT clip{mmlBody.left + 4, y, textRight, y + lineH};
          SetTextColor(target, headerTrack >= 0 ? RGB(150, 200, 255) : RGB(198, 206, 222));
          const std::wstring wide = toWide(view.text.substr(begin, end - begin));
          ExtTextOutW(target, mmlTextLeft, y, ETO_CLIPPED, &clip, wide.c_str(),
                      static_cast<UINT>(wide.size()), nullptr);
        }

        // ==========================================================================================
        // THE STATE GUTTER, drawn AFTER the text so it sits over the row rather than under it.
        //
        // WHY A COLUMN AND NOT A PREFIX ON THE `#track` LINE. The document is generated and parsed by
        // `akseq::mml`, and a marker written INTO it would be text the parser has to accept - so every
        // keystroke in the editor would fail validation against text that had never been touched. The
        // gutter is presentation: the document says `#track 3`, and the pane says what track 3 is doing.
        //
        // THIS IS THE USER'S REQUEST: "update the track lines to indicate which tracks are solo'd and
        // which ones are muted and active". So each track's header carries two letters when both are
        // true, one when one is, and NOTHING when the track is simply playing:
        //
        //     M   the user muted it
        //     S   it is in the solo set
        //     MS  both (muted wins for the audio, and both are still worth seeing)
        //     -   active: neither muted nor soloed, so it is playing
        //
        // THE `-` IS DELIBERATE AND IS NOT DECORATION. An empty cell and a cell that says "active" look
        // the same in a screenshot, and the user asked for ACTIVE to be indicated - so it is written.
        // A track silenced because ANOTHER track is soloed is drawn dimmed but with no letter, because
        // its own state is not muted: what muted it is elsewhere on screen.
        // ==========================================================================================
        if (g_app.mmlEditing) {
          // No gutter while editing: the caret and the columns have to agree with the text, and the
          // edit surface is about the document rather than about the mix.
        } else {
          RECT gutter{mmlVisibleLeft, textTop, mmlVisibleLeft + kMmlGutterWidth,
                      textTop + visible * lineH};
          if (gutter.bottom > mmlBody.bottom - 2) gutter.bottom = mmlBody.bottom - 2;
          HBRUSH gb = CreateSolidBrush(RGB(17, 20, 27));
          FillRect(target, &gutter, gb);
          DeleteObject(gb);
          for (int row = 0; row < visible; ++row) {
            const std::size_t line = static_cast<std::size_t>(row + g_app.mmlScrollLine);
            if (line + 1 >= view.lineStarts.size()) break;
            const int track = mmlTrackOfLine(view, static_cast<int>(line));
            if (track < 0) continue;
            const bool muted = (g_app.mutedMask & (std::uint64_t{1} << static_cast<unsigned>(track))) != 0;
            const bool soloed = isTrackSoloed(track);
            const int y = textTop + row * lineH;
            RECT cell{mmlVisibleLeft, y, mmlVisibleLeft + kMmlGutterWidth, y + lineH};
            // THE THREE STATES THE USER NAMED, and a fourth that is implied by the first.
            //
            //   M   muted - either by the user, or because ANOTHER track is soloed. Both are "not
            //       audible", and a mixer shows a silenced channel as silenced whoever silenced it.
            //       The distinction is still visible: the M button on that track's arrangement row is
            //       only lit when the USER muted it.
            //   S   in the solo set
            //   MS  both
            //   -   active: audible, neither muted nor soloed
            const bool audible = !muted && (g_app.soloMask == 0 || soloed);
            std::string marker;
            COLORREF colour = RGB(96, 106, 128);
            if (muted && soloed) {
              marker = "MS";
              colour = RGB(226, 140, 120);
            } else if (muted) {
              marker = "M";
              colour = RGB(214, 96, 96);
            } else if (soloed) {
              marker = "S";
              colour = RGB(255, 214, 140);
            } else {
              marker = "-";
              colour = audible ? RGB(96, 150, 110) : RGB(90, 98, 116);
            }
            // A coloured bar down the leading edge, so the state is visible at a glance and not only by
            // reading two letters - the same reason the tab strip marks its selection with a bar.
            if (muted || soloed) {
              RECT edge{cell.left, cell.top + 2, cell.left + 2, cell.bottom - 2};
              HBRUSH eb = CreateSolidBrush(colour);
              FillRect(target, &edge, eb);
              DeleteObject(eb);
            }
            SetTextColor(target, colour);
            RECT text{cell.left + 3, cell.top, cell.right, cell.bottom};
            DrawTextW(target, toWide(marker).c_str(), -1, &text,
                      DT_CENTER | DT_SINGLELINE | DT_VCENTER);
            // A silenced track's own line is dimmed too, so the state is legible from the text row and
            // not only from the margin: a mixer shows a muted channel as muted, everywhere.
            if (!audible) {
              const std::size_t textBegin = view.lineStarts[line];
              std::size_t textEnd = view.lineStarts[line + 1];
              if (textEnd > textBegin && view.text[textEnd - 1] == '\n') --textEnd;
              RECT dim{mmlTextLeft, y, textRight, y + lineH};
              HBRUSH dimBrush = CreateSolidBrush(RGB(21, 24, 31));
              FillRect(target, &dim, dimBrush);
              DeleteObject(dimBrush);
              SetTextColor(target, RGB(104, 112, 130));
              const std::wstring wide = toWide(view.text.substr(textBegin, textEnd - textBegin));
              ExtTextOutW(target, mmlTextLeft, y, ETO_CLIPPED, &dim, wide.c_str(),
                          static_cast<UINT>(wide.size()), nullptr);
            }
          }
        }

        // THE CARET, drawn on top of the text it sits in. A one-character bar rather than a blinking
        // one: the pane already has a flash for refusals, and a second moving thing would compete
        // with it. Its position comes from the same line/column arithmetic the click uses.
        if (g_app.mmlEditing && g_app.mmlCaret >= 0) {
          const MmlCell cell = mmlCellOfOffset(view, static_cast<std::size_t>(g_app.mmlCaret));
          const int row = cell.line - g_app.mmlScrollLine;
          if (row >= 0 && row < visible && cell.column >= 0) {
            const int x = mmlTextLeft + cell.column * cellW;
            RECT caret{x, textTop + row * lineH, x + 2, textTop + (row + 1) * lineH};
            HBRUSH ink = CreateSolidBrush(RGB(255, 226, 150));
            FillRect(target, &caret, ink);
            DeleteObject(ink);
          }
        }

        SelectObject(target, previousFont);
        DeleteObject(mmlFont);
      }
    }
  }

  if (g_app.sidebarTab == 2) {
  const Panes panes = paneRects(hwnd);
  const RECT arr = panes.arrangement;
  const RECT nota = panes.notation;

  // ==================== UPPER PANE: the track list ====================
  {
    HBRUSH arrBrush = CreateSolidBrush(RGB(21, 24, 31));
    FillRect(target, &arr, arrBrush);
    DeleteObject(arrBrush);

    const int rulerBottom = arr.top + kArrangementRulerHeight;
    RECT ruler{arr.left, arr.top, arr.right, rulerBottom};
    HBRUSH rulerBrush = CreateSolidBrush(RGB(30, 34, 44));
    FillRect(target, &ruler, rulerBrush);
    DeleteObject(rulerBrush);

    // The block column: the whole song fitted to the pane, scaled by THIS pane's own zoom. The
    // region block is a summary, so fitting it is the default and zoom is what makes it wider than
    // the pane and needing the horizontal scroll.
    const int arrBlockLeft = arr.left + g_app.songLayout.labelWidth + 6;
    const int arrBlockAvail = std::max(static_cast<int>(arr.right - arrBlockLeft - 10), 40);
    const int blockW = std::max(g_app.songLayout.blockWidth, 1);
    const double blockScale =
        (static_cast<double>(arrBlockAvail) * g_app.arrangementZoom / 100.0) / blockW;
    const auto arrX = [&](float blockX) {
      return arrBlockLeft + static_cast<int>(static_cast<double>(blockX) * blockScale) -
             g_app.arrangementScrollX;
    };

    HRGN arrClip = CreateRectRgn(arr.left, arr.top, arr.right, arr.bottom);
    SelectClipRgn(target, arrClip);

    // Ruler: the sequence's own measure markers, which carry absolute bar numbers.
    //
    // The left margin carries the header the pane is named by, so the numbers can be read as bar
    // numbers rather than as bare digits (docs/09 §9.2: measures listed in the top pane's header).
    {
      SetTextColor(target, RGB(120, 128, 145));
      RECT label{arr.left + 6, arr.top, arrBlockLeft - 6, rulerBottom};
      DrawTextW(target, toWide(akseq::loc::tr("pane.measures")).c_str(), -1, &label,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }
    SetTextColor(target, RGB(150, 158, 176));
    int lastLabelX = -1000;
    for (const auto& mark : g_app.songLayout.measures) {
      const int x = arrX(static_cast<float>(mark.x));
      if (x < arrBlockLeft - 2) continue;
      if (x > arr.right) break;
      RECT line{x, rulerBottom - 7, x + 1, rulerBottom};
      HBRUSH b = CreateSolidBrush(RGB(74, 84, 104));
      FillRect(target, &line, b);
      DeleteObject(b);
      if (x - lastLabelX >= 30) {
        char label[16];
        std::snprintf(label, sizeof(label), "%s%d", mark.labelled ? "" : "~", mark.number);
        const std::wstring w = toWide(label);
        RECT lr{x + 3, arr.top, x + 60, rulerBottom - 8};
        DrawTextW(target, w.c_str(), -1, &lr, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        lastLabelX = x;
      }
    }

    // One row per channel: the number, then the compressed whole-track summary.
    // The badges are rebuilt every paint, so a stale rectangle can never outlive the badge it belonged
    // to - which is what would happen if they were appended to a vector that was never cleared.
    g_app.modulationBadges.clear();
    g_app.loopRegionHits.clear();
    const int rowTop = rulerBottom;
    for (const auto& row : g_app.songLayout.rows) {
      const int y = arrangementRowScreenY(row);
      if (y + row.height < rowTop || y > arr.bottom) continue;
      const bool selected = isTrackSelected(row.track);

      RECT labelRect{arr.left, y, arrBlockLeft - 6, y + row.height};
      HBRUSH lb = CreateSolidBrush(selected ? RGB(44, 54, 74) : RGB(25, 28, 36));
      FillRect(target, &labelRect, lb);
      DeleteObject(lb);

      RECT blockRect{arrBlockLeft, y + 2,
                     arrBlockLeft + std::max(static_cast<int>(blockW * blockScale), 8),
                     y + row.height - 3};
      if (blockRect.right > arr.right) blockRect.right = arr.right;
      HBRUSH bb = CreateSolidBrush(selected ? RGB(30, 36, 48) : RGB(25, 28, 36));
      FillRect(target, &blockRect, bb);
      DeleteObject(bb);

      // The blips. A summary that rounded notes away would lie about which parts are dense, so
      // song_layout guarantees each is at least a pixel wide.
      HBRUSH blipBrush = CreateSolidBrush(selected ? RGB(126, 186, 255) : RGB(92, 106, 130));
      for (const auto& blip : row.block.blips) {
        const int x0 = arrX(blip.left);
        int x1 = arrX(blip.right);
        if (x1 <= x0) x1 = x0 + 1;
        if (x1 < blockRect.left || x0 > blockRect.right) continue;
        RECT r{std::max(x0, static_cast<int>(blockRect.left)),
               y + 2 + static_cast<int>(blip.top),
               std::min(x1, static_cast<int>(blockRect.right)),
               y + 3 + static_cast<int>(blip.bottom)};
        if (r.bottom <= r.top) r.bottom = r.top + 1;
        FillRect(target, &r, blipBrush);
      }
      DeleteObject(blipBrush);

      // Modulation badges: one where a vibrato or tremolo is switched ON and one where it is switched
      // OFF, placed at the tick they happen at.
      //
      // The row is the whole song squeezed into `blockWidth` pixels, so a tick maps to
      // `tick / lastTick * blockWidth` and then through arrX like everything else in this row. Doing it
      // Counted loop regions. ONE BLOCK PER PAIR, drawn with its repeat count in the corner rather than
      // unrolled: the expansion is the Player's job, and an editor showing a phrase 256 times would be
      // showing the expansion instead of the music. This is the region block the user asked for.
      // Slurs, before the loop frames so a region's border sits on top of a curve that runs through it.
      // A slur is the one thing in this pane that is about how a note SOUNDS rather than when it plays,
      // so it is drawn as a curve between the two notes rather than as another block.
      if (g_app.songLayout.lastTick > 0) {
        const double slurTicks =
            static_cast<double>(g_app.songLayout.blockWidth) / g_app.songLayout.lastTick;
        for (const auto& span : g_app.slurSpans) {
          if (span.track != row.track) continue;
          if (span.toTick < 0 ||
              static_cast<std::uint32_t>(span.toTick) > g_app.songLayout.lastTick) {
            continue;
          }
          const int x0 = arrX(static_cast<float>(span.fromTick * slurTicks));
          const int x1 = arrX(static_cast<float>(span.toTick * slurTicks));
          if (x1 < blockRect.left || x0 > blockRect.right) continue;
          // A shallow arc, drawn as a run of one-pixel columns so it reads as a curve at any zoom
          // without pulling in a path API. `arc` peaks in the middle; the ends land on the rows the two
          // notes occupy, which is what makes it read as "these are connected".
          const int midY = y + 4;
          const int span_ = std::max(x1 - x0, 1);
          const int arcHeight = std::min(span_ / 3 + 2, std::max(row.height / 3, 3));
          HBRUSH slurBrush = CreateSolidBrush(RGB(236, 196, 120));
          for (int x = x0; x <= x1; ++x) {
            const double t01 = static_cast<double>(x - x0) / static_cast<double>(span_);
            const int lift = static_cast<int>(4.0 * t01 * (1.0 - t01) * arcHeight);
            RECT seg{x, midY + arcHeight - lift, x + 1, midY + arcHeight - lift + 1};
            FillRect(target, &seg, slurBrush);
          }
          DeleteObject(slurBrush);
        }
      }

      if (g_app.songLayout.lastTick > 0) {
        const double regionTicks =
            static_cast<double>(g_app.songLayout.blockWidth) / g_app.songLayout.lastTick;
        for (const auto& region : g_app.loopRegions) {
          if (region.track != row.track) continue;
          if (region.startTick < 0 ||
              static_cast<std::uint32_t>(region.startTick) > g_app.songLayout.lastTick) {
            continue;
          }
          const int startX = arrX(static_cast<float>(region.startTick * regionTicks));
          const int endX = arrX(static_cast<float>(region.endTick * regionTicks));
          // Inset by depth, so a nested region stays visible inside its parent rather than covering it.
          const int inset = 2 + region.depth * 3;
          RECT box{startX, y + inset, std::max(endX, startX + 3), y + row.height - inset};
          if (box.right < blockRect.left || box.left > blockRect.right) continue;
          // AN OUTLINE, NOT A FILL. A solid block hides the very notes it is meant to bracket, and the
          // point of showing a region is to see what is inside it: the frame says "these notes repeat",
          // and the notes stay readable through it.
          HBRUSH frameBrush = CreateSolidBrush(RGB(96, 126, 174));
          FrameRect(target, &box, frameBrush);
          DeleteObject(frameBrush);
          // A brighter leading edge, so where a region starts is unambiguous when blocks abut.
          RECT edge{box.left, box.top, std::min(box.left + 2, box.right), box.bottom};
          HBRUSH eb = CreateSolidBrush(RGB(126, 162, 222));
          FillRect(target, &edge, eb);
          DeleteObject(eb);
          // The repeat count, in a small badge in the corner. ONLY THE BADGE IS THE CONTROL: the rest of
          // the block is the music, and clicking a note inside a region has to select that note rather
          // than change how many times the region repeats.
          char countLabel[16];
          std::snprintf(countLabel, sizeof(countLabel), "x%d", region.count);
          const int badgeW = 8 + static_cast<int>(std::strlen(countLabel)) * 7;
          RECT badge{box.left + 2, box.top + 2, std::min(box.left + 2 + badgeW, box.right), box.top + 16};
          if (badge.right > badge.left + 4) {
            HBRUSH badgeBrush = CreateSolidBrush(RGB(58, 78, 110));
            FillRect(target, &badge, badgeBrush);
            DeleteObject(badgeBrush);
            SetTextColor(target, RGB(214, 228, 250));
            RECT badgeText{badge.left + 3, badge.top, badge.right - 2, badge.bottom};
            DrawTextW(target, toWide(countLabel).c_str(), -1, &badgeText,
                      DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
            const std::size_t regionIndex =
                static_cast<std::size_t>(&region - g_app.loopRegions.data());
            g_app.loopRegionHits.push_back(AppState::RegionHit{badge, regionIndex});
          }
        }
      }

      // that way rather than inventing a second axis means a badge lines up with the blips it belongs
      // to, and moves with them when the pane is zoomed or scrolled.
      if (g_app.songLayout.lastTick > 0) {
        const double ticksToBlock =
            static_cast<double>(g_app.songLayout.blockWidth) / g_app.songLayout.lastTick;
        for (std::size_t si = 0; si < g_app.modulation.size(); ++si) {
          const auto& span = g_app.modulation[si];
          if (span.track != row.track) continue;
          if (span.startTick < 0 ||
              static_cast<std::uint32_t>(span.startTick) > g_app.songLayout.lastTick) {
            continue;
          }

          const int onX = arrX(static_cast<float>(span.startTick * ticksToBlock));
          const int offX = arrX(static_cast<float>(span.endTick * ticksToBlock));
          const int top = y + 2;
          const int bottom = y + row.height - 3;
          // Vibrato and tremolo get different hues so a row carrying both is readable at a glance.
          const COLORREF onColour = modulationColour(span.isTremolo);

          if (onX >= blockRect.left - 2 && onX <= blockRect.right + 2) {
            RECT r{onX - 2, top, onX + 3, bottom};
            HBRUSH b = CreateSolidBrush(onColour);
            FillRect(target, &r, b);
            DeleteObject(b);
            // The click target is much wider than the bar. A 5-pixel bar is readable but is not a
            // thing a mouse can be aimed at: the first version stored the drawn rectangle and a click
            // one pixel off fell through to the row underneath it, which selected the track instead of
            // describing the modulator. Only badges that were drawn get a target, so an off-screen
            // badge cannot be clicked.
            g_app.modulationBadges.push_back({RECT{onX - 12, top, onX + 12, bottom}, si, false});
          }
          if (offX >= blockRect.left - 2 && offX <= blockRect.right + 2) {
            // The OFF marker is a notch top and bottom rather than a bar, so on and off are not
            // confused when they land close together.
            HBRUSH b = CreateSolidBrush(RGB(120, 128, 140));
            RECT r{offX - 2, top, offX + 3, top + 3};
            FillRect(target, &r, b);
            RECT r2{offX - 2, bottom - 3, offX + 3, bottom};
            FillRect(target, &r2, b);
            DeleteObject(b);
            g_app.modulationBadges.push_back({RECT{offX - 12, top, offX + 12, bottom}, si, true});
          }
        }
      }

      // The mixer, beside the channel number: a volume bar and a pan marker. Both are drawn from the
      // same rectangles that the click handler tests, so what is on screen is what responds.
      const int mixLeft = arr.left + 6 + 162;
      const int mixRight = std::min(static_cast<int>(arr.right) - 8,
                                    static_cast<int>(arr.left) + 6 +
                                        static_cast<int>(g_app.songLayout.labelWidth));
      if (mixRight - mixLeft > 24 && row.track < 64) {
        const int midY = y + row.height / 2;
        g_app.trackGainRect[row.track] = RECT{mixLeft, midY - 7, mixRight - 14, midY - 1};
        g_app.trackPanRect[row.track] = RECT{mixRight - 12, midY - 7, mixRight, midY - 1};

        const int gain = g_app.trackGain[row.track];
        const int shown = gain >= 0 ? gain : 100;  // 100 of 127 when the song decides
        HBRUSH track = CreateSolidBrush(RGB(30, 34, 44));
        FillRect(target, &g_app.trackGainRect[row.track], track);
        DeleteObject(track);
        RECT fill = g_app.trackGainRect[row.track];
        fill.right = fill.left + (fill.right - fill.left) * shown / 127;
        HBRUSH bar = CreateSolidBrush(gain >= 0 ? RGB(126, 186, 255) : RGB(72, 82, 100));
        FillRect(target, &fill, bar);
        DeleteObject(bar);

        // Pan: a line with the centre marked and a dot at the current position. A pan value with no
        // visible centre cannot be read back.
        HBRUSH panTrack = CreateSolidBrush(RGB(30, 34, 44));
        FillRect(target, &g_app.trackPanRect[row.track], panTrack);
        DeleteObject(panTrack);
        const int pan = g_app.trackPan[row.track];
        const int pshown = pan >= 0 ? pan : 64;
        const int panW = g_app.trackPanRect[row.track].right - g_app.trackPanRect[row.track].left;
        const int centreX = g_app.trackPanRect[row.track].left + panW / 2;
        RECT centre{centreX, g_app.trackPanRect[row.track].top, centreX + 1,
                    g_app.trackPanRect[row.track].bottom};
        HBRUSH centreBrush = CreateSolidBrush(RGB(96, 106, 128));
        FillRect(target, &centre, centreBrush);
        DeleteObject(centreBrush);
        const int dotX = g_app.trackPanRect[row.track].left + panW * pshown / 127;
        RECT dot{dotX - 1, g_app.trackPanRect[row.track].top, dotX + 2,
                 g_app.trackPanRect[row.track].bottom};
        HBRUSH dotBrush = CreateSolidBrush(pan >= 0 ? RGB(255, 214, 140) : RGB(120, 132, 156));
        FillRect(target, &dot, dotBrush);
        DeleteObject(dotBrush);
      }

      // THE ROW'S STATE, resolved once, so the label's colour, the two buttons and the text all agree.
      //
      // `mutedRow` is the SECONDARY state as well as the user's own: a track silenced because something
      // else is soloed reads as muted, which is what it sounds like. `soloed` is the user's bit in the
      // solo SET - "these tracks are soloed" is now a set, which is what the user asked for.
      const bool mutedRow = g_app.player != nullptr && g_app.player->isTrackMuted(row.track);
      const bool soloed = isTrackSoloed(static_cast<int>(row.track));
      SetTextColor(target, mutedRow ? RGB(104, 110, 126)
                                   : (soloed ? RGB(255, 214, 140)
                                             : (selected ? RGB(240, 244, 250) : RGB(150, 158, 176))));
      // The marker is a PREFIX on the row label rather than a colour alone: the state has to be
      // visible without knowing which shade means what, and it is the only place mute and solo show.
      // TWO BUTTONS, at the head of the row. Drawn before the label and stored, so the click uses the
      // rectangle that was actually painted - this project has paid more than once for drawing one
      // rectangle and hit-testing another.
      {
        const int boxTop = y + (row.height - 15) / 2;
        g_app.trackMuteRect[row.track] = RECT{arr.left + 6, boxTop, arr.left + 21, boxTop + 15};
        g_app.trackSoloRect[row.track] = RECT{arr.left + 24, boxTop, arr.left + 39, boxTop + 15};
        HBRUSH mBrush = CreateSolidBrush(mutedRow ? RGB(214, 96, 96) : RGB(38, 42, 54));
        FillRect(target, &g_app.trackMuteRect[row.track], mBrush);
        DeleteObject(mBrush);
        HBRUSH sBrush = CreateSolidBrush(soloed ? RGB(226, 176, 96) : RGB(38, 42, 54));
        FillRect(target, &g_app.trackSoloRect[row.track], sBrush);
        DeleteObject(sBrush);
        SetTextColor(target, mutedRow ? RGB(255, 236, 236) : RGB(150, 158, 176));
        RECT mr{g_app.trackMuteRect[row.track].left, g_app.trackMuteRect[row.track].top,
                g_app.trackMuteRect[row.track].right, g_app.trackMuteRect[row.track].bottom};
        DrawTextW(target, L"M", -1, &mr, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        SetTextColor(target, soloed ? RGB(48, 36, 16) : RGB(150, 158, 176));
        RECT sr{g_app.trackSoloRect[row.track].left, g_app.trackSoloRect[row.track].top,
                g_app.trackSoloRect[row.track].right, g_app.trackSoloRect[row.track].bottom};
        DrawTextW(target, L"S", -1, &sr, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
      }
      std::string label = row.label;
      // Then the INSTRUMENT's name - the thing the program selects - where one exists. `row.label` is
      // already the channel number, so an unnamed one still reads as it did before names existed.
      if (g_app.player != nullptr && row.track < 64) {
        const std::string named =
            instrumentLabelForProgram(static_cast<int>(g_app.player->soundingProgramOfTrack(row.track)));
        if (!named.empty()) label += "  " + named;
      }
      const std::wstring label2 = toWide(label);
      RECT lr{arr.left + 46, y, arr.left + 6 + 156, y + row.height};
      DrawTextW(target, label2.c_str(), -1, &lr,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }

    // The playhead, shared with the lower pane: one position, drawn in both.
    {
      const double ticksToBlockPixels = blockW / static_cast<double>(
          std::max<std::uint32_t>(g_app.songLayout.lastTick, 1));
      const int x = arrX(static_cast<float>(g_app.playTick * ticksToBlockPixels));
      if (x >= arr.left && x <= arr.right) {
        RECT ph{x, rulerBottom, x + 2, arr.bottom};
        HBRUSH b = CreateSolidBrush(RGB(255, 96, 96));
        FillRect(target, &ph, b);
        DeleteObject(b);
      }
    }

    SelectClipRgn(target, nullptr);
    DeleteObject(arrClip);

    // The arrangement pane's own zoom pair, in its ruler strip just left of its scrollbar.
    {
      HGDIOBJ f = SelectObject(target, GetStockObject(DEFAULT_GUI_FONT));
      const int bw = 20;
      const int bh = kArrangementRulerHeight - 4;
      const int by = arr.top + 2;
      const int right = arr.right - kScrollBarThickness - 6;
      g_app.arrZoomIn = RECT{right - bw, by, right, by + bh};
      g_app.arrZoomOut = RECT{g_app.arrZoomIn.left - bw - 2, by, g_app.arrZoomIn.left - 2, by + bh};
      auto zoomButton = [&](const RECT& r, const wchar_t* glyph) {
        HBRUSH b = CreateSolidBrush(RGB(40, 46, 60));
        FillRect(target, &r, b);
        DeleteObject(b);
        SetTextColor(target, RGB(200, 212, 234));
        RECT t = r;
        DrawTextW(target, glyph, -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      };
      zoomButton(g_app.arrZoomOut, L"\x2212");
      zoomButton(g_app.arrZoomIn, L"+");
      SelectObject(target, f);
    }

    // The upper pane's own vertical scrollbar, drawn last so it sits above the rows.
    {
      RECT track{arr.right - kScrollBarThickness, rulerBottom, arr.right, arr.bottom};
      const int viewport = std::max(static_cast<int>(arr.bottom - rulerBottom), 1);
      const int content = std::max(g_app.songLayout.height - g_app.songLayout.rulerHeight, 1);
      g_app.arrangementScrollBar = track;
      (void)drawScrollBar(target, track, viewport, content, g_app.arrangementScrollY, false);
    }
  }

  // ==================== THE DIVIDER ====================
  {
    HBRUSH db = CreateSolidBrush(RGB(52, 60, 76));
    FillRect(target, &panes.divider, db);
    DeleteObject(db);
    // A grip, so it reads as draggable rather than as a gap between two panes.
    const int midX = (panes.divider.left + panes.divider.right) / 2;
    RECT grip{midX - 26, panes.divider.top + 2, midX + 26, panes.divider.bottom - 2};
    HBRUSH gb = CreateSolidBrush(RGB(92, 104, 128));
    FillRect(target, &grip, gb);
    DeleteObject(gb);
  }

  // ==================== LOWER PANE: notation ====================
  const int rollTop = nota.top + kNotationRulerHeight;
  const int rollViewH = std::max(static_cast<int>(nota.bottom - nota.top), 1);
  const int originX = nota.left + 12;
  const int axisW = kAxisWidth;
  const int rollViewW = std::max(static_cast<int>(nota.right - (originX + axisW)), 1);

  // Resolve "fit the pane" before anything is measured: a song should open showing all of itself.
  if (g_app.notationZoom <= 0 && g_app.layout.rollWidth > 0) {
    const int available = std::max(static_cast<int>(nota.right - (nota.left + 12 + kAxisWidth)), 100);
    g_app.notationZoom = std::clamp(available * 100 / std::max(g_app.layout.rollWidth, 1), 5, 400);
  }

  // Ticks -> pixels for the notation pane, computed once and used by the seek ruler AND the
  // playhead, so the two cannot disagree about where a tick is.
  const double ticksToPixels =
      g_app.layout.lastTick > 0
          ? static_cast<double>(g_app.layout.rollWidth) / static_cast<double>(g_app.layout.lastTick)
          : 0.0;

  // Seek ruler. Click or drag here to move the playhead.
  {
    RECT seekRuler{nota.left, nota.top, nota.right, rollTop};
    HBRUSH rb = CreateSolidBrush(RGB(30, 34, 44));
    FillRect(target, &seekRuler, rb);
    DeleteObject(rb);

    HFONT rulerFont = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH, uiFace());
    HGDIOBJ previous = SelectObject(target, rulerFont);
    int lastX = -1000;
    for (const auto& mark : g_app.songLayout.measures) {
      const int x =
          noteScreenX(g_app.layout.marginLeft + static_cast<int>(mark.tick * ticksToPixels));
      if (x < originX + axisW - 40 || x > nota.right) continue;
      RECT line{x, rollTop - 5, x + 1, rollTop};
      HBRUSH b = CreateSolidBrush(RGB(70, 80, 100));
      FillRect(target, &line, b);
      DeleteObject(b);
      if (x - lastX >= 34) {
        SetTextColor(target, RGB(140, 148, 166));
        char label[16];
        std::snprintf(label, sizeof(label), "%d", mark.number);
        RECT lr{x + 3, nota.top, x + 50, rollTop - 4};
        DrawTextW(target, toWide(label).c_str(), -1, &lr, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        lastX = x;
      }
    }
    SelectObject(target, previous);
    DeleteObject(rulerFont);
  }

  // Pitch axis, drawn fixed on the left of the notation viewport.
  RECT axisRect{originX, rollTop, originX + axisW, rollTop + rollViewH};
  HBRUSH axisBrush = CreateSolidBrush(RGB(24, 27, 34));
  FillRect(target, &axisRect, axisBrush);
  DeleteObject(axisBrush);

  HRGN clip = CreateRectRgn(originX, rollTop, originX + axisW + rollViewW, rollTop + rollViewH);
  SelectClipRgn(target, clip);

  HFONT tinyFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH, uiFace());
  oldFont = SelectObject(target, tinyFont);

  // Octave rows and labels.
  for (const auto& row : g_app.layout.rows) {
    if (!row.isOctave) continue;
    const int y = rollTop + row.y - g_app.layout.marginTop - g_app.scrollY;
    if (y < rollTop || y > rollTop + rollViewH) continue;
    RECT line{originX + axisW, y, originX + axisW + rollViewW, y + 1};
    HBRUSH b = CreateSolidBrush(RGB(42, 48, 64));
    FillRect(target, &line, b);
    DeleteObject(b);

    SetTextColor(target, RGB(111, 119, 136));
    char label[16];
    std::snprintf(label, sizeof(label), "C%d", row.key / 12 - 1);
    const std::wstring w = toWide(label);
    RECT lr{originX, y - 8, originX + axisW - 8, y + 8};
    DrawTextW(target, w.c_str(), -1, &lr, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
  }

  // Bar grid. Through the same helper the notes use, so the grid and the notes cannot drift apart.
  for (const auto& g : g_app.layout.grid) {
    const int x = noteScreenX(g.x);
    if (x < originX + axisW || x > originX + axisW + rollViewW) continue;
    RECT line{x, rollTop, x + 1, rollTop + rollViewH};
    HBRUSH b = CreateSolidBrush(RGB(30, 36, 49));
    FillRect(target, &line, b);
    DeleteObject(b);
  }

  // Notes, clipped to the viewport. Drawn through the same helpers hit testing uses.
  for (const auto& note : g_app.layout.notes) {
    // The lower pane draws only the SELECTED regions (docs/09). With one channel selected that is
    // the point of the arrangement view: work on a single part without the others in the way. With
    // several selected they are drawn together, distinguished by the per-channel colour.
    if (!isTrackSelected(note.track)) continue;
    const int x = noteScreenX(note.x);
    const int w = std::max(note.w, 2);
    // Culled against the NOTATION pane, not against the window. These two checks still used the
    // old single-pane constants (kRollTop = the header height), so everything below y = 52 + pane
    // height was skipped and the lower pane drew its grid and nothing else.
    const int notesLeft = originX + axisW;
    if (x + w < notesLeft || x > notesLeft + rollViewW) continue;
    const int y = noteScreenY(note.y);
    const int h = std::max(note.h, 2);
    if (y + h < rollTop || y > rollTop + rollViewH) continue;
    RECT nr{x, y, x + w, y + h};
    HBRUSH b = CreateSolidBrush(parseColour(akseq::view::trackColour(note.track)));
    FillRect(target, &nr, b);
    DeleteObject(b);

    // A MATERIA EXTENSION MADE VISIBLE, WITHOUT A SECOND LANE TO READ.
    //
    // A velocity below the default draws a dark bar across the head of the note, proportional to how much
    // of it is missing: at 127 there is no bar at all, and at 1 the note is almost fully capped. It is
    // shading rather than a colour, so a quiet note is still the same instrument's colour, and it is a
    // strip rather than a fill, so the note does not disappear. AKAO stores no velocity, so this can only
    // ever come from the editor's own table - see EffectKind::Velocity.
    if (!g_app.velocities.empty() && note.track < g_app.seq.tracks.size() &&
        note.eventIndex < g_app.seq.tracks[note.track].events.size()) {
      const std::uint32_t offset = g_app.seq.tracks[note.track].events[note.eventIndex].offset;
      const int velocity =
          g_app.velocities.get(static_cast<std::uint8_t>(note.track), offset);
      if (velocity < akseq::edit::NoteVelocities::kDefault) {
        const int capW = std::max(1, w * (akseq::edit::NoteVelocities::kDefault - velocity) /
                                        akseq::edit::NoteVelocities::kDefault);
        RECT shade{x, y, x + capW, y + std::min(h, 2)};
        HBRUSH shadow = CreateSolidBrush(RGB(12, 14, 18));
        FillRect(target, &shade, shadow);
        DeleteObject(shadow);
      }
    }

    // The resize preview: the note extended or shortened to where its edge has been dragged to. The
    // dragged edge is a tick position, so the width is that many ticks through the same scale the
    // notes use.
    if (g_app.resizingNote && g_app.resizeTrack == static_cast<int>(note.track) &&
        g_app.resizeEvent == static_cast<int>(note.eventIndex)) {
      const int previewW =
          std::max(static_cast<int>(static_cast<double>(g_app.resizeTicks) * ticksToPixels), 2);
      RECT pr{x, y, x + previewW, y + h};
      HBRUSH pv = CreateSolidBrush(RGB(255, 226, 150));
      FrameRect(target, &pr, pv);
      DeleteObject(pv);
    }
    // The pitch-drag preview: an outline where the note WILL land, drawn from the pending semitone
    // count so the model stays untouched until the button comes up.
    if (g_app.draggingNote && g_app.dragSemitones != 0 &&
        g_app.dragTrack == static_cast<int>(note.track) &&
        g_app.dragEvent == static_cast<int>(note.eventIndex)) {
      const int step = std::max(g_app.layout.rowHeight, 1);
      const int ghostY = y - g_app.dragSemitones * step;
      HBRUSH ghost = CreateSolidBrush(parseColour(akseq::view::trackColour(note.track)));
      HGDIOBJ oldPen = SelectObject(target, GetStockObject(NULL_PEN));
      HGDIOBJ oldBrush = SelectObject(target, ghost);
      Rectangle(target, x, ghostY, x + w, ghostY + h);
      SelectObject(target, oldBrush);
      SelectObject(target, oldPen);
      DeleteObject(ghost);
    }

    // The selection, as an outline rather than a recolour, so the note's instrument colour stays
    // readable while it is selected.
    if (g_app.selectedTrack >= 0 &&
        static_cast<std::size_t>(g_app.selectedTrack) == note.track &&
        g_app.selectedEvent == note.eventIndex) {
      HBRUSH sel = CreateSolidBrush(RGB(255, 255, 255));
      RECT top{x, y, x + std::max(w, 3), y + 1};
      RECT bottom{x, y + h - 1, x + std::max(w, 3), y + h};
      RECT leftEdge{x, y, x + 1, y + h};
      RECT rightEdge{x + std::max(w, 3) - 1, y, x + std::max(w, 3), y + h};
      FillRect(target, &top, sel);
      FillRect(target, &bottom, sel);
      FillRect(target, &leftEdge, sel);
      FillRect(target, &rightEdge, sel);
      DeleteObject(sel);
    }
  }

  SelectObject(target, oldFont);
  DeleteObject(tinyFont);

  // --- playhead -------------------------------------------------------------
  // Positioned from the layout's own tick scale (computed once, above), so it lines up with the bar
  // grid and with the seek ruler exactly.
  const int playX = noteScreenX(g_app.layout.marginLeft +
                                static_cast<int>(g_app.playTick * ticksToPixels));
  if (playX >= g_app.notationPane.left && playX <= g_app.notationPane.right) {
    RECT ph{playX, rollTop, playX + 2, rollTop + rollViewH};
    HBRUSH b = CreateSolidBrush(RGB(255, 96, 96));
    FillRect(target, &ph, b);
    DeleteObject(b);
  }

  SelectClipRgn(target, nullptr);
  DeleteObject(clip);

  // The notation pane's zoom pair, in the ruler strip above the roll.
  {
    HGDIOBJ f = SelectObject(target, GetStockObject(DEFAULT_GUI_FONT));
    const int bw = 18;
    const int bh = kNotationRulerHeight - 2;
    const int by = nota.top + 1;
    const int right = nota.right - kScrollBarThickness - 6;
    g_app.notaZoomIn = RECT{right - bw, by, right, by + bh};
    g_app.notaZoomOut = RECT{g_app.notaZoomIn.left - bw - 2, by, g_app.notaZoomIn.left - 2, by + bh};
    auto zoomButton = [&](const RECT& r, const wchar_t* glyph) {
      HBRUSH b = CreateSolidBrush(RGB(40, 46, 60));
      FillRect(target, &r, b);
      DeleteObject(b);
      SetTextColor(target, RGB(200, 212, 234));
      RECT t = r;
      DrawTextW(target, glyph, -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };
    zoomButton(g_app.notaZoomOut, L"\x2212");
    zoomButton(g_app.notaZoomIn, L"+");
    SelectObject(target, f);
  }

  // The lower pane's scrollbars: vertical for the pitch range, horizontal for the song once the
  // notation is zoomed wider than the pane.
  {
    const int zoom = g_app.notationZoom > 0 ? g_app.notationZoom : 100;
    // ---- THE EFFECT LANES --------------------------------------------------------------------------
  //
  // One band per effect the selected track uses, stacked upward from the foot of the roll: volume first
  // (the one every song has), then pan, then the depths. Each is drawn as straight segments between the
  // breakpoints its model gives.
  //
  // THEY SCROLL WITH THE MUSIC rather than floating over it, because a lane pinned to the window would
  // lie about where a fade happens. They sit inside the pane clip for the same reason.
  //
  // AND THEY ARE ONLY WORTH DRAWING BECAUSE OF §12.4: until the Volume cue updated the SOUNDING voice, a
  // fade was emitted as 64 cues and filed away, so this would have drawn a ramp the player never played.
  {
    // The lane stack stops ABOVE the rack strip and the horizontal scrollbar, both of which are painted
    // over this pane: without this the bottom lane is half covered by the rack, which is what the first
    // build of the strip did.
    const int laneBottomLimit =
        nota.bottom - kScrollBarThickness - 4 - (kRackStripHeight + kRackStripGap);
    constexpr int kLaneHeight = 34;
    constexpr int kLaneGap = 2;
    const int available = laneBottomLimit - rollTop - 40;
    const int room = std::max(available / std::max(kLaneHeight + kLaneGap, 1), 0);
    // THE LANE SLOT COUNT IS THE BOUND OF THE LOOP, not only of the writes inside it.
    //
    // `effectLaneRect`, `laneHandleCount`, `laneValuePeak`, `lanePlotTop` and `lanePlotBottom` are all
    // eight entries wide. The loop used to be bounded by `min(effectLanes.size(), room)`, and only SOME
    // of the writes inside it carried a `laneIndex < 8` guard - so four of them (`laneHandleCount`,
    // `laneValuePeak`, `lanePlotTop`, `lanePlotBottom`) were one extra lane, or one taller pane, away
    // from writing past the end of a fixed array. Only six lanes exist today, which is why it had not
    // fired yet; bounding the loop says so once instead of relying on six separate guards being right.
    constexpr int kLaneSlots = 8;
    const int shown =
        std::min(static_cast<int>(g_app.effectLanes.size()), std::min(room, kLaneSlots));
    // THE BOUND THE PRESS PATH USES IS THIS ONE. See `effectLanePainted`.
    g_app.effectLanePainted = shown;
    int laneCursor = laneBottomLimit;
    for (int laneIndex = 0; laneIndex < shown; ++laneIndex) {
      const auto& lane = g_app.effectLanes[static_cast<std::size_t>(laneIndex)];
      const bool expanded = laneIndex == g_app.expandedLane;
      // An expanded lane has to be tall enough to show and grab its values; the collapsed height is what
      // makes a stack of lanes fit at all.
      //
      // THE STACK IS ACCUMULATED, not computed from the index. The first version offset only the open
      // lane, so opening one drew it straight over the lane above it - a lane is not a fixed grid, its
      // height changes, and every lane after it has to move by that much.
      const int thisHeight = expanded ? 96 : kLaneHeight;
      const int bottom = laneCursor;
      const int top = bottom - thisHeight;
      laneCursor = top - kLaneGap;
      // (the rectangle is stored below, once left and right are known)
      const int left = originX + axisW;
      const int right = nota.right - kScrollBarThickness;
      if (left >= right) break;
      // Stored from the numbers actually painted, so the click uses the band the user sees.
      if (laneIndex < 8) g_app.effectLaneRect[laneIndex] = RECT{left, top, right, bottom};

      RECT band{left, top, right, bottom};
      HBRUSH bandBrush = CreateSolidBrush(RGB(16, 19, 25));
      FillRect(target, &band, bandBrush);
      DeleteObject(bandBrush);
      HBRUSH edgeBrush = CreateSolidBrush(RGB(46, 54, 70));
      RECT topEdge{left, top, right, top + 1};
      FillRect(target, &topEdge, edgeBrush);
      DeleteObject(edgeBrush);

      // The LABEL carries the colour as well as the line, because a constant effect draws a flat line and
      // a flat line has no colour to read. The whole band then says which effect it is at a glance.
      SetTextColor(target, effectColour(lane.kind));
      RECT laneLabel{left + 6, top + 2, left + 130, top + 16};
      DrawTextW(target, toWide(akseq::edit::effectKindName(lane.kind)).c_str(), -1, &laneLabel,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER);

      // A LANE WITH ONE POINT IS NOT AN EMPTY LANE, and a lane's last point is not where its value stops.
      //
      // The first version of this skipped any lane with fewer than two points and drew the line only
      // BETWEEN breakpoints. Both were wrong in the same way: a breakpoint states the value from its tick
      // ONWARDS, so a track whose only pan event is one 0xAA has a pan of that value for the whole song -
      // and this drew NOTHING for it, which reads as "this track has no pan" rather than "pan never
      // changes". Measured, not reasoned: a screenshot of the pan lane with panbrello added showed the
      // label and no line at all, and a pixel census of the lane's rows found no pixel of the lane's own
      // colour outside the label text.
      //
      // So the sweep is over KNOTS, and the last knot is the right edge of the pane carrying the last
      // point's value: the value in force, drawn to the end of what is on screen.
      if (g_app.layout.lastTick <= 0 || lane.points.empty()) continue;
      const double laneTtp = static_cast<double>(g_app.layout.rollWidth) /
                             static_cast<double>(g_app.layout.lastTick);
      // Pan and the depths run 0..127; reverb is 16-bit, so it is scaled by its own largest value.
      double peak = 127.0;
      for (const auto& point : lane.points) {
        peak = std::max(peak, static_cast<double>(std::abs(point.value)));
      }
      const int plotTop = top + 16;
      const int plotHeight = std::max(bottom - plotTop - 2, 2);
      auto levelY = [&](double value) {
        return bottom - 2 - static_cast<int>(std::clamp(value / peak, 0.0, 1.0) * plotHeight);
      };
      auto pointX = [&](std::int32_t tick) {
        return noteScreenX(g_app.layout.marginLeft +
                           static_cast<int>(static_cast<double>(tick) * laneTtp));
      };

      // THE PANBRELLO BAND, drawn BEFORE the centre line so the line stays readable on top of it: the
      // band is the wobble, the line is the centre it wobbles around, and both have to be legible at
      // once. Column by column, from the same knots the line uses, so the two cannot disagree about where
      // a breakpoint is.
      if (lane.banded) {
        const COLORREF laneInk = effectColour(lane.kind);
        // Named apart from the lane's own `band` and `bandBrush` above: a local that hides another local
        // is how a fill ended up painting over the wrong rectangle in this pane once already.
        HBRUSH lfoBandBrush = CreateSolidBrush(RGB(GetRValue(laneInk) / 3 + 8, GetGValue(laneInk) / 3 + 8,
                                                     GetBValue(laneInk) / 3 + 12));
        struct Knot {
          int x;
          int low;
          int high;
          bool banded;
        };
        std::vector<Knot> knots;
        knots.reserve(lane.points.size() + 1);
        for (const auto& point : lane.points) {
          knots.push_back(Knot{pointX(point.tick), point.banded ? point.bandLow : point.value,
                               point.banded ? point.bandHigh : point.value, point.banded});
        }
        // The tail: the excursion holds until something changes it.
        if (knots.back().x < right) {
          knots.push_back(Knot{right, knots.back().low, knots.back().high, knots.back().banded});
        }
        for (std::size_t i = 1; i < knots.size(); ++i) {
          const Knot& a = knots[i - 1];
          const Knot& b = knots[i];
          // A pair with no excursion at either end contributes nothing, which is what keeps the band from
          // painting a hairline under a lane that is banded only somewhere else.
          if (!a.banded && !b.banded) continue;
          const int fromX = std::max(std::min(a.x, b.x), left);
          const int toX = std::min(std::max(a.x, b.x), right - 1);
          for (int cx = fromX; cx <= toX; ++cx) {
            const double along = b.x == a.x ? 0.0
                                            : static_cast<double>(cx - a.x) / static_cast<double>(b.x - a.x);
            const double low = a.low + (b.low - a.low) * along;
            const double high = a.high + (b.high - a.high) * along;
            const int yLow = levelY(low);
            const int yHigh = levelY(high);
            RECT lfoBand{cx, std::min(yLow, yHigh), cx + 1, std::max(yLow, yHigh) + 1};
            FillRect(target, &lfoBand, lfoBandBrush);
          }
        }
        DeleteObject(lfoBandBrush);
      }

      // The centre line, over the band.
      {
        HBRUSH lineBrush = CreateSolidBrush(effectColour(lane.kind));
        struct Knot {
          int x;
          int y;
        };
        std::vector<Knot> knots;
        knots.reserve(lane.points.size() + 1);
        for (const auto& point : lane.points) {
          knots.push_back(Knot{pointX(point.tick), levelY(static_cast<double>(point.value))});
        }
        if (knots.back().x < right) knots.push_back(Knot{right, knots.back().y});
        for (std::size_t i = 1; i < knots.size(); ++i) {
          const Knot& a = knots[i - 1];
          const Knot& b = knots[i];
          // A column at a time, so it reads as a line at any zoom without a path API. A zero-width
          // segment is drawn as a single column rather than divided by zero: a volume and an expression on
          // the same tick legitimately produce two points at one x.
          const int fromX = std::max(std::min(a.x, b.x), left);
          const int toX = std::min(std::max(a.x, b.x), right - 1);
          for (int cx = fromX; cx <= toX; ++cx) {
            const double along = b.x == a.x ? 0.0
                                            : static_cast<double>(cx - a.x) / static_cast<double>(b.x - a.x);
            const int cy = a.y + static_cast<int>(static_cast<double>(b.y - a.y) * along);
            RECT dot{cx, cy, cx + 1, cy + 2};
            FillRect(target, &dot, lineBrush);
          }
        }
        DeleteObject(lineBrush);
      }

      if (!expanded) continue;
      g_app.laneHandleCount[laneIndex] = 0;
      g_app.laneValuePeak[laneIndex] = peak;
      g_app.lanePlotTop[laneIndex] = top + 16;
      g_app.lanePlotBottom[laneIndex] = bottom;
      // EXPANDED: a readout and a grab handle at every breakpoint, and the tick under each. This is the
      // difference between a lane that shows you an effect and a lane you can edit.
      for (const auto& point : lane.points) {
        const int x = noteScreenX(
            g_app.layout.marginLeft + static_cast<int>(static_cast<double>(point.tick) * laneTtp));
        const double level = std::clamp(static_cast<double>(point.value) / peak, 0.0, 1.0);
        const int y = bottom - 2 - static_cast<int>(level * plotHeight);
        if (x < left || x >= right) continue;
        // A vertical guide, so a value can be read against the ruler above it.
        HBRUSH guide = CreateSolidBrush(RGB(40, 48, 62));
        RECT line{x, top + 16, x + 1, bottom};
        FillRect(target, &line, guide);
        DeleteObject(guide);
        // The handle: 7x7, which is small enough not to hide the curve and large enough to grab.
        RECT handle{x - 3, y - 3, x + 4, y + 4};
        HBRUSH handleBrush = CreateSolidBrush(effectColour(lane.kind));
        FillRect(target, &handle, handleBrush);
        DeleteObject(handleBrush);
        if (laneIndex < 8 && g_app.laneHandleCount[laneIndex] < 64) {
          g_app.laneHandleRect[laneIndex][g_app.laneHandleCount[laneIndex]] = handle;
          ++g_app.laneHandleCount[laneIndex];
        }
        // The value, right of the handle, in the effect's own colour.
        char valueText[32];
        std::snprintf(valueText, sizeof(valueText), "%d", point.value);
        SetTextColor(target, effectColour(lane.kind));
        RECT valueRect{x + 7, y - 8, x + 62, y + 8};
        DrawTextW(target, toWide(valueText).c_str(), -1, &valueRect,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        // And the tick, so an edit can be placed against the music.
        char tickText[32];
        std::snprintf(tickText, sizeof(tickText), "t%d", point.tick);
        SetTextColor(target, RGB(110, 120, 140));
        RECT tickRect{x - 20, bottom - 13, x + 26, bottom - 1};
        DrawTextW(target, toWide(tickText).c_str(), -1, &tickRect, DT_CENTER | DT_SINGLELINE);
      }
    }
  }
  RECT vtrack{nota.right - kScrollBarThickness, rollTop, nota.right, nota.bottom - kScrollBarThickness};
    const int vcontent = std::max(g_app.layout.rollHeight, 1);
    g_app.notationScrollBar = vtrack;
    (void)drawScrollBar(target, vtrack, std::max(rollViewH, 1), vcontent, g_app.scrollY, false);

    RECT htrack{originX + axisW, nota.bottom - kScrollBarThickness, nota.right - kScrollBarThickness,
                nota.bottom};
    const int hcontent = std::max(g_app.layout.rollWidth * zoom / 100, 1);
    g_app.notationHScrollBar = htrack;
    (void)drawScrollBar(target, htrack, std::max(rollViewW, 1), hcontent, g_app.scrollX, true);
  }

  }
  // (closes `if (g_app.sidebarTab == 2)`, the two-pane view)

  // --- transport ------------------------------------------------------------
  RECT transport{kSidebarWidth, height - kTransportHeight, width, height};
  HBRUSH tb = CreateSolidBrush(RGB(28, 32, 42));
  FillRect(target, &transport, tb);
  DeleteObject(tb);

  // Through the tempo map, not by a single ticks-per-frame rate: that rate is not a property of a
  // song that changes tempo. (An earlier version had this backwards as well, which made the time
  // readout ~4.8x too fast at 120 bpm / ppqn 48.)
  const double seconds =
      g_app.player ? g_app.player->secondsAtTick(static_cast<std::int32_t>(g_app.playTick)) : 0.0;

  // Composed from whole catalog entries, not one format string with English words inside it. This was
  // the last place in the app where a sentence was built in C++ rather than read from the catalog,
  // and it is why the Japanese build still had "[ ] note   shift+[ ] song" in the bottom bar.
  char transportText[512];
  char tickText[32];
  char lastTickText[32];
  std::snprintf(tickText, sizeof(tickText), "%llu",
                static_cast<unsigned long long>(g_app.playTick));
  std::snprintf(lastTickText, sizeof(lastTickText), "%llu",
                static_cast<unsigned long long>(g_app.layout.lastTick));
  char clockText[32];
  std::snprintf(clockText, sizeof(clockText), "%02d:%05.2f", static_cast<int>(seconds) / 60,
                seconds - 60.0 * (static_cast<int>(seconds) / 60));
  const std::string middle =
      !g_app.statusMessage.empty()
          ? g_app.statusMessage
      : !g_app.startupNotice.empty()
          ? g_app.startupNotice
          : (akseq::loc::tr("status.bank", {{"name", g_app.bankName}}) + "   |   " +
             akseq::loc::tr("status.audio", {{"state", g_app.audioStatus}}));
  const std::string transportLine =
      std::string(g_app.playing ? akseq::loc::tr("status.playing") : akseq::loc::tr("status.paused")) +
      "  " + (g_app.dirty ? akseq::loc::tr("status.edited") : "") + "  " +
      akseq::loc::tr("status.tickof", {{"tick", tickText}, {"last", lastTickText}}) + "  |  " +
      clockText + "  |  " + middle + "  |  " + akseq::loc::tr("status.hints");
  std::snprintf(transportText, sizeof(transportText), "%s", transportLine.c_str());

  // Actual buttons, not hints: a keyboard-only path is undiscoverable and, as it turned out, hard
  // to exercise. Each rect is stored so the click handler uses exactly what was drawn.
  const int buttonH = kTransportHeight - 10;
  const int buttonTop = height - kTransportHeight + 5;
  auto drawButton = [&](int right, int w, const wchar_t* label, bool enabled, COLORREF bgOn,
                        COLORREF fgOn) -> RECT {
    RECT r{right - w, buttonTop, right, buttonTop + buttonH};
    HBRUSH brush = CreateSolidBrush(enabled ? bgOn : RGB(34, 37, 46));
    FillRect(target, &r, brush);
    DeleteObject(brush);
    SetTextColor(target, enabled ? fgOn : RGB(92, 98, 112));
    RECT text = r;
    DrawTextW(target, label, -1, &text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    return r;
  };

  const int buttonGap = 6;
  int buttonRight = width - 14;
  g_app.exportRect = drawButton(buttonRight, 92, toWide(akseq::loc::tr("action.export")).c_str(), g_app.dirty, RGB(46, 96, 64),
                                RGB(220, 255, 230));
  buttonRight = g_app.exportRect.left - buttonGap;
  // WAV export. Enabled whenever a song is loaded, because it needs no edits: the point is to hear the
  // song as the app plays it, edited or not.
  g_app.wavRect = drawButton(buttonRight, 92, toWide(akseq::loc::tr("action.exportWav")).c_str(),
                             g_app.loaded, RGB(44, 62, 84), RGB(206, 224, 250));
  buttonRight = g_app.wavRect.left - buttonGap;
  g_app.exportMidSf2Rect = drawButton(buttonRight, 116, toWide(akseq::loc::tr("action.exportMidSf2")).c_str(),
                                      g_app.loaded, RGB(44, 62, 84), RGB(206, 224, 250));
  buttonRight = g_app.exportMidSf2Rect.left - buttonGap;
  g_app.importMidRect = drawButton(buttonRight, 92, toWide(akseq::loc::tr("action.importMid")).c_str(),
                                   true, RGB(44, 62, 84), RGB(206, 224, 250));
  buttonRight = g_app.importMidRect.left - buttonGap;
  g_app.redoRect = drawButton(buttonRight, 62, toWide(akseq::loc::tr("action.redo")).c_str(), g_app.undo.canRedo(), RGB(44, 48, 62),
                              RGB(205, 214, 232));
  buttonRight = g_app.redoRect.left - buttonGap;
  g_app.undoRect = drawButton(buttonRight, 62, toWide(akseq::loc::tr("action.undo")).c_str(), g_app.undo.canUndo(), RGB(44, 48, 62),
                              RGB(205, 214, 232));

  // How much history is available, so a user can see the editor is remembering.
  if (g_app.loaded && (g_app.undo.canUndo() || g_app.undo.canRedo())) {
    SetTextColor(target, RGB(150, 158, 175));
    RECT history{g_app.undoRect.left - 190, buttonTop, g_app.undoRect.left - 10,
                 buttonTop + buttonH};
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "history %zu back / %zu fwd", g_app.undo.undoDepth(),
                  g_app.undo.redoDepth());
    DrawTextA(target, buffer, -1, &history, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
  }
  const std::wstring wideTransport = toWide(transportText);
  SetTextColor(target, g_app.playing ? RGB(140, 240, 170) : RGB(154, 163, 178));
  oldFont = SelectObject(target, GetStockObject(DEFAULT_GUI_FONT));
  RECT tr{kSidebarWidth + 14, height - kTransportHeight + 8, width - 12, height};
  DrawTextW(target, wideTransport.c_str(), -1, &tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
  SelectObject(target, oldFont);

  // --- help overlay (F1) ----------------------------------------------------
  // REVERB BYPASS, drawn LAST so the detail panel cannot cover it.
  //
  // It is a BYPASS rather than an edit: the song's own 0xC2/0xC3 are the music's instructions and this
  // overrides them. Turning it on does not touch the events, so it is undone by turning it off.
  if (g_app.reverbRect.right > g_app.reverbRect.left) {
    HBRUSH rb = CreateSolidBrush(g_app.reverbBypassed ? RGB(150, 86, 56) : RGB(36, 40, 52));
    FillRect(target, &g_app.reverbRect, rb);
    DeleteObject(rb);
    SetTextColor(target, g_app.reverbBypassed ? RGB(255, 224, 198) : RGB(150, 158, 176));
    DrawTextW(target, toWide(akseq::loc::tr("action.reverb")).c_str(), -1, &g_app.reverbRect,
              DT_CENTER | DT_SINGLELINE | DT_VCENTER);
  }

  // --- THE EFFECT RACK, at the transport -------------------------------------
  //
  // ONE ROW PER EFFECT, not one per effect IN USE: a rack that only listed what the track already had
  // could never be the place an effect is added from. Each row is one button and one rectangle - the
  // rectangle the paint filled in is the one the click is tested against.
  //
  // Drawn HERE, at the end, for the same reason the reverb bypass is: everything that must always be
  // visible is painted after the panes, or a pane that happens to paint later hides it.
  {
    const std::size_t track = static_cast<std::size_t>(std::max(g_app.selectedTrack, 0));
    const std::vector<akseq::edit::EffectRackEntry> rows =
        akseq::edit::effectRack(g_app.seq, static_cast<std::uint8_t>(track), &g_app.velocities);

    constexpr int kRowHeight = kRackStripHeight;
    constexpr int kRackGap = 3;
    // Above the pane's horizontal scrollbar, and in the band the lane stack reserved for it.
    const int stripBottom = height - kTransportHeight - kScrollBarThickness - 2;
    const int stripTop = stripBottom - kRowHeight;
    g_app.rackRowCount = 0;

    HGDIOBJ rackFont = SelectObject(target, GetStockObject(DEFAULT_GUI_FONT));
    int x = kSidebarWidth + 8;
    const int limit = width - 14;
    // The heading, so the strip says what it is without the help overlay being open.
    {
      SetTextColor(target, RGB(120, 130, 150));
      RECT head{x, stripTop, x + 58, stripBottom};
      DrawTextW(target, L"EFFECTS", -1, &head, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
      x += 62;
    }
    for (const auto& row : rows) {
      const std::string name = akseq::edit::effectKindName(row.kind);
      const bool viewOff = g_app.rackViewOff[static_cast<int>(row.kind)];
      // What the row says it will DO, so the click is not a guess. "stop" writes the format's own off
      // event; "hide" is the view switch for an effect that HAS no off event (a volume or a pan is an
      // absolute level, not a switch), and saying "stop" there would promise an edit that never happens.
      const bool hasOffEvent = !akseq::edit::effectOffEvents(row.kind).empty();
      const char* action = !row.inUse ? "+"
                           : viewOff  ? "show"
                           : row.on   ? (hasOffEvent ? "stop" : "hide")
                                      : "add";
      const std::string label = std::string(action) + " " + name;
      const int w = 34 + static_cast<int>(name.size()) * 7 + 18;
      if (x + w > limit) break;  // only the rows that FIT get a rectangle, so none is clickable off-screen
      RECT button{x, stripTop, x + w, stripBottom};
      const COLORREF bg = !row.inUse ? RGB(30, 34, 44)
                          : viewOff  ? RGB(46, 42, 38)
                          : row.on   ? RGB(44, 70, 58)
                                     : RGB(58, 50, 40);
      HBRUSH b = CreateSolidBrush(bg);
      FillRect(target, &button, b);
      DeleteObject(b);
      SetTextColor(target, !row.inUse ? RGB(126, 134, 152)
                                      : viewOff ? RGB(176, 150, 120)
                                                : (row.on ? RGB(196, 240, 210) : RGB(240, 214, 168)));
      RECT text = button;
      text.left += 6;
      text.right -= 4;
      DrawTextW(target, toWide(label).c_str(), -1, &text,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
      g_app.rackRowRect[g_app.rackRowCount] = button;
      g_app.rackRowKind[g_app.rackRowCount] = static_cast<int>(row.kind);
      ++g_app.rackRowCount;
      x = button.right + kRackGap;
    }

    // --- THE REVERB BADGE ---------------------------------------------------
    //
    // 0xC2 ReverbOn / 0xC3 ReverbOff / 0xEA ReverbDepth are already in the lane model; this is the
    // SETTINGS instead of the curve - the depth in force, the song's own reverb preset, and how much of
    // it the app is applying. Hit-tested like the modulation badges: click it and the status line says
    // all of it, including whether the depth is currently switched off.
    {
      const int depth = reverbDepthOfTrack(static_cast<int>(track));
      const bool on = reverbOnOfTrack(static_cast<int>(track));
      char text[160];
      std::snprintf(text, sizeof(text), "REVERB %s  depth 0x%04X  preset %u  wet %d%%%s",
                    on ? "on" : "off", static_cast<unsigned>(depth),
                    static_cast<unsigned>(g_app.seq.reverbType), g_app.reverbWet,
                    g_app.reverbBypassed ? "  BYPASSED" : "");
      const int w = 20 + static_cast<int>(std::strlen(text)) * 7;
      const int left = std::max(x + 10, limit - w);
      if (left > x + 4) {
        g_app.reverbBadgeRect = RECT{left, stripTop, limit, stripBottom};
        HBRUSH b = CreateSolidBrush(on && !g_app.reverbBypassed ? RGB(38, 56, 62) : RGB(40, 34, 34));
        FillRect(target, &g_app.reverbBadgeRect, b);
        DeleteObject(b);
        SetTextColor(target, on && !g_app.reverbBypassed ? RGB(186, 226, 240) : RGB(196, 156, 156));
        RECT textRect = g_app.reverbBadgeRect;
        textRect.left += 6;
        DrawTextW(target, toWide(text).c_str(), -1, &textRect,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
      } else {
        g_app.reverbBadgeRect = RECT{};  // not drawn, so it cannot be clicked
      }
    }
    SelectObject(target, rackFont);
  }

  if (g_app.showHelp) {
    const char* headings[] = {"help.mouse", "help.keys"};
    const std::vector<std::vector<const char*>> entries = {
        {"help.mouse.1", "help.mouse.2", "help.mouse.3", "help.mouse.4"},
        {"help.keys.1", "help.keys.2", "help.keys.3", "help.keys.4", "help.keys.5"},
    };

    const int lineHeight = 20;
    int lines = 0;
    for (const auto& group : entries) lines += static_cast<int>(group.size()) + 2;  // heading + gap

    RECT panel{kSidebarWidth + 40, kHeaderHeight + 30, std::min(width - 40, kSidebarWidth + 900),
               kHeaderHeight + 30 + 46 + lines * lineHeight};
    HBRUSH backing = CreateSolidBrush(RGB(20, 23, 30));
    FillRect(target, &panel, backing);
    DeleteObject(backing);
    HBRUSH edge = CreateSolidBrush(RGB(92, 104, 132));
    RECT border{panel.left, panel.top, panel.right, panel.top + 1};
    FillRect(target, &border, edge);
    border = {panel.left, panel.bottom - 1, panel.right, panel.bottom};
    FillRect(target, &border, edge);
    border = {panel.left, panel.top, panel.left + 1, panel.bottom};
    FillRect(target, &border, edge);
    border = {panel.right - 1, panel.top, panel.right, panel.bottom};
    FillRect(target, &border, edge);
    DeleteObject(edge);

    HGDIOBJ helpFont = SelectObject(target, GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(target, TRANSPARENT);
    SetTextColor(target, RGB(232, 238, 250));
    RECT helpTitle{panel.left + 18, panel.top + 12, panel.right - 18, panel.top + 34};
    DrawTextW(target, toWide(akseq::loc::tr("help.title")).c_str(), -1, &helpTitle,
              DT_LEFT | DT_SINGLELINE);
    SetTextColor(target, RGB(126, 136, 158));
    RECT subtitle{panel.left + 18, panel.top + 32, panel.right - 18, panel.top + 52};
    DrawTextW(target, toWide(akseq::loc::tr("help.close")).c_str(), -1, &subtitle,
              DT_LEFT | DT_SINGLELINE);

    int y = panel.top + 62;
    for (std::size_t s = 0; s < entries.size(); ++s) {
      SetTextColor(target, RGB(150, 200, 250));
      RECT heading{panel.left + 18, y, panel.right - 18, y + lineHeight};
      DrawTextW(target, toWide(akseq::loc::tr(headings[s])).c_str(), -1, &heading,
                DT_LEFT | DT_SINGLELINE);
      y += lineHeight;
      SetTextColor(target, RGB(206, 212, 226));
      for (const char* key : entries[s]) {
        RECT line{panel.left + 34, y, panel.right - 18, y + lineHeight};
        DrawTextW(target, toWide(akseq::loc::tr(key)).c_str(), -1, &line,
                  DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        y += lineHeight;
      }
      y += lineHeight;  // a blank line between the groups
    }
    SelectObject(target, helpFont);
  }

}

// --- the modulation modal ---------------------------------------------------------------------
//
// A picture of the modulator and its four settings, each with a decrement and an increment.
//
// The curve is the driver's OWN waveform, not an illustration of one: LfoForm::value() reads the table
// the FF7 driver ships, so what is plotted is what will be played. For shape 6 - the one 1065 of the
// 1114 spans in the set select - that means the amplitude ramp is visible as it happens, which a plain
// sine would not show.
//
// Drawn as an overlay in the main window rather than as a second HWND. See AppState::ModModal.
void drawModulationModal(HDC dc) {
  auto& m = g_app.modModal;
  if (!m.open) return;
  if (m.span >= g_app.modulation.size()) {
    m.open = false;
    return;
  }
  const auto& span = g_app.modulation[m.span];

  RECT client{};
  GetClientRect(g_app.window, &client);
  const int w = 440;
  const int h = 300;
  const int left = (client.right - w) / 2;
  const int top = (client.bottom - h) / 2;
  m.panel = RECT{left, top, left + w, top + h};

  HBRUSH panel = CreateSolidBrush(RGB(24, 27, 34));
  FillRect(dc, &m.panel, panel);
  DeleteObject(panel);

  HBRUSH border = CreateSolidBrush(RGB(120, 150, 200));
  RECT edge{left, top, left + w, top + 1};
  FillRect(dc, &edge, border);
  edge = RECT{left, top + h - 1, left + w, top + h};
  FillRect(dc, &edge, border);
  edge = RECT{left, top, left + 1, top + h};
  FillRect(dc, &edge, border);
  edge = RECT{left + w - 1, top, left + w, top + h};
  FillRect(dc, &edge, border);
  DeleteObject(border);

  HFONT font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                           uiFace());
  HGDIOBJ oldFont = SelectObject(dc, font);
  SetBkMode(dc, TRANSPARENT);

  wchar_t heading[128];
  std::swprintf(heading, 128, L"%s  -  track %u  -  tick %d",
                span.isTremolo ? L"Tremolo" : L"Vibrato", static_cast<unsigned>(span.track) + 1,
                span.startTick);
  SetTextColor(dc, RGB(226, 232, 242));
  RECT head{left + 14, top + 10, left + w - 14, top + 32};
  DrawTextW(dc, heading, -1, &head, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

  // The waveform: exactly one cycle of the modulation form.
  m.shapeArea = RECT{left + 14, top + 40, left + w - 14, top + 40 + 110};
  HBRUSH back = CreateSolidBrush(RGB(14, 16, 22));
  FillRect(dc, &m.shapeArea, back);
  DeleteObject(back);
  const int midY = (m.shapeArea.top + m.shapeArea.bottom) / 2;
  HPEN axis = CreatePen(PS_SOLID, 1, RGB(60, 68, 84));
  HGDIOBJ oldPen = SelectObject(dc, axis);
  MoveToEx(dc, m.shapeArea.left, midY, nullptr);
  LineTo(dc, m.shapeArea.right, midY);
  DeleteObject(axis);

  const akseq::play::LfoForm* form = akseq::edit::spanShape(span);
  if (form != nullptr && form->count > 3) {
    const std::size_t loopLength = form->count - 3 - form->loopStart;
    const std::size_t samples = loopLength;
    const int width = m.shapeArea.right - m.shapeArea.left - 1;
    const int half = (m.shapeArea.bottom - m.shapeArea.top) / 2 - 4;
    HPEN curve = CreatePen(PS_SOLID, 1, modulationColour(span.isTremolo));
    SelectObject(dc, curve);
    bool started = false;
    for (std::size_t i = 0; i < samples; ++i) {
      const std::size_t step = form->loopStart + i;
      const int v = form->values[step < form->count ? step : form->count - 1];
      const int x = m.shapeArea.left + static_cast<int>(static_cast<double>(i) / (samples > 1 ? samples - 1 : 1) * width);
      const int y = midY - static_cast<int>(static_cast<double>(v) / 32768.0 * half);
      if (!started) {
        MoveToEx(dc, x, y, nullptr);
        started = true;
      } else {
        LineTo(dc, x, y);
      }
    }
    SelectObject(dc, oldPen);
    DeleteObject(curve);
  } else {
    SetTextColor(dc, RGB(200, 160, 140));
    RECT none{left + 20, midY - 10, left + w - 20, midY + 10};
    DrawTextW(dc, L"shape not carried by this build", -1, &none, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
  }

  // The settings. Each row is: label, value, then minus and plus buttons.
  const wchar_t* labels[AppState::ModModal::kSettings] = {L"delay", L"rate", L"shape", L"depth"};
  const int values[AppState::ModModal::kSettings] = {span.delay, span.rate, span.shape, span.depth};
  const int rowTop = m.shapeArea.bottom + 12;
  const int rowHeight = 26;
  for (int i = 0; i < AppState::ModModal::kSettings; ++i) {
    const int y = rowTop + i * rowHeight;
    wchar_t line[96];
    std::swprintf(line, 96, L"%s", labels[i]);
    SetTextColor(dc, RGB(170, 180, 196));
    RECT lr{left + 20, y, left + 110, y + rowHeight};
    DrawTextW(dc, line, -1, &lr, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    std::swprintf(line, 96, L"%d", values[i]);
    SetTextColor(dc, RGB(226, 232, 242));
    RECT vr{left + 112, y, left + 190, y + rowHeight};
    DrawTextW(dc, line, -1, &vr, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);

    m.minus[i] = RECT{left + 202, y + 3, left + 228, y + rowHeight - 3};
    m.plus[i] = RECT{left + 234, y + 3, left + 260, y + rowHeight - 3};
    HBRUSH button = CreateSolidBrush(RGB(44, 50, 64));
    FillRect(dc, &m.minus[i], button);
    FillRect(dc, &m.plus[i], button);
    DeleteObject(button);
    SetTextColor(dc, RGB(210, 218, 232));
    RECT mr = m.minus[i];
    DrawTextW(dc, L"-", -1, &mr, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    RECT pr = m.plus[i];
    DrawTextW(dc, L"+", -1, &pr, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
  }

  // The hint, and the close button.
  m.close = RECT{left + w - 84, top + h - 34, left + w - 14, top + h - 12};
  HBRUSH closeBrush = CreateSolidBrush(RGB(52, 58, 74));
  FillRect(dc, &m.close, closeBrush);
  DeleteObject(closeBrush);
  SetTextColor(dc, RGB(226, 232, 242));
  RECT cr = m.close;
  DrawTextW(dc, L"Close", -1, &cr, DT_CENTER | DT_SINGLELINE | DT_VCENTER);

  SetTextColor(dc, RGB(140, 150, 168));
  RECT hint{left + 16, top + h - 34, left + w - 96, top + h - 12};
  DrawTextW(dc, L"Escape closes.  Changes apply immediately.", -1, &hint,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER);

  SelectObject(dc, oldFont);
  DeleteObject(font);
}

void paintWindow(HWND hwnd) {
  PAINTSTRUCT ps{};
  HDC dc = BeginPaint(hwnd, &ps);

  RECT rc{};
  GetClientRect(hwnd, &rc);

  // Double buffer: the roll can carry thousands of rectangles.
  HDC mem = CreateCompatibleDC(dc);
  HBITMAP bitmap = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
  HGDIOBJ oldBitmap = SelectObject(mem, bitmap);

  drawApp(hwnd, mem);

  // The modal last, so it sits over everything the app drew.
  drawModulationModal(mem);

  BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);

  SelectObject(mem, oldBitmap);
  DeleteObject(bitmap);
  DeleteDC(mem);
  EndPaint(hwnd, &ps);
}

void stopTransport(HWND hwnd) {
  if (!g_app.loaded || g_app.player == nullptr) return;
  // Stop means stop: rewind to the loop start AND silence. A button that only pauses is a pause
  // button with two names, and the user asked for play / stop / pause as three things.
  g_app.playing = false;
  // RING OUT, do not guillotine. RELEASING THE VOICES STOPS THE MUSIC AT ONCE - every note's own release
  // runs - and only the reverb tail continues, which is what was asked for. The device is stopped and
  // the playhead rewound once that tail has run, in the timer.
  // LONG ENOUGH FOR THE RELEASE TO FINISH. This was 1.4 seconds - SHORTER than the ADSR release on these
  // banks - so the tail was still sounding when the device was stopped, and THAT is what the user heard
  // as "abruptly stopped". The window has to outlast the sound, not the other way round.
  constexpr double kRingOutSeconds = 3.0;
  g_app.player->releaseAllVoices(kRingOutSeconds);
  g_app.ringingOut = true;
  g_app.ringOutRewinds = true;
  g_app.ringOutDoneAt = GetTickCount64() + static_cast<unsigned long long>(kRingOutSeconds * 1000.0);
  // THE TIMER MUST BE RUNNING, because it is what applies the release and what ends the ring-out. Stop
  // used to kill it; when the pause path was added the kill moved, and a stop that leaves no timer
  // leaves the song playing for ever - which is exactly what it did.
  SetTimer(hwnd, kPlayTimer, kPlayTimerMs, nullptr);
  showStatus(akseq::loc::tr("status.stopped"));
  InvalidateRect(hwnd, nullptr, FALSE);
}

// Seek the playhead to a tick, honouring the snap mode. Seeks are expressed in ticks so they survive
// zoom and scroll, and so a snap lands on a musical position rather than a pixel.
void seekToTick(std::int32_t tick) {
  if (!g_app.loaded || g_app.player == nullptr) return;
  const std::int32_t last = static_cast<std::int32_t>(g_app.layout.lastTick);
  tick = std::clamp(tick, 0, std::max(last, 0));
  if (g_app.snapMode != SnapMode::Off) {
    std::int32_t step = 1;
    if (g_app.snapMode == SnapMode::Beat) {
      step = g_app.songLayout.firstTicksPerBeat > 0 ? g_app.songLayout.firstTicksPerBeat
                                                    : g_app.seq.ppqn;
    } else if (g_app.snapMode == SnapMode::Measure) {
      const int perBeat = g_app.songLayout.firstTicksPerBeat > 0 ? g_app.songLayout.firstTicksPerBeat
                                                                 : g_app.seq.ppqn;
      const int beats = g_app.songLayout.firstBeatsPerMeasure > 0
                            ? g_app.songLayout.firstBeatsPerMeasure
                            : 4;
      step = perBeat * beats;
    }
    if (step > 0) tick = (tick / step) * step;
  }
  g_app.player->seekToTick(tick);
  g_app.playTick = tick;
  InvalidateRect(nullptr, nullptr, FALSE);
}

// Cycle the time signature through the meters that actually occur in the FF7 set.
//
// A meter is two operand bytes in one 0xFD event, so this is a length-preserving edit that goes
// through exactly the same verified path as a note change: edit the model, re-encode, patch the
// song's own overlay, re-serialise. A chooser that offered arbitrary numbers could propose a meter
// the format cannot express; these are the ones the format demonstrably can.
// Commit the inline tempo entry.
//
// The edit is the same two operand bytes as the meter, so it goes through the same verified export
// path, and the Player is rebuilt so the change is audible immediately rather than at the next load.
void commitTempoEntry() {
  if (!g_app.editingTempo) return;
  const std::string text = g_app.tempoEntry;
  g_app.editingTempo = false;
  g_app.tempoEntry.clear();
  if (text.empty()) {
    showStatus(akseq::loc::tr("status.tempo.unchanged"));
    return;
  }
  double bpm = 0.0;
  try {
    bpm = std::stod(text);
  } catch (...) {
    showStatus(akseq::loc::tr("status.tempo.notnumber", {{"text", text}}));
    return;
  }
  auto change = akseq::edit::setTempo(g_app.seq, bpm);
  if (!change.ok()) {
    showStatus(akseq::loc::tr("status.tempo.refused", {{"detail", change.error.detail}}));
    return;
  }
  applyModelChange("tempo");
  char buffer[224];
  // Report the tempo ACHIEVED, not the one asked for. A period is a whole number, so the request is
  // quantised and on a slow song one step is a visible fraction of a BPM.
  std::snprintf(buffer, sizeof(buffer),
                "tempo %.2f -> %.2f BPM (period %u; asked for %.2f, quantised to what the format can "
                "express)",
                change.value.bpmBefore, change.value.bpmAfter, change.value.periodAfter,
                change.value.bpmRequested);
  showStatus(buffer);
}

void cycleMeter() {
  if (!g_app.loaded) return;
  int perBeat = 0, numerator = 0, denominator = 0;
  const bool has = akseq::edit::findTimeSignature(g_app.seq, &perBeat, &numerator, &denominator);
  const auto meters = akseq::edit::knownMeters();
  std::size_t index = 0;
  if (has) {
    for (std::size_t i = 0; i < meters.size(); ++i) {
      if (meters[i].first == numerator && meters[i].second == denominator) {
        index = (i + 1) % meters.size();
        break;
      }
    }
  }
  const auto target = meters[index];
  auto change = akseq::edit::setTimeSignature(g_app.seq, target.first, target.second);
  if (!change.ok()) {
    showStatus(akseq::loc::tr("status.meter.refused", {{"detail", change.error.detail}}));
    return;
  }
  applyModelChange("meter");
  char buffer[192];
  std::snprintf(buffer, sizeof(buffer), "meter %d/%d -> %d/%d   (ticksPerBeat %d -> %d)",
                change.value.numeratorBefore, change.value.denominatorBefore,
                change.value.numeratorAfter, change.value.denominatorAfter,
                change.value.ticksPerBeatBefore, change.value.ticksPerBeatAfter);
  showStatus(buffer);
}

void togglePlay(HWND hwnd) {
  if (!g_app.loaded || g_app.player == nullptr) return;
  const bool wasPlaying = g_app.playing;
  g_app.playing = !g_app.playing;
  // LONG ENOUGH FOR THE RELEASE TO FINISH - 1.4 seconds was SHORTER than the ADSR release on these banks,
  // so the tail was still sounding when the device was stopped, which is what the user heard as "abruptly
  // stopped". The window has to outlast the sound, not the other way round.
  constexpr double kRingOutSeconds = 3.0;
  if (g_app.playing) {
    startAudio();  // falls back to silent-but-real rendering when there is no device
    SetTimer(hwnd, kPlayTimer, kPlayTimerMs, nullptr);
    // RESUME returns to where the MUSIC stopped, not to where the reverb tail got to: the ring-out
    // advances the render, so the live position is inside the tail.
    if (!wasPlaying && g_app.ringingOut) {
      g_app.ringingOut = false;
      seekToTick(static_cast<std::int32_t>(g_app.pauseTick));
    }
  } else {
    // PAUSE RINGS OUT, like stop and for the same reason - the user asked for "stop OR pause". It does
    // NOT rewind, so the position is remembered and restored on resume.
    g_app.pauseTick = g_app.playTick;
    g_app.player->releaseAllVoices(kRingOutSeconds);
    g_app.ringingOut = true;
    g_app.ringOutRewinds = false;
    g_app.ringOutDoneAt = GetTickCount64() + static_cast<unsigned long long>(kRingOutSeconds * 1000.0);
    SetTimer(hwnd, kPlayTimer, kPlayTimerMs, nullptr);
  }
  InvalidateRect(hwnd, nullptr, FALSE);
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_CREATE: {
      g_app.window = hwnd;
      for (int t = 0; t < 64; ++t) {
        g_app.trackGain[t] = -1;  // the song decides
        g_app.trackPan[t] = -1;
      }
      g_app.list = CreateWindowExW(
          0, L"LISTBOX", L"",
          WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_CLIPSIBLINGS,
          12, 40, kSidebarWidth - 24, 600, hwnd, reinterpret_cast<HMENU>(1), nullptr, nullptr);
      // Subclass it: see listProc for why.
      if (g_app.list != nullptr && g_listOldProc == nullptr) {
        g_listOldProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(g_app.list, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&listProc)));
      }
      HFONT listFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                   DEFAULT_PITCH, uiFace());
      SendMessageW(g_app.list, WM_SETFONT, reinterpret_cast<WPARAM>(listFont), TRUE);

      // THE MML PANE'S OWN CONTROLS, created once and hidden until the tab needs them.
      //
      // A REAL SCROLLBAR RATHER THAN A DRAWN ONE. The pane can hold a few thousand lines for a full
      // song, so it needs a scrollbar a user can drag, page and click - and the native control gives
      // all three, plus the wheel contract, without a hit-test of my own that would drift from the
      // drawing.
      //
      // THERE IS NO EDIT CONTROL ANY MORE. The pane's editor is the pane: the same font, the same
      // characters, the same rectangles, with a red outline and a caret (see the note above
      // `mmlCellOfOffset`). A real EDIT control would change the layout the moment Edit was pressed,
      // which is exactly what the user objected to - and it measured at 40 ms per open at 65 KB, which
      // is a stall on a document this app generates rather than loads.
      g_app.mmlScroll = CreateWindowExW(
          0, L"SCROLLBAR", L"", WS_CHILD | SBS_VERT | WS_CLIPSIBLINGS, 0, 0, 16, 100, hwnd,
          reinterpret_cast<HMENU>(3), nullptr, nullptr);

      // One filler for all three tabs. This used to fill the list directly, which is how a tab switch
      // could leave the previous tab's rows on screen: two places writing one control.
      if (!g_app.songs.empty()) {
        // Reopen the song the user was last on. Only honoured when the folder also came from the
        // settings: an index means nothing against a different collection, and a command-line folder
        // is an instruction for this run.
        int start = 0;
        if (g_app.startupSong >= 0 && g_app.startupSong < static_cast<int>(g_app.songs.size())) {
          start = g_app.startupSong;
        }
        SendMessageW(g_app.list, LB_SETCURSEL, start, 0);
        loadSong(start);
      }
      // AFTER loadSong, not before: the instrument tab lists the BANK's articulations, and the bank is
      // parsed while loading the first song. Filling first left that tab with an empty list, which
      // looks like a broken tab rather than a lifecycle mistake.
      refreshSidebarList();
      // The list box is the only focusable child, so Windows gives it focus — which means the
      // transport shortcuts (space, arrows, home, PgUp/PgDn) went to the list and never reached the
      // window procedure. That read as "the shortcuts are broken". Focus belongs on the main window;
      // the list is driven by the mouse, and selection is handled in WM_COMMAND.
      SetFocus(hwnd);
      return 0;
    }

    case WM_SIZE: {
      layoutSidebar(hwnd);
      clampScroll(hwnd);
      return 0;
    }

    case WM_COMMAND: {
      if (LOWORD(wParam) == 1 && HIWORD(wParam) == LBN_SELCHANGE) {
        const int sel = static_cast<int>(SendMessageW(g_app.list, LB_GETCURSEL, 0, 0));
        loadSong(sel);
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      // Clicking the list gives it focus; hand it back so the transport shortcuts keep working.
      SetFocus(hwnd);
      return 0;
    }

    case WM_TIMER: {
#ifdef AKSEQ_HAS_AUDIO
      // THE KEYBOARD AUDITION ENDS HERE. The note has been played out (the device thread sets
      // `auditionDone` when it drains the slot) or the deadline the writer set has passed - the
      // deadline is the belt for the braces above, because a machine with no audio device never
      // renders, so the flag would never be set and this timer would poll for ever. `stop()` is
      // idempotent, like the song's, so it is asked unconditionally.
      if (wParam == kAuditionTimer) {
        if (g_app.auditionDone.load(std::memory_order_acquire) ||
            GetTickCount64() >= g_app.auditionStopAt) {
          if (g_app.auditionOutput != nullptr) g_app.auditionOutput->stop();
          KillTimer(hwnd, kAuditionTimer);
        }
        return 0;
      }
#endif
      // The ring-out finishes here, and only here: this is where the device is stopped and stop become
      // "rewound and silent". The timer is deliberately NOT killed when stop is pressed, because it is
      // what keeps the audio callback fed while the tail decays.
      if (wParam == kPlayTimer && g_app.ringingOut && g_app.player != nullptr) {
        // FINISH ON THE PLAYER'S OWN END, not only on the clock. The render is extended by the ring-out,
        // so finished() means the voices AND the reverb have both run out, which is the honest signal.
        // The clock stays as a safety net in case the device never renders again.
        if (g_app.player->finished() || GetTickCount64() >= g_app.ringOutDoneAt) {
          g_app.ringingOut = false;
          if (g_app.ringOutRewinds) {
            g_app.player->rewind();
            g_app.playTick = 0;
          }
          stopAudio();
          KillTimer(hwnd, kPlayTimer);
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
      }
      if (wParam == kPlayTimer && g_app.playing && g_app.player != nullptr) {
        // THE CHANNEL LIST FOLLOWS THE PATCH. A comparison per tick, and a rewrite only where a track's
        // sounding program (or its mute state) actually changed - so a song that changes instrument 1635
        // times costs a handful of listbox updates and a song that changes none costs a comparison.
        refreshChannelListIfStale();
        if (!g_app.audioRunning) {
          // No device: advance the real Player so the playhead follows the actual render instead of
          // an independent clock that would drift away from it. 16 ms of audio at 44.1 kHz.
          const std::size_t frames = kSampleRate / 60;
          if (g_app.scratch.size() < frames * 2) g_app.scratch.assign(frames * 2, 0);
          g_app.player->render(g_app.scratch.data(), frames);
        }
        if (g_app.player->finished()) g_app.player->rewind();
        g_app.playTick = static_cast<double>(g_app.player->tickAtFrame(
            g_app.player->positionFrames()));
        // Follow the playhead. `playTick` is in TICKS and `scrollX` is in PIXELS, so the two are
        // converted here rather than compared: the previous version compared a tick count against a
        // pixel scroll and assigned one from the other, which threw the view somewhere arbitrary the
        // moment playback started. Same family as the loop point that was a byte offset in a tick
        // variable - two numbers that both mean "a position" and do not mean the same units.
        {
          const int zoom = g_app.notationZoom > 0 ? g_app.notationZoom : 100;
          const double ttp =
              g_app.layout.lastTick > 0
                  ? static_cast<double>(g_app.layout.rollWidth) /
                        static_cast<double>(g_app.layout.lastTick)
                  : 0.0;
          const int margin = g_app.layout.marginLeft * zoom / 100;
          const int playPixels =
              static_cast<int>((g_app.layout.marginLeft + g_app.playTick * ttp) * zoom / 100) - margin;
          const int viewWidth = visibleRollWidth(hwnd);
          const int onScreen = playPixels - g_app.scrollX;
          if (onScreen < 0 || onScreen > viewWidth - 40) {
            g_app.scrollX = playPixels - viewWidth / 3;
            clampScroll(hwnd);
          }
        }
        // THE MML PANE'S SCROLLBAR IS THE ONLY THING THAT CHANGES ON A PLAYBACK TICK, and the whole
        // pane used to be invalidated for it. `invalidatePanes` covers the client right of the sidebar,
        // which on this tab is the entire document; the playhead highlight is a token, so that is what
        // is invalidated.
        //
        // THIS IS THE FIX FOR THE REPORTED FREEZE: the timer fires every 16 ms, so a full-pane
        // invalidation repainted a 1424x861 double-buffered bitmap sixty times a second - the tab strip,
        // the header, the transport and every visible row of text - which starves the UI thread while the
        // audio device thread keeps playing. That is exactly "everything freezes and nothing responds to
        // a mouse except in the header. Music still plays."
        if (g_app.sidebarTab == 3 && g_app.mmlHighlightRect.right > g_app.mmlHighlightRect.left) {
          RECT damage = g_app.mmlHighlightRect;
          InflateRect(&damage, 2, 2);
          InvalidateRect(hwnd, &damage, FALSE);
        } else {
          invalidatePanes(hwnd);
        }
      }
      return 0;
    }

    case WM_LBUTTONDOWN: {
      const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
      const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
      // ANY CLICK ENDS A FIELD'S CLAIM ON THE KEYBOARD.
      //
      // A text field owns the keyboard while it is open - that is what stops `[` transposing the song
      // behind a source note - but it used to own it until Enter or Escape arrived, and NOTHING ELSE
      // closed it. So after clicking into the instrument Name field and then clicking a track row, the
      // field stayed open and every later keystroke was swallowed by it: `S` (solo), `M` (mute) and
      // Space (play) did nothing at all, silently, with no status line. That is the "the control is
      // there but does nothing" failure this project keeps meeting, and it reads to a user exactly as
      // "solo does not work". Committing on any press is the same rule the tab strip already follows.
      if (g_app.editingOrigin) commitOriginEntry();
      if (g_app.instrumentField >= 0) commitInstrumentField();
      // The knob's field is dropped rather than committed: the drag already applied its value on
      // release, and leaving it selected across an unrelated click is what kept `S` dead. A press that
      // really is on a knob re-selects it a few lines below.
      if (g_app.adsrField >= 0 && !g_app.adsrDragging) {
        g_app.adsrField = -1;
        g_app.adsrTyping = false;
        g_app.adsrEntry.clear();
      }
      // THE SONG TAB'S OWN CONTROLS: the two editable fields, the driver drop-down and its Change
      // button. Tested before everything else on this tab because they are drawn over the pane, and -
      // like every other control in this app - from the rectangles the paint produced.
      if (g_app.sidebarTab == 0) {
        const auto inBox = [&](const RECT& r) {
          return r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
        };
        // A CLICK ANYWHERE ELSE CLOSES AN OPEN DROP-DOWN. A list that stayed open would swallow the
        // next click, which is the "control that does nothing" failure in a different costume.
        const bool wasOpen = g_app.driverMenuOpen >= 0;
        g_app.driverMenuOpen = -1;
        if (wasOpen) {
          for (int i = 0; i < g_app.driverItemCount; ++i) {
            if (!inBox(g_app.driverItemRect[i])) continue;
            const auto all = akseq::config::drivers();
            if (i >= static_cast<int>(all.size())) break;
            g_app.driverId = std::string(all[static_cast<std::size_t>(i)].id);
            showStatus(std::string(akseq::loc::tr("driver.label")) + ": " +
                       std::string(akseq::loc::tr(all[static_cast<std::size_t>(i)].title)));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        if (inBox(g_app.driverDownRect)) {
          g_app.driverMenuOpen = 0;
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        if (g_app.driverChangeRect.right > g_app.driverChangeRect.left &&
            inBox(g_app.driverChangeRect)) {
          // THE CHANGE BUTTON IS A PLACEHOLDER, and it says so. The user: "There will be a change
          // button which can attempt to migrate the current driver to another one. Put the change
          // button beside the drop down, however leave it as a place holder for now." A migration
          // rewrites a song for another driver's opcode set and no such rewrite exists, so the honest
          // answer is the sentence rather than a silent no-op.
          showStatus(akseq::loc::tr("driver.change.hint"));
          MessageBoxW(hwnd, toWide(akseq::loc::tr("driver.dialog.note")).c_str(),
                      toWide(akseq::loc::tr("driver.dialog.title")).c_str(),
                      MB_OK | MB_ICONINFORMATION);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        for (int i = 0; i < 2; ++i) {
          if (!inBox(g_app.songFieldRect[i])) continue;
          g_app.songField = i;
          g_app.songEntry = i == 0 ? g_app.songTitleEdit : g_app.songFileEdit;
          SetFocus(hwnd);
          showStatus("type a value, Enter applies it, Escape abandons it");
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
      }
      // THE MML PANE'S OWN BUTTONS. Tested before the panes for the same reason the effect rack is:
      // they are painted over the pane, so a click on one must not also fall through to whatever the
      // pane would have done with it. `Edit` turns the pane into the editor, `Apply` commits and
      // `Cancel` abandons; the rectangles come from the paint, so a click cannot land on a button that
      // was not drawn.
      //
      // AND IT CONSUMES ONLY WHAT IT IS SHOWING. This block used to end in an unconditional `return 0`,
      // which swallowed EVERY press on this tab - including a press on the transport ribbon, which sits
      // in the same client area above the pane. Measured against the geometry: the pane's top is
      // `kHeaderHeight + 24` = 94 while the ribbon occupies y 26..60 and its buttons start at
      // x = kSidebarWidth + 12, well inside the pane's x range - so Play, Stop, Undo, Redo and Export
      // did nothing at all while the MML tab was open, and neither did anything else in the header.
      // That is the reported symptom exactly: "the tabs and transport pane at the top and the export
      // buttons at the bottom stop responding".
      if (g_app.sidebarTab == 3) {
        const auto hits = [&](const RECT& r) {
          return r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
        };
        if (hits(g_app.mmlEditButton)) {
          enterMmlEdit();
          return 0;
        }
        if (hits(g_app.mmlApplyButton)) {
          // APPLY IS THE SAME VALIDATION THE EDITOR HAS BEEN RUNNING ALL ALONG. By the time this is
          // pressed the document either already describes the song or has been flagged invalid, so
          // this adopts what the user typed and closes the editor - and a document that is still
          // invalid refuses here, flashing the outline, rather than closing over a broken song.
          if (g_app.mmlEditError.empty()) {
            leaveMmlEdit();
          } else {
            mmlValidateInPlace();
          }
          return 0;
        }
        if (hits(g_app.mmlCancelButton)) {
          // CANCEL THROWS THE TEXT AWAY AND REBUILDS THE VIEW FROM THE MODEL. The document is a VIEW,
          // so "discard" means regenerating it - there is no second copy of the song to restore.
          g_app.mmlCaret = -1;
          g_app.mmlEditing = false;
          g_app.mmlEditError.clear();
          g_app.mmlInvalidAt = 0;
          invalidateMmlView();
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }

        // THE `#track N` HEADERS ARE CHANNEL CONTROLS. The user: "The #track headers can be treated
        // like channels, if a user left clicks it, it can mute and unmute it. If they middle-click it,
        // it solo's that track. If they right-click it, all tracks default back to unmuted." So the
        // header row is tested BEFORE the document behind it, which is the rule this app follows
        // everywhere a control is drawn over content.
        //
        // THE PRESS RECTANGLE IS THE WHOLE ROW. The paint records it from `mmlVisibleLeft` to `textRight`
        // - the gutter, the text and the blank space after it - so there is no column of the header that
        // looks like a control and is not one. A gap between the drawn row and the tested row is how a
        // press becomes a no-op, which is what the earlier rectangle produced.
        for (const auto& header : g_app.mmlTrackHeaders) {
          if (!hits(header.rect) || header.track < 0) continue;
          const auto bit = std::uint64_t{1} << static_cast<unsigned>(header.track);
          const bool muted = (g_app.mutedMask & bit) != 0;
          g_app.mutedMask = muted ? (g_app.mutedMask & ~bit) : (g_app.mutedMask | bit);
          // A MUTE IS A PLAYER SETTING, NOT AN EDIT. applyMute pushes it into the running Player so
          // the change is audible at once and the song is not restarted - the same rule the M/S keys
          // and the mixer buttons follow.
          applyMute();
          showStatus(akseq::loc::tr(muted ? "mml.track.unmuted" : "mml.track.muted",
                                    {{"track", std::to_string(header.track + 1)}}));
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        // A CLICK IN THE DOCUMENT SEEKS, but only when the pane is NOT being edited: while editing the
        // same gesture places the caret, which is what a click in a text view has to mean. It is
        // confined to the text grid the paint recorded, so a press in the pane's margins - or on the
        // status line, or on the outline - is not a seek either.
        //
        // The line and column come from the grid the PAINT recorded (`mmlTextRect`, `mmlCellWidth`,
        // `mmlLineHeight`), never from a second copy of the geometry here: this project has drawn one
        // rectangle and hit-tested another more than once, and a character cell is exactly the kind of
        // small offset that is invisible until a click lands on the wrong token.
        const bool inTextGrid =
            x >= g_app.mmlTextRect.left - 23 && x < g_app.mmlTextRect.right &&
            y >= g_app.mmlTextRect.top && y < g_app.mmlTextRect.bottom;
        const int column = g_app.mmlCellWidth > 0
                               ? (x - static_cast<int>(g_app.mmlTextRect.left)) / g_app.mmlCellWidth
                               : -1;
        const int row = g_app.mmlLineHeight > 0
                            ? (y - static_cast<int>(g_app.mmlTextRect.top)) / g_app.mmlLineHeight
                            : -1;
        const MmlView& mmlClicked = mmlView();
        if (inTextGrid && column >= 0 && row >= 0 && row < g_app.mmlVisibleRows) {
          const std::size_t line = static_cast<std::size_t>(row + g_app.mmlScrollLine);
          if (line < mmlClicked.lineStarts.size()) {
            const std::size_t begin = mmlClicked.lineStarts[line];
            const std::size_t end = line + 1 < mmlClicked.lineStarts.size()
                                        ? mmlClicked.lineStarts[line + 1]
                                        : mmlClicked.text.size();
            std::size_t offset = begin + static_cast<std::size_t>(column);
            if (offset >= end) offset = end > begin ? end - 1 : begin;
            if (g_app.mmlEditing) {
              g_app.mmlCaret = static_cast<int>(offset);
            } else {
              const std::int32_t tick = mmlTickAtOffset(mmlClicked, offset);
              if (tick >= 0) {
                seekToTick(tick);
                showStatus(akseq::loc::tr("mml.seek", {{"tick", std::to_string(tick)}}));
              } else {
                showStatus(akseq::loc::tr("mml.noseek"));
              }
            }
            InvalidateRect(hwnd, nullptr, FALSE);
          }
        }
        // EVERYTHING ELSE FALLS THROUGH. The pane covers the client area on this tab, so a press that
        // fell through to the arrangement or the roll would act on a song the user cannot see - the same
        // rule the effect rack and the reverb badge follow for being painted over the panes. But
        // falling through to the TAB STRIP and the TRANSPORT RIBBON is exactly right: they are drawn
        // above and below this pane, they are visible, and they are the controls the user was pressing.
        //
        // The one thing that must not fall through to the panes behind is a press inside the pane's own
        // rectangle, so that is what is consumed here and nothing more.
        RECT paneRect{};
        GetClientRect(hwnd, &paneRect);
        if (x >= kSidebarWidth && y >= kHeaderHeight && y < paneRect.bottom - kTransportHeight) {
          return 0;
        }
      }
      // THE RACK AND THE REVERB BADGE ARE TESTED FIRST. They are painted LAST, over the panes, so a click
      // on one of them must not also fall through to the note or the lane underneath it - the rule the
      // effect lanes themselves follow, for the same reason.
      {
        const auto inBox = [&](const RECT& r) {
          return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
        };
        for (int row = 0; row < g_app.rackRowCount; ++row) {
          if (!inBox(g_app.rackRowRect[row])) continue;
          rackActivateRow(row);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        if (g_app.reverbBadgeRect.right > g_app.reverbBadgeRect.left &&
            inBox(g_app.reverbBadgeRect)) {
          const int track = std::max(g_app.selectedTrack, 0);
          char buffer[256];
          std::snprintf(buffer, sizeof(buffer),
                        "reverb: %s  depth 0x%04X  the song's preset %u  wet %d%%  %s  (track %d)",
                        reverbOnOfTrack(track) ? "on" : "off", static_cast<unsigned>(reverbDepthOfTrack(track)),
                        static_cast<unsigned>(g_app.seq.reverbType), g_app.reverbWet,
                        g_app.reverbBypassed ? "BYPASSED by the header button" : "not bypassed",
                        track + 1);
          showStatus(buffer);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
      }
      // EFFECT LANES: a click expands one to show and edit its values, and a click on the open one closes
      // it again. This comes BEFORE everything else that lives in the notation pane, because the lanes
      // sit at the foot of it and a click there must not also drop a note - which it did, and the status
      // bar said "no note nearby" while the lane the user aimed at did nothing at all.
      if (!g_app.modModal.open) {
        // THE PRESS PATH USES THE BOUND THE PAINT USED - `effectLanePainted` - and not its own idea of how
        // many lanes there are. The two disagreed once and a lane that was NOT DRAWN could still be
        // clicked at the position it had before the pane shrank, or from another tab entirely.
        const int laneCount =
            std::min(g_app.effectLanePainted, static_cast<int>(g_app.effectLanes.size()));
        for (int li = 0; li < laneCount; ++li) {
          const RECT& laneBox = g_app.effectLaneRect[li];
          if (laneBox.right <= laneBox.left) continue;
          if (x >= laneBox.left && x <= laneBox.right && y >= laneBox.top && y <= laneBox.bottom) {
            // THE LABEL TOGGLES; THE BODY EDITS.
            //
            // Aiming at a 7-pixel handle was the first design and it was unusable: pressing anywhere a
            // few pixels away silently CLOSED the lane instead, so the gesture people would try first -
            // grab the line and pull it - did nothing at all. Now a press on the label opens or closes
            // the lane, and a press anywhere in the open body grabs the NEAREST value and drags it.
            if (x <= laneBox.left + 130) {
              g_app.expandedLane = g_app.expandedLane == li ? -1 : li;
              InvalidateRect(hwnd, nullptr, FALSE);
              return 0;
            }
            if (g_app.expandedLane == li && li < 8 && g_app.laneHandleCount[li] > 0) {
              // THE HANDLES ARE FROM THE LAST PAINT; THE POINTS ARE FROM NOW.
              //
              // The bound of this search is the LANE'S OWN POINT COUNT, not the number of handles left
              // over from a previous model. `laneHandleCount`/`laneHandleRect` are products of the paint,
              // and `effectLanes` is replaced by every length-changing edit and by every lane drag - so
              // between a rebuild and the next paint a handle can name a point that no longer exists,
              // and `points[best]` then reads past the end of a vector that may already have been freed.
              //
              // Measured, not reasoned: AddressSanitizer reported a heap-buffer-overflow READ of 4 bytes
              // at this line, located 4 bytes past an 80-byte `vector<EffectPoint>` region, and a
              // heap-use-after-free at this same line when the lane had been rebuilt shorter. `best` is
              // therefore bounded by the LIVE point count, and a lane with no points falls through to the
              // toggle below rather than grabbing a point that is not there.
              const int livePoints = static_cast<int>(
                  g_app.effectLanes[static_cast<std::size_t>(li)].points.size());
              const int handles = std::min(g_app.laneHandleCount[li], livePoints);
              // The nearest handle in x, which is what the user is pointing at.
              int best = -1;
              int bestDistance = 1 << 30;
              for (int pi = 0; pi < handles; ++pi) {
                const RECT& handleBox = g_app.laneHandleRect[li][pi];
                const int centre = (handleBox.left + handleBox.right) / 2;
                const int distance = std::abs(centre - x);
                if (distance < bestDistance) {
                  bestDistance = distance;
                  best = pi;
                }
              }
              if (best >= 0) {
                g_app.laneDragLane = li;
                g_app.laneDragPoint = best;
                g_app.laneDragStartY = y;
                g_app.laneDragStartValue =
                    g_app.effectLanes[static_cast<std::size_t>(li)]
                        .points[static_cast<std::size_t>(best)]
                        .value;
                SetCapture(hwnd);
                return 0;
              }
            }
            g_app.expandedLane = g_app.expandedLane == li ? -1 : li;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
        }
      }

      // The sidebar's tabs and the origin field come first, and are guarded on the modal - which owns
      // the mouse while it is open, so a click that belongs to the panel never also changes a tab.
      if (!g_app.modModal.open) {
        const auto inside = [&](const RECT& r) {
          return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
        };
        for (int i = 0; i < kSidebarTabCount; ++i) {
          if (!inside(g_app.tabRect[i])) continue;
          if (g_app.sidebarTab != i) {
            // Commit rather than discard: switching tabs with text in the origin field must not throw
            // it away, and it is written to disk as it is committed.
            if (g_app.editingOrigin) commitOriginEntry();
            if (g_app.instrumentField >= 0) commitInstrumentField();
            g_app.sidebarTab = i;
            g_app.editingOrigin = false;
            // A different tab shows a different collection, so the model has to resolve the panel's sample
            // again before the waveform is decoded - otherwise the Instruments tab shows the sample the
            // Samples tab was on, which is a number about the other list.
            g_app.panelSample = (i == 4)
                                    ? g_app.sampleSelected
                                    : (i == 1 ? firstSampleOfProgram(g_app.instrumentProgram) : -1);
            if ((i == 1 || i == 4) && g_app.waveFor != g_app.panelSample) buildWaveform();
            refreshSidebarList();
            layoutSidebar(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          return 0;
        }
        if (g_app.sidebarTab == 1) {
          // THE INSTRUMENT'S OWN FIELDS: name, source, GM patch, and the kind flag. Tested before the
          // sample fields below, because they are drawn above them.
          for (int i = 0; i < 3; ++i) {
            if (!inside(g_app.instrumentFieldRect[i])) continue;
            const akseq::config::Instrument* instrument =
                g_app.instruments.instrumentForProgram(g_app.instrumentProgram);
            if (instrument == nullptr) return 0;
            g_app.instrumentField = i;
            g_app.instrumentEntry = i == 0   ? instrument->name
                                    : i == 1 ? instrument->source
                                             : (instrument->generalMidiPatch >= 0
                                                    ? std::to_string(instrument->generalMidiPatch)
                                                    : std::string());
            SetFocus(hwnd);
            showStatus(akseq::loc::tr("instrument.field.hint"));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
          if (g_app.instrumentKindRect.right > g_app.instrumentKindRect.left &&
              inside(g_app.instrumentKindRect)) {
            // THE USER'S LABEL, and only the user's label. The derived evidence is not consulted and the
            // sequence's runtime 0xEC state is not touched: docs/12 7.2 - where the label and the evidence
            // disagree the LABEL WINS, and the disagreement is shown rather than resolved.
            if (g_app.instrumentProgram >= 0 &&
                g_app.instrumentProgram < static_cast<int>(g_app.instruments.instruments.size())) {
              auto& instrument =
                  g_app.instruments.instruments[static_cast<std::size_t>(g_app.instrumentProgram)];
              instrument.kind = instrument.kind == akseq::config::InstrumentKind::Drum
                                    ? akseq::config::InstrumentKind::Melodic
                                    : akseq::config::InstrumentKind::Drum;
              saveInstrumentModel();
              showStatus(akseq::loc::tr(instrument.kind == akseq::config::InstrumentKind::Drum
                                            ? "instrument.kind.set.drum"
                                            : "instrument.kind.set.melodic"));
              refreshSidebarList();
              InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
          }
        }
        if (g_app.sidebarTab == 1 || g_app.sidebarTab == 4) {
          // THE WAVEFORM'S ZOOM CONTROLS. Tested before the envelope fields, because they are drawn on top
          // of the waveform and the click must land on what it looks like it lands on.
          const auto inBox = [&](const RECT& r) {
            return r.right > r.left && x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
          };
          const int total = static_cast<int>(g_app.waveSamples.size());
          if (inBox(g_app.waveFitRect)) {
            g_app.waveZoom = 0;
            g_app.waveFirst = 0;
            showStatus(akseq::loc::tr("instrument.zoom.fitted"));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
          if (inBox(g_app.waveZoomInRect) || inBox(g_app.waveZoomOutRect)) {
            const int base = g_app.waveZoom > 0 ? g_app.waveZoom : 100;
            g_app.waveZoom = std::clamp(base + (inBox(g_app.waveZoomInRect) ? 50 : -50), 0, 4000);
            if (g_app.waveZoom == 0) g_app.waveFirst = 0;
            char buffer[128];
            std::snprintf(buffer, sizeof(buffer), "%s %d%% (%d %s)", akseq::loc::tr("instrument.zoom").c_str(),
                          g_app.waveZoom, total, akseq::loc::tr("instrument.samples.count").c_str());
            showStatus(g_app.waveZoom == 0 ? akseq::loc::tr("instrument.zoom.fitted") : buffer);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
          // THE ENVELOPE FIELDS. Tested before the origin field, because they are drawn above it and the
          // click must land on what it looks like it lands on.
          for (int i = 0; i < 4; ++i) {
            if (!inside(g_app.adsrFieldRect[i])) continue;
            const int fieldIndex = kAdsrShown[i];
            // Commit rather than discard: an origin note typed and then abandoned by clicking a knob must
            // not be thrown away - the same rule the tab switch follows.
            if (g_app.editingOrigin) commitOriginEntry();
            if (g_app.instrumentField >= 0) commitInstrumentField();
            g_app.adsrField = fieldIndex;
            g_app.adsrDragStartY = y;
            g_app.adsrDragStartValue =
                (g_app.bank && g_app.panelSample >= 0 &&
                 g_app.panelSample < static_cast<int>(g_app.bank->articulationCount()))
                    ? g_app.bank->articulations[static_cast<std::size_t>(g_app.panelSample)]
                          .adsrFields[static_cast<std::size_t>(fieldIndex)]
                    : 0;
            g_app.adsrDragValue = g_app.adsrDragStartValue;
            g_app.adsrDragging = true;
            g_app.adsrTyping = false;
            g_app.adsrEntry.clear();
            SetCapture(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
        }
        if ((g_app.sidebarTab == 1 || g_app.sidebarTab == 4) && g_app.originRect.right > 0 &&
            inside(g_app.originRect)) {
          g_app.adsrField = -1;  // the origin field takes the keyboard, so the knob must let it go
          g_app.adsrTyping = false;
          g_app.adsrEntry.clear();
          g_app.editingOrigin = true;
          g_app.originEntry = g_app.origins.find(g_app.panelSample);
          SetFocus(hwnd);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        // THE SAMPLE'S OWN FIELDS - its name, its source and its GM patch. Separate rectangles and a
        // separate editing state from the instrument's, because they write different objects; the user's
        // requirement is that the two names are independent, and one editor for both would be exactly the
        // conflation docs/12 exists to undo.
        if (g_app.sidebarTab == 1 || g_app.sidebarTab == 4) {
          for (int i = 0; i < 3; ++i) {
            if (g_app.instruments.empty()) break;
            if (!inside(g_app.sampleFieldRect[i])) continue;
            const int id = g_app.panelSample;
            const akseq::config::Sample* sample = g_app.instruments.sampleById(id);
            if (sample == nullptr) return 0;
            if (g_app.adsrField >= 0) {  // the knob gives the keyboard up, as it does for the origin field
              g_app.adsrField = -1;
              g_app.adsrTyping = false;
              g_app.adsrEntry.clear();
            }
            g_app.sampleField = i;
            g_app.sampleEntry = i == 0   ? sample->name
                                : i == 1 ? sample->source
                                         : (sample->generalMidiPatch >= 0
                                                ? std::to_string(sample->generalMidiPatch)
                                                : std::string());
            SetFocus(hwnd);
            showStatus(akseq::loc::tr("instrument.samplefield.hint"));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
        }
        // THE SAMPLE LIST INSIDE THE SAMPLE VIEW. It sets the SAME selection the sidebar's list does,
        // because there is one selected sample in this application and two lists that show it - a second
        // selection would let the waveform, the fields and the keyboard describe three different samples.
        if ((g_app.sidebarTab == 1 || g_app.sidebarTab == 4) && g_app.sampleListRows > 0 &&
            g_app.sampleListRowHeight > 0 &&
            x >= g_app.sampleListRect.left && x < g_app.sampleListRect.right &&
            y >= g_app.sampleListRect.top && y < g_app.sampleListRect.bottom) {
          const int row = (y - static_cast<int>(g_app.sampleListRect.top)) / g_app.sampleListRowHeight;
          const int id = g_app.sampleListFirst + row;
          const int total = g_app.instruments.empty()
                                ? static_cast<int>(g_app.bank ? g_app.bank->articulationCount() : 0)
                                : static_cast<int>(g_app.instruments.samples.size());
          if (id >= 0 && id < total) {
            g_app.sampleSelected = id;
            g_app.panelSample = id;
            buildWaveform();
            // The sidebar's list follows, so the two lists cannot show different selections.
            if (g_app.list != nullptr && g_app.sidebarTab == 4) {
              SendMessageW(g_app.list, LB_SETCURSEL, id, 0);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
        }
        // THE KEYBOARD: a click on a key PLAYS it - "we should have a piano here that can show the samples
        // assigned (and play when someone clicks them)". The key is found from the rectangle the paint
        //
        // THE HEIGHT OF THE CLICK IS THE VELOCITY: "velocity can be triggered depending on height of key
        // pressed (higher = lighter velocity)" (user). The mapping is the key row's own geometry, which
        // the paint recorded in `pianoVelocityTop`/`pianoVelocitySpan`, so it cannot disagree with where
        // the keys are drawn.
        if ((g_app.sidebarTab == 1 || g_app.sidebarTab == 4) && g_app.pianoKeyCount > 0) {
          for (int i = 0; i < g_app.pianoKeyCount; ++i) {
            const RECT& box = g_app.pianoKeyRect[i];
            if (box.right <= box.left) continue;
            if (x < box.left || x > box.right || y < box.top || y > box.bottom) continue;
            const int span = std::max(g_app.pianoVelocitySpan, 1);
            const double where = std::clamp(
                static_cast<double>(y - g_app.pianoVelocityTop) / static_cast<double>(span), 0.0, 1.0);
            // 127 at the very top, 1 at the bottom, and never 0 - a velocity of 0 is not a quiet note in
            // this model, it is a note that does not sound.
            const int velocity =
                static_cast<int>(std::lround(127.0 - where * 126.0));
            auditionPianoKey(g_app.instrumentProgram, kPianoFirstKey + i, velocity);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
        }
      }
      // THE MODAL OWNS THE MOUSE WHILE IT IS OPEN. That is what makes it modal: without consuming
      // every click here, pressing a button would also select a track or move the playhead behind the
      // panel, and the modal would be a picture rather than a dialogue.
      if (g_app.modModal.open) {
        auto& m = g_app.modModal;
        auto inside = [&](const RECT& r) {
          return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
        };
        if (inside(m.close) || !inside(m.panel)) {
          m.open = false;
        } else if (m.span < g_app.modulation.size()) {
          const auto& span = g_app.modulation[m.span];
          // A step per setting, small enough to be usable and large enough to hear. The delay is in
          // ticks, the depth is a byte whose top bit selects the range, and the shape wraps over the
          // driver's sixteen forms.
          int delay = span.delay;
          int rate = span.rate;
          int shape = span.shape;
          int depth = span.depth;
          bool changed = false;
          for (int i = 0; i < AppState::ModModal::kSettings; ++i) {
            const int step = inside(m.plus[i]) ? 1 : (inside(m.minus[i]) ? -1 : 0);
            if (step == 0) continue;
            changed = true;
            switch (i) {
              case 0: delay = std::clamp(delay + step * 8, 0, 255); break;
              case 1: rate = std::clamp(rate + step, 0, 255); break;
              case 2: shape = (shape + step + 16) % 16; break;
              case 3: depth = std::clamp(depth + step, 0, 255); break;
              default: break;
            }
          }
          if (changed) {
            if (akseq::edit::setModulation(g_app.seq, span, delay, rate, shape, depth)) {
              // Through applyModelChange, so this edit joins the undo stack and the badges follow it
              // exactly like every other edit. Not a length-changing edit: the operands are inline, so
              // no byte moves.
              applyModelChange("modulation");
              // The spans were recomputed, so the modal must point at the same one by position rather
              // than keep an index that may now mean a different span.
              const auto after = akseq::edit::modulationSpans(g_app.seq);
              for (std::size_t i = 0; i < after.size(); ++i) {
                if (after[i].track == span.track && after[i].startTick == span.startTick &&
                    after[i].isTremolo == span.isTremolo) {
                  g_app.modModal.span = i;
                  break;
                }
              }
              showStatus("modulation changed");
            } else {
              showStatus("this modulation cannot be changed here");
            }
          }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      const Panes panes = paneRects(hwnd);
      auto hit = [&](const RECT& r) {
        return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
      };
      if (hit(g_app.wavRect)) {
        exportWav();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (hit(g_app.exportMidSf2Rect)) {
        exportMidSf2(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (hit(g_app.importMidRect)) {
        importMidi(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (hit(g_app.exportRect)) {
        // No guard here on purpose: exportEdited() already refuses when the song is unedited and says
        // so with status.export.nothing. Adding a second copy of that condition in the handler would
        // be two places to keep in step, which is the mistake this round was hunting for, not a fix
        // for it.
        exportEdited();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (hit(g_app.undoRect)) {
        undoEdit();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (hit(g_app.redoRect)) {
        redoEdit();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // The zoom buttons live in the panes' own ruler strips, so they are tested before the pane
      // content. Each pane zooms itself: the arrangement's summaries get wider, the notation's notes
      // get wider, and neither should move because the other changed.
      if (hit(g_app.arrZoomIn) || hit(g_app.arrZoomOut) || hit(g_app.notaZoomIn) ||
          hit(g_app.notaZoomOut)) {
        const int step = (hit(g_app.arrZoomIn) || hit(g_app.notaZoomIn)) ? 10 : -10;
        if (hit(g_app.arrZoomIn) || hit(g_app.arrZoomOut)) {
          g_app.arrangementZoom = std::clamp(g_app.arrangementZoom + step, 25, 800);
          showStatus(akseq::loc::tr("status.zoom.arrangement",
                                    {{"percent", std::to_string(g_app.arrangementZoom)}}));
        } else {
          // 0 means "fit to the pane", which is a real state rather than a zoom level, so the first
          // click starts from 100 rather than from zero.
          const int from = g_app.notationZoom > 0 ? g_app.notationZoom : 100;
          g_app.notationZoom = std::clamp(from + step, 25, 800);
          showStatus(akseq::loc::tr("status.zoom.notation",
                                    {{"percent", std::to_string(g_app.notationZoom)}}));
        }
        clampScroll(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // The ARRANGEMENT pane's own ruler seeks too, not just the notation pane's.
      //
      // Both rulers are drawn with measure numbers, both sit directly under the transport, and the
      // help used to say only "click the ruler to seek" - so the arrangement one was the more obvious
      // target and did nothing. This is tested AFTER the zoom buttons, which are drawn on the same
      // strip, so a click on a button still zooms.
      {
        const RECT arr = g_app.arrangementPane;
        RECT arrSeekRuler{arr.left, arr.top, arr.right, arr.top + kArrangementRulerHeight};
        if (g_app.loaded && hit(arrSeekRuler)) {
          g_app.draggingPlayhead = true;
          g_app.playheadDragIsNotation = false;
          SetCapture(hwnd);
          seekToTick(tickAtArrangementX(x));
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
      }
      // Scrollbars sit ON TOP of their panes, so they are tested before the pane content.
      {
        const int zoom = g_app.notationZoom > 0 ? g_app.notationZoom : 100;
        if (hit(g_app.arrangementScrollBar)) {
          g_app.scrollDragTarget = 1;
          g_app.arrangementScrollY =
              scrollFromPointer(y, g_app.arrangementScrollBar.top,
                                static_cast<int>(g_app.arrangementScrollBar.bottom -
                                                 g_app.arrangementScrollBar.top),
                                std::max(static_cast<int>(g_app.arrangementPane.bottom -
                                                          g_app.arrangementPane.top -
                                                          kArrangementRulerHeight),
                                         1),
                                std::max(g_app.songLayout.height - g_app.songLayout.rulerHeight, 1));
          SetCapture(hwnd);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        if (hit(g_app.notationScrollBar)) {
          g_app.scrollDragTarget = 2;
          g_app.scrollY = scrollFromPointer(
              y, g_app.notationScrollBar.top,
              static_cast<int>(g_app.notationScrollBar.bottom - g_app.notationScrollBar.top),
              std::max(static_cast<int>(g_app.notationPane.bottom - g_app.notationPane.top -
                                        kNotationRulerHeight - kScrollBarThickness),
                       1),
              std::max(g_app.layout.rollHeight, 1));
          SetCapture(hwnd);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        if (hit(g_app.notationHScrollBar)) {
          g_app.scrollDragTarget = 3;
          g_app.scrollX = scrollFromPointer(
              x, g_app.notationHScrollBar.left,
              static_cast<int>(g_app.notationHScrollBar.right - g_app.notationHScrollBar.left),
              std::max(visibleRollWidth(hwnd), 1), std::max(g_app.layout.rollWidth * zoom / 100, 1));
          SetCapture(hwnd);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
      }
      // The divider drags.
      // Transport ribbon: play/pause and stop.
      if (hit(g_app.playRect)) {
        togglePlay(hwnd);
        return 0;
      }
      if (hit(g_app.stopRect)) {
        stopTransport(hwnd);
        return 0;
      }
      if (hit(g_app.folderRect)) {
        chooseFolder(hwnd);
        return 0;
      }
      if (hit(g_app.newSongRect)) {
        onNewSong(hwnd);
        return 0;
      }
      if (hit(g_app.bpmRect)) {
        g_app.editingTempo = true;
        // START EMPTY. Pre-filling with the current tempo made typing APPEND to it: clicking the
        // readout at 81.49 and typing 144 produced 81.49144, which then committed silently. The
        // prompt says "type a tempo in BPM", so typing has to replace rather than extend. The current
        // value is still reported, but in the prompt where it is information rather than content.
        g_app.tempoEntry.clear();
        char current[32];
        std::snprintf(current, sizeof(current), "%.2f",
                      g_app.player ? g_app.player->bpmAtTick(0) : 120.0);
        showStatus(akseq::loc::tr("status.tempo.prompt", {{"current", current}}));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (hit(g_app.meterRect)) {
        cycleMeter();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (g_app.reverbRect.right > g_app.reverbRect.left && hit(g_app.reverbRect)) {
        g_app.reverbBypassed = !g_app.reverbBypassed;
        applyReverbBypass();
        showStatus(g_app.reverbBypassed ? akseq::loc::tr("status.reverb.off")
                                        : akseq::loc::tr("status.reverb.on"));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // The notation pane's seek ruler: click or drag to move the playhead. Snapping is applied by
      // seekToTick, so there is one place it can be forgotten and it is not here.
      {
        RECT seekRuler{g_app.notationPane.left, g_app.notationPane.top,
                       g_app.notationPane.right, g_app.notationPane.top + kNotationRulerHeight};
        if (g_app.loaded && hit(seekRuler)) {
          g_app.draggingPlayhead = true;
          g_app.playheadDragIsNotation = true;
          SetCapture(hwnd);
          seekToTick(tickAtNotationX(x));
          return 0;
        }
      }
      if (hit(panes.divider)) {
        g_app.draggingDivider = true;
        SetCapture(hwnd);
        return 0;
      }
      // The mixer bars sit inside the arrangement pane, beside the channel numbers, so they are
      // tested before the row selection. Clicking along a bar sets the value at that point, which is
      // enough for a control this size and needs no drag state to get stuck.
      if (g_app.loaded && hit(g_app.arrangementPane)) {
        for (std::size_t t = 0; t < g_app.songLayout.rows.size() && t < 64; ++t) {
          const std::size_t track = g_app.songLayout.rows[t].track;
          if (track >= 64) continue;
          const RECT g = g_app.trackGainRect[track];
          const RECT p = g_app.trackPanRect[track];
          if (g.right > g.left && hit(g)) {
            const int span = static_cast<int>(g.right - g.left);
            g_app.trackGain[track] = std::clamp((x - static_cast<int>(g.left)) * 127 / span, 0, 127);
            applyMixer();
            showStatus(akseq::loc::tr("status.mix.gain",
                                      {{"track", std::to_string(track)},
                                       {"value", std::to_string(g_app.trackGain[track])}}));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
          if (p.right > p.left && hit(p)) {
            const int span = static_cast<int>(p.right - p.left);
            g_app.trackPan[track] = std::clamp((x - static_cast<int>(p.left)) * 127 / span, 0, 127);
            applyMixer();
            showStatus(akseq::loc::tr("status.mix.pan",
                                      {{"track", std::to_string(track)},
                                       {"value", std::to_string(g_app.trackPan[track])}}));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
        }
      }
      // Upper pane: clicking a region selects that region. Shift adds it to the selection, which is
      // what makes the lower pane draw several channels at once.
      if (g_app.loaded && hit(g_app.arrangementPane)) {
        // A modulation badge takes the click before the row does, so pressing one describes the
        // modulator instead of also moving the region selection out from under it. The rectangles are
        // the ones the drawing code recorded, so a badge that is not on screen cannot be clicked.
        bool consumedByBadge = false;
        for (const auto& badge : g_app.modulationBadges) {
          if (x < badge.rect.left || x > badge.rect.right || y < badge.rect.top ||
              y > badge.rect.bottom) {
            continue;
          }
          const auto& span = g_app.modulation[badge.span];
          char buffer[240];
          std::snprintf(buffer, sizeof(buffer),
                        "%s on track %u at tick %d: %s  delay %d  rate %d  shape %d  depth %d%s",
                        span.isTremolo ? "Tremolo" : "Vibrato",
                        static_cast<unsigned>(span.track) + 1, span.startTick,
                        badge.isEnd ? "switched off here" : "starts here", span.delay, span.rate,
                        span.shape, span.depth,
                        span.depth == 0 ? "  (no depth: modulates nothing)" : "");
          showStatus(buffer);
          // And open the modal, which is what the user asked a badge to do: the status line is a
          // one-line summary, the modal is the picture and the editable settings.
          g_app.modModal.open = true;
          g_app.modModal.span = badge.span;
          consumedByBadge = true;
          break;
        }
        if (consumedByBadge) {
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        for (const auto& regionHit : g_app.loopRegionHits) {
          if (x < regionHit.rect.left || x > regionHit.rect.right || y < regionHit.rect.top ||
              y > regionHit.rect.bottom) {
            continue;
          }
          if (regionHit.index >= g_app.loopRegions.size()) continue;
          const auto& region = g_app.loopRegions[regionHit.index];
          static const int kSteps[] = {2, 3, 4, 6, 8, 16, 32, 64, 256};
          constexpr int kStepCount = static_cast<int>(sizeof(kSteps) / sizeof(kSteps[0]));
          const int step = (GetKeyState(VK_SHIFT) & 0x8000) != 0 ? -1 : 1;
          int at = 0;
          for (int i = 0; i < kStepCount; ++i) {
            if (kSteps[i] == region.count) { at = i; break; }
          }
          const int next = kSteps[(at + step + kStepCount) % kStepCount];
          if (setLoopCountOnModel(region, next)) {
            char buffer[192];
            std::snprintf(buffer, sizeof(buffer), "loop track %u ticks %d..%d: repeat x%d (was x%d)",
                          static_cast<unsigned>(region.track) + 1, region.startTick, region.endTick,
                          next, region.count);
            showStatus(buffer);
          }
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        const int index = arrangementRowAt(y);
        if (index >= 0) {
          const std::size_t track =
              g_app.songLayout.rows[static_cast<std::size_t>(index)].track;
          // MUTE AND SOLO, before the row selection: a press on either button is a press on the
          // BUTTON, not a new selection. The rectangles are the ones the paint filled in, so the thing
          // clicked and the thing drawn are one number.
          const int trackIndex = static_cast<int>(track);
          if (trackIndex >= 0 && trackIndex < 64) {
            // `inside` belongs to the modal-check block above and is out of scope here, so the test is
            // written against the click coordinates this handler already parsed.
            const auto inBox = [&](const RECT& r) {
              return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
            };
            if (inBox(g_app.trackMuteRect[trackIndex])) {
              g_app.mutedMask ^= (std::uint64_t{1} << trackIndex);
              applyMute();
              const bool nowMuted = (g_app.mutedMask & (std::uint64_t{1} << trackIndex)) != 0;
              showStatus(akseq::loc::tr(nowMuted ? "status.track.muted" : "status.track.unmuted",
                                        {{"track", std::to_string(trackIndex + 1)}}));
              InvalidateRect(hwnd, nullptr, FALSE);
              return 0;
            }
            if (inBox(g_app.trackSoloRect[trackIndex])) {
              // A TOGGLE IN A SET, not a radio button. The user: "please also allow multiple tracks to
              // be solo'd on both the MML tab and the sequencer tab" - so this ADDS or REMOVES one track
              // and leaves the others alone, where the old single-field version had to clear them.
              g_app.soloMask ^= (std::uint64_t{1} << trackIndex);
              applyMute();
              const bool nowSoloed = isTrackSoloed(trackIndex);
              showStatus(akseq::loc::tr(nowSoloed ? "status.track.solo" : "status.track.solo.off",
                                        {{"track", std::to_string(trackIndex + 1)}}));
              InvalidateRect(hwnd, nullptr, FALSE);
              return 0;
            }
          }
          const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
          if (!shift) std::fill(g_app.rowSelected.begin(), g_app.rowSelected.end(), false);
          g_app.rowSelected[track] = shift ? !g_app.rowSelected[track] : true;
          g_app.selectedTrack = static_cast<int>(track);
          g_app.selectedEvent = 0;
          char buffer[160];
          std::snprintf(buffer, sizeof(buffer), "channel %zu%s  -  %zu channel(s) shown",
                        track + 1, shift ? " toggled" : " selected", selectedTrackCount());
          showStatus(buffer);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        SetFocus(hwnd);
        return 0;
      }
      // Lower pane: pick a note in the selected region(s).
      if (g_app.loaded && hit(g_app.notationPane)) {
        // The right edge resizes, and grabbing it selects the note; otherwise the press picks a note
        // and arms a pitch drag. The edge is tested first because it is the narrower target.
        if (!startNoteResize(x, y)) {
          pickNote(x, y);
          startNoteDrag(y);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      SetFocus(hwnd);
      return 0;
    }

    case WM_MOUSEMOVE:
      // AN ENVELOPE FIELD BEING DRAGGED. Handled first, and while the mouse is captured, so a drag that
      // wanders off the field keeps editing rather than silently stopping - the same discipline the
      // effect-lane drag follows.
      if (g_app.adsrDragging && g_app.adsrField >= 0) {
        const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
        // Half a unit per pixel: the largest field is 127 wide and the panel is ~40 pixels tall, so a
        // whole-pixel step would make the top of the range unreachable and the bottom unaimable.
        const int step = (g_app.adsrDragStartY - y) / 2;
        const int maxValue = kAdsrFields[g_app.adsrField].maxValue;
        const int value = std::clamp(g_app.adsrDragStartValue + step, 0, maxValue);
        if (value != g_app.adsrDragValue) {
          g_app.adsrDragValue = value;
          // THE GRAPH FOLLOWS THE KNOB, not just the committed value: the drag shows the envelope the
          // field WOULD produce, so the picture and the number move together. Nothing is written to the
          // bank here - that still happens once, on release.
          if (g_app.bank && g_app.panelSample >= 0 &&
              g_app.panelSample < static_cast<int>(g_app.bank->articulationCount())) {
            const auto& art =
                g_app.bank->articulations[static_cast<std::size_t>(g_app.panelSample)];
            std::array<std::uint8_t, 8> draft = art.adsrFields;
            draft[static_cast<std::size_t>(g_app.adsrField)] = static_cast<std::uint8_t>(value);
            buildEnvelopeCurveFor(draft);
          }
          char text[96];
          std::snprintf(text, sizeof(text), "%s = %d (of %d) - release to apply",
                        kAdsrFields[g_app.adsrField].label, value, maxValue);
          showStatus(text);
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
      }
      // A LANE VALUE BEING DRAGGED. Also handled while the mouse is captured, so a drag that wanders out
      // of the band keeps editing rather than silently stopping.
      if (g_app.laneDragLane >= 0 && g_app.laneDragLane < 8) {
        const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
        const int li = g_app.laneDragLane;
        const int plotTop = g_app.lanePlotTop[li];
        const int plotBottom = g_app.lanePlotBottom[li];
        const double peak = g_app.laneValuePeak[li] > 0 ? g_app.laneValuePeak[li] : 127.0;
        const double span = std::max(plotBottom - 2 - plotTop, 1);
        const double level =
            std::clamp(static_cast<double>(plotBottom - 2 - y) / span, 0.0, 1.0);
        const int value = static_cast<int>(level * peak + 0.5);
        if (li < static_cast<int>(g_app.effectLanes.size()) &&
            g_app.laneDragPoint <
                static_cast<int>(g_app.effectLanes[static_cast<std::size_t>(li)].points.size())) {
          const auto& point = g_app.effectLanes[static_cast<std::size_t>(li)]
                                  .points[static_cast<std::size_t>(g_app.laneDragPoint)];
          // The LANE's kind goes with the point, because a velocity point writes to the extension's side
          // table rather than to an operand - and the two must not be confused, or a drag in the velocity
          // lane would try to write a byte that does not exist.
          const auto laneKind = g_app.effectLanes[static_cast<std::size_t>(li)].kind;
          if (writeEffectPointValue(std::max(g_app.selectedTrack, 0), laneKind, point, value)) {
            refreshEffectLanes();
            char text[96];
            std::snprintf(text, sizeof(text), "%s = %d",
                          akseq::edit::effectKindName(laneKind), value);
            showStatus(text);
          }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (g_app.resizingNote) {
        // The dragged edge IS a tick position, so the new length is where the pointer is - clamped to
        // the lengths this NOTE can actually take, asked of the core rather than re-derived here.
        //
        // The eleven table values are DELTAS and the sounding length is the delta plus the note's own
        // adjustment, so they are not the same set. Clamping to the raw table asked for 192 when only
        // 190 exists, and the core refused every drag past the maximum - correctly, because it will
        // not silently write a length nobody asked for.
        const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
        const int wanted = tickAtNotationX(x) - g_app.resizeStartTick;
        int ticks = g_app.resizeTicks;
        if (g_app.resizeTrack >= 0 && g_app.resizeEvent >= 0) {
          const auto allowed = akseq::edit::achievableDurations(
              g_app.seq, static_cast<std::size_t>(g_app.resizeTrack),
              static_cast<std::size_t>(g_app.resizeEvent));
          if (!allowed.empty()) {
            ticks = allowed.front();
            for (const int candidate : allowed) {
              if (std::abs(candidate - wanted) < std::abs(ticks - wanted)) ticks = candidate;
            }
          }
        }
        if (ticks != g_app.resizeTicks) {
          g_app.resizeTicks = ticks;
          char buffer[160];
          std::snprintf(buffer, sizeof(buffer), "length -> %d ticks", ticks);
          showStatus(buffer);
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
      }
      if (g_app.draggingNote) {
        // One row is one key, which is what the roll's row height IS. Negative because screen y grows
        // downward and pitch grows upward.
        const int rowHeight = std::max(g_app.layout.rowHeight, 1);
        const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
        const int semitones = (g_app.dragStartY - y) / rowHeight;
        if (semitones != g_app.dragSemitones) {
          g_app.dragSemitones = semitones;
          char buffer[160];
          std::snprintf(buffer, sizeof(buffer), "key %d -> %d", g_app.dragStartKey,
                        g_app.dragStartKey + semitones);
          showStatus(buffer);
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
      }
      if (g_app.scrollDragTarget != 0) {
        const int px = static_cast<int>(static_cast<short>(LOWORD(lParam)));
        const int py = static_cast<int>(static_cast<short>(HIWORD(lParam)));
        const int zoom = g_app.notationZoom > 0 ? g_app.notationZoom : 100;
        if (g_app.scrollDragTarget == 1) {
          g_app.arrangementScrollY = scrollFromPointer(
              py, g_app.arrangementScrollBar.top,
              static_cast<int>(g_app.arrangementScrollBar.bottom - g_app.arrangementScrollBar.top),
              std::max(static_cast<int>(g_app.arrangementPane.bottom - g_app.arrangementPane.top -
                                        kArrangementRulerHeight),
                       1),
              std::max(g_app.songLayout.height - g_app.songLayout.rulerHeight, 1));
          if (g_app.arrangementScrollY < 0) g_app.arrangementScrollY = 0;
        } else if (g_app.scrollDragTarget == 2) {
          g_app.scrollY = scrollFromPointer(
              py, g_app.notationScrollBar.top,
              static_cast<int>(g_app.notationScrollBar.bottom - g_app.notationScrollBar.top),
              std::max(static_cast<int>(g_app.notationPane.bottom - g_app.notationPane.top -
                                        kNotationRulerHeight - kScrollBarThickness),
                       1),
              std::max(g_app.layout.rollHeight, 1));
          clampScroll(hwnd);
        } else {
          g_app.scrollX = scrollFromPointer(
              px, g_app.notationHScrollBar.left,
              static_cast<int>(g_app.notationHScrollBar.right - g_app.notationHScrollBar.left),
              std::max(visibleRollWidth(hwnd), 1), std::max(g_app.layout.rollWidth * zoom / 100, 1));
          clampScroll(hwnd);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (g_app.draggingDivider) {
        const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
        g_app.dividerY = y;
        paneRects(hwnd);  // clamps and caches, so drawing and hit-testing stay in step while dragging
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (g_app.draggingPlayhead) {
        const int dragX = static_cast<int>(static_cast<short>(LOWORD(lParam)));
        seekToTick(g_app.playheadDragIsNotation ? tickAtNotationX(dragX) : tickAtArrangementX(dragX));
        return 0;
      }
      return 0;

    // THE MML PANE'S OTHER TWO CHANNEL GESTURES. The user: "If they middle-click it, it solo's that
    // track. If they right-click it, all tracks default back to unmuted."
    //
    // They are separate messages rather than one handler with a button test, because Windows does not
    // send WM_LBUTTONDOWN for them - and the header rectangles are the PAINT's, so a middle click lands
    // on the same row a left click would.
    case WM_MBUTTONDOWN:
    case WM_RBUTTONDOWN: {
      if (g_app.sidebarTab != 3) break;
      const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
      const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
      const auto hits = [&](const RECT& r) {
        return r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
      };
      for (const auto& header : g_app.mmlTrackHeaders) {
        if (!hits(header.rect) || header.track < 0) continue;
        if (message == WM_MBUTTONDOWN) {
          // SOLO IS A TOGGLE IN A SET. The user asked for multiple solos "on both the MML tab and the
          // sequencer tab", so a middle click ADDS this track to the soloed set or removes it, and the
          // others are left exactly as they were. The same mask the arrangement's S button and the `S`
          // key write, so the three controls cannot disagree about who is soloed.
          g_app.soloMask ^= (std::uint64_t{1} << static_cast<unsigned>(header.track));
          applyMute();
          showStatus(akseq::loc::tr(isTrackSoloed(header.track) ? "mml.track.solo"
                                                                : "mml.track.solo.off",
                                    {{"track", std::to_string(header.track + 1)}}));
        } else {
          // RIGHT CLICK CLEARS EVERYTHING: mute and solo both, because "all tracks default back to
          // unmuted" is not satisfied by clearing one of the two.
          g_app.mutedMask = 0;
          g_app.soloMask = 0;
          applyMute();
          showStatus(akseq::loc::tr("mml.track.unmute.all"));
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      return 0;
    }

    case WM_LBUTTONUP:
      // AN ENVELOPE FIELD: applied on RELEASE, so a drag is one edit and one rebuild rather than one per
      // pixel. The field stays selected afterwards, which is what lets a digit key start typing into it.
      if (g_app.adsrDragging) {
        const int fieldIndex = g_app.adsrField;
        const int value = g_app.adsrDragValue;
        g_app.adsrDragging = false;
        ReleaseCapture();
        if (fieldIndex >= 0) applyAdsrEdit(fieldIndex, value);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (g_app.laneDragLane >= 0) {
        const int li = g_app.laneDragLane;
        g_app.laneDragLane = -1;
        g_app.laneDragPoint = -1;
        ReleaseCapture();
        // ONE commit for the whole drag, through the path every other edit uses - so undo restores the
        // value the drag started from rather than one step per mouse move.
        if (li >= 0 && li < static_cast<int>(g_app.effectLanes.size())) {
          applyModelChange("an effect lane value");
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (g_app.resizingNote) {
        const int ticks = g_app.resizeTicks;
        const int track = g_app.resizeTrack;
        const int event = g_app.resizeEvent;
        g_app.resizingNote = false;
        if (track >= 0 && event >= 0 && g_app.loaded && ticks > 0 &&
            static_cast<std::size_t>(track) < g_app.seq.tracks.size() &&
            static_cast<std::size_t>(event) < g_app.seq.tracks[track].events.size()) {
          const int was = g_app.seq.tracks[track].events[event].duration;
          if (ticks == was) {
            // Nothing to do. Committing anyway would put an undo step in the history that restores
            // exactly what is already there, which is worse than useless in a list of edits.
            showStatus(akseq::loc::tr("status.length.unchanged", {{"ticks", std::to_string(was)}}));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
          auto changed = akseq::edit::setNoteDuration(g_app.seq, static_cast<std::size_t>(track),
                                                      static_cast<std::size_t>(event), ticks);
          if (!changed.ok()) {
            showStatus(akseq::loc::tr("status.resize.refused", {{"detail", changed.error.detail}}));
          } else {
            applyModelChange("note length");
            g_app.selectedTrack = track;
            g_app.selectedEvent = event;
            const int now = g_app.seq.tracks[track].events[event].duration;
            char buffer[224];
            // The ACHIEVED length, and the eleven values quoted are DELTAS rather than lengths: a
            // sounding length is a delta plus this note's own adjustment, which is why 192 in the
            // table is 190 here. Saying "the format can express 192" next to a length of 190 invites
            // exactly the confusion that made the first version clamp to the wrong set.
            std::snprintf(buffer, sizeof(buffer),
                          "length %d -> %d ticks (the eleven delta values become 190, 94, 46, 22, 10, "
                          "4, 1, 30, 14, 6, 2 as lengths for this note)",
                          was, now);
            showStatus(buffer);
          }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (g_app.draggingNote) {
        const int semitones = g_app.dragSemitones;
        const int track = g_app.dragTrack;
        const int event = g_app.dragEvent;
        const int startKey = g_app.dragStartKey;
        g_app.draggingNote = false;
        g_app.dragSemitones = 0;
        // Applied on RELEASE, not during the drag: the preview is drawn from dragSemitones alone, so
        // the model is untouched until the user commits and a whole drag is ONE undo step rather than
        // one per semitone crossed.
        if (semitones != 0 && track >= 0 && event >= 0 && g_app.loaded) {
          std::vector<akseq::edit::Shift> added;
          auto changed = akseq::edit::setNoteKeyAcrossOctaves(
              g_app.seq, static_cast<std::size_t>(track), static_cast<std::size_t>(event),
              startKey + semitones, &added);
          if (!changed.ok()) {
            showStatus(akseq::loc::tr("status.move.refused", {{"detail", changed.error.detail}}));
          } else {
            if (added.empty()) {
              applyModelChange("drag note");
            } else {
              applyLengthChangingEdit("drag note", added);
            }
            // After the rebuild, which may have reset the selection.
            g_app.selectedTrack = track;
            g_app.selectedEvent = static_cast<int>(changed.value.eventIndex);
            char buffer[192];
            std::snprintf(buffer, sizeof(buffer), "moved the note: key %d -> %d%s",
                          changed.value.keyBefore, changed.value.keyAfter,
                          added.empty() ? "" : " (octave change inserted and restored)");
            showStatus(buffer);
          }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (g_app.scrollDragTarget != 0) {
        g_app.scrollDragTarget = 0;
        ReleaseCapture();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (g_app.draggingDivider) {
        g_app.draggingDivider = false;
        ReleaseCapture();
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      if (g_app.draggingPlayhead) {
        g_app.draggingPlayhead = false;
        ReleaseCapture();
      }
      return 0;

    // THE MML PANE'S SCROLLBAR. It is a real child control, so the parent receives its notifications
    // here with the control's own HWND in `lParam` - which is how a scrollbar in any of the other panes
    // (the listbox, for one) would arrive. Matching on the HWND keeps the two apart.
    case WM_VSCROLL: {
      if (g_app.mmlScroll != nullptr && reinterpret_cast<HWND>(lParam) == g_app.mmlScroll) {
        SCROLLINFO si{};
        si.cbSize = sizeof(si);
        si.fMask = SIF_TRACKPOS;
        GetScrollInfo(g_app.mmlScroll, SB_CTL, &si);
        int line = g_app.mmlScrollLine;
        switch (LOWORD(wParam)) {
          case SB_LINEUP: line -= 1; break;
          case SB_LINEDOWN: line += 1; break;
          case SB_PAGEUP: line -= g_app.mmlVisibleRows > 1 ? g_app.mmlVisibleRows - 1 : 1; break;
          case SB_PAGEDOWN: line += g_app.mmlVisibleRows > 1 ? g_app.mmlVisibleRows - 1 : 1; break;
          case SB_THUMBTRACK:
          case SB_THUMBPOSITION: line = si.nTrackPos; break;
          default: return 0;
        }
        if (line < 0) line = 0;
        if (line > g_app.mmlScrollMax) line = g_app.mmlScrollMax;
        if (line != g_app.mmlScrollLine) {
          g_app.mmlScrollLine = line;
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
      }
      break;
    }

    case WM_MOUSEWHEEL: {
      const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
      const int steps = delta / WHEEL_DELTA;
      // Which pane the pointer is over decides what scrolls. The wheel following the pointer is
      // what makes two independently scrollable panes usable rather than a guessing game.
      POINT cursor{static_cast<LONG>(static_cast<short>(LOWORD(lParam))),
                   static_cast<LONG>(static_cast<short>(HIWORD(lParam)))};
      ScreenToClient(hwnd, &cursor);
      // THE MML PANE SCROLLS ITS OWN TEXT, and it is checked first because on its tab it covers the
      // client area: a wheel over it must not move the arrangement behind it. The panes are never both
      // visible, so the pointer is the only thing that says which one the user means.
      if (g_app.sidebarTab == 3 && !g_app.mmlEditing) {
        RECT client{};
        GetClientRect(hwnd, &client);
        const int textTop = kHeaderHeight + 24 + 28;
        if (cursor.x >= kSidebarWidth + 24 && cursor.x < client.right - 24 && cursor.y >= textTop &&
            cursor.y < client.bottom - 24) {
          g_app.mmlScrollLine -= steps * 3;
          if (g_app.mmlScrollLine < 0) g_app.mmlScrollLine = 0;
          if (g_app.mmlScrollLine > g_app.mmlScrollMax) g_app.mmlScrollLine = g_app.mmlScrollMax;
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
      }
      const bool overArrangement =
          cursor.y >= g_app.arrangementPane.top && cursor.y < g_app.arrangementPane.bottom &&
          cursor.x >= g_app.arrangementPane.left;
      // CTRL+WHEEL ZOOMS the pane under the pointer - the gesture every editor uses, and the one a user
      // tries first. Plain and Shift wheel still scroll, so nothing is taken away.
      //
      // THE WAVEFORM ZOOMS ABOUT THE POINTER, like the notation: the sample under the cursor stays under
      // the cursor, which is what makes a zoom usable without a separate pan control. The clamp is the
      // zoom's own (docs/09: the notation clamps to 25..800), and "fit" is reached by zooming out to the
      // floor or by the FIT button rather than by a value that happens to look fitted.
      if ((GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) != 0 && steps != 0 &&
          (g_app.sidebarTab == 1 || g_app.sidebarTab == 4) && g_app.adsrWaveRect.right > 0 &&
          cursor.x >= g_app.adsrWaveRect.left && cursor.x < g_app.adsrWaveRect.right &&
          cursor.y >= g_app.adsrWaveRect.top && cursor.y < g_app.adsrWaveRect.bottom) {
        const int total = static_cast<int>(g_app.waveSamples.size());
        const int width = std::max(static_cast<int>(g_app.adsrWaveRect.right) -
                                       static_cast<int>(g_app.adsrWaveRect.left),
                                   1);
        // The sample under the pointer, from the window the LAST paint used - so the anchor is where the
        // user is looking rather than where a previous zoom left it.
        const int visibleBefore =
            g_app.waveZoom > 0 && total > 0
                ? std::max(32, total * 100 / std::max(g_app.waveZoom, 1))
                : total;
        const int anchor =
            g_app.waveFirst + (cursor.x - g_app.adsrWaveRect.left) * visibleBefore / width;
        const int base = g_app.waveZoom > 0 ? g_app.waveZoom : 100;
        g_app.waveZoom = std::clamp(base + steps * 25, 0, 4000);
        if (g_app.waveZoom == 0) {
          g_app.waveFirst = 0;  // fit: the whole sample, whatever the pane is
        } else if (total > 0) {
          const int visibleAfter = std::max(32, total * 100 / std::max(g_app.waveZoom, 1));
          const int offsetIntoWindow =
              (cursor.x - static_cast<int>(g_app.adsrWaveRect.left)) * visibleAfter / width;
          g_app.waveFirst = std::max(anchor - offsetIntoWindow, 0);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if ((GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) != 0 && steps != 0) {
        const int step = steps * 10;
        if (overArrangement) {
          const int base = g_app.arrangementZoom > 0 ? g_app.arrangementZoom : 100;
          g_app.arrangementZoom = std::clamp(base + step, 25, 800);
        } else {
          const int base = g_app.notationZoom > 0 ? g_app.notationZoom : 100;
          g_app.notationZoom = std::clamp(base + step, 25, 800);
        }
        clampScroll(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (overArrangement) {
        if ((GET_KEYSTATE_WPARAM(wParam) & MK_SHIFT) != 0) {
          g_app.arrangementScrollX -= steps * 60;
          if (g_app.arrangementScrollX < 0) g_app.arrangementScrollX = 0;
        } else {
          g_app.arrangementScrollY -= steps * g_app.songLayout.rowHeight;
          if (g_app.arrangementScrollY < 0) g_app.arrangementScrollY = 0;
        }
      } else if ((GET_KEYSTATE_WPARAM(wParam) & MK_SHIFT) != 0) {
        g_app.scrollX -= steps * 90;
      } else {
        g_app.scrollY -= steps * 48;
      }
      clampScroll(hwnd);
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }

    case WM_CHAR:
      // Inline tempo entry. WM_CHAR rather than WM_KEYDOWN because this is text, and going through
      // TranslateMessage means the field accepts whatever the keyboard layout produces rather than
      // assuming a US one.
      if (g_app.modModal.open && wParam == VK_ESCAPE) {
        g_app.modModal.open = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // THE SONG TAB'S OWN TWO FIELDS: the title and the file name an export will write. Free text, so
      // the FIELD IS THE ONLY THING THAT DECIDES what accepting means - the title is the user's word for
      // the song and the file name is what the disk will be asked to hold.
      if (g_app.songField >= 0) {
        const wchar_t ch = static_cast<wchar_t>(wParam);
        if (ch == L'\r' || ch == L'\n') {
          commitSongField();
        } else if (ch == 0x1B) {  // Escape
          cancelSongField();
        } else if (ch == L'\b') {
          if (!g_app.songEntry.empty()) g_app.songEntry.pop_back();
        } else if (ch >= 0x20 && ch < 0x7F) {
          // A FILE NAME CANNOT HOLD A PATH SEPARATOR. Accepting one would let the export write outside
          // the song's own folder, which is not an edit anyone made on purpose.
          const bool separator = g_app.songField == 1 &&
                                 (ch == L'\\' || ch == L'/' || ch == L':' || ch == L'*' ||
                                  ch == L'?' || ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|');
          if (!separator && g_app.songEntry.size() < 96) {
            g_app.songEntry.push_back(static_cast<char>(ch));
          }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // THE MML PANE'S EDITOR, which is the pane itself: printable characters are INSERTED at the
      // caret, Backspace deletes before it, Enter is refused (a line break is a width-changing edit),
      // and every change is validated at once through `mmlValidateInPlace`. A refusal keeps the text
      // on screen, flashes the outline and says "invalid MML" - the user's own request.
      if (g_app.sidebarTab == 3 && g_app.mmlEditing) {
        const wchar_t ch = static_cast<wchar_t>(wParam);
        if (ch == 0x1B) {  // Escape leaves the editor without touching the document
          leaveMmlEdit();
          return 0;
        }
        if (ch == L'\r' || ch == L'\n') {
          // A NEWLINE WOULD MOVE EVERY BYTE AFTER IT, and AKAO addresses its loops and jumps with
          // 16-bit relative offsets. Refused with a reason rather than silently swallowed.
          g_app.mmlEditError = "a line break would move every byte after it";
          g_app.mmlInvalidAt = GetTickCount64();
          showStatus(akseq::loc::tr("mml.invalid"));
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        {
          if (mmlView().text.empty()) return 0;
          if (g_app.mmlCaret < 0 || static_cast<std::size_t>(g_app.mmlCaret) > mmlView().text.size()) {
            g_app.mmlCaret = 0;
          }
          bool changed = false;
          if (ch == L'\b') {
            if (g_app.mmlCaret > 0) changed = mmlPatchText(g_app.mmlCaret - 1, '\0', false);
          } else if (ch >= 0x20 && ch < 0x7F) {
            changed = mmlPatchText(g_app.mmlCaret, static_cast<char>(ch), true);
          } else {
            return 0;
          }
          // VALIDATED AT ONCE, and the document is only ADOPTED when it still describes the song. A
          // refusal keeps the text on screen so the user can see what they typed, flashes the outline
          // and says "invalid MML" - which is the user's own request, verbatim.
          if (changed) mmlValidateInPlace();
        }
        return 0;
      }
      if (g_app.editingTempo) {
        const wchar_t ch = static_cast<wchar_t>(wParam);
        if (ch == L'\r' || ch == L'\n') {
          commitTempoEntry();
        } else if (ch == 0x1B) {  // Escape
          g_app.editingTempo = false;
          g_app.tempoEntry.clear();
          showStatus(akseq::loc::tr("status.tempo.unchanged"));
        } else if (ch == L'\b') {
          if (!g_app.tempoEntry.empty()) g_app.tempoEntry.pop_back();
        } else if ((ch >= L'0' && ch <= L'9') || ch == L'.') {
          if (g_app.tempoEntry.size() < 8) g_app.tempoEntry.push_back(static_cast<char>(ch));
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // The origin field owns the keyboard the same way, and takes FREE TEXT rather than digits: it is
      // a provenance note and nothing parses it. Printable characters only, so a stray control code
      // cannot end up in a file the user has to read.
      // AN INSTRUMENT FIELD TAKES TYPED TEXT - free text for the name and the source, digits for the GM
      // patch. Printable characters only, so a stray control code cannot reach the manifest, and the
      // number field refuses anything that is not a digit rather than parsing garbage.
      if (g_app.instrumentField >= 0 && !g_app.editingOrigin) {
        const wchar_t ch = static_cast<wchar_t>(wParam);
        const bool numeric = g_app.instrumentField == 2;
        if (ch == L'\r' || ch == L'\n') {
          commitInstrumentField();
        } else if (ch == 0x1B) {  // Escape
          cancelInstrumentField();
        } else if (ch == L'\b') {
          if (!g_app.instrumentEntry.empty()) g_app.instrumentEntry.pop_back();
        } else if (numeric ? (ch >= L'0' && ch <= L'9') : (ch >= 0x20 && ch < 0x7F)) {
          if (g_app.instrumentEntry.size() < (numeric ? 3u : 96u)) {
            g_app.instrumentEntry.push_back(static_cast<char>(ch));
          }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // AND THE SAMPLE'S OWN FIELDS TAKE TYPED TEXT THE SAME WAY - its own name, its own source, its own
      // GM patch. Same rules, different object: typing here can never change the instrument's name.
      if (g_app.sampleField >= 0 && !g_app.editingOrigin) {
        const wchar_t ch = static_cast<wchar_t>(wParam);
        const bool numeric = g_app.sampleField == 2;
        if (ch == L'\r' || ch == L'\n') {
          commitSampleField();
        } else if (ch == 0x1B) {  // Escape
          cancelSampleField();
        } else if (ch == L'\b') {
          if (!g_app.sampleEntry.empty()) g_app.sampleEntry.pop_back();
        } else if (numeric ? (ch >= L'0' && ch <= L'9') : (ch >= 0x20 && ch < 0x7F)) {
          if (g_app.sampleEntry.size() < (numeric ? 3u : 96u)) {
            g_app.sampleEntry.push_back(static_cast<char>(ch));
          }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // AN ENVELOPE FIELD TAKES A TYPED NUMBER. Digits only, and only after a click has selected the
      // field - otherwise every keystroke in the app would be a number for a knob nobody pointed at.
      if (g_app.adsrField >= 0 && !g_app.editingOrigin) {
        const wchar_t ch = static_cast<wchar_t>(wParam);
        const int maxValue = kAdsrFields[g_app.adsrField].maxValue;
        if (ch == L'\r' || ch == L'\n') {
          if (!g_app.adsrEntry.empty()) {
            // atoi, then the SAME clamp the drag uses: a typed 999 cannot leave the field out of range,
            // which is the "no way to leave it in a broken state" the user asked for.
            applyAdsrEdit(g_app.adsrField, std::clamp(std::atoi(g_app.adsrEntry.c_str()), 0, maxValue));
          }
          g_app.adsrTyping = false;
          g_app.adsrEntry.clear();
        } else if (ch == 0x1B) {  // Escape
          g_app.adsrTyping = false;
          g_app.adsrEntry.clear();
          g_app.adsrField = -1;
          showStatus("envelope edit abandoned");
        } else if (ch == L'\b') {
          if (!g_app.adsrTyping) {
            g_app.adsrTyping = true;
            g_app.adsrEntry.clear();
          }
          if (!g_app.adsrEntry.empty()) g_app.adsrEntry.pop_back();
        } else if (ch >= L'0' && ch <= L'9') {
          // The first digit REPLACES the value rather than appending to it, which is the failure the
          // tempo field shipped with: typing 144 at 81.49 produced 81.49144.
          if (!g_app.adsrTyping) {
            g_app.adsrTyping = true;
            g_app.adsrEntry.clear();
          }
          if (g_app.adsrEntry.size() < 4) g_app.adsrEntry.push_back(static_cast<char>(ch));
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (g_app.editingOrigin) {
        const wchar_t ch = static_cast<wchar_t>(wParam);
        if (ch == L'\r' || ch == L'\n') {
          commitOriginEntry();
        } else if (ch == 0x1B) {  // Escape
          g_app.editingOrigin = false;
          g_app.originEntry.clear();
        } else if (ch == L'\b') {
          if (!g_app.originEntry.empty()) g_app.originEntry.pop_back();
        } else if (ch >= 0x20 && ch < 0x7F && g_app.originEntry.size() < 96) {
          g_app.originEntry.push_back(static_cast<char>(ch));
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      return 0;

    case WM_KEYDOWN: {
      // The modal owns the keyboard while it is open, and Escape closes it.
      if (g_app.modModal.open && wParam == VK_ESCAPE) {
        g_app.modModal.open = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // While the tempo field is being typed into it owns the keyboard: otherwise [ and ] would
      // transpose the song behind the entry, and a stray Space would start playback in the middle of
      // typing a number.
      if (g_app.modModal.open && wParam == VK_ESCAPE) {
        g_app.modModal.open = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (g_app.editingTempo) {
        if (wParam == VK_RETURN) {
          commitTempoEntry();
        } else if (wParam == VK_ESCAPE) {
          g_app.editingTempo = false;
          g_app.tempoEntry.clear();
          showStatus(akseq::loc::tr("status.tempo.unchanged"));
        } else if (wParam == VK_BACK) {
          if (!g_app.tempoEntry.empty()) g_app.tempoEntry.pop_back();
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // THE MML PANE PAGES WITH THE KEYBOARD, not only with the scrollbar and the wheel. A few hundred
      // lines is a document, and Page/Home/End are what a user tries on a document; the scrollbar
      // alone would leave the pane the one surface in the app that only answers the mouse.
      if (g_app.sidebarTab == 3 && !g_app.mmlEditing &&
          (wParam == VK_NEXT || wParam == VK_PRIOR || wParam == VK_HOME || wParam == VK_END)) {
        const int page = g_app.mmlVisibleRows > 1 ? g_app.mmlVisibleRows - 1 : 1;
        int line = g_app.mmlScrollLine;
        switch (wParam) {
          case VK_NEXT: line += page; break;
          case VK_PRIOR: line -= page; break;
          case VK_HOME: line = 0; break;
          default: line = g_app.mmlScrollMax; break;
        }
        if (line < 0) line = 0;
        if (line > g_app.mmlScrollMax) line = g_app.mmlScrollMax;
        if (line != g_app.mmlScrollLine) {
          g_app.mmlScrollLine = line;
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
      }
      // And the origin field, which otherwise swallows every keystroke: the click that opened it
      // worked and nothing else did, which is the control-is-there-but-does-nothing failure this
      // project keeps meeting. Enter commits and writes the file, Escape abandons the edit.
      if (g_app.editingOrigin) {
        if (wParam == VK_RETURN) {
          commitOriginEntry();
        } else if (wParam == VK_ESCAPE) {
          g_app.editingOrigin = false;
          g_app.originEntry.clear();
        } else if (wParam == VK_BACK) {
          if (!g_app.originEntry.empty()) g_app.originEntry.pop_back();
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // And an INSTRUMENT field, which owns the keyboard while it is being typed into: Space must not
      // start playback in the middle of a source note, and [ or ] must not transpose the song behind it.
      if (g_app.instrumentField >= 0) {
        if (wParam == VK_RETURN) {
          commitInstrumentField();
        } else if (wParam == VK_ESCAPE) {
          cancelInstrumentField();
        } else if (wParam == VK_BACK) {
          if (!g_app.instrumentEntry.empty()) g_app.instrumentEntry.pop_back();
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // And a SAMPLE field, which owns the keyboard for the same reason the instrument's does.
      if (g_app.sampleField >= 0) {
        if (wParam == VK_RETURN) {
          commitSampleField();
        } else if (wParam == VK_ESCAPE) {
          cancelSampleField();
        } else if (wParam == VK_BACK) {
          if (!g_app.sampleEntry.empty()) g_app.sampleEntry.pop_back();
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      // And an ENVELOPE FIELD, which owns the keyboard the same way: Space must not start playback while
      // a number is being typed into a knob, and [ or ] must not transpose the song behind it.
      //
      // BUT IT ONLY OWNS WHAT IT USES. The first version returned 0 for EVERY key, so this block was a
      // one-way door: after a single click on a knob, `S`, `M` and Space were dead until Escape was
      // pressed, and the app said nothing about why. Digits are the keys that feed WM_CHAR into the field
      // (the characters arrive in a separate message), so they are still consumed here; anything else
      // means the user has moved on, so the field lets go and the key is handled normally below.
      if (g_app.adsrField >= 0) {
        const int fieldIndex = g_app.adsrField;
        const int maxValue = kAdsrFields[fieldIndex].maxValue;
        const int current =
            (g_app.bank && g_app.panelSample >= 0 &&
             g_app.panelSample < static_cast<int>(g_app.bank->articulationCount()))
                ? g_app.bank->articulations[static_cast<std::size_t>(g_app.panelSample)]
                      .adsrFields[static_cast<std::size_t>(fieldIndex)]
                : 0;
        const bool digit = wParam >= '0' && wParam <= '9';
        const bool owned = digit || wParam == VK_RETURN || wParam == VK_ESCAPE ||
                           wParam == VK_UP || wParam == VK_DOWN || wParam == VK_BACK;
        if (!owned) {
          g_app.adsrField = -1;
          g_app.adsrTyping = false;
          g_app.adsrEntry.clear();
        } else if (wParam == VK_RETURN) {
          if (!g_app.adsrEntry.empty()) {
            applyAdsrEdit(fieldIndex, std::clamp(std::atoi(g_app.adsrEntry.c_str()), 0, maxValue));
          }
          g_app.adsrTyping = false;
          g_app.adsrEntry.clear();
        } else if (wParam == VK_ESCAPE) {
          g_app.adsrTyping = false;
          g_app.adsrEntry.clear();
          g_app.adsrField = -1;
          showStatus("envelope edit abandoned");
        } else if (wParam == VK_UP || wParam == VK_DOWN) {
          // Keyboard entry as well as dragging and typing: one unit per press, clamped, applied at once.
          applyAdsrEdit(fieldIndex, std::clamp(current + (wParam == VK_UP ? 1 : -1), 0, maxValue));
        } else if (wParam == VK_BACK) {
          if (!g_app.adsrTyping) {
            g_app.adsrTyping = true;
            g_app.adsrEntry.clear();
          }
          if (!g_app.adsrEntry.empty()) g_app.adsrEntry.pop_back();
        }
        if (owned) {
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        // Not the field's key: fall through to the command switch with the field now closed.
      }
      switch (wParam) {
        case VK_INSERT:  // insert a note before the selection, taking its time from the note before
          editNoteAtSelection(true);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        case VK_DELETE:  // remove the selected note, giving its time back to the note before it
          editNoteAtSelection(false);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        case VK_F4: {  // how much vibrato and tremolo depth to apply
          static constexpr int kSteps[] = {100, 50, 200, 0};
          int next = kSteps[0];
          for (std::size_t i = 0; i < std::size(kSteps); ++i) {
            if (kSteps[i] == g_app.modulationScale) {
              next = kSteps[(i + 1) % std::size(kSteps)];
              break;
            }
          }
          g_app.modulationScale = next;
          if (g_app.player) g_app.player->setModulationScale(next);
          showStatus(next == 0
                         ? akseq::loc::tr("status.mod.off")
                         : akseq::loc::tr("status.mod.scale",
                                          {{"percent", std::to_string(next)}}));
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        case VK_F3: {  // cycle the tag code page: system -> Shift-JIS -> UTF-8
          switch (g_tagCodePage) {
            case TagCodePage::System:
              g_tagCodePage = TagCodePage::ShiftJis;
              break;
            case TagCodePage::ShiftJis:
              g_tagCodePage = TagCodePage::Utf8;
              break;
            case TagCodePage::Utf8:
              g_tagCodePage = TagCodePage::System;
              break;
          }
          // Re-decode from the stored bytes rather than reloading: the tag's bytes are the truth and
          // only their interpretation changed.
          if (!g_app.songTitleRaw.empty()) {
            g_app.songTitle =
                akseq::text::toUtf8(g_app.songTitleRaw, akseq::text::TagEncoding::SystemCodePage);
          }
          showStatus(akseq::loc::tr("status.tagcodepage", {{"name", tagCodePageName()}}));
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        case VK_F2: {  // switch language: en <-> ja, and persist nothing yet
          const auto next = akseq::loc::locale() == akseq::loc::Locale::English
                                ? akseq::loc::Locale::Japanese
                                : akseq::loc::Locale::English;
          akseq::loc::setLocale(next);
          showStatus(akseq::loc::tr("status.locale", {{"name", akseq::loc::localeName(next)}}));
          // The title bar is set by the window itself, so it has to be re-set rather than repainted.
          SetWindowTextW(hwnd, toWide(akseq::loc::tr("app.title")).c_str());
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        case 'N': {  // cycle the playhead snap: off -> beat -> measure
          switch (g_app.snapMode) {
            case SnapMode::Off:
              g_app.snapMode = SnapMode::Beat;
              showStatus(akseq::loc::tr("status.snap", {{"mode", akseq::loc::tr("status.snapmode.beat")}}));
              break;
            case SnapMode::Beat:
              g_app.snapMode = SnapMode::Measure;
              showStatus(akseq::loc::tr("status.snap", {{"mode", akseq::loc::tr("status.snapmode.measure")}}));
              break;
            case SnapMode::Measure:
              g_app.snapMode = SnapMode::Off;
              showStatus(akseq::loc::tr("status.snap", {{"mode", akseq::loc::tr("status.snapmode.off")}}));
              break;
          }
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        case 'L':  // toggle song looping - a per-song property, and a user choice
          if (g_app.player) {
            if (!g_app.player->hasLoop()) {
              showStatus(akseq::loc::tr("status.looping.none"));
            } else {
              g_app.player->setLooping(!g_app.player->looping());
              showStatus(g_app.player->looping() ? "looping on" : "looping off");
            }
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          return 0;
        case VK_F1:  // the help overlay; F1 or Escape closes it
          g_app.showHelp = !g_app.showHelp;
          // THE LIST IS A CHILD WINDOW AND PAINTS OVER THE OVERLAY. Drawing the help on the parent
          // cannot win against a child control, so the list steps aside while it is up - the same
          // mechanism the SEQUENCER tab uses, and the only fix that does not need a second window.
          if (g_app.showHelp) {
            ShowWindow(g_app.list, SW_HIDE);
          } else {
            layoutSidebar(hwnd);
          }
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        case VK_ESCAPE:
          if (g_app.showHelp) {
            g_app.showHelp = false;
            layoutSidebar(hwnd);  // and the list comes back for whichever tab is showing
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
          }
          break;
        case VK_SPACE: togglePlay(hwnd); return 0;
        case VK_OEM_4:  // [
          transposeSelection(-1, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        case VK_OEM_6:  // ]
          transposeSelection(+1, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        case 'Z':
          if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) {
              redoEdit();
            } else {
              undoEdit();
            }
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          return 0;
        case 'Y':
          if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            redoEdit();
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          return 0;
        case VK_OEM_PLUS:   // '=' / '+'
        case VK_OEM_MINUS:  // '-' / '_'
        case '0': {
          // Zoom, one control per pane as specified. Ctrl+Shift zooms the ARRANGEMENT (its block
          // summaries get wider); Ctrl alone zooms the notation; Ctrl+0 fits the notation to the
          // pane again.
          const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
          if (!ctrl) return 0;
          const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
          if (wParam == '0') {
            g_app.notationZoom = 0;
            showStatus(akseq::loc::tr("status.zoom.fit"));
          } else {
            const int step = (wParam == VK_OEM_PLUS) ? 10 : -10;
            if (shift) {
              g_app.arrangementZoom = std::clamp(g_app.arrangementZoom + step, 25, 800);
              char b[96];
              std::snprintf(b, sizeof(b), "arrangement zoom: %d%%", g_app.arrangementZoom);
              showStatus(b);
            } else {
              const int current = g_app.notationZoom > 0 ? g_app.notationZoom : 100;
              g_app.notationZoom = std::clamp(current + step, 5, 400);
              char b[96];
              std::snprintf(b, sizeof(b), "notation zoom: %d%%", g_app.notationZoom);
              showStatus(b);
            }
          }
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        case 'S':  // Ctrl+S exports the song; bare S solos the selected track
          if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            exportEdited();
          } else {
            const int track = g_app.selectedTrack;
            if (track < 0 || track >= 64) {
              showStatus(akseq::loc::tr("status.track.none"));
            } else {
              // THE `S` KEY TOGGLES ITS OWN BIT and leaves the others alone, which is what makes several
              // tracks soloable one keystroke at a time - the user's request, and the reason solo is a
              // mask rather than an index.
              g_app.soloMask ^= (std::uint64_t{1} << track);
              applyMute();
              showStatus(akseq::loc::tr(isTrackSoloed(track) ? "status.track.solo"
                                                             : "status.track.solo.off",
                                        {{"track", std::to_string(track + 1)}}));
            }
          }
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        case 'M': {  // mute or unmute the selected track
          const int track = g_app.selectedTrack;
          if (track < 0 || track >= 64) {
            showStatus(akseq::loc::tr("status.track.none"));
          } else {
            g_app.mutedMask ^= (std::uint64_t{1} << track);
            applyMute();
            const bool muted = (g_app.mutedMask & (std::uint64_t{1} << track)) != 0;
            showStatus(akseq::loc::tr(muted ? "status.track.muted" : "status.track.unmuted",
                                      {{"track", std::to_string(track)}}));
          }
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        }
        case VK_HOME:
          g_app.playTick = 0.0;
          g_app.scrollX = 0;
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        case VK_LEFT: g_app.scrollX -= 60; break;
        case VK_RIGHT: g_app.scrollX += 60; break;
        case VK_UP: g_app.scrollY -= 40; break;
        case VK_DOWN: g_app.scrollY += 40; break;
        case VK_PRIOR:
          if (g_app.current > 0) {
            SendMessageW(g_app.list, LB_SETCURSEL, g_app.current - 1, 0);
            loadSong(g_app.current - 1);
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          return 0;
        case VK_NEXT:
          if (g_app.current + 1 < static_cast<int>(g_app.songs.size())) {
            SendMessageW(g_app.list, LB_SETCURSEL, g_app.current + 1, 0);
            loadSong(g_app.current + 1);
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          return 0;
        default: return 0;
      }
      clampScroll(hwnd);
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }

    case WM_ERASEBKGND:
      return 1;  // we paint every pixel ourselves

    // A minimum size, because without one the window can be dragged down until the fixed 268-pixel
    // sidebar fills it and the panes have nothing left - at 344x241 the transport buttons are pushed
    // left across the sidebar and the piano roll is a sliver. Nothing crashes; it just becomes
    // unusable with no way back except knowing to resize.
    //
    // The numbers are the chrome the layout actually has, plus room for a pane worth looking at, and
    // they are converted from client to window coordinates with the window's real style so the frame
    // is accounted for rather than guessed at.
    case WM_GETMINMAXINFO: {
      RECT wanted{0, 0, kSidebarWidth + 400, kHeaderHeight + kTransportHeight + 260};
      const LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
      AdjustWindowRect(&wanted, static_cast<DWORD>(style), FALSE);
      auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
      info->ptMinTrackSize.x = wanted.right - wanted.left;
      info->ptMinTrackSize.y = wanted.bottom - wanted.top;
      return 0;
    }

    case WM_PAINT:
      paintWindow(hwnd);
      return 0;

    case WM_DESTROY:
      // Save before quitting, and report where it went: a settings file the user cannot find is a
      // settings file they cannot fix.
      if (g_app.loaded || g_app.current >= 0) {
        const fs::path written = writeSettings(currentSettings(hwnd));
        if (!written.empty()) g_app.settingsPath = written;
      }
      KillTimer(hwnd, kPlayTimer);
      PostQuitMessage(0);
      return 0;

    default:
      break;
  }
  return DefWindowProcW(hwnd, message, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR commandLine, int) {
  // COM, for the folder picker. Apartment-threaded because the dialog is a UI object.
  const HRESULT comInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  (void)comInit;
  // THE COMMON CONTROLS, before any window is created. The New Song dialog's UPDOWN spinner and its
  // arrow keys come from comctl32, and a control class that was never registered fails to create with
  // no error visible anywhere - a spinner that silently does not exist reads as "the arrows do nothing".
  {
    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_UPDOWN_CLASS | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);
  }
  // Install the system-code-page decoder before anything reads a tag. Core cannot have one - it must
  // stay portable - and it deliberately has no default, because silently assuming UTF-8 is the bug
  // this seam exists to prevent.
  akseq::text::setSystemCodePageDecoder(&decodeSystemCodePage);

  // Settings first, so the locale and the tag code page are in force before anything is drawn or
  // decoded. A command-line folder still wins over the saved one: an explicit argument is an
  // instruction for this run, and silently ignoring it would make the app unusable for testing.
  akseq::config::Settings startup = readStartupSettings(nullptr, g_app.settingsPath);
  akseq::loc::setLocale(startup.locale == "ja" ? akseq::loc::Locale::Japanese
                                               : akseq::loc::Locale::English);
  applyTagCodePageSetting(startup.tagCodePage);
  g_app.reverbWet = startup.reverbWet;
  // THE DRIVER IS RESOLVED AGAINST THE REGISTRY BEFORE ANYTHING IS DRAWN. A settings file naming a
  // driver this build does not have is a real state - a file written by a later build, or hand-edited -
  // and the honest answer is the default with a notice, not a blank Driver Mode line.
  if (akseq::config::driverById(startup.driver) != nullptr) {
    g_app.driverId = startup.driver;
  } else if (!startup.driver.empty()) {
    g_app.driverId = std::string(akseq::config::kDefaultDriverId);
    if (!startup.diagnostics.empty()) startup.diagnostics.push_back("unknown driver: " + startup.driver);
  }

  // SURFACE THE SETTINGS DIAGNOSTICS, which nothing did before.
  //
  // `parseSettings` records every malformed line in `Settings::diagnostics`, `clampSettings` repairs
  // every out-of-range value, and `settings.h` states the intent plainly: "the whole point of clamping
  // and diagnostics is that nonsense is visible". It was not visible. The vector was populated,
  // tested, and then dropped on the floor at this call site, so a user with a hand-edited or truncated
  // settings file got silent repairs and no way to know why their window position or zoom had reset.
  //
  // Reported AFTER setLocale, so it is in the user's language, and through showStatus, which is just a
  // string - the window does not exist yet, and the message is drawn when it first paints.
  if (!startup.diagnostics.empty()) {
    g_app.startupNotice = akseq::loc::tr("status.settings.repaired",
                                         {{"count", std::to_string(startup.diagnostics.size())},
                                          {"first", startup.diagnostics.front()}});
  }

  // An optional folder argument, so the app can be pointed at any PSF collection — and so an edit
  // can be tested against a copy rather than the user's own files. A MiniPSF's export lands beside
  // its source (its `_lib` must be adjacent), so this also keeps test exports out of the fixtures.
  g_app.folder = fs::path(L"FF7PSF");
  bool folderFromCommandLine = false;
  if (commandLine != nullptr && commandLine[0] != L'\0') {
    std::wstring text(commandLine);
    const std::size_t first = text.find_first_not_of(L" \t\"");
    if (first != std::wstring::npos) {
      std::size_t last = text.find_last_not_of(L" \t\"");
      g_app.folder = fs::path(text.substr(first, last - first + 1));
      folderFromCommandLine = true;
    }
  }
  if (!folderFromCommandLine && !startup.songFolder.empty()) {
    g_app.folder = fs::path(startup.songFolder);
    g_app.startupSong = startup.lastSong;
  }
  std::error_code ec;
  if (!fs::is_directory(g_app.folder, ec)) {
    // WALK UP FROM THE EXECUTABLE, rather than looking beside it.
    //
    // The default is the RELATIVE path "FF7PSF", so it resolves against the WORKING DIRECTORY. That is
    // right when the app is started from the repository root and wrong when it is DOUBLE-CLICKED, where
    // the working directory is the executable's own folder - and the old fallback did not rescue it,
    // because it pointed at <exe dir>\FF7PSF while the executable lives in build\app. So the same miss
    // happened twice and the app opened with no songs, which reads as the application being broken
    // rather than the path being wrong.
    //
    // build\app -> build -> repository root is where FF7PSF actually is, so four levels is generous and
    // the loop stops at the filesystem root regardless.
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    fs::path dir = fs::path(exePath).parent_path();
    for (int up = 0; up < 4; ++up) {
      std::error_code probe;
      const fs::path candidate = dir / L"FF7PSF";
      if (fs::is_directory(candidate, probe)) {
        g_app.folder = candidate;
        break;
      }
      const fs::path parent = dir.parent_path();
      if (parent.empty() || parent == dir) break;  // at the root
      dir = parent;
    }
  }
  scanSongs();

  // THE KEYBOARD AUDITION'S BUFFER, ALLOCATED ONCE AND NEVER RESIZED OR FREED.
  //
  // The audition's device thread reads it (see `auditionRenderThunk`), and storage a render callback can
  // see has to outlive every callback and must never move - so it is allocated here, before the window
  // exists, rather than at the first key press. This is the allocation the member's own comment
  // promises, and without it every audition would take the "no audition buffer" path and be silent.
#ifdef AKSEQ_HAS_AUDIO
  g_app.auditionPcm.assign(static_cast<std::size_t>(AppState::kAuditionSlots) *
                               static_cast<std::size_t>(AppState::kAuditionSlotFrames) * 2,
                           static_cast<std::int16_t>(0));
#endif

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = windowProc;
  wc.hInstance = instance;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = nullptr;
  wc.lpszClassName = L"AkaoSequencerWindow";
  if (RegisterClassExW(&wc) == 0) return 1;

  HWND hwnd = CreateWindowExW(0, wc.lpszClassName, toWide(akseq::loc::tr("app.title")).c_str(),
                              WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              startup.windowX >= 0 ? startup.windowX : CW_USEDEFAULT,
                              startup.windowY >= 0 ? startup.windowY : CW_USEDEFAULT,
                              startup.windowW, startup.windowH, nullptr, nullptr, instance, nullptr);
  if (hwnd == nullptr) return 1;

  // The saved divider percentage, applied before the first paint so the panes open where they were.
  g_app.dividerPercent = startup.dividerPercent;
  g_app.notationZoom = startup.notationZoom;
  g_app.arrangementZoom = startup.arrangementZoom;
  if (g_app.player) g_app.player->setLooping(startup.loop);

  ShowWindow(hwnd, startup.windowMaximized ? SW_SHOWMAXIMIZED : SW_SHOW);
  UpdateWindow(hwnd);

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return 0;
}
