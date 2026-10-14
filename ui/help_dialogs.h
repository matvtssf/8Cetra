#pragma once

#include <QDialog>
#include <QString>

namespace akseq::ui {

struct Theme;

// The Preferences dialog, opened from File -> Preferences.
// Intentionally blank inside as requested: "nothing will be in the preferences menu yet, leave it blank".
class PreferencesDialog : public QDialog {
  Q_OBJECT

 public:
  explicit PreferencesDialog(const Theme& theme, QWidget* parent = nullptr);

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  const Theme& theme_;
};

// The About dialog, opened from Help -> About.
// Displays the application name, pre-1.0 version string, description, and build metadata.
class AboutDialog : public QDialog {
  Q_OBJECT

 public:
  explicit AboutDialog(const Theme& theme, QWidget* parent = nullptr);

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  const Theme& theme_;
};

// The Help dialog (controls and shortcuts), opened from Help -> Help... or F1.
class HelpDialog : public QDialog {
  Q_OBJECT

 public:
  explicit HelpDialog(const Theme& theme, QWidget* parent = nullptr);

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  const Theme& theme_;
};

}  // namespace akseq::ui
