// gate_midi_import — File > Import MIDI's SESSION ADOPTION, driven in process (docs/153 §153.11h).
//
// THE REPORT THIS PINS. 2026-11-03, the user: "I did so after loading the FF7 prelude theme ... and when I
// imported i:\music work\psf\ff7\ff7ac_cloudsmiles.mid, nothing plays or imports and the sequence screen looks
// like the prelude theme again.. I'm seeing a lot of marker flags ... So part of the midi file is at least
// importing." Measured on the running build: the model WAS the MIDI (21 tracks, 1685 notes, the file's 58
// markers), but `Playback::load` answered "no Akao bank in this image" — because the user's order was
// PSF loaded for its samples -> New Song (which clears `flattened_`) -> Import MIDI. With the load failed, the
// PREVIOUS song's unrolled timeline stayed in `Playback`, so `refreshFromModel` fed the prelude's events to the
// notation/roll/score panes while the status bar named the MIDI's track count. Two defects, one screen:
//   1. a model change with no image of its own dropped the session's sample bank, and
//   2. a FAILED load left the previous song's timeline feeding the views.
//
// WHAT THIS GATE DOES. It builds the REAL MainWindow — the same class and the same file list the product
// ships, exactly like gate_mcp_transport — and runs two scenarios:
//   [A] a COLD session: `newSong("ff7", 16)` on a window that has never loaded a song, then the import. A
//       session with no samples at all must fall back to the FF7 host image the other imports already use,
//       and the resulting song must play.
//   [B] THE USER'S ORDER: open the FF7 prelude fixture (its sample bank), `newSong("ff7", 16)` (which clears
//       the image), then the same import. The song must keep the bank, and the PLAYER's timeline must be the
//       IMPORTED song's — `last_tick == view_last_tick` is the assertion that catches the stale prelude
//       timeline, because the fixture's timeline is 10048 ticks and the generated MIDI's is 576.
//
// It calls `importMidiForCheck`, which is the SAME analyse -> convert -> adopt body File > Import MIDI runs
// after its native file picker and modal: the dialog half is unreachable headlessly, the adoption half is
// where the defect lived, and now it is one shared function rather than a second copy.
//
// SKIP (exit 3) when the fixture is absent, like every fixture-dependent gate: a skipped gate is never a
// passing gate.

#include "mcp/akseq_debug_seams.h"
#include "shell.h"

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what, const std::string& detail = std::string()) {
  ++g_checks;
  if (condition) {
    std::printf("  [ ok ] %s\n", what.c_str());
  } else {
    ++g_failures;
    std::printf("  [FAIL] %s%s\n", what.c_str(), detail.empty() ? "" : (": " + detail).c_str());
  }
  std::fflush(stdout);
}

// ---- A MINIMAL STANDARD MIDI FILE -------------------------------------------------------------------
// Format 1, 96 ticks per quarter, two tracks: tempo + a piano line of eight quarter notes followed by a
// three-note overlapping chord released in ONSET order. Written rather than shipped as a fixture because a
// MIDI file is a few dozen bytes and a committed binary would be the one fixture this gate does not need.
// The chord is the 2026-11-04 "notes cut off quickly" shape (docs/153 §153.11i): the first-started note's
// note-off used to delete every note still sounding after it, leaving them at duration 0.
void appendBigEndian32(std::vector<std::uint8_t>* out, std::uint32_t value) {
  out->push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
  out->push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
  out->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
  out->push_back(static_cast<std::uint8_t>(value & 0xFF));
}

void appendBigEndian16(std::vector<std::uint8_t>* out, std::uint16_t value) {
  out->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
  out->push_back(static_cast<std::uint8_t>(value & 0xFF));
}

void appendTrack(std::vector<std::uint8_t>* file, const std::vector<std::uint8_t>& body) {
  file->push_back('M');
  file->push_back('T');
  file->push_back('r');
  file->push_back('k');
  appendBigEndian32(file, static_cast<std::uint32_t>(body.size()));
  file->insert(file->end(), body.begin(), body.end());
}

std::vector<std::uint8_t> buildMidiFile() {
  std::vector<std::uint8_t> file;
  file.push_back('M');
  file.push_back('T');
  file.push_back('h');
  file.push_back('d');
  appendBigEndian32(&file, 6);
  appendBigEndian16(&file, 1);   // format 1
  appendBigEndian16(&file, 2);   // two tracks
  appendBigEndian16(&file, 96);  // ticks per quarter

  // Track 0: the file's name and one tempo event. 500000 us/quarter = 120 BPM.
  std::vector<std::uint8_t> meta;
  meta.push_back(0x00);
  meta.push_back(0xFF);
  meta.push_back(0x03);
  const std::string name = "gate_midi_import";
  meta.push_back(static_cast<std::uint8_t>(name.size()));
  meta.insert(meta.end(), name.begin(), name.end());
  meta.push_back(0x00);
  meta.push_back(0xFF);
  meta.push_back(0x51);
  meta.push_back(0x03);
  meta.push_back(0x07);
  meta.push_back(0xA1);
  meta.push_back(0x20);  // 500000
  meta.push_back(0x00);
  meta.push_back(0xFF);
  meta.push_back(0x2F);
  meta.push_back(0x00);
  appendTrack(&file, meta);

  // Track 1: program 0 on channel 0, then eight quarter notes 60..67.
  std::vector<std::uint8_t> notes;
  notes.push_back(0x00);
  notes.push_back(0xFF);
  notes.push_back(0x03);
  const std::string part = "piano";
  notes.push_back(static_cast<std::uint8_t>(part.size()));
  notes.insert(notes.end(), part.begin(), part.end());
  notes.push_back(0x00);
  notes.push_back(0xC0);
  notes.push_back(0x00);  // program change, GM grand piano
  for (int i = 0; i < 8; ++i) {
    notes.push_back(0x00);
    notes.push_back(0x90);
    notes.push_back(static_cast<std::uint8_t>(60 + i));
    notes.push_back(0x64);
    // A delta of 96 is one byte in SMF's variable-length encoding (96 & 0x80 == 0).
    notes.push_back(0x60);
    notes.push_back(0x80);
    notes.push_back(static_cast<std::uint8_t>(60 + i));
    notes.push_back(0x40);
  }
  // The overlapping chord, at tick 768 (the end of the eighth quarter note): C4 for 96 ticks, E4 for 192,
  // G4 for 384 — released oldest-first, which is the order that used to destroy the other two.
  notes.push_back(0x00);
  notes.push_back(0x90);
  notes.push_back(60);
  notes.push_back(0x64);
  notes.push_back(0x00);
  notes.push_back(0x90);
  notes.push_back(64);
  notes.push_back(0x64);
  notes.push_back(0x00);
  notes.push_back(0x90);
  notes.push_back(67);
  notes.push_back(0x64);
  notes.push_back(0x60);  // +96: release C4
  notes.push_back(0x80);
  notes.push_back(60);
  notes.push_back(0x40);
  notes.push_back(0x60);  // +96: release E4
  notes.push_back(0x80);
  notes.push_back(64);
  notes.push_back(0x40);
  // +192: release G4 (0x81 0x40 is SMF's 192 in variable-length encoding: 1<<7 | 64).
  notes.push_back(0x81);
  notes.push_back(0x40);
  notes.push_back(0x80);
  notes.push_back(67);
  notes.push_back(0x40);
  notes.push_back(0x00);
  notes.push_back(0xFF);
  notes.push_back(0x2F);
  notes.push_back(0x00);
  appendTrack(&file, notes);
  return file;
}

bool writeMidiFile(const std::filesystem::path& path) {
  const std::vector<std::uint8_t> bytes = buildMidiFile();
  // std::ofstream with a std::filesystem::path rather than QFile: the path is opened through the WIDE API,
  // which is the same encoding the rest of the shell's file I/O uses (`songPath()`), and it keeps this
  // probe's I/O independent of the Qt object under test.
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    std::printf("  (could not open %s for writing)\n", path.string().c_str());
    return false;
  }
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  out.close();
  return static_cast<bool>(out);
}

// ---- REPORT LINES -----------------------------------------------------------------------------------
// `importMidiForCheck` appends a `state: key=value` block after the conversion report; the gate reads the same
// strings the check prints, so what it asserts is what a person running `--import-midi` sees.
std::string stateValue(const std::vector<std::string>& lines, const std::string& key) {
  const std::string prefix = "state: " + key + "=";
  for (const std::string& line : lines) {
    if (line.rfind(prefix, 0) == 0) return line.substr(prefix.size());
  }
  return {};
}

bool contains(const std::string& text, const std::string& needle) {
  return text.find(needle) != std::string::npos;
}

// The four invariants the report and the seam have to agree on for a session that can actually be used:
// a bank (so it is not silent), a player timeline, and a player timeline that belongs to THIS model.
struct ImportVerdict {
  bool parsed = false;
  long long tracks = 0;
  long long notes = 0;
  long long lastTick = -1;
  long long viewLastTick = -1;
  std::string bank;
  std::string audio;
};

ImportVerdict readVerdict(const std::vector<std::string>& report) {
  ImportVerdict v;
  const std::string tracks = stateValue(report, "tracks");
  const std::string notes = stateValue(report, "notes");
  const std::string last = stateValue(report, "last_tick");
  const std::string view = stateValue(report, "view_last_tick");
  v.bank = stateValue(report, "bank");
  v.audio = stateValue(report, "audio");
  v.parsed = !tracks.empty() && !notes.empty() && !last.empty() && !view.empty();
  if (v.parsed) {
    v.tracks = std::atoll(tracks.c_str());
    v.notes = std::atoll(notes.c_str());
    v.lastTick = std::atoll(last.c_str());
    v.viewLastTick = std::atoll(view.c_str());
  }
  return v;
}

// THE USER'S 2026-11-04 REPORT, AS AN ASSERTION: "the imported midi track has notes that are cutting off
// quickly when they shouldn't." The generated file ends with a C-E-G chord whose notes start together and are
// released oldest-first; the importer's note-off handler used to erase the matched sounding note AND every
// note after it in the list, so the two later notes came out at duration 0. The model is read through the real
// seam, so this is the same data the MCP's akseq_track answers with.
//
// Rescaled to the model's 48 PPQN: the chord is at tick 384 with lengths 48, 96 and 192.
void checkChordDurations(akseq::mcp::DebugSeam* seam, const std::string& label) {
  if (seam == nullptr) return;
  const akseq::mcp::StatusInfo status = seam->status();
  bool c4 = false;
  bool e4 = false;
  bool g4 = false;
  int notes = 0;
  int zero = 0;
  for (int t = 0; t < status.tracks; ++t) {
    akseq::mcp::TrackInfo info;
    std::string error;
    if (!seam->track(t, 0, 512, &info, &error)) continue;
    std::vector<akseq::mcp::EventInfo> events = info.events;
    while (events.size() < static_cast<std::size_t>(info.eventCount)) {
      akseq::mcp::TrackInfo page;
      if (!seam->track(t, static_cast<std::size_t>(events.size()), 512, &page, &error)) break;
      if (page.events.empty()) break;
      events.insert(events.end(), page.events.begin(), page.events.end());
    }
    for (const akseq::mcp::EventInfo& e : events) {
      if (e.category != 0) continue;  // akseq::codec::akao::Category::Note
      ++notes;
      if (e.duration == 0) ++zero;
      if (e.tick != 384) continue;
      if (e.key == 60 && e.duration == 48) c4 = true;
      if (e.key == 64 && e.duration == 96) e4 = true;
      if (e.key == 67 && e.duration == 192) g4 = true;
    }
  }
  check(notes > 0, label + ": the imported model carries notes");
  check(c4 && e4 && g4,
        label + ": the chord keeps its written lengths (48/96/192 ticks; C4=" +
            std::string(c4 ? "ok" : "wrong") + " E4=" + std::string(e4 ? "ok" : "wrong") +
            " G4=" + std::string(g4 ? "ok" : "wrong") + ")");
  check(zero == 0, label + ": no imported note is left at duration 0", std::to_string(zero) + " zero-length");
}

void checkPlayable(akseq::mcp::DebugSeam* seam, const std::vector<std::string>& report,
                   const std::string& label, const std::string& expectedBankMarker) {
  const ImportVerdict v = readVerdict(report);
  check(v.parsed, label + ": the check report carries the session state", "state: lines missing");
  check(v.tracks > 0, label + ": the imported model has tracks", std::to_string(v.tracks));
  check(v.notes > 0, label + ": the imported model has notes", std::to_string(v.notes));
  check(!v.bank.empty(), label + ": a sample bank is in use", v.bank);
  check(contains(v.bank, expectedBankMarker) || expectedBankMarker.empty(),
        label + ": the bank is the FF7 sample bank", v.bank);
  // THE LOAD SUCCEEDED, NOT MERELY "A MODEL ARRIVED": the pre-fix failure string is "silent: no bank".
  check(!contains(v.audio, "no bank"), label + ": Playback::load found the bank", v.audio);
  // THE DEFECT'S OWN SIGNATURE: the player's timeline is the PREVIOUS song's. The prelude fixture's is
  // 10048 ticks and the generated MIDI's is 576, so this cannot pass by coincidence.
  check(v.lastTick > 0, label + ": the Player built a music timeline", std::to_string(v.lastTick));
  check(v.lastTick == v.viewLastTick,
        label + ": the Player timeline is THIS model's, not the previous song's",
        "player " + std::to_string(v.lastTick) + " vs model " + std::to_string(v.viewLastTick));

  // THE SEAM MUST AGREE WITH THE REPORT. The MCP status is the product's own answer to "what is loaded", and
  // it had the stale value too (last_tick 10048 over a 21-track MIDI model).
  if (seam != nullptr) {
    const akseq::mcp::StatusInfo status = seam->status();
    check(status.loaded, label + ": the seam says a song is loaded");
    check(status.lastTick == static_cast<std::int32_t>(v.lastTick),
          label + ": akseq_status agrees with the report's timeline",
          std::to_string(status.lastTick) + " vs " + std::to_string(v.lastTick));
    check(static_cast<long long>(status.tracks) == v.tracks, label + ": akseq_status agrees on the track count",
          std::to_string(status.tracks) + " vs " + std::to_string(v.tracks));
    check(!contains(status.audioStatus, "no bank"), label + ": the seam's audio status names no missing bank",
          status.audioStatus);
    check(!status.bankName.empty(), label + ": the seam names the bank in use", status.bankName);
    checkChordDurations(seam, label);
  }
}

}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  std::printf("gate_midi_import: File > Import MIDI's adoption, in process\n");

  // THE GATE MUST NOT MEASURE THE MACHINE'S PREFERENCES (the same reason gate_mcp_transport points the shell
  // at a private settings file): a user's saved MCP switch would start a listener here, and a saved song
  // folder would send the host-image fallback somewhere else. One temp file, deleted on the way out.
  //
  // BESIDE THE GATE'S OWN EXE, not %TEMP%: MEASURED, a write to `QDir::tempPath()` from this process answers
  // "Access is denied" (both QFile and std::ofstream, long and 8.3 forms) while the same directory is
  // writable from the shell's other children — so the gate uses the one directory it must be able to write:
  // its own build output directory, which is this executable's folder. Nothing outside the build tree is
  // touched.
  const QString tempDir = QCoreApplication::applicationDirPath();
  const std::filesystem::path settingsFile =
      std::filesystem::path((tempDir + QStringLiteral("/8cetra-gate-midi-%1.txt")
                                            .arg(QCoreApplication::applicationPid())).toStdWString());
  qputenv("AKSEQ_SETTINGS_FILE", QByteArray::fromStdString(settingsFile.string()));

  const std::string fixture = (argc > 1) ? argv[1] : "FF7PSF/101 The Prelude.minipsf";
  std::error_code ec;
  if (!std::filesystem::exists(fixture, ec)) {
    std::printf("gate_midi_import: SKIP - no fixture at %s\n", fixture.c_str());
    return 3;  // a skipped run is never a pass; ctest treats 3 as SKIP
  }
  const std::filesystem::path fixtureDir = std::filesystem::path(fixture).parent_path();

  // The generated MIDI, beside the settings file we already own.
  const std::filesystem::path midiFile =
      std::filesystem::path((tempDir + QStringLiteral("/8cetra-gate-import-%1.mid")
                                            .arg(QCoreApplication::applicationPid())).toStdWString());
  if (!writeMidiFile(midiFile)) {
    std::printf("gate_midi_import: FAIL - could not write the generated MIDI to %s\n", midiFile.string().c_str());
    return 1;
  }

  {
    akseq::ui::MainWindow window;
    window.setSuppressModals(true);
    // THE HOST-IMAGE FALLBACK IS PART OF WHAT THIS GATE MEASURES, so the song folder is pointed at the
    // fixture's own directory: `songFolder_/101 The Prelude.minipsf` is where the FF8/PSX/NDS imports (and
    // now the MIDI import) resolve the project's reference FF7 bank from. Without this the fallback would be
    // resolved from the build tree's working directory and the cold case would only pass by luck.
    window.setSongFolder(fixtureDir);
    akseq::mcp::DebugSeam* seam = akseq::mcp::makeShellDebugSeam(&window);
    check(seam != nullptr, "the shell supplies its debug seam");

    // ---- [A] A COLD SESSION: no song has ever loaded a bank --------------------------------
    //
    // This is the same defect one step earlier in the user's workflow: a brand-new FF7 session imported a MIDI
    // and played nothing. The import has to find the FF7 host image the other import families already fall back
    // to (the project's own reference PSF set beside the song folder).
    {
      std::printf("\n--- [A] cold FF7 session: new song, then import ---\n");
      window.newSong("ff7", 16);
      check(window.hasSong(), "A: New Song gives the session a model to import into");
      const akseq::mcp::StatusInfo before = seam != nullptr ? seam->status() : akseq::mcp::StatusInfo{};
      // THE COLD STATE, MEASURED: a New Song on a window that has never loaded a song has no samples, and
      // `Playback::load` says so. That is the honest starting point the import has to improve on.
      check(contains(before.audioStatus, "no bank"), "A: the cold session starts with no sample bank",
            before.audioStatus);

      std::vector<std::string> report;
      QString error;
      const bool imported =
          window.importMidiForCheck(QString::fromStdWString(midiFile.wstring()), &report, &error);
      check(imported, "A: the MIDI imports", error.toStdString());
      checkPlayable(seam, report, "A", "FF7 sample bank");
    }

    // ---- [B] THE USER'S ORDER: PSF loaded for its samples, then New Song, then the import ----
    {
      std::printf("\n--- [B] the user's order: prelude, New Song, import ---\n");
      QString openError;
      const bool opened = window.openSong(QString::fromUtf8(fixture.c_str()), &openError);
      check(opened, "B: the FF7 prelude fixture opens (it carries the sample bank)",
            openError.toStdString());
      // THE USER'S SECOND COMPLAINT, as an assertion: clicking New Song must not lose the samples. Before the
      // fix this load failed (flattened_ is cleared by `newSong`, and no bank was handed over) and left the
      // prelude's timeline in the Player.
      window.newSong("ff7", 16);
      const akseq::mcp::StatusInfo afterNew = seam != nullptr ? seam->status() : akseq::mcp::StatusInfo{};
      check(!contains(afterNew.audioStatus, "no bank"), "B: New Song kept the session's sample bank",
            afterNew.audioStatus);
      check(afterNew.lastTick != 10048, "B: New Song replaced the prelude timeline",
            std::to_string(afterNew.lastTick));

      std::vector<std::string> report;
      QString error;
      const bool imported =
          window.importMidiForCheck(QString::fromStdWString(midiFile.wstring()), &report, &error);
      check(imported, "B: the MIDI imports", error.toStdString());
      checkPlayable(seam, report, "B", "FF7 sample bank");
      const ImportVerdict v = readVerdict(report);
      check(v.lastTick != 10048,
            "B: the player's timeline is NOT the prelude fixture's 10048 ticks", std::to_string(v.lastTick));
      check(stateValue(report, "expanded") == "1",
            "B: the panes are fed a timeline at all", stateValue(report, "expanded"));

      // THE FIRST EDIT RELOADS THE PLAYER (`applyModelChange` is the one place every edit commits through), and
      // an imported song has no image, so that reload survives only because the bank is carried as an
      // OVERRIDE. Without that, the song goes silent on the first note the user edits - the same class as the
      // reverb-change "bank disappeared" report, and a landmine the import fix would otherwise plant.
      //
      // `editSelfTest` drives delete/undo/redo/transpose and the mixer through the SHIPPING handlers; its
      // lines carry PASS/FAIL tokens, so "no FAIL line" is the verdict, and the seam then answers whether the
      // Player still has a bank at all.
      const std::vector<std::string> editLines = window.editSelfTest();
      bool editOk = true;
      for (const std::string& line : editLines) {
        if (contains(line, "FAIL")) {
          editOk = false;
          std::printf("  %s\n", line.c_str());
        }
      }
      check(editOk, "B: the edit self-test ran on the imported song");
      const akseq::mcp::StatusInfo afterEdit = seam != nullptr ? seam->status() : akseq::mcp::StatusInfo{};
      check(!contains(afterEdit.audioStatus, "no bank"),
            "B: an edit reloads the Player without losing the bank", afterEdit.audioStatus);
      check(afterEdit.lastTick > 0 && afterEdit.lastTick != 10048,
            "B: the timeline after an edit is still the imported song's",
            std::to_string(afterEdit.lastTick));
    }

    delete seam;
  }

  // The probe's own temp files; nothing the user supplied.
  std::error_code ignored;
  std::filesystem::remove(midiFile, ignored);
  std::filesystem::remove(settingsFile, ignored);

  std::printf("\n");
  if (g_failures == 0) {
    std::printf("gate_midi_import: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("gate_midi_import: FAIL (%d of %d checks failed)\n", g_failures, g_checks);
  return 1;
}
