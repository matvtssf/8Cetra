// SongPanel — the Song tab: modern web-inspired dashboard readout for loaded song facts
// and audio hardware budget.
//
// THE TAB IS A MODERN DASHBOARD READOUT. Refactored from the old Win32 property form into a
// web-inspired layout: a prominent hero card with song identity and sound engine badges, a top row of
// KPI metric cards (runtime length, tempo, active tracks, sequence note events), and a two-column grid
// detailing the SPU sample memory (ARAM) budget with breakdown, the music system driver architecture,
// hardware DSP reverb configuration, and playback loop structure.
//
// Every colour comes from Theme (docs/16 §16.6) and every user-visible word from `akseq::loc::tr`.

#pragma once

#include "theme.h"

#include <QString>
#include <QWidget>

#include <cstdint>

class QFrame;
class QLabel;
class QPushButton;
class QScrollArea;

namespace akseq::ui {

// Everything the Song tab shows, as plain facts.
struct SongFacts {
  bool loaded = false;
  QString title;          // the song's title, as shown
  QString fileName;       // the source file's name
  QString bankName;       // e.g. "FF7 sample bank", or empty
  QString bankSource;     // where the bank came from
  QString driverId;       // "ff7" etc.
  int trackCount = 0;     // the sequence's track count
  int noteCount = 0;
  int channelsUsed = 0;   // distinct hardware channels the song's tracks land on
  int channelsBudget = 0; // the driver's channel budget
  long long aramUsedBytes = 0;
  long long aramTotalBytes = 0;
  long long aramBankBytes = 0;
  long long aramDriverBytes = 0;   // an estimate
  long long aramOpcodesBytes = 0;
  long long aramEchoBytes = 0;
  int reverbType = 0;
  bool reverbDerived = false;
  double reverbDerivedDelayMs = 80.0;
  int maxTracks = 0;               // the driver's limit
  double lengthSeconds = 0.0;
  double bpm = 0.0;
  bool hasLoop = false;
  std::int32_t loopStart = 0;
  std::int32_t loopEnd = 0;
  bool dirty = false;              // unsaved edits
};

class SongPanel : public QWidget {
  Q_OBJECT

 public:
  explicit SongPanel(const Theme& theme, QWidget* parent = nullptr);
  void setTheme(const Theme& theme);
  void setFacts(const SongFacts& facts);
  void retranslate();
  [[nodiscard]] QString summary() const;

 signals:
  void driverChangeRequested(const QString& driverId);
  void reverbRequested();

 private:
  class AramMeter;
  class DriverDropDown;
  class DriverMenu;

  void build();
  void applyStyle();
  void refresh();
  void openDriverMenu();

  Theme theme_ = Theme::dark();
  SongFacts facts_;

  QScrollArea* scrollArea_ = nullptr;
  QWidget* contentWidget_ = nullptr;

  // Hero Card
  QFrame* heroCard_ = nullptr;
  QLabel* heroTitle_ = nullptr;
  QLabel* heroFileName_ = nullptr;
  QLabel* heroBankName_ = nullptr;
  QLabel* heroVersionBadge_ = nullptr;
  QLabel* heroSystemBadge_ = nullptr;
  QLabel* heroStatusBadge_ = nullptr;

  // KPI Metric Tiles
  QLabel* kpiLengthValue_ = nullptr;
  QLabel* kpiLengthUnit_ = nullptr;
  QLabel* kpiTempoValue_ = nullptr;
  QLabel* kpiTempoUnit_ = nullptr;
  QLabel* kpiTracksValue_ = nullptr;
  QLabel* kpiNotesValue_ = nullptr;

  // Sound Engine Driver Card
  QFrame* driverCard_ = nullptr;
  DriverDropDown* driverDown_ = nullptr;
  DriverMenu* menu_ = nullptr;
  QLabel* driverArchBadge_ = nullptr;
  QLabel* driverAkaoVer_ = nullptr;

  // SPU Sample Memory (ARAM) Card
  QFrame* aramCard_ = nullptr;
  QLabel* aramStatusBadge_ = nullptr;
  QLabel* aramBudgetVal_ = nullptr;
  AramMeter* meter_ = nullptr;
  QLabel* aramBankVal_ = nullptr;
  QLabel* aramOpcodesVal_ = nullptr;
  QLabel* aramDriverVal_ = nullptr;
  QLabel* aramEchoVal_ = nullptr;

  // DSP Reverb & Echo Card
  QFrame* reverbCard_ = nullptr;
  QPushButton* reverbButton_ = nullptr;
  QLabel* reverbDelayVal_ = nullptr;
  QLabel* reverbBufferVal_ = nullptr;

  // Playback & Loop Structure Card
  QFrame* loopCard_ = nullptr;
  QLabel* loopBadge_ = nullptr;
  QLabel* loopRangeVal_ = nullptr;
  QLabel* polyphonyVal_ = nullptr;
  QLabel* docStateVal_ = nullptr;
};

}  // namespace akseq::ui
