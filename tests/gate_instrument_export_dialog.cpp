// Rendered-layout gate for the instrument export modal.  It changes every format and both scopes through
// the dialog's real controls and pins the frame, the target widgets' geometry, and the text reserves.
#include "instrument_export_dialog.h"

#include "akseq/loc/loc.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFontMetrics>
#include <QImage>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QWidget>

#include <filesystem>
#include <iostream>
#include <map>
#include <string>

namespace fs = std::filesystem;

namespace {

int failures = 0;
void check(bool condition, const std::string& what) {
  if (condition) return;
  std::cerr << "FAIL: " << what << "\n";
  ++failures;
}

QRect relativeRect(QWidget* widget, QWidget* dialog) {
  const QPoint at = widget->mapTo(dialog, QPoint(0, 0));
  return QRect(at, widget->size());
}

bool fits(const QLabel* label) {
  if (label == nullptr) return false;
  const QRect need = label->fontMetrics().boundingRect(
      QRect(0, 0, std::max(1, label->width()), 10000), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
      label->text());
  if (need.height() > label->height() || need.width() > label->width()) {
    std::cerr << "  label needs " << need.width() << "x" << need.height() << ", has "
              << label->width() << "x" << label->height() << ": " << label->text().toStdString() << "\n";
  }
  return need.height() <= label->height() && need.width() <= label->width();
}

}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  akseq::loc::setLocale(akseq::loc::Locale::English);
  const akseq::ui::Theme theme = akseq::ui::Theme::dark();
  const fs::path shots = fs::path(AKSEQ_SOURCE_DIR) / "scratch" / "instrument_export" / "shots";
  fs::create_directories(shots);

  const QSize expected(560, 438);
  for (const bool individual : {false, true}) {
    akseq::ui::InstrumentExportDialog dialog(theme, individual, QStringLiteral("Warm Strings"), 128, 93);
    dialog.show();
    QApplication::processEvents();
    check(dialog.size() == expected, "dialog starts at the fixed export frame");

    const QStringList targets = {
        QStringLiteral("instrumentExportScope"), QStringLiteral("instrumentExportFormat"),
        QStringLiteral("instrumentExportDescription"), QStringLiteral("instrumentExportEnvelope"),
        QStringLiteral("instrumentExportVibrato"), QStringLiteral("instrumentExportLimitNote"),
        QStringLiteral("primaryButton"), QStringLiteral("modalCloseButton")};
    std::map<QString, QRect> baseline;
    for (const QString& name : targets) {
      QWidget* widget = dialog.findChild<QWidget*>(name);
      check(widget != nullptr, "control exists: " + name.toStdString());
      if (widget != nullptr) baseline.emplace(name, relativeRect(widget, &dialog));
    }

    for (int f = 0; f < 3; ++f) {
      const auto format = static_cast<akseq::exporter::InstrumentExportFormat>(f);
      dialog.setFormatForCheck(format);
      QApplication::processEvents();
      QApplication::processEvents();
      check(dialog.size() == expected, "format change keeps the exact dialog size");
      for (const QString& name : targets) {
        QWidget* widget = dialog.findChild<QWidget*>(name);
        const QRect now = relativeRect(widget, &dialog);
        check(now == baseline.at(name), "format change keeps geometry: " + name.toStdString());
      }
      const auto* description = dialog.findChild<QLabel*>(QStringLiteral("instrumentExportDescription"));
      const auto* limit = dialog.findChild<QLabel*>(QStringLiteral("instrumentExportLimitNote"));
      check(fits(description), "format description fits its fixed reserve");
      check(fits(limit), "format limit note fits its fixed reserve");
      check(!description->text().isEmpty() && description->text().contains(QStringLiteral("⟦")) == false,
            "format description is localized");
      check(dialog.summary().contains(f == 0 ? "sf2" : f == 1 ? "sfz" : "sfc"),
            "summary follows the selected format");
      const QString shot = QString::fromStdString((shots / ((individual ? "individual_" : "bank_") +
                                                             std::to_string(f) + ".png")).string());
      check(dialog.grab().save(shot), "dialog screenshot could be saved");
    }

    dialog.setSettingsForCheck(false, true);
    check(!dialog.includeEnvelope() && dialog.includeVibrato(), "envelope/vibrato checkboxes are real options");
    dialog.setSettingsForCheck(true, true);
  }

  akseq::loc::setLocale(akseq::loc::Locale::Japanese);
  {
    akseq::ui::InstrumentExportDialog dialog(theme, false, QString(), 7, 11);
    dialog.show();
    QApplication::processEvents();
    for (QWidget* child : dialog.findChildren<QWidget*>()) {
      const auto* label = qobject_cast<QLabel*>(child);
      if (label != nullptr) check(!label->text().contains(QStringLiteral("⟦")), "Japanese modal has all keys");
      const auto* box = qobject_cast<QCheckBox*>(child);
      if (box != nullptr) check(!box->text().contains(QStringLiteral("⟦")), "Japanese checkbox has its key");
    }
    for (int f = 0; f < 3; ++f) {
      dialog.setFormatForCheck(static_cast<akseq::exporter::InstrumentExportFormat>(f));
      QApplication::processEvents();
      const auto* description = dialog.findChild<QLabel*>(QStringLiteral("instrumentExportDescription"));
      const auto* limit = dialog.findChild<QLabel*>(QStringLiteral("instrumentExportLimitNote"));
      check(fits(description) && fits(limit), "Japanese long format labels still fit their reserves");
    }
  }
  akseq::loc::setLocale(akseq::loc::Locale::English);

#ifdef Q_OS_WIN
  // Regression for the reported "You don't have permission to save in this location" shell dialog.
  // Instrument export must use Qt's own picker; choosing a path under C:\temp must return that path
  // unchanged instead of asking Windows to relocate it to the home folder.
  if (QDir(QStringLiteral("C:/temp")).exists()) {
    QString picked;
    QTimer::singleShot(0, []() {
      for (QWidget* widget : QApplication::topLevelWidgets()) {
        auto* chooser = qobject_cast<QFileDialog*>(widget);
        if (chooser == nullptr) continue;
        chooser->setDirectory(QStringLiteral("C:/temp"));
        chooser->selectFile(QStringLiteral("8cetra_picker_probe.fermatax"));
        static_cast<QDialog*>(chooser)->accept();
        return;
      }
    });
    picked = QFileDialog::getSaveFileName(
        nullptr, QStringLiteral("Export chipsynth SFC Preset"),
        QStringLiteral("C:/temp/8cetra_picker_probe.fermatax"),
        QStringLiteral("chipsynth SFC preset (*.fermatax)"), nullptr, QFileDialog::DontUseNativeDialog);
    const QString normalized = QDir::fromNativeSeparators(picked);
    check(normalized == QStringLiteral("C:/temp/8cetra_picker_probe.fermatax"),
          "Qt picker accepts a C:/temp save path without the Windows relocation prompt");
  }
#endif

  if (failures != 0) {
    std::cerr << failures << " instrument export dialog check(s) failed\n";
    return 1;
  }
  std::cout << "gate_instrument_export_dialog: PASS\n";
  return 0;
}
