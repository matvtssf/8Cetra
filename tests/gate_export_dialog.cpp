// gate_export_dialog — verifies that ExportDialog shows only the rows that apply to each active
// tab and native output format (with no orphaned QFormLayout labels and no stray self-contained
// toggle on MID/SF2, WAV, FF7, FF9, SPC, PSF2, IT, N64, or read-only drivers).

#include "export_dialog.h"
#include "theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTabBar>
#include <QTabWidget>

#include <cstdio>
#include <string>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& label, const std::string& detail = {}) {
  if (cond) {
    std::printf("PASS: %s\n", label.c_str());
  } else {
    ++gFailures;
    if (detail.empty()) {
      std::printf("FAIL: %s\n", label.c_str());
    } else {
      std::printf("FAIL: %s (%s)\n", label.c_str(), detail.c_str());
    }
  }
}

struct ExpectedRows {
  bool title = false;
  bool artist = false;
  bool comment = false;
  bool system = false;
  bool selfContained = false;
  bool length = false;
  bool fade = false;
  bool includeSf2 = false;
  bool midiOptions = false;
};

struct Controls {
  QTabWidget* tabs = nullptr;
  QFormLayout* form = nullptr;
  QLineEdit* title = nullptr;
  QLineEdit* artist = nullptr;
  QLineEdit* comment = nullptr;
  QLabel* system = nullptr;
  QCheckBox* selfContained = nullptr;
  QLabel* lockWarning = nullptr;
  QSpinBox* length = nullptr;
  QSpinBox* fade = nullptr;
  QCheckBox* includeSf2 = nullptr;
  QPushButton* midiOptions = nullptr;
  QLabel* midiSummary = nullptr;
  QLabel* midiWrap = nullptr;
};

Controls findControls(akseq::ui::ExportDialog& dlg) {
  Controls c;
  c.tabs = dlg.findChild<QTabWidget*>(QStringLiteral("exportFormatTabs"));
  c.form = dlg.findChild<QFormLayout*>();
  c.title = dlg.findChild<QLineEdit*>(QStringLiteral("exportTitle"));
  c.artist = dlg.findChild<QLineEdit*>(QStringLiteral("exportArtist"));
  c.comment = dlg.findChild<QLineEdit*>(QStringLiteral("exportComment"));
  c.system = dlg.findChild<QLabel*>(QStringLiteral("openCardBadge"));
  c.selfContained = dlg.findChild<QCheckBox*>(QStringLiteral("exportSelfContained"));
  c.lockWarning = dlg.findChild<QLabel*>(QStringLiteral("exportLockWarning"));
  c.length = dlg.findChild<QSpinBox*>(QStringLiteral("exportLength"));
  c.fade = dlg.findChild<QSpinBox*>(QStringLiteral("exportFadeout"));
  c.includeSf2 = dlg.findChild<QCheckBox*>(QStringLiteral("exportIncludeSf2"));
  c.midiOptions = dlg.findChild<QPushButton*>(QStringLiteral("exportMidiOptions"));
  c.midiSummary = nullptr;
  if (c.form != nullptr && c.midiOptions != nullptr) {
    for (int r = 0; r < c.form->rowCount(); ++r) {
      QLayoutItem* item = c.form->itemAt(r, QFormLayout::FieldRole);
      if (item == nullptr || item->layout() == nullptr) continue;
      if (item->layout()->indexOf(c.midiOptions) >= 0) {
        for (int k = 0; k < item->layout()->count(); ++k) {
          if (auto* lbl = qobject_cast<QLabel*>(item->layout()->itemAt(k)->widget())) {
            c.midiSummary = lbl;
            break;
          }
        }
        break;
      }
    }
  }
  c.midiWrap = dlg.findChild<QLabel*>(QStringLiteral("exportMidiWrapWarning"));
  return c;
}

bool selectTab(Controls& c, akseq::ui::ExportFormat fmt) {
  if (c.tabs == nullptr) return false;
  for (int i = 0; i < c.tabs->count(); ++i) {
    if (c.tabs->tabBar()->tabData(i).toInt() == static_cast<int>(fmt)) {
      c.tabs->setCurrentIndex(i);
      QApplication::processEvents();
      return true;
    }
  }
  return false;
}

void checkFieldAndLabel(const Controls& c, QWidget* field, bool wantVisible,
                        const std::string& label) {
  if (field == nullptr) {
    check(false, label + " exists");
    return;
  }
  const bool gotVisible = field->isVisible();
  check(gotVisible == wantVisible, label + (wantVisible ? " visible" : " hidden"),
        gotVisible ? "was visible" : "was hidden");
  if (c.form != nullptr) {
    if (QWidget* buddy = c.form->labelForField(field); buddy != nullptr) {
      const bool buddyVisible = buddy->isVisible();
      check(buddyVisible == wantVisible,
            label + " label" + (wantVisible ? " visible" : " hidden"),
            buddyVisible ? "was visible" : "was hidden");
    }
  }
}

void verifyRows(const std::string& caseName, const Controls& c, const ExpectedRows& e) {
  checkFieldAndLabel(c, c.title, e.title, caseName + " title");
  checkFieldAndLabel(c, c.artist, e.artist, caseName + " artist");
  checkFieldAndLabel(c, c.comment, e.comment, caseName + " comment");
  checkFieldAndLabel(c, c.system, e.system, caseName + " system");
  checkFieldAndLabel(c, c.selfContained, e.selfContained, caseName + " selfContained");
  checkFieldAndLabel(c, c.length, e.length, caseName + " length");
  checkFieldAndLabel(c, c.fade, e.fade, caseName + " fade");
  if (e.fade && c.fade != nullptr) {
    check(c.fade->isEnabled(), caseName + " fade enabled when visible");
  }
  checkFieldAndLabel(c, c.includeSf2, e.includeSf2, caseName + " includeSf2");
  if (c.midiOptions != nullptr) {
    check(c.midiOptions->isVisible() == e.midiOptions,
          caseName + " midiOptions" + (e.midiOptions ? " visible" : " hidden"));
  } else {
    check(false, caseName + " midiOptions exists");
  }
  if (c.midiSummary != nullptr) {
    check(c.midiSummary->isVisible() == e.midiOptions,
          caseName + " midiSummary" + (e.midiOptions ? " visible" : " hidden"));
  } else {
    check(false, caseName + " midiSummary exists");
  }
  if (c.midiWrap != nullptr && !e.midiOptions) {
    check(!c.midiWrap->isVisible(), caseName + " midiWrap hidden off MID/SF2 tab");
  }
  if (c.lockWarning != nullptr && !e.system) {
    check(!c.lockWarning->isVisible(), caseName + " lockWarning hidden off native tab");
  }
}

void maybeSaveShot(akseq::ui::ExportDialog& dlg, const QString& shotDir, const QString& filename) {
  if (shotDir.isEmpty()) return;
  QDir().mkpath(shotDir);
  QApplication::processEvents();
  const QString fullPath = QDir(shotDir).filePath(filename);
  dlg.grab().save(fullPath);
  std::printf("SHOT: %s\n", fullPath.toUtf8().constData());
}

void testDriver(const akseq::ui::Theme& theme, const char* driverId, bool expectNativeTab,
                const ExpectedRows& nativeExpected, const QString& shotDir,
                const QString& nativeShot = QString(), const QString& midShot = QString(),
                const QString& wavShot = QString()) {
  const std::string id(driverId);
  akseq::ui::ExportDialog dlg(theme, QStringLiteral("Test Song"), QString::fromStdString(id),
                              120.0, QString::fromStdString(id));
  dlg.show();
  QApplication::processEvents();
  Controls c = findControls(dlg);
  check(c.tabs != nullptr && c.form != nullptr, id + " has tabs and form");

  const QSize initialSize = dlg.size();
  const QRect initialTabsRect = c.tabs != nullptr ? c.tabs->geometry() : QRect();
  auto* buttons = dlg.findChild<QDialogButtonBox*>();
  const QRect initialButtonsRect = buttons != nullptr ? buttons->geometry() : QRect();

  const auto rectStr = [](const QRect& r) {
    return std::to_string(r.x()) + "," + std::to_string(r.y()) + " " + std::to_string(r.width()) +
           "x" + std::to_string(r.height());
  };
  const auto checkGeom = [&](const std::string& label, const QRect& got, const QRect& want) {
    check(got == want, label, "got=" + rectStr(got) + " want=" + rectStr(want));
  };

  const bool hasNative = selectTab(c, akseq::ui::ExportFormat::Psf);
  check(hasNative == expectNativeTab, id + (expectNativeTab ? " has native tab" : " omits native tab"));
  if (expectNativeTab && (id == "genesis" || id == "segacd" || id == "genesis32x")) {
    check(dlg.formatTabText() == QStringLiteral("VGM"), id + " native tab must be labelled VGM");
  }
  if (expectNativeTab && hasNative) {
    verifyRows(id + "/native", c, nativeExpected);
    check(dlg.size() == initialSize, id + "/native keeps fixed size");
    if (c.tabs != nullptr) checkGeom(id + "/native keeps tab bar pinned", c.tabs->geometry(), initialTabsRect);
    if (buttons != nullptr) checkGeom(id + "/native keeps buttons pinned", buttons->geometry(), initialButtonsRect);
    if (!nativeShot.isEmpty()) maybeSaveShot(dlg, shotDir, nativeShot);
  }

  check(selectTab(c, akseq::ui::ExportFormat::MidiSf2), id + " has MID/SF2 tab");
  ExpectedRows midExpected;
  midExpected.includeSf2 = true;
  midExpected.midiOptions = true;
  verifyRows(id + "/mid", c, midExpected);
  check(dlg.size() == initialSize, id + "/mid keeps fixed size");
  if (c.tabs != nullptr) checkGeom(id + "/mid keeps tab bar pinned", c.tabs->geometry(), initialTabsRect);
  if (buttons != nullptr) checkGeom(id + "/mid keeps buttons pinned", buttons->geometry(), initialButtonsRect);
  if (!midShot.isEmpty()) maybeSaveShot(dlg, shotDir, midShot);

  check(selectTab(c, akseq::ui::ExportFormat::Wav), id + " has WAV tab");
  ExpectedRows wavExpected;
  wavExpected.length = true;
  wavExpected.fade = true;
  verifyRows(id + "/wav", c, wavExpected);
  check(dlg.size() == initialSize, id + "/wav keeps fixed size");
  if (c.tabs != nullptr) checkGeom(id + "/wav keeps tab bar pinned", c.tabs->geometry(), initialTabsRect);
  if (buttons != nullptr) checkGeom(id + "/wav keeps buttons pinned", buttons->geometry(), initialButtonsRect);
  if (!wavShot.isEmpty()) maybeSaveShot(dlg, shotDir, wavShot);
}

}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  const QString shotDir = qEnvironmentVariable("AKSEQ_EXPORT_SHOT_DIR");
  const akseq::ui::Theme theme = akseq::ui::Theme::dark();

  ExpectedRows psf1Overlay;
  psf1Overlay.title = true;
  psf1Overlay.artist = true;
  psf1Overlay.comment = true;
  psf1Overlay.system = true;
  psf1Overlay.selfContained = true;
  psf1Overlay.length = true;
  psf1Overlay.fade = true;

  ExpectedRows psf1NoToggle = psf1Overlay;
  psf1NoToggle.selfContained = false;

  ExpectedRows spcRows;
  spcRows.title = true;
  spcRows.system = true;

  ExpectedRows systemOnly;
  systemOnly.system = true;

  testDriver(theme, "ff8", true, psf1Overlay, shotDir, QStringLiteral("export_ff8_psf.png"),
             QStringLiteral("export_ff8_mid.png"), QStringLiteral("export_ff8_wav.png"));
  testDriver(theme, "ff7", true, psf1NoToggle, shotDir, QStringLiteral("export_ff7_psf.png"));
  testDriver(theme, "ff9", true, psf1NoToggle, shotDir);
  testDriver(theme, "ff4", true, spcRows, shotDir, QStringLiteral("export_ff4_spc.png"));
  testDriver(theme, "ffx", true, systemOnly, shotDir);
  testDriver(theme, "it", true, systemOnly, shotDir, QStringLiteral("export_it_module.png"));
  testDriver(theme, "n64", true, systemOnly, shotDir);
  testDriver(theme, "gc", false, systemOnly, shotDir, QString(),
             QStringLiteral("export_gc_mid.png"));
  testDriver(theme, "genesis", true, systemOnly, shotDir);
  testDriver(theme, "segacd", true, systemOnly, shotDir);
  testDriver(theme, "genesis32x", true, systemOnly, shotDir);
  testDriver(theme, "ff1", false, systemOnly, shotDir);

  if (gFailures == 0) {
    std::printf("gate_export_dialog: ALL PASSED\n");
    return 0;
  }
  std::printf("gate_export_dialog: %d FAILURE(S)\n", gFailures);
  return 1;
}
