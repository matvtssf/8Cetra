#include "effect_rack_view.h"
#include "cakewalk_zoom_widget.h"
#include "effect_names.h"  // the effect words the user reads (catalog), not the format identifiers
#include "knob.h"
#include "lfo_picker.h"
#include "piano_roll_view.h"
#include "dialog_chrome.h"
#include <QListWidget>
#include <QMenu>
#include <QToolButton>
#include <QWindow>

#include "akseq/edit/effect_nodes.h"
#include "akseq/edit/level_nodes.h"
#include "akseq/edit/node_shape.h"
// ninSpcTempoPeriodFor: an N-SPC document's tempo vcmd converted to the model's period, so the Tempo page reads
// the source dialect through the bridge's own law instead of finding no 0xE8 event (docs/132 §2.3).
#include "akseq/codec/snes/ninspc_to_akao.h"
#include "akseq/codec/n64/conker.h"
#include "akseq/chip/spu_reverb.h"
#include "akseq/chip/spu2_reverb.h"
#include "akseq/play/lfo_forms.h"
#include "akseq/play/n64_reverb.h"
#include "akseq/play/player.h"  // lfoRateHzForCode: the Player's own LFO rate law, so the scope zooms with the timeline
#include "akseq/edit/modulation.h"
#include "akseq/edit/song_edit.h"  // bpmForPeriod — the tempo band reads the same conversion the player does
#include "akseq/loc/loc.h"
#include "akseq/view/song_layout.h"  // the bar grid the track list draws

#include <memory>
#include <utility>

#include <QElapsedTimer>
#include <QFontMetrics>
#include <QComboBox>
#include <QCheckBox>
#include <QFormLayout>
#include <QIntValidator>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QHideEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QShowEvent>
#include <QWheelEvent>
#include <QSignalBlocker>
#include <QStringList>
#include <QStyleOptionTab>
#include <QTimer>
#include <QHBoxLayout>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabBar>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>
#include <functional>
#include <limits>
#include <string>
#include <unordered_set>

namespace akseq::ui {

using akseq::edit::EffectKind;
using akseq::edit::EffectLane;
using akseq::edit::EffectPoint;
using akseq::edit::EffectRackEntry;

namespace {

// One lane's height on the Main page, and the gap between lanes. The Win32 shell used the same shape and
// its comment records why the gap matters: lanes are not a fixed grid, and a lane drawn over the one above
// it hides an effect entirely.
constexpr int kLaneHeight = 46;
constexpr int kLaneGap = 6;
// The per-effect page's band: one effect with a whole page to itself, so it can afford to be readable.
constexpr int kBigLaneHeight = 120;
// The value strip above a per-effect band.
constexpr int kHeaderHeight = 34;
// The values are 0..127 for the AKAO effects; the velocity extension is 1..127 and the reverb is 16-bit.
// The Capcom LFO rate and portamento are full bytes (0..255) and use effectValueMax(kind) instead, so
// a lane's scale follows its own command rather than clamping a real 255 to the top of a 127 plot.
constexpr int kPlotPad = 6;
// THE TEMPO MAP, on the Main page. The user: "because it's also a timeline, maybe we can devote some
// vertical room for the tempo map." A band pinned to the BOTTOM of the page — always visible however
// many lanes the track has — carrying the song's own 0xE8 Tempo events as a step plot, which is what a
// tempo map is: the speed holds, then it changes.
constexpr int kTempoHeight = 30;

// -------------------------------------------------------------------------------------------------
// THE NODE EDITOR — item 4 of the 2026-10-20 round.
//
// The user: "we need the left pane that has the 'explanation' to lose all explanations, but replace it with
// drop downs, text fields with labels for each node's parameter that can be edited."
//
// So the left column of a per-effect page is an editor, not a story: one labelled control per parameter the
// selected node actually carries (a number field, or a drop-down where the value is an enumeration such as an
// LFO form or a mode selector). Read-only nodes show their kind and nothing else. The widgets are real Qt
// controls, so clicking a field and typing works exactly as it looks, and every commit goes through the same
// `RackNodeEdit` request a drag does.
// -------------------------------------------------------------------------------------------------

QString formatMbt(int tick, int tpb, int num) {
  tpb = std::max(1, tpb);
  num = std::max(1, num);
  const int perBar = tpb * num;
  const int bar = (tick / perBar) + 1;
  const int beat = ((tick % perBar) / tpb) + 1;
  const int within = tick % tpb;
  return QStringLiteral("%1:%2:%3")
      .arg(bar, 3, 10, QLatin1Char('0'))
      .arg(beat, 2, 10, QLatin1Char('0'))
      .arg(within, 3, 10, QLatin1Char('0'));
}

int parseMbt(const QString& str, int tpb, int num, int fallback) {
  tpb = std::max(1, tpb);
  num = std::max(1, num);
  const int perBar = tpb * num;
  const QString clean = str.trimmed();
  const QStringList parts = clean.split(QRegularExpression(QStringLiteral("[:./ ]")), Qt::SkipEmptyParts);
  if (parts.size() >= 3) {
    bool ok1 = false, ok2 = false, ok3 = false;
    const int bar = parts[0].toInt(&ok1);
    const int beat = parts[1].toInt(&ok2);
    const int within = parts[2].toInt(&ok3);
    if (ok1 && ok2 && ok3) {
      return std::max(0, (std::max(1, bar) - 1) * perBar + (std::max(1, beat) - 1) * tpb + std::max(0, within));
    }
  }
  if (parts.size() == 2) {
    bool ok1 = false, ok2 = false;
    const int bar = parts[0].toInt(&ok1);
    const int beat = parts[1].toInt(&ok2);
    if (ok1 && ok2) {
      return std::max(0, (std::max(1, bar) - 1) * perBar + (std::max(1, beat) - 1) * tpb);
    }
  }
  bool ok = false;
  const int raw = clean.toInt(&ok);
  if (ok) return std::max(0, raw);
  return fallback;
}

static QCursor makePencilCursor() {
  QPixmap px(24, 24);
  px.fill(Qt::transparent);
  QPainter p(&px);
  p.setRenderHint(QPainter::Antialiasing, true);
  QPolygonF tip;
  tip << QPointF(0, 0) << QPointF(6, 1) << QPointF(1, 6);
  p.setPen(Qt::NoPen);
  p.setBrush(QColor(25, 25, 25));
  p.drawPolygon(tip);

  QPolygonF wood;
  wood << QPointF(6, 1) << QPointF(10, 5) << QPointF(5, 10) << QPointF(1, 6);
  p.setBrush(QColor(225, 185, 135));
  p.drawPolygon(wood);

  QPolygonF body;
  body << QPointF(10, 5) << QPointF(18, 13) << QPointF(13, 18) << QPointF(5, 10);
  p.setBrush(QColor(245, 195, 35));
  p.setPen(QPen(QColor(50, 40, 10), 1.0));
  p.drawPolygon(body);

  QPolygonF ferrule;
  ferrule << QPointF(18, 13) << QPointF(20, 15) << QPointF(15, 20) << QPointF(13, 18);
  p.setBrush(QColor(180, 185, 190));
  p.setPen(QPen(QColor(70, 75, 80), 0.8));
  p.drawPolygon(ferrule);

  QPolygonF eraser;
  eraser << QPointF(20, 15) << QPointF(23, 18) << QPointF(18, 23) << QPointF(15, 20);
  p.setBrush(QColor(240, 110, 130));
  p.setPen(QPen(QColor(80, 20, 30), 1.0));
  p.drawPolygon(eraser);
  return QCursor(px, 0, 0);
}

static const QCursor& getPencilCursor() {
  static const QCursor cur = makePencilCursor();
  return cur;
}

struct EditorField {
  std::string id;
  QString label;
  int value = 0;
  int min = 0;
  int max = 0;
  bool combo = false;
  bool formPicker = false;
  bool readOnly = false;
  bool knob = false;
  bool isTick = false;
  QStringList options;            // display text, parallel to optionValues
  std::vector<int> optionValues;  // the values the drop-down entries stand for
};

class NodeEditorPanel : public QWidget {
 public:
  explicit NodeEditorPanel(QWidget* parent) : QWidget(parent) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(4, 2, 4, 2);
    outer->setSpacing(2);
    title_ = new QLabel(this);
    title_->setWordWrap(true);
    outer->addWidget(title_);

    scrollArea_ = new QScrollArea(this);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea_->setStyleSheet(QStringLiteral("QScrollArea { background: transparent; border: none; }"));
    auto* formContainer = new QWidget(scrollArea_);
    formContainer->setStyleSheet(QStringLiteral("background: transparent;"));
    form_ = new QFormLayout(formContainer);
    form_->setContentsMargins(0, 0, 2, 0);
    form_->setHorizontalSpacing(6);
    form_->setVerticalSpacing(2);
    form_->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    scrollArea_->setWidget(formContainer);
    outer->addWidget(scrollArea_, 1);
    setAutoFillBackground(false);
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    setFont(theme_.uiFont(-3));
    title_->setFont(theme_.uiFont(-3, true));
    title_->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.textDim.name()));
    update();
  }

  void setMeter(int tpb, int num) {
    ticksPerBeat_ = std::max(1, tpb);
    numerator_ = std::max(1, num);
  }

  void setRows(const QString& title, const std::vector<EditorField>& fields,
               std::function<void(const std::string&, int)> onEdit) {
    onEdit_ = std::move(onEdit);
    fields_ = fields;
    title_->setText(title);
    while (QLayoutItem* item = form_->takeAt(0)) {
      if (QWidget* widget = item->widget()) {
        // HIDE NOW, DELETE LATER. deleteLater() alone leaves the old rows PAINTING until the event loop runs,
        // and a synchronous rebuild (the shell's edit path) then shows them overlapping the new rows. Hiding is
        // safe inside a widget's own signal; deleting is not, which is why the deletion stays deferred.
        widget->hide();
        widget->deleteLater();
      }
      delete item;
    }
    edits_.clear();
    combos_.clear();
    pickers_.clear();
    knobs_.clear();
    bool knobsPlaced = false;
    for (const EditorField& field : fields) {
      if (field.knob) {
        if (!knobsPlaced) {
          knobsPlaced = true;
          auto* knobRowWidget = new QWidget(this);
          auto* knobHBox = new QHBoxLayout(knobRowWidget);
          knobHBox->setContentsMargins(0, 4, 0, 4);
          knobHBox->setSpacing(4);
          knobHBox->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

          for (const EditorField& kf : fields) {
            if (!kf.knob) continue;
            auto* knobCol = new QVBoxLayout();
            knobCol->setContentsMargins(0, 0, 0, 0);
            knobCol->setSpacing(2);
            knobCol->setAlignment(Qt::AlignHCenter);

            QString shortLabel = kf.label;
            if (kf.id == "adsrAttack") shortLabel = QStringLiteral("Att");
            else if (kf.id == "adsrDecay") shortLabel = QStringLiteral("Dec");
            else if (kf.id == "adsrSustainLevel") shortLabel = QStringLiteral("SusL");
            else if (kf.id == "adsrSustainRate") shortLabel = QStringLiteral("SusR");
            else if (kf.id == "adsrRelease") shortLabel = QStringLiteral("Rel");

            auto* kLabel = new QLabel(shortLabel, knobRowWidget);
            kLabel->setFont(theme_.uiFont(-4, true));
            kLabel->setAlignment(Qt::AlignCenter);
            kLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.textDim.name()));
            kLabel->setToolTip(kf.label);
            knobCol->addWidget(kLabel, 0, Qt::AlignHCenter);

            auto* knob = new Knob(theme_, kf.max, [this, id = kf.id](int value) {
              if (onEdit_ == nullptr) return;
              onEdit_(id, value);
            }, knobRowWidget, 28);
            knob->setValue(std::clamp(kf.value, kf.min, kf.max));
            knob->setTheme(theme_);
            // (The body disc this used to switch off is gone from the knob itself as of the 2026-10-24 flat
            // redesign; the comment that lived here said "remove black circular background".)
            knob->setEnabled(!kf.readOnly);
            knobs_.push_back(knob);
            knobCol->addWidget(knob, 0, Qt::AlignHCenter);

            knobHBox->addLayout(knobCol);
          }
          form_->addRow(knobRowWidget);
        }
        continue;
      }
      auto* label = new QLabel(field.label, this);
      label->setFont(theme_.uiFont(-3));
      label->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.textPrimary.name()));
      if (field.formPicker) {
        auto* picker = new LfoShapeButton(this);
        picker->setTheme(theme_);
        picker->setForm(field.value);
        if (field.readOnly) picker->setEnabled(false);
        const std::string id = field.id;
        connect(picker, &LfoShapeButton::formChosen, this, [this, id, field](int form) {
          if (field.readOnly || onEdit_ == nullptr) return;
          onEdit_(id, form);
        });
        pickers_.push_back(picker);
        edits_.push_back(nullptr);
        combos_.push_back(nullptr);
        form_->addRow(label, picker);
      } else if (field.combo) {
        auto* combo = new QComboBox(this);
        combo->setFont(theme_.uiFont(-3));
        for (int i = 0; i < field.options.size(); ++i) {
          const int value = i < static_cast<int>(field.optionValues.size()) ? field.optionValues[i] : i;
          combo->addItem(field.options[i], value);
        }
        const auto at = std::find(field.optionValues.begin(), field.optionValues.end(), field.value);
        if (at != field.optionValues.end()) {
          combo->setCurrentIndex(static_cast<int>(std::distance(field.optionValues.begin(), at)));
        }
        const std::string id = field.id;
        connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, combo, id]() {
          if (onEdit_ == nullptr) return;
          const int value = combo->currentData().toInt();
          onEdit_(id, value);
        });
        combos_.push_back(combo);
        edits_.push_back(nullptr);
        form_->addRow(label, combo);
      } else if (field.isTick) {
        auto* edit = new QLineEdit(formatMbt(field.value, ticksPerBeat_, numerator_), this);
        edit->setFont(theme_.uiFont(-3));
        edit->setMaximumWidth(80);
        edit->setToolTip(QString::fromStdString(akseq::loc::tr(
            "effect.edit.tickTooltip", {{"ticks", std::to_string(field.value)}})));
        if (field.readOnly) {
          edit->setReadOnly(true);
          edit->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.textFaint.name()));
        }
        const std::string id = field.id;
        connect(edit, &QLineEdit::editingFinished, this, [this, edit, id, field]() {
          if (field.readOnly) return;
          if (onEdit_ == nullptr) return;
          int value = parseMbt(edit->text(), ticksPerBeat_, numerator_, field.value);
          value = std::clamp(value, field.min, field.max);
          edit->setText(formatMbt(value, ticksPerBeat_, numerator_));
          edit->setToolTip(QString::fromStdString(akseq::loc::tr(
              "effect.edit.tickTooltip", {{"ticks", std::to_string(value)}})));
          if (value == field.value) return;
          onEdit_(id, value);
        });
        combos_.push_back(nullptr);
        edits_.push_back(edit);
        form_->addRow(label, edit);
      } else {
        auto* edit = new QLineEdit(QString::number(field.value), this);
        edit->setFont(theme_.uiFont(-3));
        edit->setValidator(new QIntValidator(field.min, field.max, edit));
        edit->setMaximumWidth(70);
        if (field.readOnly) {
          edit->setReadOnly(true);
          edit->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.textFaint.name()));
        }
        const std::string id = field.id;
        connect(edit, &QLineEdit::editingFinished, this, [this, edit, id, field]() {
          if (field.readOnly) return;
          if (onEdit_ == nullptr) return;
          bool ok = false;
          int value = edit->text().toInt(&ok);
          if (!ok) {
            edit->setText(QString::number(field.value));
            return;
          }
          value = std::clamp(value, field.min, field.max);
          edit->setText(QString::number(value));
          if (value == field.value) return;
          onEdit_(id, value);
        });
        combos_.push_back(nullptr);
        edits_.push_back(edit);
        form_->addRow(label, edit);
      }
    }
    updateGeometry();
  }

  void clear() {
    title_->clear();
    while (QLayoutItem* item = form_->takeAt(0)) {
      if (QWidget* widget = item->widget()) {
        // HIDE NOW, DELETE LATER. deleteLater() alone leaves the old rows PAINTING until the event loop runs,
        // and a synchronous rebuild (the shell's edit path) then shows them overlapping the new rows. Hiding is
        // safe inside a widget's own signal; deleting is not, which is why the deletion stays deferred.
        widget->hide();
        widget->deleteLater();
      }
      delete item;
    }
    edits_.clear();
    combos_.clear();
    pickers_.clear();
    knobs_.clear();
    fields_.clear();
    onEdit_ = nullptr;
  }

  [[nodiscard]] int fieldCount() const { return static_cast<int>(fields_.size()); }

  [[nodiscard]] QString report() const {
    QStringList parts;
    for (const EditorField& field : fields_) {
      parts << QStringLiteral("%1=%2").arg(QString::fromStdString(field.id)).arg(field.value);
    }
    return parts.join(QStringLiteral(";"));
  }

  // Set a field programmatically (the self-test seam). Returns false when no such field exists.
  bool setFieldValue(const std::string& id, int value) {
    for (std::size_t i = 0; i < fields_.size(); ++i) {
      EditorField& field = fields_[i];
      if (field.id != id) continue;
      field.value = std::clamp(value, field.min, field.max);
      if (field.knob) {
        int knobIdx = 0;
        for (const EditorField& other : fields_) {
          if (&other == &field) break;
          if (other.knob) ++knobIdx;
        }
        if (knobIdx < static_cast<int>(knobs_.size()) && knobs_[static_cast<std::size_t>(knobIdx)] != nullptr) {
          knobs_[static_cast<std::size_t>(knobIdx)]->setValue(field.value);
        }
      } else if (i < edits_.size() && edits_[i] != nullptr) {
        if (field.isTick) {
          edits_[i]->setText(formatMbt(field.value, ticksPerBeat_, numerator_));
        } else {
          edits_[i]->setText(QString::number(field.value));
        }
      }
      return true;
    }
    return false;
  }

  [[nodiscard]] const std::vector<EditorField>& fields() const noexcept { return fields_; }
  // The FORM picker readback: how many entries the modal would list. Says "none" when this node has no form.
  [[nodiscard]] QString pickerReport() const {
    if (pickers_.empty() || pickers_.front() == nullptr) return QStringLiteral("formPicker=0");
    return QStringLiteral("formPicker=1 entries=%1").arg(pickers_.front()->pickerEntryCountForCheck());
  }

 protected:
  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter p(this);
    p.fillRect(rect(), theme_.paneBg);
  }

 private:
  Theme theme_ = Theme::dark();
  QLabel* title_ = nullptr;
  QScrollArea* scrollArea_ = nullptr;
  QFormLayout* form_ = nullptr;
  std::function<void(const std::string&, int)> onEdit_;
  std::vector<EditorField> fields_;
  // Parallel to fields_: a numeric field has an edit and no combo, a drop-down the other way round.
  std::vector<QLineEdit*> edits_;
  std::vector<QComboBox*> combos_;
  std::vector<LfoShapeButton*> pickers_;
  std::vector<Knob*> knobs_;
  int ticksPerBeat_ = 48;
  int numerator_ = 4;
};

}  // namespace

// -------------------------------------------------------------------------------------------------
// LaneCanvas — one page's painting surface.
//
// It draws either every lane the track touches (Main) or one effect on a taller band (a per-effect tab),
// and both go through `paintLane`, so the two pages cannot draw the same curve differently. That is the
// whole reason there is one class rather than two: ui/effect_lanes_view.cpp draws the same curve again in
// the pane below, and three implementations of one line would be three opinions about it.
// -------------------------------------------------------------------------------------------------

// -------------------------------------------------------------------------------------------------
// SwitchInfoPanel — the left pane of an ON/OFF effect's page.
//
// The user, 2026-10-20: "maybe the on/off flags should have information in the left pane, maybe a preview
// picture of how it works (like sample offset shows a waveform where the sample before the loop point is
// chopped off) ... all of them can provide a brief explanation of what the effect does." So a switch page's
// selected node shows: the effect's name, the node's tick and state, ONE sentence about what the command does,
// and a small drawing of the mechanism. Their nodes are still selectable, draggable and deletable exactly like
// any other typed node - this panel replaces the field editor for a switch, it does not replace the gestures.
// -------------------------------------------------------------------------------------------------
namespace switch_info {

[[nodiscard]] inline const char* keyFor(EffectKind kind) noexcept {
  switch (kind) {
    case EffectKind::Slur: return "slur";
    case EffectKind::Legato: return "legato";
    case EffectKind::SampleOffset: return "sampleOffset";
    case EffectKind::Sustaining: return "sustaining";
    case EffectKind::PitchMod: return "pitchMod";
    case EffectKind::Noise: return "noise";
    case EffectKind::ReverbDepth: return "reverbDepth";
    case EffectKind::Sustain: return "sustain";
    default: return "unknown";
  }
}

}  // namespace switch_info

class SwitchInfoPanel : public QWidget {
 public:
  explicit SwitchInfoPanel(QWidget* parent) : QWidget(parent) { setAttribute(Qt::WA_StyledBackground, false); }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }
  void setInfo(EffectKind kind, bool on, std::int32_t tick, bool hasSelection) {
    kind_ = kind;
    on_ = on;
    tick_ = tick;
    hasSelection_ = hasSelection;
    update();
  }
  // THE PITCH-MOD PAIRING NOTE (2026-10-20 follow-up): on the PMOD page the current channel is the CARRIER, and
  // the hardware modulates it with the PREVIOUS channel. The user: "if track 2 is being modulated, then you
  // would put Track 1 as the modulator and put the sample name in it too." Tracks are shown 1-BASED (the
  // sequencer's own numbering), samples by the loaded bank's program name.
  void setPitchModPair(int carrierTrack, const QString& carrierSample, int modulatorTrack,
                       const QString& modulatorSample) {
    carrierTrack_ = carrierTrack;
    carrierSample_ = carrierSample;
    modulatorTrack_ = modulatorTrack;
    modulatorSample_ = modulatorSample;
    update();
  }
  [[nodiscard]] QString report() const {
    QStringList parts;
    parts << QStringLiteral("kind=%1").arg(QString::fromLatin1(switch_info::keyFor(kind_)));
    parts << QStringLiteral("selection=%1").arg(hasSelection_ ? 1 : 0);
    if (kind_ == EffectKind::PitchMod) {
      parts << QStringLiteral("carrierTrack=%1 carrierSample='%2' modulatorTrack=%3 modulatorSample='%4'")
                   .arg(carrierTrack_)
                   .arg(carrierSample_)
                   .arg(modulatorTrack_)
                   .arg(modulatorSample_);
    }
    return parts.join(QStringLiteral(" "));
  }

 protected:
  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const int w = width();
    p.setFont(theme_.uiFont(-1, true));
    p.setPen(theme_.textPrimary);
    const QString title = QString::fromStdString(akseq::loc::tr(
        std::string("effect.switch.") + switch_info::keyFor(kind_) + ".name"));
    p.drawText(QRect(4, 0, w - 8, 20), Qt::AlignLeft | Qt::AlignVCenter, title);
    if (hasSelection_) {
      const QString state = QString::fromStdString(akseq::loc::tr(on_ ? "instrument.switch.on" : "instrument.switch.off"));
      p.setPen(on_ ? theme_.accent : theme_.textFaint);
      p.drawText(QRect(4, 20, w - 8, 18), Qt::AlignLeft | Qt::AlignVCenter,
                 QStringLiteral("t%1  %2").arg(tick_).arg(state));
    }
    int y = 42;
    if (kind_ == EffectKind::PitchMod) {
      // Which channel is the carrier and which one modulates it, with the samples each is playing.
      const auto line = [&](const char* key, int track, const QString& sample) {
        QString text = QString::fromStdString(akseq::loc::tr(key));
        text.replace(QStringLiteral("{track}"), QString::number(track));
        text.replace(QStringLiteral("{sample}"), sample);
        p.setFont(theme_.uiFont(-3));
        p.setPen(track == carrierTrack_ ? theme_.textPrimary : theme_.textDim);
        p.drawText(QRect(4, y, w - 8, 15), Qt::AlignLeft | Qt::AlignVCenter, text);
        y += 15;
      };
      line("effect.switch.pitchMod.carrier", carrierTrack_, carrierSample_);
      if (modulatorTrack_ > 0) {
        line("effect.switch.pitchMod.modulator", modulatorTrack_, modulatorSample_);
      } else {
        p.setFont(theme_.uiFont(-3));
        p.setPen(theme_.textFaint);
        p.drawText(QRect(4, y, w - 8, 15), Qt::AlignLeft | Qt::AlignVCenter,
                   QString::fromStdString(akseq::loc::tr("effect.switch.pitchMod.noModulator")));
        y += 15;
      }
    }
    // THE PREVIEW DRAWING. Schematic on purpose: it explains the mechanism, not the song's values.
    const QRectF picture(4, y, w - 8, 40);
    paintPreview(p, picture);
    // THE ON/OFF LEGEND, IN THE LEFT PANE. The lane's own ON/OFF labels live in the gutter the pane covers on a
    // per-effect page, so a switch page showed two states in its lane and neither word here; the user asked for
    // them "in the left pane ... like the others". Drawn against the picture's right edge, ON above OFF, with
    // the node's state highlighted when one is selected.
    if (akseq::edit::isSwitchEffect(kind_)) {
      const QString onText = QString::fromStdString(akseq::loc::tr("effect.rack.on"));
      const QString offText = QString::fromStdString(akseq::loc::tr("effect.rack.off"));
      const QFontMetrics small(theme_.uiFont(-3));
      const int textW = std::max(small.horizontalAdvance(onText), small.horizontalAdvance(offText)) + 4;
      const QRect onRect(static_cast<int>(picture.right()) - textW, static_cast<int>(picture.top()) + 1,
                         textW, small.height());
      const QRect offRect(static_cast<int>(picture.right()) - textW,
                          static_cast<int>(picture.bottom()) - small.height() - 1, textW, small.height());
      p.setFont(theme_.uiFont(-3));
      p.setPen(hasSelection_ && on_ ? theme_.accent : theme_.textFaint);
      p.drawText(onRect, Qt::AlignRight | Qt::AlignVCenter, onText);
      p.setPen(hasSelection_ && !on_ ? theme_.accent : theme_.textFaint);
      p.drawText(offRect, Qt::AlignRight | Qt::AlignVCenter, offText);
    }
    // THE ONE SENTENCE. Wrapped by hand against the widget's width so the panel needs no child labels.
    const QString explain = QString::fromStdString(akseq::loc::tr(
        std::string("effect.switch.") + switch_info::keyFor(kind_) + ".explain"));
    p.setFont(theme_.uiFont(-3));
    p.setPen(theme_.textDim);
    const QFontMetrics metrics(theme_.uiFont(-3));
    p.drawText(QRect(4, y + 44, w - 8, height() - y - 44), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
               explain);
    (void)metrics;
  }

 private:
  void paintPreview(QPainter& p, const QRectF& area) {
    p.save();
    p.setPen(QPen(theme_.border, 1.0));
    p.setBrush(theme_.controlBg);
    p.drawRoundedRect(area, 5.0, 5.0);
    const QRectF plot = area.adjusted(7, 7, -7, -7);
    const QColor c = theme_.accent;
    p.setPen(QPen(c, 1.4));
    p.setBrush(Qt::NoBrush);
    const double mid = plot.center().y();
    switch (kind_) {
      case EffectKind::Slur:
      case EffectKind::Legato: {
        const double n1x = plot.left() + 10;
        const double n2x = plot.left() + plot.width() - 14;
        const double ny = mid + 5;
        p.setBrush(c);
        p.save();
        p.translate(n1x, ny);
        p.rotate(-20);
        p.drawEllipse(QPointF(0, 0), 4.5, 3.2);
        p.restore();
        p.save();
        p.translate(n2x, ny);
        p.rotate(-20);
        p.drawEllipse(QPointF(0, 0), 4.5, 3.2);
        p.restore();
        p.setPen(QPen(c, 1.2));
        p.drawLine(QPointF(n1x + 3.8, ny), QPointF(n1x + 3.8, ny - 14));
        p.drawLine(QPointF(n2x + 3.8, ny), QPointF(n2x + 3.8, ny - 14));
        if (kind_ == EffectKind::Slur) {
          p.setBrush(Qt::NoBrush);
          p.setPen(QPen(c, 1.5, Qt::SolidLine, Qt::RoundCap));
          QPainterPath slurPath;
          slurPath.moveTo(n1x + 4, ny - 15);
          slurPath.quadTo((n1x + n2x) / 2 + 4, ny - 24, n2x + 4, ny - 15);
          p.drawPath(slurPath);
        } else {
          p.setPen(QPen(c, 3.0, Qt::SolidLine, Qt::FlatCap));
          p.drawLine(QPointF(n1x + 3.8, ny - 13), QPointF(n2x + 3.8, ny - 13));
        }
        break;
      }
      case EffectKind::SampleOffset: {
        const double loopX = plot.left() + plot.width() * 0.38;
        p.fillRect(QRectF(loopX, plot.top() + 1, plot.right() - loopX, plot.height() - 2),
                   QColor(c.red(), c.green(), c.blue(), 30));
        QPainterPath wave;
        const int steps = 40;
        for (int i = 0; i <= steps; ++i) {
          const double x = plot.left() + (plot.width() * i) / steps;
          const double env = (x < loopX) ? 0.35 : 1.0;
          const double y = mid + std::sin(i * 0.75) * 8.0 * env;
          if (i == 0) wave.moveTo(x, y); else wave.lineTo(x, y);
        }
        p.setPen(QPen(c, 1.3));
        p.drawPath(wave);
        p.setPen(QPen(theme_.accentHover, 1.8));
        p.drawLine(QPointF(loopX, plot.top()), QPointF(loopX, plot.bottom()));
        break;
      }
      case EffectKind::Sustaining: {
        QPainterPath env;
        const double x0 = plot.left() + 4;
        const double xA = x0 + plot.width() * 0.15;
        const double xD = xA + plot.width() * 0.15;
        const double xR = x0 + plot.width() * 0.70;
        const double xEnd = plot.right() - 4;
        const double yTop = plot.top() + 4;
        const double ySus = mid - 1;
        const double yBot = plot.bottom() - 3;
        env.moveTo(x0, yBot);
        env.lineTo(xA, yTop);
        env.lineTo(xD, ySus);
        env.lineTo(xR, ySus);
        env.lineTo(xEnd, yBot);
        QPainterPath fill = env;
        fill.lineTo(x0, yBot);
        p.setBrush(QColor(c.red(), c.green(), c.blue(), 35));
        p.setPen(Qt::NoPen);
        p.drawPath(fill);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(c, 1.5));
        p.drawPath(env);
        p.setPen(QPen(theme_.textFaint, 1.0, Qt::DashLine));
        p.drawLine(QPointF(xR, plot.top()), QPointF(xR, plot.bottom()));
        break;
      }
      case EffectKind::PitchMod: {
        const double top = plot.top() + 8;
        const double bottom = plot.bottom() - 6;
        QPainterPath carrier;
        QPainterPath modulator;
        const int steps = 60;
        for (int i = 0; i <= steps; ++i) {
          const double t = static_cast<double>(i) / steps;
          const double x = plot.left() + t * plot.width();
          const double modVal = std::sin(t * 2.0 * 3.14159265);
          const double modY = bottom + modVal * 4.0;
          if (i == 0) modulator.moveTo(x, modY); else modulator.lineTo(x, modY);
          const double phase = t * 18.0 + modVal * 2.8;
          const double carY = top + std::sin(phase) * 5.0;
          if (i == 0) carrier.moveTo(x, carY); else carrier.lineTo(x, carY);
        }
        p.setPen(QPen(c, 1.4));
        p.drawPath(carrier);
        p.setPen(QPen(theme_.effectReverb, 1.2));
        p.drawPath(modulator);
        break;
      }
      case EffectKind::Noise: {
        QPainterPath noise;
        const int steps = 40;
        for (int i = 0; i <= steps; ++i) {
          const double x = plot.left() + (plot.width() * i) / steps;
          const double amp = (i % 2 == 0) ? 1.0 : -1.0;
          const double env = std::sin(3.14159 * i / steps);
          const double r = ((i * 37 + 13) % 19) / 19.0;
          const double y = mid + amp * (env * 12.0 * (0.4 + 0.6 * r));
          if (i == 0) noise.moveTo(x, y); else noise.lineTo(x, y);
        }
        p.setPen(QPen(c, 1.2));
        p.drawPath(noise);
        break;
      }
      case EffectKind::Sustain: {
        // THE PEDAL IS A TWO-STATE STEP: down while the pedal is held, up when it is released. Drawn like
        // the other switch pages, with the pedal's plate at the foot so the diagram names the control.
        const double x0 = plot.left() + 8;
        const double xMid = plot.center().x();
        const double x1 = plot.right() - 8;
        const double yDown = plot.top() + 4;
        const double yUp = plot.bottom() - 3;
        p.setPen(QPen(c, 2.0));
        p.drawLine(QPointF(x0, yUp), QPointF(xMid, yUp));
        p.drawLine(QPointF(xMid, yUp), QPointF(xMid, yDown));
        p.drawLine(QPointF(xMid, yDown), QPointF(x1, yDown));
        // the pedal plate under the step
        QRectF pedal(xMid - plot.width() * 0.10, plot.bottom() - 10, plot.width() * 0.20, 6);
        p.setBrush(QColor(c.red(), c.green(), c.blue(), 60));
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(pedal, 4.0, 4.0);
        break;
      }
      case EffectKind::ReverbDepth: {
        const double x0 = plot.left() + 8;
        p.setPen(QPen(c, 2.0));
        p.drawLine(QPointF(x0, plot.bottom() - 3), QPointF(x0, plot.top() + 3));
        const int numReflections = 12;
        p.setPen(QPen(c, 1.2));
        for (int i = 1; i <= numReflections; ++i) {
          const double rx = x0 + (plot.width() - 16) * (i / static_cast<double>(numReflections));
          const double h = (plot.height() - 8) * std::exp(-i * 0.28) * (((i * 17) % 7 + 3) / 10.0);
          p.drawLine(QPointF(rx, plot.bottom() - 3), QPointF(rx, plot.bottom() - 3 - h));
        }
        QPainterPath decayEnv;
        decayEnv.moveTo(x0, plot.top() + 3);
        for (int i = 1; i <= 20; ++i) {
          const double ex = x0 + (plot.width() - 16) * (i / 20.0);
          const double ey = plot.bottom() - 3 - (plot.height() - 8) * std::exp(-i * 0.22);
          decayEnv.lineTo(ex, ey);
        }
        p.setPen(QPen(theme_.textFaint, 1.0, Qt::DashLine));
        p.drawPath(decayEnv);
        break;
      }
      default:
        break;
    }
    p.restore();
  }

  Theme theme_ = Theme::dark();
  EffectKind kind_ = EffectKind::Slur;
  bool on_ = false;
  bool hasSelection_ = false;
  std::int32_t tick_ = 0;
  int carrierTrack_ = 1;
  QString carrierSample_;
  int modulatorTrack_ = 0;
  QString modulatorSample_;
};

class LaneCanvas : public QWidget {
 public:
  LaneCanvas(int page, QWidget* parent) : QWidget(parent), page_(page) {
    editor_ = new NodeEditorPanel(this);
    editor_->setTheme(theme_);
    editor_->hide();
    switchInfo_ = new SwitchInfoPanel(this);
    switchInfo_->setTheme(theme_);
    switchInfo_->hide();
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    if (editor_ != nullptr) editor_->setTheme(theme_);
    if (switchInfo_ != nullptr) switchInfo_->setTheme(theme_);
    update();
  }
  int scrollY_ = 0;
  void setScrollY(int sy) {
    if (scrollY_ == sy) return;
    scrollY_ = sy;
    update();
  }
  [[nodiscard]] int scrollY() const noexcept { return scrollY_; }
  [[nodiscard]] int totalContentHeight() const;
  void setModel(const akseq::codec::akao::Sequence* seq, int track) {
    seq_ = seq;
    track_ = track;
    rebuild();
  }
  // A HUB-DRIVEN SONG: the lanes come from the hub score, not from an AKAO event stream (docs/194 §194.21).
  void setHubTrack(std::shared_ptr<const akseq::hub::HubTrack> track) {
    hubTrack_ = std::move(track);
    rebuild();
  }
  void setHubTrackQuiet(std::shared_ptr<const akseq::hub::HubTrack> track) {
    hubTrack_ = std::move(track);
  }
  // The one effect this page shows. Ignored on the Main page.
  void setKind(EffectKind kind) {
    kind_ = kind;
    rebuild();
  }
  // THE TEMPO PAGE'S DRIVER RANGE (docs/92). Text only: the plot's y-scale stays the song's own tempo map so
  // the map remains readable; the RANGE is the fact the user asked to see beside it.
  void setDriverTempoRange(double minBpm, double maxBpm) {
    driverTempoMin_ = minBpm;
    driverTempoMax_ = maxBpm;
    update();
  }
  // Which hardware's vocabulary names the effect (Reverb on PS1, Echo on SNES). Text only: the lane's model
  // is the same field either way, which is exactly why the label has to be told which machine it is on.
  void setEffectNameFamily(akseq::edit::EffectNameFamily family) {
    family_ = family;
    update();
  }
  // THE SLIDE OPCODE IS A DRIVER FACT, NOT A FAMILY FACT: both AKAO SNES generations share the family's
  // vocabulary, but V3 (FF5) slides with $D6 while V4 (FF6/CT) decodes $D6 as an ABSOLUTE OCTAVE and
  // slides with $C8 — the wrong byte on a V4 song consumed the length operand as the octave and fed the
  // value byte to the decoder as the next opcode. Pushed from the shell's running driver.
  void setSnesSlideIsV4(bool v4) {
    snesSlideIsV4_ = v4;
    update();
  }
  void setSnapToNote(bool on) { snapToNote_ = on; }
  void setGridSnapTicks(int ticks) { gridSnapTicks_ = ticks; }
  void setN64ReverbPreset(int preset) {
    n64ReverbPreset_ = preset;
    updateEditor();
  }
  void setN64ReverbState(akseq::play::N64ReverbSystem system, int preset,
                         const akseq::play::N64ReverbParameters& params) {
    n64ReverbSystem_ = system;
    n64ReverbPreset_ = preset;
    n64ReverbParams_ = params;
    hasN64ReverbParams_ = true;
    updateEditor();
  }
  void setN64AuxBusState(std::shared_ptr<const akseq::codec::n64::ConkerFxParameters> bus) {
    n64AuxBus_ = std::move(bus);
    if (page_ == 2 && kind_ == EffectKind::ReverbDepth) updateEditor();
  }
  void setMusyxFx(std::shared_ptr<const akseq::codec::n64::MusyxEffects> fx) {
    musyxFx_ = std::move(fx);
    if (page_ == 2 && kind_ == EffectKind::ReverbDepth) updateEditor();
  }
  void setLoopRegions(const std::vector<RackLoopRegion>& regions) {
    loopRegions_ = regions;
    if (selectedLoopRegion_ >= static_cast<int>(loopRegions_.size())) {
      selectedLoopRegion_ = -1;
    }
    if (page_ == 3) {
      updateEditor();
      update();
    }
  }
  void setRackView(EffectRackView* view) { rackView_ = view; }
  void setTool(PianoRollTool tool);
  void updateCursor() {
    if (page_ == 0) {
      unsetCursor();
      return;
    }
    if (page_ == 3) {
      setCursor(Qt::ArrowCursor);
      return;
    }
    if (currentTool_ == PianoRollTool::Pencil) {
      setCursor(getPencilCursor());
    } else if (currentTool_ == PianoRollTool::Line || currentTool_ == PianoRollTool::Select ||
               currentTool_ == PianoRollTool::Delete) {
      setCursor(Qt::CrossCursor);
    } else {
      unsetCursor();
    }
  }
  void clearNodeSelection() {
    selectedLevelNodes_.clear();
    selectedEffectNodes_.clear();
    selectedSwitchPoints_.clear();
    selectedTempoNodes_.clear();
    selectedLevelNode_ = -1;
    selectedEffectNode_ = -1;
    selectedPoint_ = -1;
    selectedTempoNode_ = -1;
    selectedLoopRegion_ = -1;
  }
  [[nodiscard]] bool usesLanePointsSelection() const {
    return isSwitchPage() || kind_ == EffectKind::ReverbDepth;
  }
  [[nodiscard]] bool hasSelection() const {
    if (page_ == 1) return !selectedTempoNodes_.empty() || selectedTempoNode_ >= 0;
    if (page_ == 3) return selectedLoopRegion_ >= 0;
    if (usesLanePointsSelection()) return !selectedSwitchPoints_.empty() || selectedPoint_ >= 0;
    if (kind_ == EffectKind::Volume) return !selectedLevelNodes_.empty() || selectedLevelNode_ >= 0;
    return !selectedEffectNodes_.empty() || selectedEffectNode_ >= 0;
  }
  [[nodiscard]] std::size_t selectedNodeCount() const {
    if (page_ == 1) {
      return !selectedTempoNodes_.empty() ? selectedTempoNodes_.size() : (selectedTempoNode_ >= 0 ? 1 : 0);
    }
    if (page_ == 3) return selectedLoopRegion_ >= 0 ? 1 : 0;
    if (usesLanePointsSelection()) {
      return !selectedSwitchPoints_.empty() ? selectedSwitchPoints_.size() : (selectedPoint_ >= 0 ? 1 : 0);
    }
    if (kind_ == EffectKind::Volume) {
      return !selectedLevelNodes_.empty() ? selectedLevelNodes_.size() : (selectedLevelNode_ >= 0 ? 1 : 0);
    }
    return !selectedEffectNodes_.empty() ? selectedEffectNodes_.size() : (selectedEffectNode_ >= 0 ? 1 : 0);
  }
  void selectSingleNode(int index) {
    clearNodeSelection();
    if (index < 0) return;
    if (page_ == 1) {
      selectedTempoNodes_.insert(index);
      selectedTempoNode_ = index;
    } else if (page_ == 3) {
      selectedLoopRegion_ = index;
    } else if (usesLanePointsSelection()) {
      selectedSwitchPoints_.insert(index);
      selectedPoint_ = index;
    } else if (kind_ == EffectKind::Volume) {
      selectedLevelNodes_.insert(index);
      selectedLevelNode_ = index;
    } else {
      selectedEffectNodes_.insert(index);
      selectedEffectNode_ = index;
    }
  }
  void toggleNodeSelected(int index) {
    if (index < 0) return;
    if (page_ == 1) {
      if (selectedTempoNodes_.count(index) > 0) {
        selectedTempoNodes_.erase(index);
        if (selectedTempoNode_ == index) {
          selectedTempoNode_ = selectedTempoNodes_.empty() ? -1 : *selectedTempoNodes_.begin();
        }
      } else {
        selectedTempoNodes_.insert(index);
        selectedTempoNode_ = index;
      }
    } else if (usesLanePointsSelection()) {
      if (selectedSwitchPoints_.count(index) > 0) {
        selectedSwitchPoints_.erase(index);
        if (selectedPoint_ == index) {
          selectedPoint_ = selectedSwitchPoints_.empty() ? -1 : *selectedSwitchPoints_.begin();
        }
      } else {
        selectedSwitchPoints_.insert(index);
        selectedPoint_ = index;
      }
    } else if (kind_ == EffectKind::Volume) {
      if (selectedLevelNodes_.count(index) > 0) {
        selectedLevelNodes_.erase(index);
        if (selectedLevelNode_ == index) {
          selectedLevelNode_ = selectedLevelNodes_.empty() ? -1 : *selectedLevelNodes_.begin();
        }
      } else {
        selectedLevelNodes_.insert(index);
        selectedLevelNode_ = index;
      }
    } else {
      if (selectedEffectNodes_.count(index) > 0) {
        selectedEffectNodes_.erase(index);
        if (selectedEffectNode_ == index) {
          selectedEffectNode_ = selectedEffectNodes_.empty() ? -1 : *selectedEffectNodes_.begin();
        }
      } else {
        selectedEffectNodes_.insert(index);
        selectedEffectNode_ = index;
      }
    }
  }
  [[nodiscard]] bool tempoNodeSelected(int index) const {
    if (selectedTempoNodes_.count(index) > 0) return true;
    return selectedTempoNode_ == index;
  }
  [[nodiscard]] bool pointSelected(int index) const {
    if (selectedSwitchPoints_.count(index) > 0) return true;
    return selectedPoint_ == index;
  }
  // THE USER-FACING WORD for an effect kind comes from `effect_names.h` (catalog), not from the core's
  // `effectKindName()`: that one is the format identifier the docs and --report use (L-10). The two must not
  // be interchanged — a lane label is UI text, a report field is not.
  [[nodiscard]] QString effectName(EffectKind kind) const { return effectDisplayName(kind, family_); }
  // THE VOLUME PAGE'S OUTPUT TARGET, for the left pane's "what this event becomes" sentence: the running
  // driver's AKAO version selects the export outcome (docs/91 §4), and its title is the word in the sentence.
  // THE PROGRAM NAMES the editor's program fields show, pushed by the shell from the loaded bank's name table.
  // A crossfade's operands are PROGRAM NUMBERS, so naming them is how a user picks the sample the overlay voice
  // plays. An empty name falls back to the number.
  void setProgramLabels(const QStringList& labels) {
    programLabels_ = labels;
    updateEditor();
  }
  void setLevelTarget(akseq::edit::LevelTargetFamily family, const QString& driverLabel) {
    levelTargetFamily_ = family;
    levelTargetDriver_ = driverLabel;
    update();
  }
  void setTargetDriverId(const QString& driverId) {
    targetDriverId_ = driverId;
    updateEditor();
    update();
  }
  // THE VOLUME PAGE'S TYPED NODES AS TEXT, for the headless check. Empty for every other page. The report is a
  // widget READBACK: the counts come from the same node list the glyphs are drawn from, so a page that lost
  // its nodes cannot pass by recomputing them somewhere else.
  [[nodiscard]] QString levelNodeReport() const;
  // THE MODULATION PAGES' TYPED NODES AS TEXT (docs/93), same readback rule: the counts come from
  // `effectNodes_`, the list the glyphs are painted from.
  [[nodiscard]] QString effectNodeReport() const;
  void setVerticalZoom(double factor) {
    verticalZoom_ = factor;
    update();
  }
  // THE SNAP GUIDE (the user, 2026-10-24): the rack resolves the snapped tick and hands it here; the page draws the
  // line with its own `xForTick`, so the guide and the lanes share one conversion.
  void setSnapGuide(bool on, std::int32_t tick);
  void paintSnapGuide(QPainter& p) const;
  void setTimeline(int originX, double pixelsPerTick, int scrollX) {
    originX_ = originX;
    pixelsPerTick_ = pixelsPerTick;
    scrollX_ = scrollX;
    positionEditor();
    positionSwitchInfo();
    update();
  }

  [[nodiscard]] int laneCount() const {
    if (page_ == 1) return tempo_.empty() ? 0 : 1;
    if (page_ == 3) {
      const int markers = seq_ != nullptr ? static_cast<int>(seq_->markers.size()) : 0;
      return markers + static_cast<int>(loopRegions_.size());
    }
    return static_cast<int>(lanes_.size());
  }
  [[nodiscard]] QString pageValues() const {
    if (page_ == 1) {
      // THE DRIVER'S OWN RANGE FIRST: the user asked the Tempo tab to show "the minimum tempo the driver can
      // support, to the maximum tempo". The song's events follow it on the same strip.
      const QString range = QString::fromStdString(akseq::loc::tr(
          "effect.rack.tempoRange", {{"min", QString::number(driverTempoMin_, 'f', 1).toStdString()},
                                     {"max", QString::number(driverTempoMax_, 'f', 1).toStdString()}}));
      if (tempo_.empty()) {
        return range + QStringLiteral("   ") +
               QString::fromStdString(akseq::loc::tr("effect.rack.noTempo"));
      }
      QStringList parts;
      for (const auto& pt : tempo_) {
        parts << QStringLiteral("%1:%2 BPM").arg(pt.first).arg(QString::number(pt.second, 'f', 1));
        if (parts.size() >= 12) {
          parts << QStringLiteral("...");
          break;
        }
      }
      return range + QStringLiteral("   ") + parts.join(QStringLiteral("   "));
    }
    if (page_ == 3) {
      const std::size_t mCount = seq_ != nullptr ? seq_->markers.size() : 0;
      const std::size_t lCount = loopRegions_.size();
      if (mCount == 0 && lCount == 0) {
        return QString::fromStdString(akseq::loc::tr("effect.markers.empty"));
      }
      if (lCount > 0) {
        return QString::fromStdString(akseq::loc::tr(
            "effect.markers.loopsCount",
            {{"markers", std::to_string(mCount)}, {"loops", std::to_string(lCount)}}));
      }
      QStringList parts;
      for (const auto& m : seq_->markers) {
        parts << QStringLiteral("%1 (t%2)").arg(QString::fromStdString(m.name)).arg(m.tick);
      }
      return parts.join(QStringLiteral("   "));
    }
    if (lanes_.empty()) {
      return QString::fromStdString(akseq::loc::tr(
          "effect.rack.noLane",
          {{"lane", effectName(kind_).toStdString()}}));
    }
    return valuesText(lanes_.front());
  }
  [[nodiscard]] double lastPaintMs() const { return lastPaintMs_; }
  [[nodiscard]] bool isEmptyPage() const {
    if (page_ == 1) return tempo_.empty();
    if (page_ == 3) return (seq_ == nullptr || seq_->markers.empty()) && loopRegions_.empty();
    return lanes_.empty();
  }
  // THE HEIGHT THIS PAGE'S BAND ACTUALLY PAINTS AT, for the rack's self-test: the vertical zoom control has to
  // move the VIEW, not just the stored number (the user's "it's not zooming in and out" on the Pan tab). This
  // is the same `effectBandRect()` every paint path reads, so a page that ignored the zoom cannot report one.
  // MAIN, TEMPO AND MARKERS return 0: they do not paint a per-effect band at all (Main stacks short lane
  // bands; Tempo/Markers draw their own dedicated pages).
  [[nodiscard]] int levelBandHeightForCheck() const {
    return page_ == 2 ? effectBandRect().height() : 0;
  }
  // ---- NODE EDITING (2026-10-20) -----------------------------------------------------------------
  // The editing state lives here so `EffectRackView` can route a global edit handler into every page without
  // knowing which page is showing, exactly like the timeline and theme pushes.
  void setNodeEditHandler(RackNodeEditHandler handler) {
    editHandler_ = std::move(handler);
    update();
  }
  // THE PER-NOTE VELOCITY EXTENSION (docs/138 §4.6): the shell's table, pushed into the page like the theme
  // and the model. Null means "this session has no velocity state" and then `effectLanes` reports no Velocity
  // lane at all, so the page is empty for the honest reason.
  void setNoteVelocities(const akseq::edit::NoteVelocities* velocities) {
    velocities_ = velocities;
    rebuild();
  }
  void setVelocityEditHandler(EffectRackView::VelocityEditHandler handler) {
    velocityEditHandler_ = std::move(handler);
  }
  // One velocity bar per note: the value the table holds for this track, at the note's tick. Read from the
  // lane the model reports, so the bars and the playback expansion can never disagree about which notes
  // carry a velocity.
  [[nodiscard]] int velocityPointCount() const {
    if (kind_ != EffectKind::Velocity || lanes_.empty()) return 0;
    return static_cast<int>(lanes_.front().points.size());
  }
  [[nodiscard]] int selectedVelocityValue() const {
    if (kind_ != EffectKind::Velocity || lanes_.empty() || selectedPoint_ < 0 ||
        selectedPoint_ >= static_cast<int>(lanes_.front().points.size())) {
      return -1;
    }
    return lanes_.front().points[static_cast<std::size_t>(selectedPoint_)].value;
  }
  // THE VELOCITY PAGE'S SELF-TEST SEAMS. `--selftest-ui` drives the same handler a mouse release does, so a
  // drag that is not connected cannot pass by calling the model directly.
  [[nodiscard]] bool selectFirstVelocityPoint() {
    if (!isVelocityPage()) return false;
    selectedPoint_ = 0;
    update();
    return true;
  }
  [[nodiscard]] bool setSelectedVelocity(int velocity) {
    if (!isVelocityPage() || selectedPoint_ < 0 ||
        selectedPoint_ >= static_cast<int>(lanes_.front().points.size()) ||
        velocityEditHandler_ == nullptr) {
      return false;
    }
    const int clamped = std::clamp(velocity, akseq::edit::NoteVelocities::kMin,
                                   akseq::edit::NoteVelocities::kMax);
    return velocityEditHandler_(track_, lanes_.front().points[static_cast<std::size_t>(selectedPoint_)].offset,
                                clamped);
  }
  // The gestures, as callables: mouse gestures and the self-test seam use the SAME functions, so a check
  // cannot pass through a path the user does not have.
  [[nodiscard]] bool moveSelectedNode(std::int32_t tick);
  [[nodiscard]] bool deleteSelectedNode();
  [[nodiscard]] bool setSelectedField(const std::string& fieldId, int value);
  [[nodiscard]] QString editorReport() const;
  [[nodiscard]] int editorFieldCount() const;
  // The FORM picker readback (the 2026-10-20 follow-up): "formPicker=1 entries=16" when the selected node's
  // editor built the rendered-shape button, or empty when the node has no form field.
  [[nodiscard]] QString formPickerReport() const {
    if (editor_ == nullptr || editor_->fieldCount() <= 0) return QString();
    return editor_->pickerReport();
  }
  // ON/OFF EFFECTS (Slur, Legato, SampleOffset, Sustaining, PitchMod, Noise, Reverb): their lane points are the
  // full on/off commands, so they are selectable, draggable and deletable like typed nodes, but their left pane is
  // a diagram + one sentence rather than a form.
  //
  // THE SELECTION HAS TO GO THROUGH `isSwitchPage()`, not merely `isSwitchEffect()`. The REVERB page is a switch
  // EFFECT that is deliberately NOT a switch PAGE (see `isSwitchPage`: it has its own chrome, and a click on it
  // selects from `effectNodes_`, never from `selectedPoint_`). This helper used to set `selectedPoint_` anyway,
  // so on a song whose only on/off effect is Reverb the self-test selected a point that the page's own delete
  // path cannot see and reported "an on/off command is selectable and deletable" as a FAILURE - about a page
  // where the mouse gesture works. The helper now claims only the pages whose gesture it actually drives.
  bool selectFirstSwitchPointForCheck() {
    if (page_ != 2 || !isSwitchPage() || lanes_.empty()) return false;
    for (int i = 0; i < static_cast<int>(lanes_.front().points.size()); ++i) {
      if (lanes_.front().points[static_cast<std::size_t>(i)].offset == 0xFFFFFFFFu) continue;
      selectedPoint_ = i;
      updateEditor();
      update();
      return true;
    }
    return false;
  }
  [[nodiscard]] QString switchInfoReport() const {
    return switchInfo_ != nullptr ? switchInfo_->report() : QString();
  }
  [[nodiscard]] QString switchPointReport() const {
    if (page_ != 2 || !akseq::edit::isSwitchEffect(kind_) || lanes_.empty()) return QString();
    return QStringLiteral("points=%1 selected=%2")
        .arg(static_cast<int>(lanes_.front().points.size()))
        .arg(selectedPoint_);
  }
  bool selectFirstCrossfadeNodeForCheck() {
    if (page_ != 2 || kind_ != EffectKind::Crossfade) return false;
    for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
      if (effectNodes_[i].kind != akseq::edit::EffectNodeKind::CrossfadeArm) continue;
      selectedEffectNode_ = static_cast<int>(i);
      updateEditor();
      update();
      return true;
    }
    return false;
  }
  bool selectFirstAdsrNodeForCheck() {
    if (page_ != 2 || kind_ != EffectKind::Adsr) return false;
    for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
      if (effectNodes_[i].offset == 0xFFFFFFFFu) continue;
      selectedEffectNode_ = static_cast<int>(i);
      updateEditor();
      update();
      return true;
    }
    return false;
  }
  // Select the first RAMP start node on this page (the handle whose editor shows FROM/TO/LENGTH/DIRECTION), so a
  // check can reach the fade editor without a mouse.
  bool selectFirstRampNodeForCheck() {
    if (kind_ == EffectKind::Volume) {
      for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
        const auto& node = levelNodes_[i];
        if (node.kind == akseq::edit::LevelNodeKind::ExpressionRamp && !node.rampEnd &&
            !node.readOnly) {
          selectedLevelNode_ = static_cast<int>(i);
          updateEditor();
          update();
          return true;
        }
      }
      return false;
    }
    for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
      const auto kind = effectNodes_[i].kind;
      const bool ramp = kind == akseq::edit::EffectNodeKind::PanRamp ||
                        kind == akseq::edit::EffectNodeKind::TremoloSlide ||
                        kind == akseq::edit::EffectNodeKind::VibratoSlide ||
                        kind == akseq::edit::EffectNodeKind::PitchSlide;
      if (ramp && !effectNodes_[i].rampEnd && !effectNodes_[i].readOnly) {
        selectedEffectNode_ = static_cast<int>(i);
        updateEditor();
        update();
        return true;
      }
    }
    return false;
  }
  // Select the first node on this page whose kind carries an LFO FORM, so a check can reach the picker without a
  // mouse. Returns false when the page has no such node.
  bool selectFirstFormNodeForCheck() {
    for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
      const auto kind = effectNodes_[i].kind;
      if (kind == akseq::edit::EffectNodeKind::PanLfoArm ||
          kind == akseq::edit::EffectNodeKind::TremoloArm ||
          kind == akseq::edit::EffectNodeKind::VibratoArm) {
        selectedEffectNode_ = static_cast<int>(i);
        updateEditor();
        update();
        return true;
      }
    }
    return false;
  }
  // ITEM 5's readback: how many ROWS the Main page stacks (tempo row + one row per in-use tab) and what their
  // labels are. Read from the page's own lane list, so a missing summary row is a failure rather than a
  // recomputation that agrees with itself.
  [[nodiscard]] int mainRowCountForCheck() const {
    if (page_ != 0) return 0;
    return static_cast<int>(lanes_.size()) + (tempo_.empty() ? 0 : 1);
  }
  [[nodiscard]] QString mainRowsReport() const;
  // WHERE A JUST-MOVED EVENT WENT (from → to), reported by the shell from the move result. A move REORDERS
  // the bytes, so the remembered offset no longer names the node the user dragged; the hint is the only
  // identity that survives the rebuild.
  void setMovedEventHint(std::uint32_t fromOffset, std::uint32_t toOffset) {
    movedHintFrom_ = fromOffset;
    movedHintTo_ = toOffset;
  }
  [[nodiscard]] bool selectMarqueeForCheck(const QRect& box);

 protected:
  void paintEvent(QPaintEvent* event) override;
  // CLICK TO SELECT, DRAG TO MOVE, RIGHT-CLICK TO DELETE. `mousePressEvent` also decides which gesture the
  // press starts; the move/release pair commits a drag through the same handler the editor fields use.
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;

 private:
  void rebuild();
  [[nodiscard]] QColor laneColour(EffectKind kind) const;
  [[nodiscard]] int xForTick(std::int32_t tick) const;
  [[nodiscard]] std::int32_t tickForX(int x) const;
  [[nodiscard]] QString valuesText(const EffectLane& lane) const;
  void paintLane(QPainter& p, const EffectLane& lane, const QRect& band);
  // THE TYPED LEVEL NODES (docs/91). `levelNodes_` is rebuilt with this page's lane and pairs with its points
  // by index; the glyph layer draws on the SAME effective curve the lane already draws.
  [[nodiscard]] QRect effectBandRect() const;
  [[nodiscard]] double ticksPerSecondAt(std::int32_t tick) const;
  [[nodiscard]] int yForLevel(int effective, const QRect& band) const;
  void paintLevelNodes(QPainter& p, const QRect& band);
  void paintLevelGlyph(QPainter& p, const akseq::edit::LevelNode& node, int x, int y, bool selected);
  [[nodiscard]] bool selectLevelNodeAt(const QPoint& pos);
  [[nodiscard]] QString nodeSummaryText() const;
  // An effect-node pair (a ramp's start and landing) is ONE event and therefore ONE selection: both glyphs
  // carry the ring when either is clicked, which is what the user asked for before deleting one of them.
  [[nodiscard]] bool levelNodeSelected(int index) const;
  [[nodiscard]] bool effectNodeSelected(int index) const;
  // ---- THE MODULATION PAGES' TYPED NODES (docs/93, Pan first) ------------------------------------
  // `value` is in the page's own lane unit; `effectNodeLaneValue` is the ONE place that crosses a node's raw
  // operand into it (the standing pitch state's tuning byte, docs/121 §6.4.1).
  [[nodiscard]] int yForEffectNode(double value, const QRect& band) const;
  [[nodiscard]] int laneValueAt(std::int32_t tick) const;
  [[nodiscard]] int lfoDepthAt(std::int32_t tick, akseq::edit::EffectNodeSink sink) const;
  void paintLfoScopes(QPainter& p, const QRect& band, const QRect& dirty);
  void paintEffectNodes(QPainter& p, const QRect& band);
  void paintEffectGlyph(QPainter& p, const akseq::edit::EffectNode& node, int x, int y, bool selected);
  [[nodiscard]] int hitLevelNodeAt(const QPoint& pos) const;
  [[nodiscard]] int hitEffectNodeAt(const QPoint& pos) const;
  [[nodiscard]] int hitSwitchPointAt(const QPoint& pos) const;
  [[nodiscard]] bool selectEffectNodeAt(const QPoint& pos);
  // ---- ON/OFF EFFECTS' LEFT PANE (2026-10-20) -------------------------------------------------------
  [[nodiscard]] bool isSwitchPage() const {
    return page_ == 2 && akseq::edit::isSwitchEffect(kind_) && kind_ != EffectKind::ReverbDepth;
  }
  [[nodiscard]] int snapTick(int rawTick) const;
  [[nodiscard]] int effectiveSnapStep() const;
  [[nodiscard]] int valueForY(int y) const;
  [[nodiscard]] QRect tempoPageBandRect() const;
  [[nodiscard]] double bpmForY(int y, const QRect& band) const;
  [[nodiscard]] int yForBpmOnPage(double bpm, const QRect& band) const;
  [[nodiscard]] int hitTempoNodeAt(const QPoint& pos) const;
  [[nodiscard]] bool selectTempoNodeAt(const QPoint& pos);
  [[nodiscard]] bool isDrawableStrokePage() const;
  void addStrokePoint(int tick, int value);
  void rebuildLineStrokePoints();
  void commitStrokePoints();
  [[nodiscard]] int hitLoopRegionAt(const QPoint& pos, bool* onBadge = nullptr) const;
  [[nodiscard]] QRect loopRegionRect(int index, std::size_t pass) const;
  void insertNodeAt(int tick, int val);
  void handleQuickAddClick(const QPoint& pos);
  [[nodiscard]] bool selectSwitchPointAt(const QPoint& pos);
  // A velocity bar is hit-tested at its TOP CAP, not anywhere on the stem: the stem of a quiet note is a long
  // line, and selecting by "nearest stem" would pick the wrong note whenever two notes are close in time.
  [[nodiscard]] bool selectVelocityPointAt(const QPoint& pos);
  [[nodiscard]] bool isVelocityPage() const {
    return kind_ == EffectKind::Velocity && velocities_ != nullptr && !lanes_.empty();
  }
  void updateSwitchInfo();
  void positionSwitchInfo();
  [[nodiscard]] int adsrLatchValue(akseq::edit::EffectNodeKind kind) const;
  // The offset of the LAST ADSR command of `kind` at or before the selected node's tick, or 0xFFFFFFFF.
  [[nodiscard]] std::uint32_t adsrLatchOffset(akseq::edit::EffectNodeKind kind) const;
  [[nodiscard]] QString nodeSummaryText2() const;
  // ---- THE LEFT-PANE EDITOR (item 4 of the 2026-10-20 round) --------------------------------------
  void updateEditor();
  void positionEditor();
  [[nodiscard]] std::vector<EditorField> editorFieldsForSelection() const;
  [[nodiscard]] QString editorTitleForSelection() const;
  // Build the request for the selected node's field. The view owns the opcode layout and the field masks;
  // the shell applies it to the model.
  [[nodiscard]] bool requestFieldEdit(const std::string& fieldId, int value);
  [[nodiscard]] std::vector<std::uint32_t> selectedNodeOffsets() const;
  [[nodiscard]] bool selectedNodeIsRampEnd() const;
  [[nodiscard]] std::int32_t selectedNodeStartTick() const;
  // The source offset of the selected RAMP event (start/landing pair), or 0xFFFFFFFF. Used to highlight the
  // CONNECTION between the pair's two glyphs - the user: "the polygon connecting them should highlight too right?"
  [[nodiscard]] std::uint32_t selectedRampOffset() const;
  // The event a moved/edited node belongs to, for the selection restore after the shell rebuilds the page.
  void rememberSelectionForRebuild();
  [[nodiscard]] bool restoreSelectionAfterRebuild();
  // The tempo map band at the TOP of the Main page's rows (item 5), and the shared full-page plot.
  void paintTempoRow(QPainter& p, const QRect& band);
  // Dedicated full-height tempo page for the Tempo tab.
  void paintFullTempoPage(QPainter& p, const QRect& band);
  // Dedicated markers page for the Markers tab.
  void paintMarkersPage(QPainter& p);

  int page_ = 0;
  const akseq::codec::akao::Sequence* seq_ = nullptr;
  int track_ = -1;
  EffectKind kind_ = EffectKind::Volume;
  akseq::edit::EffectNameFamily family_ = akseq::edit::EffectNameFamily::PlayStation;
  // The PitchWheel insert's SNES opcode selector: false = V3's $D6, true = V4's $C8.
  bool snesSlideIsV4_ = false;
  std::vector<EffectLane> lanes_;
  std::shared_ptr<const akseq::hub::HubTrack> hubTrack_;  // owned snapshot: lanes come from the hub (C++ JAI/Genesis/MusyX songs)
  // THE SONG'S TEMPO MAP, tick -> BPM, sorted by tick. Collected in `rebuild` from the 0xE8 events of an AKAO
  // document or, for an N-SPC document, from its own tempo vcmd through the bridge's period law; drawn as the
  // Main page's TOP row and as the Tempo page.
  using TempoPoint = std::pair<std::int32_t, double>;
  struct TempoNode {
    int track = 0;
    std::size_t eventIndex = 0;
    std::uint32_t offset = 0xFFFFFFFFu;
    std::int32_t tick = 0;
    std::uint16_t period = 0;
    double bpm = 120.0;
  };
  std::vector<TempoPoint> tempo_;
  std::vector<TempoNode> tempoNodes_;
  int selectedTempoNode_ = -1;
  std::unordered_set<int> selectedTempoNodes_;
  std::vector<RackLoopRegion> loopRegions_;
  int selectedLoopRegion_ = -1;
  bool draggingLoop_ = false;
  int dragLoopIndex_ = -1;
  int dragLoopStartX_ = 0;
  std::int32_t dragLoopWantStartTick_ = 0;
  double tempoMin_ = 0.0;
  double tempoMax_ = 0.0;
  // The RUNNING driver's supported BPM span, pushed by the shell (docs/92): shown on the Tempo page's strip.
  double driverTempoMin_ = 20.0;
  double driverTempoMax_ = 304.82;
  // The bar grid's ticks, one per measure — shared by every band the page draws.
  std::vector<std::int32_t> measureTicks_;
  Theme theme_ = Theme::dark();
  // The loaded bank's program names (index -> name), for the crossfade editor's program fields.
  QStringList programLabels_;
  int originX_ = 0;
  double pixelsPerTick_ = 1.0;
  int scrollX_ = 0;
  // The snap guide's last resolved position, set by the rack (see setSnapGuide).
  bool snapGuideOn_ = false;
  std::int32_t snapGuideTick_ = -1;
  double lastPaintMs_ = 0.0;
  double verticalZoom_ = 1.0;
  // The typed level nodes, one per point of this page's Volume lane (empty on every other page). Rebuilt in
  // `rebuild()`, so the glyphs and the curve can never describe different point lists.
  std::vector<akseq::edit::LevelNode> levelNodes_;
  int selectedLevelNode_ = -1;
  // The modulation pages' typed nodes, one per canonical event (+ one landing/cut per ramp). Empty on the
  // Volume page and on every tab whose typed model does not exist yet.
  std::vector<akseq::edit::EffectNode> effectNodes_;
  int selectedEffectNode_ = -1;
  akseq::edit::LevelTargetFamily levelTargetFamily_ = akseq::edit::LevelTargetFamily::PlayStation;
  QString levelTargetDriver_ = QStringLiteral("ff7");
  QString targetDriverId_ = QStringLiteral("ff7");
  // THE EDIT HANDLER, pushed in by EffectRackView; null means the pages are read-only (no shell edit path).
  RackNodeEditHandler editHandler_;
  // The left-pane editor. Owned by this page; shown only when a per-effect node is selected.
  NodeEditorPanel* editor_ = nullptr;
  // A switch page's left pane: name + tick/state + one sentence + a schematic of the mechanism.
  SwitchInfoPanel* switchInfo_ = nullptr;
  int selectedPoint_ = -1;
  std::unordered_set<int> selectedLevelNodes_;
  std::unordered_set<int> selectedEffectNodes_;
  std::unordered_set<int> selectedSwitchPoints_;
  bool selectingMarquee_ = false;
  QPoint marqueeStart_;
  QRect marqueeRect_;
  PianoRollTool currentTool_ = PianoRollTool::Pencil;
  // A DRAG IN FLIGHT: which node, where the button went down, and the tick the ghost line is at. The commit
  // happens on release; the model is not touched before then.
  bool dragging_ = false;
  int dragNode_ = -1;
  int dragStartX_ = 0;
  std::int32_t dragTargetTick_ = 0;
  bool dragMoved_ = false;
  // THE PER-NOTE VELOCITY TABLE (docs/138 §4.6), when the shell has one; not owned. Null means the Velocity
  // page cannot exist (the model reports no lane), so this is also the "is this a velocity page" gate.
  const akseq::edit::NoteVelocities* velocities_ = nullptr;
  EffectRackView::VelocityEditHandler velocityEditHandler_;
  // A VELOCITY DRAG IN FLIGHT: the value the bar started on and the value under the cursor. The commit
  // happens on release, exactly like every other node gesture.
  int dragStartValue_ = -1;
  int dragValue_ = -1;
  // The selection to restore after the shell's synchronous rebuild replays the pages from the model.
  bool rememberSelection_ = false;
  bool rememberIsLevel_ = false;
  bool rememberRampEnd_ = false;
  bool rememberIsSwitch_ = false;
  bool rememberIsTempo_ = false;
  std::uint32_t rememberPointOffset_ = 0xFFFFFFFFu;
  std::uint32_t rememberOffset_ = 0xFFFFFFFFu;
  std::int32_t rememberTick_ = 0;
  // THE MOVE HINT (see setMovedEventHint): where the shell says the just-moved event landed. 0/0 means none.
  std::uint32_t movedHintFrom_ = 0;
  std::uint32_t movedHintTo_ = 0;
  // Set while an editor field is committing: the shell rebuilds the page inside the widget's own signal
  // handler, and the editor must not delete that widget until the signal has returned.
  bool suppressEditorRefresh_ = false;
  bool snapToNote_ = false;
  int gridSnapTicks_ = 0;
  int n64ReverbPreset_ = -1;
  akseq::play::N64ReverbSystem n64ReverbSystem_ = akseq::play::N64ReverbSystem::Zelda64;
  akseq::play::N64ReverbParameters n64ReverbParams_{};
  bool hasN64ReverbParams_ = false;
  std::shared_ptr<const akseq::codec::n64::ConkerFxParameters> n64AuxBus_;
  std::shared_ptr<const akseq::codec::n64::MusyxEffects> musyxFx_;
  bool pencilDrawing_ = false;
  bool lineDrawing_ = false;
  int lineStartTick_ = 0;
  int lineStartValue_ = 0;
  int lineEndTick_ = 0;
  int lineEndValue_ = 0;
  std::vector<std::pair<int, int>> strokePoints_;
  EffectRackView* rackView_ = nullptr;
};

QColor LaneCanvas::laneColour(EffectKind kind) const {
  return theme_.effectColour(kind, Theme::EffectSegmentType::Set);
}

// THE SNAP GUIDE, ONE PLACE. Every exit from `paintEvent` calls it, because a page showing its "select a track"
// placeholder is still a pane the user is pointing at — the first screenshot of this feature had the line in the
// two panes above and missing here, which is exactly the state this call order fixes.
void LaneCanvas::paintSnapGuide(QPainter& p) const {
  if (!snapGuideOn_ || snapGuideTick_ < 0) return;
  const int gx = xForTick(snapGuideTick_);
  if (gx < originX_ - 1 || gx >= width()) return;
  QColor guide = theme_.accent;
  guide.setAlpha(185);
  p.setPen(QPen(guide, 1.5));
  p.drawLine(gx, 0, gx, height());
  const QFontMetrics fm(theme_.uiFont(-1));
  const QString label = QString::number(snapGuideTick_);
  const int w = fm.horizontalAdvance(label) + 6;
  QRect tag(gx + 1, 0, w, fm.height());
  if (tag.right() > width()) tag.moveLeft(gx - w - 1);
  p.fillRect(tag, theme_.accent);
  p.setPen(theme_.windowBg);
  p.setFont(theme_.uiFont(-1));
  p.drawText(tag, Qt::AlignCenter, label);
}

void LaneCanvas::setSnapGuide(bool on, std::int32_t tick) {
  if (snapGuideOn_ == on && snapGuideTick_ == tick) return;
  snapGuideOn_ = on;
  snapGuideTick_ = tick;
  update();
}

int LaneCanvas::xForTick(std::int32_t tick) const {
  return originX_ + static_cast<int>(std::lround(static_cast<double>(tick) * pixelsPerTick_)) -
         scrollX_;
}

std::int32_t LaneCanvas::tickForX(int x) const {
  return static_cast<std::int32_t>(
      std::llround(static_cast<double>(x + scrollX_ - originX_) / std::max(1e-9, pixelsPerTick_)));
}

void LaneCanvas::rebuild() {
  // THE LEVEL SELECTION'S BYTE OFFSET, captured before the clear. A page is rebuilt MORE THAN ONCE per edit
  // (the velocity-table push that follows the model replay calls `setNoteVelocities` → `rebuild` on every
  // page), the restore flag is a ONE-SHOT consumed by the first rebuild, and the old code cleared the
  // selection here and then let the first-node fallback re-select — so any edit whose node was not already
  // the first on the page lost its selection, and the editor jumped to tick 0 (the `--selftest-ui`
  // node-move check's report). The offset is the identity that survives a rebuild: the restore-by-hint
  // handles the MOVED node (its offset changes), and this handles every other edit.
  const std::uint32_t keepLevelOffset =
      (selectedLevelNode_ >= 0 && selectedLevelNode_ < static_cast<int>(levelNodes_.size()))
          ? levelNodes_[static_cast<std::size_t>(selectedLevelNode_)].offset
          : 0xFFFFFFFFu;
  const std::uint32_t keepTempoOffset =
      (selectedTempoNode_ >= 0 && selectedTempoNode_ < static_cast<int>(tempoNodes_.size()))
          ? tempoNodes_[static_cast<std::size_t>(selectedTempoNode_)].offset
          : 0xFFFFFFFFu;
  lanes_.clear();
  levelNodes_.clear();
  selectedLevelNode_ = -1;
  tempo_.clear();
  tempoNodes_.clear();
  selectedTempoNode_ = -1;
  selectedTempoNodes_.clear();
  measureTicks_.clear();
  if (seq_ == nullptr) return;

  // THE TEMPO MAP AND THE BAR GRID ARE SONG FACTS, not per-track ones, so they are collected before the
  // track check: the Main page draws them whether or not a track has been chosen yet.
  const int ppqn = seq_->ppqn > 0 ? seq_->ppqn : 48;
  // THE TEMPO MAP. The AKAO model carries tempo as its own `0xE8` event (a period); an N-SPC document carries
  // the SNAPSHOT's tempo vcmd instead ($E7 Standard, $E2 Earlier - the decode names it "Tempo"/"TempoFade"),
  // so reading 0xE8 there found nothing and the Tempo page said "no tempo" while the song plainly has one.
  // Both are converted to the model's own period (`ninSpcTempoPeriodFor`) before the SAME period->BPM law, so
  // the band and the bridge's playback cannot disagree. A tempo FADE is one step to its target at the command's
  // tick, which is exactly what the bridge emits ("a tempo fade is approximated by one step").
  const bool ninSpcDocument = seq_->driver == akseq::codec::akao::SourceDriver::NinSnes;
  for (std::size_t trIdx = 0; trIdx < seq_->tracks.size(); ++trIdx) {
    const auto& track = seq_->tracks[trIdx];
    for (std::size_t evIdx = 0; evIdx < track.events.size(); ++evIdx) {
      const auto& e = track.events[evIdx];
      if (ninSpcDocument) {
        const std::string_view mnemonic =
            e.mnemonic != nullptr ? std::string_view(e.mnemonic) : std::string_view();
        if (mnemonic != "Tempo" && mnemonic != "TempoFade") continue;
        const std::uint8_t operand = mnemonic == "Tempo" ? e.raw[0] : e.raw[1];
        const std::uint16_t period = akseq::codec::snes::ninSpcTempoPeriodFor(operand);
        if (period == 0) continue;
        const double bpm = akseq::edit::bpmForPeriod(period, ppqn);
        tempo_.push_back({e.tick, bpm});
        tempoNodes_.push_back(TempoNode{static_cast<int>(trIdx), evIdx, 0xFFFFFFFFu, e.tick, period, bpm});
        continue;
      }
      if (e.opcode != 0xE8 || e.category != akseq::codec::akao::Category::Tempo) continue;
      const auto period = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      if (period == 0) continue;
      const double bpm = akseq::edit::bpmForPeriod(period, ppqn);
      tempo_.push_back({e.tick, bpm});
      tempoNodes_.push_back(TempoNode{static_cast<int>(trIdx), evIdx, e.offset, e.tick, period, bpm});
    }
  }
  std::sort(tempo_.begin(), tempo_.end(),
            [](const TempoPoint& a, const TempoPoint& b) { return a.first < b.first; });
  std::sort(tempoNodes_.begin(), tempoNodes_.end(), [](const TempoNode& a, const TempoNode& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.offset < b.offset;
  });
  tempoMin_ = 0.0;
  tempoMax_ = 0.0;
  for (const TempoPoint& point : tempo_) {
    if (tempoMin_ == 0.0 || point.second < tempoMin_) tempoMin_ = point.second;
    tempoMax_ = std::max(tempoMax_, point.second);
  }

  {
    akseq::view::SongLayoutOptions gridOptions;
    gridOptions.rowHeight = 1;
    gridOptions.rowGap = 0;
    gridOptions.rulerHeight = 0;
    gridOptions.blockWidth = 1;
    gridOptions.blockInset = 0;
    gridOptions.labelWidth = 0;
    const akseq::view::SongLayout gridLayout = akseq::view::buildSongLayout(*seq_, gridOptions);
    measureTicks_.reserve(gridLayout.measures.size());
    for (const auto& mark : gridLayout.measures) measureTicks_.push_back(mark.tick);
  }

  if (page_ == 1) {
    const bool restored = restoreSelectionAfterRebuild();
    if (!restored && keepTempoOffset != 0xFFFFFFFFu) {
      for (std::size_t i = 0; i < tempoNodes_.size(); ++i) {
        if (tempoNodes_[i].offset != keepTempoOffset) continue;
        selectedTempoNode_ = static_cast<int>(i);
        selectedTempoNodes_.insert(selectedTempoNode_);
        break;
      }
    }
    updateEditor();
    return;
  }

  if (page_ == 3) {
    updateEditor();
    return;
  }

  if (track_ < 0 || track_ >= static_cast<int>(seq_->tracks.size())) {
    updateEditor();
    return;
  }

  const auto all = hubTrack_ != nullptr ? akseq::edit::hubEffectLanes(*hubTrack_)
                                         : akseq::edit::effectLanes(*seq_, static_cast<std::uint8_t>(track_), velocities_);
  if (page_ == 0) {
    // MAIN IS A SUMMARY OF THE TABS THAT EXIST (item 5, 2026-10-20). The user asked for "a summary of all tabs
    // that are in use", and that is literally one ROW per in-use EffectKind, in tab order: a tab whose effect
    // was only switched (no breakpoints) still gets its row here, because a missing row and an empty lane are
    // different pictures of the same song. The tempo map is the TOP row of these rows, not a band pinned to
    // the bottom of the pane (see paintEvent).
    lanes_.clear();
    const auto rack = hubTrack_ != nullptr ? akseq::edit::hubEffectRack(*hubTrack_)
                                          : akseq::edit::effectRack(*seq_, static_cast<std::uint8_t>(track_), velocities_);
    for (const auto& row : rack) {
      if (!row.inUse) continue;
      EffectLane summary;
      summary.kind = row.kind;
      for (const auto& lane : all) {
        if (lane.kind == row.kind) {
          summary = lane;
          break;
        }
      }
      lanes_.push_back(std::move(summary));
    }
    updateEditor();
    return;
  }
  // A per-effect page (page_ >= 2). THE LANE IS LOOKED UP RATHER THAN ASSUMED: an effect the rack says is inserted may
  // have no breakpoints at all (0xB4 arms vibrato and no 0xB5 depth ever follows), and inventing a flat
  // lane for it would be the dishonesty the model's header warns about. So the page is empty and says so.
  for (const auto& lane : all) {
    if (lane.kind == kind_) {
      lanes_.push_back(lane);
      break;
    }
  }
  if (akseq::edit::tabHasEffectNodes(kind_)) {
    // THE TYPED BREAKDOWN for this modulation tab, from core, so a glyph is always a node the model knows.
    effectNodes_ = akseq::edit::effectNodes(*seq_, static_cast<std::uint8_t>(track_), kind_);
    setToolTip(QString::fromStdString(akseq::loc::tr("effect.page.click")));
    const bool restored = restoreSelectionAfterRebuild();
    // THE FIRST-NODE FALLBACK RUNS ONLY WHEN NOTHING IS SELECTED. A page is rebuilt MORE THAN ONCE per edit
    // (the velocity-table push that follows the model replay calls `setNoteVelocities` → `rebuild` on every
    // page), and the restore is a one-shot flag: the second rebuild always answers "not restored", and the
    // old unconditional fallback then yanked the selection onto the first editable node — a dragged node
    // lost its selection (the editor jumped to `tick=0` for every drag whose node was not already first),
    // which is exactly what the `--selftest-ui` node-move check caught. An existing selection survives the
    // extra rebuilds; only a page with no selection yet picks the first node.
    if (!restored && (selectedEffectNode_ < 0 ||
                      selectedEffectNode_ >= static_cast<int>(effectNodes_.size()))) {
      for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
        if (!effectNodes_[i].readOnly) {
          selectedEffectNode_ = static_cast<int>(i);
          break;
        }
      }
      if (selectedEffectNode_ < 0 && !effectNodes_.empty()) selectedEffectNode_ = 0;
    }
  }
  if (kind_ == EffectKind::Volume) {
    // THE VOLUME PAGE'S TYPED BREAKDOWN. One node per lane point, from the same model, so the glyph layer and
    // the curve are paired by index (tests/level_nodes.cpp asserts that pairing).
    levelNodes_ = akseq::edit::levelNodes(*seq_, static_cast<std::uint8_t>(track_));
    setToolTip(QString::fromStdString(akseq::loc::tr("level.page.click")));
    const bool restored = restoreSelectionAfterRebuild();
    // THE PREVIOUS SELECTION STAYS when its node is still in the rebuilt list (matched by byte offset — the
    // only identity a level node carries); the first-node fallback runs only when there was no selection or
    // its node is gone. `keepLevelOffset` is the capture at the top of this function.
    if (!restored) {
      if (keepLevelOffset != 0xFFFFFFFFu) {
        for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
          if (levelNodes_[i].offset != keepLevelOffset || levelNodes_[i].readOnly) continue;
          selectedLevelNode_ = static_cast<int>(i);
          break;
        }
      }
      if (selectedLevelNode_ < 0) {
        for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
          if (!levelNodes_[i].readOnly) {
            selectedLevelNode_ = static_cast<int>(i);
            break;
          }
        }
        if (selectedLevelNode_ < 0 && !levelNodes_.empty()) selectedLevelNode_ = 0;
      }
    }
  }
  if (kind_ == EffectKind::ReverbDepth && !lanes_.empty() && !lanes_.front().points.empty()) {
    const bool restored = restoreSelectionAfterRebuild();
    if (!restored && (selectedPoint_ < 0 || selectedPoint_ >= static_cast<int>(lanes_.front().points.size()))) {
      for (std::size_t i = 0; i < lanes_.front().points.size(); ++i) {
        if (lanes_.front().points[i].offset == 0xFFFFFFFFu) continue;
        selectedPoint_ = static_cast<int>(i);
        selectedSwitchPoints_.clear();
        selectedSwitchPoints_.insert(selectedPoint_);
        break;
      }
      if (selectedPoint_ < 0) {
        selectedPoint_ = 0;
        selectedSwitchPoints_.clear();
        selectedSwitchPoints_.insert(0);
      }
    }
  }
  updateEditor();
}

QString LaneCanvas::valuesText(const EffectLane& lane) const {
  // THE VELOCITY PAGE'S STRIP COUNTS NOTES AND NAMES THE RANGE (docs/138 §4.6). A tick:value list of every
  // note would be thousands of entries and would say nothing the bars do not: a velocity belongs to an onset,
  // so the useful summary is how many onsets carry one and the span they cover.
  if (lane.kind == EffectKind::Velocity) {
    if (lane.points.empty()) {
      return QString::fromStdString(akseq::loc::tr("effect.rack.noValues"));
    }
    int minimum = akseq::edit::NoteVelocities::kMax;
    int maximum = akseq::edit::NoteVelocities::kMin;
    for (const auto& point : lane.points) {
      minimum = std::min(minimum, point.value);
      maximum = std::max(maximum, point.value);
    }
    return QStringLiteral("%1 notes   velocity %2..%3")
        .arg(static_cast<int>(lane.points.size()))
        .arg(minimum)
        .arg(maximum);
  }
  // THE VOLUME PAGE'S STRIP SAYS WHAT IS ON THE LANE, not a bare tick:value list: the tab's whole point is
  // that the breakpoints are different KINDS, so the header counts them (the left pane explains one).
  if (lane.kind == EffectKind::Volume && !levelNodes_.empty()) return nodeSummaryText();
  // A modulation page with typed nodes counts the KINDS on the strip, like the Volume page: the tab's point is
  // that the breakpoints are different things, so a bare tick:value list would throw that away.
  if (akseq::edit::tabHasEffectNodes(lane.kind) && !effectNodes_.empty()) return nodeSummaryText2();
  // THE EFFECT'S VALUES, which is half of what the user asked a per-effect tab to show: "when the user goes
  // into that tab, they will see the tab values as well as the lane envelope".
  //
  // The values are the lane's own BREAKPOINTS, printed as `tick:value` in the model's units, plus the
  // count. For a modulator the numbers that matter are not per-breakpoint at all but the ones that
  // describe the wobble — delay, rate, shape, depth — so those are read from `modulationSpans` and printed
  // instead. Which of the two a page shows is decided by the KIND rather than by whether a span happens to
  // be present, so the layout of a page does not change under the user as a song plays.
  if (lane.kind == EffectKind::VibratoDepth || lane.kind == EffectKind::TremoloDepth) {
    // `modulationSpans` reads the AKAO arm events (0xB4/0xB8) and their delay/rate/shape operands. An N-SPC
    // document's vibrato/tremolo commands are its own dialect's (`$E3/$DE`, `$EB/$E5`) and carry the same
    // three operands but different bytes, so a span recomputed from AKAO opcodes here would find nothing and
    // print "no span" over a lane that has points. The page then lists the lane's depth breakpoints below.
    const bool akaoDocument =
        seq_ != nullptr && seq_->driver != akseq::codec::akao::SourceDriver::NinSnes;
    const bool wantTremolo = lane.kind == EffectKind::TremoloDepth;
    if (akaoDocument) {
      for (const auto& span : akseq::edit::modulationSpans(*seq_)) {
        if (span.track != static_cast<std::uint8_t>(track_)) continue;
        if (span.isTremolo != wantTremolo) continue;
        return QStringLiteral("delay %1   rate %2   shape %3   depth %4")
            .arg(span.delay)
            .arg(span.rate)
            .arg(span.shape)
            .arg(span.depth);
      }
      return QStringLiteral("no %1 span on this track").arg(effectName(lane.kind));
    }
  }

  if (lane.kind == EffectKind::PitchWheel) {
    QStringList parts;
    for (const auto& pt : lane.points) {
      if (pt.fadeStart) continue;
      parts << QStringLiteral("%1:%2%3st").arg(pt.tick).arg(pt.value > 0 ? "+" : "").arg(pt.value);
      if (parts.size() >= 12) {
        parts << QStringLiteral("...");
        break;
      }
    }
    if (parts.isEmpty()) return QString::fromStdString(akseq::loc::tr("effect.rack.noValues"));
    return parts.join(QStringLiteral("   "));
  }

  // Every effect that is a two-state switch shows its commands in the effect's own words (ON/OFF), which
  // is what the per-effect tab is for: the user asked to SEE the switch, not a pair of 1s and 0s. Keyed on
  // `isSwitchEffect` rather than a hand-written list, so a switch added to the model cannot silently fall
  // through to the numeric tick:value strip.
  if (akseq::edit::isSwitchEffect(lane.kind)) {
    QStringList parts;
    for (const auto& pt : lane.points) {
      parts << QStringLiteral("%1:%2")
                   .arg(pt.tick)
                   .arg(QString::fromStdString(akseq::loc::tr(
                       pt.value > 0 ? "effect.rack.on" : "effect.rack.off")));
      if (parts.size() >= 12) {
        parts << QStringLiteral("...");
        break;
      }
    }
    if (parts.isEmpty()) {
      // A switch the track touches but has never issued a command for (e.g. only 0xAC NoiseClock): the
      // lane draws the faded OFF line, and the strip says why there is nothing to list.
      return QString::fromStdString(akseq::loc::tr("effect.rack.noValues"));
    }
    return parts.join(QStringLiteral("   "));
  }

  if (lane.kind == EffectKind::Crossfade) {
    QStringList parts;
    if (seq_ != nullptr && track_ >= 0 && track_ < static_cast<int>(seq_->tracks.size())) {
      int prog1 = -1, prog2 = -1;
      for (const auto& ev : seq_->tracks[track_].events) {
        if (ev.opcode == 0xF4 && ev.raw.size() >= 2) {
          prog1 = ev.raw[0];
          prog2 = ev.raw[1];
          break;
        }
      }
      if (prog1 >= 0) {
        parts << QStringLiteral("Voice A: %1   Voice B: %2").arg(prog1).arg(prog2);
      }
    }
    for (const auto& pt : lane.points) {
      if (pt.fadeStart) continue;
      parts << QStringLiteral("%1:bal %2").arg(pt.tick).arg(pt.value);
      if (parts.size() >= 12) {
        parts << QStringLiteral("...");
        break;
      }
    }
    if (parts.isEmpty()) return QStringLiteral("Dual-sample crossfade (Anxious Heart): 0xF4/0xF6/0xF7");
    return parts.join(QStringLiteral("   "));
  }

  QStringList parts;
  for (const auto& pt : lane.points) {
    parts << QStringLiteral("%1:%2").arg(pt.tick).arg(pt.value);
    if (parts.size() >= 12) {
      parts << QStringLiteral("...");
      break;
    }
  }
  if (parts.isEmpty()) return QStringLiteral("no values");
  return parts.join(QStringLiteral("   "));
}

void LaneCanvas::paintLane(QPainter& p, const EffectLane& lane, const QRect& band) {
  const QColor ink = laneColour(lane.kind);

  // The band's surface and its top edge. The edge is what separates one lane from the next when a lane is
  // scrolled half out of view.
  p.fillRect(band, theme_.windowBg);
  p.setPen(theme_.border);
  p.drawLine(band.left(), band.top(), band.right(), band.top());

  // THE BAR GRID, the same vertical lines per measure the track list's rows carry: "these vertical lines
  // need to show in both the track list and the effects main." Drawn after the band's surface and before
  // the curve, so a line reads as part of the band's background.
  for (std::int32_t measureTick : measureTicks_) {
    const int x = xForTick(measureTick);
    if (x < band.left() + 1 || x > band.right()) continue;
    p.setPen(theme_.gridLine);
    p.drawLine(x, band.top() + 1, x, band.bottom());
  }

  if (page_ == 0) {
    // The lane's label, in the left column, so it is never drawn over the data. The WORD is the catalog's
    // (`effect_names.h`): the user reported these lanes still reading Volume / Pan / Reverb after the
    // bilingual round, because they were taking the core's format identifier instead of a UI string.
    p.setPen(ink);
    p.drawText(QRect(metrics::kPad, band.top(), originX_ - metrics::kPad * 2, band.height()),
               Qt::AlignLeft | Qt::AlignVCenter,
               effectName(lane.kind));
    p.setPen(theme_.textFaint);
    const auto pointCount = lane.points.size();
    const QString pointCountLabel = QString::fromStdString(
        akseq::loc::trPlural("lanes.points", static_cast<long long>(pointCount),
                             {{"count", std::to_string(pointCount)}}));
    p.drawText(QRect(metrics::kPad, band.top(), originX_ - metrics::kPad * 2, band.height()),
               Qt::AlignLeft | Qt::AlignBottom, pointCountLabel);
  }

  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);
  const int midY = (plotTop + plotBottom) / 2;
  const bool isSwitch = akseq::edit::isSwitchEffect(lane.kind);
  // THE PER-NOTE VELOCITY LANE IS A BAR CHART, NOT A CURVE (docs/138 §4.6): each point is ONE NOTE's
  // velocity at the note's tick, so a line between two points would draw an interpolation the audio never
  // plays. It is excluded from the generic curve paths below and drawn as bars further down.
  const bool isVelocity = (lane.kind == akseq::edit::EffectKind::Velocity);
  const bool isPitchWheel = (lane.kind == akseq::edit::EffectKind::PitchWheel);
  constexpr double kPitchWheelMax = 12.0;
  const int yOn = plotTop + 4;
  const int yOff = plotBottom - 2;
  const auto yForValue = [&](int value) {
    if (isSwitch) return value > 0 ? yOn : yOff;
    if (isPitchWheel) {
      const double norm = std::clamp(static_cast<double>(value) / kPitchWheelMax, -1.0, 1.0);
      return midY - static_cast<int>(std::lround(norm * (plotH / 2.0)));
    }
    const double f = std::clamp(static_cast<double>(value) /
                                      static_cast<double>(akseq::edit::effectValueMax(lane.kind)),
                                  0.0, 1.0);
    return plotBottom - static_cast<int>(std::lround(f * plotH));
  };

  // Draw guide labels in the left column so they are NEVER obscured by the envelope pane or fill:
  p.setFont(theme_.uiFont(-3, true));
  p.setPen(theme_.textFaint);
  const int leftGutterW = originX_ - metrics::kPad * 2;
  if (isSwitch) {
    p.drawText(QRect(metrics::kPad, yOn - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
               QString::fromStdString(akseq::loc::tr("effect.rack.on")));
    p.drawText(QRect(metrics::kPad, yOff - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
               QString::fromStdString(akseq::loc::tr("effect.rack.off")));
  } else if (isPitchWheel) {
    p.drawText(QRect(metrics::kPad, plotTop - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("+12st"));
    p.drawText(QRect(metrics::kPad, midY - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("0"));
    p.drawText(QRect(metrics::kPad, plotBottom - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("-12st"));
  } else {
    p.drawText(QRect(metrics::kPad, plotTop - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("127"));
    p.drawText(QRect(metrics::kPad, midY - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("64"));
    p.drawText(QRect(metrics::kPad, plotBottom - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("0"));
  }
  p.setFont(theme_.uiFont(-1));

  p.save();
  p.setClipRect(band.adjusted(1, 1, -1, -1));

  if (isSwitch) {
    // Reference line at the off position:
    p.setPen(theme_.rowLine);
    p.drawLine(band.left() + 1, yOff, band.right() - 1, yOff);
  } else {
    // A centre guide, so a pan/pitch-wheel lane's zero and a level lane's midpoint are readable without a grid.
    p.setPen(theme_.rowLine);
    p.drawLine(band.left() + 1, midY, band.right() - 1, midY);
  }

  // ---- THE VELOCITY BARS ------------------------------------------------------------------------
  //
  // One bar per note, from the lane's baseline to the note's velocity: the height IS the level the Player
  // applies to that note (`edit::expandVelocityForPlayback` composes the same table), so the picture and the
  // audio share one source. Selected bar gets the accent, and the bar is capped with a 3 px head so a bar
  // whose top is hidden by the band edge is still readable.
  if (isVelocity) {
    const QColor barColour = theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set);
    for (std::size_t i = 0; i < lane.points.size(); ++i) {
      const auto& pt = lane.points[i];
      const int x = xForTick(pt.tick);
      if (x < band.left() + 1 || x > band.right() - 1) continue;
      const bool selected = page_ == 2 && pointSelected(static_cast<int>(i));
      // WHILE A DRAG IS IN FLIGHT the selected bar draws the value under the cursor, not the model's value:
      // the page is the drag's feedback, and the model is not written until release.
      const int shownValue = (selected && dragValue_ > 0) ? dragValue_ : pt.value;
      const int y = yForValue(shownValue);
      p.setPen(QPen(selected ? theme_.accent : barColour, selected ? 2.6 : 1.8, Qt::SolidLine,
                    Qt::RoundCap));
      p.drawLine(x, plotBottom, x, y);
      p.setPen(Qt::NoPen);
      p.setBrush(selected ? theme_.accent : barColour);
      p.drawRect(QRect(x - 1, y - 1, 3, 2));
    }
    p.setBrush(Qt::NoBrush);
  }

  // Determine end of track for holding static envelope values.
  std::int32_t lastTick = 0;
  if (seq_ != nullptr) {
    if (track_ >= 0 && track_ < static_cast<int>(seq_->tracks.size())) {
      lastTick = seq_->tracks[track_].endTick;
    } else {
      for (const auto& trk : seq_->tracks) lastTick = std::max(lastTick, trk.endTick);
    }
  }
  if (!lane.points.empty() && lastTick < lane.points.back().tick) {
    lastTick = lane.points.back().tick;
  }

  // The panbrello band first, so the centre line is drawn on top of it.
  if (lane.banded && !lane.points.empty()) {
    QPainterPath upper;
    QPainterPath lower;
    const int x0 = xForTick(lane.points.front().tick);
    upper.moveTo(x0, yForValue(lane.points.front().bandHigh));
    lower.moveTo(x0, yForValue(lane.points.front().bandLow));

    for (std::size_t i = 0; i + 1 < lane.points.size(); ++i) {
      const auto& ptA = lane.points[i];
      const auto& ptB = lane.points[i + 1];
      const int xB = xForTick(ptB.tick);
      if (ptA.fadeStart) {
        upper.lineTo(xB, yForValue(ptB.bandHigh));
        lower.lineTo(xB, yForValue(ptB.bandLow));
      } else {
        upper.lineTo(xB, yForValue(ptA.bandHigh));
        upper.lineTo(xB, yForValue(ptB.bandHigh));
        lower.lineTo(xB, yForValue(ptA.bandLow));
        lower.lineTo(xB, yForValue(ptB.bandLow));
      }
    }

    const auto& ptLast = lane.points.back();
    const int xEnd = xForTick(lastTick);
    if (xEnd > xForTick(ptLast.tick)) {
      upper.lineTo(xEnd, yForValue(ptLast.bandHigh));
      lower.lineTo(xEnd, yForValue(ptLast.bandLow));
    }

    QPainterPath closed = upper;
    closed.connectPath(lower.toReversed());
    p.setPen(Qt::NoPen);
    QColor fill = ink;
    fill.setAlpha(46);
    p.setBrush(fill);
    p.drawPath(closed);
  }

  // Switch envelope fill at bottom: for On segments, fill underneath the envelope down to the lane bottom.
  if (isSwitch && !lane.points.empty()) {
    QColor fill = ink;
    fill.setAlpha(46);
    if (lane.points.size() == 1) {
      if (lane.points.front().value > 0) {
        const int xA = xForTick(lane.points.front().tick);
        const int xEnd = std::max(xA, xForTick(lastTick));
        if (xEnd > xA) {
          p.fillRect(QRect(xA, yOn, xEnd - xA, plotBottom - yOn), fill);
        }
      }
    } else {
      for (std::size_t i = 0; i + 1 < lane.points.size(); ++i) {
        if (lane.points[i].value > 0) {
          const int xA = xForTick(lane.points[i].tick);
          const int xB = xForTick(lane.points[i + 1].tick);
          if (xB > xA) {
            p.fillRect(QRect(xA, yOn, xB - xA, plotBottom - yOn), fill);
          }
        }
      }
      if (lane.points.back().value > 0) {
        const int xLast = xForTick(lane.points.back().tick);
        const int xEnd = xForTick(lastTick);
        if (xEnd > xLast) {
          p.fillRect(QRect(xLast, yOn, xEnd - xLast, plotBottom - yOn), fill);
        }
      }
    }
  }

  // Pitch Wheel bipolar fill: fill between the envelope and the ZERO line (midY), so positive
  // semitone glides fill upward and negative glides fill downward. That is what makes the ramp
  // read as "the pitch went from here to there" rather than as a level.
  if (isPitchWheel && lane.points.size() > 1) {
    QColor fill = ink;
    fill.setAlpha(46);
    p.setPen(Qt::NoPen);
    p.setBrush(fill);
    for (std::size_t i = 0; i + 1 < lane.points.size(); ++i) {
      const auto& ptA = lane.points[i];
      const auto& ptB = lane.points[i + 1];
      const int xA = xForTick(ptA.tick);
      const int xB = xForTick(ptB.tick);
      if (xB < xA) continue;
      const int yA = yForValue(ptA.value);
      const int yB = yForValue(ptB.value);
      if (ptA.fadeStart) {
        // A FADE's fill follows the diagonal the envelope draws.
        // If the fade crosses midY (zero crossing), split into two triangles to avoid self-intersecting polygon artifacts:
        if ((yA < midY && yB > midY) || (yA > midY && yB < midY)) {
          const double frac = static_cast<double>(midY - yA) / static_cast<double>(yB - yA);
          const double xCross = static_cast<double>(xA) + frac * static_cast<double>(xB - xA);
          QPolygonF poly1;
          poly1 << QPointF(xA, midY) << QPointF(xA, yA) << QPointF(xCross, midY);
          p.drawPolygon(poly1);
          QPolygonF poly2;
          poly2 << QPointF(xCross, midY) << QPointF(xB, yB) << QPointF(xB, midY);
          p.drawPolygon(poly2);
        } else {
          QPolygonF poly;
          poly << QPointF(xA, midY) << QPointF(xA, yA) << QPointF(xB, yB) << QPointF(xB, midY);
          p.drawPolygon(poly);
        }
      } else {
        // A HOLD is not an interpolation: the envelope draws a horizontal line at yA until xB and drops/rises
        // to yB there. The fill has to be the RECTANGLE under that line (plus the step's own sliver), not a
        // trapezoid slanting towards the next point - a slanted fill under a holding line is exactly the
        // "fills do not connect with their nodes" the user reported on this page.
        QPolygonF hold;
        hold << QPointF(xA, midY) << QPointF(xA, yA) << QPointF(xB, yA) << QPointF(xB, midY);
        p.drawPolygon(hold);
        if (yA != yB) {
          // The vertical step at xB: a fill one pixel wide between the two levels, so the filled area has no
          // gap where the line jumps.
          p.fillRect(QRectF(xB - 0.5, std::min(yA, yB), 1.5, std::abs(yA - yB)), fill);
        }
      }
    }
    // Hold the last value to the end of the track:
    if (!lane.points.empty()) {
      const int xLast = xForTick(lane.points.back().tick);
      const int xEnd = xForTick(lastTick);
      if (xEnd > xLast) {
        const int yLast = yForValue(lane.points.back().value);
        QPolygonF poly;
        poly << QPointF(xLast, midY) << QPointF(xLast, yLast) << QPointF(xEnd, yLast)
             << QPointF(xEnd, midY);
        p.drawPolygon(poly);
      }
    }
  }

  // The envelope segments:
  // - A fade continuously ramps diagonally between its start and target.
  // - A static set value holds straight horizontally (jump interpolation) until the next breakpoint.
  // - Distinct colors signify the action: fade out, fade in, and static set.
  const auto segColour = [&](const EffectPoint& ptA, const EffectPoint& ptB) -> QColor {
    if (ptA.fadeStart) {
      if (ptB.value > ptA.value) {
        return theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn);
      } else if (ptB.value < ptA.value) {
        return theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
      }
    }
    return theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set);
  };

  // Draw faint 0 or off status line BEFORE the first effect is used, so no effect randomly starts:
  if (!akseq::edit::isDiscreteEffect(lane.kind) && !isVelocity) {
    const auto defaultValForLane = [](akseq::edit::EffectKind kind, bool isSwitchEffect) -> int {
      if (isSwitchEffect) return 0;
      if (kind == akseq::edit::EffectKind::Pan || kind == akseq::edit::EffectKind::Crossfade) return 64;
      if (kind == akseq::edit::EffectKind::Volume) return 127;
      return 0;  // PitchWheel, Vibrato, Tremolo, Reverb, Noise, etc. are 0 / off
    };

    const int defaultVal = defaultValForLane(lane.kind, isSwitch);
    const int yInit = yForValue(defaultVal);
    const int x0 = std::max(originX_, xForTick(0));

    QColor faintOff = theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
    faintOff.setAlpha(110);
    p.setPen(QPen(faintOff, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));

    if (lane.points.empty()) {
      const int xEnd = std::max(x0, xForTick(lastTick));
      if (xEnd > x0) p.drawLine(x0, yInit, xEnd, yInit);
    } else if (lane.points.front().tick > 0) {
      const int xFirst = xForTick(lane.points.front().tick);
      if (xFirst > x0) {
        p.drawLine(x0, yInit, xFirst, yInit);
        const int yFirst = yForValue(lane.points.front().value);
        if (yFirst != yInit) {
          const QColor stepCol = (lane.points.front().value > defaultVal)
                                     ? theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn)
                                     : theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
          p.setPen(QPen(stepCol, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
          p.drawLine(xFirst, yInit, xFirst, yFirst);
        }
      }
    }
  }

  // THE ADSR RAIL HAS NO CONNECTING CURVE (isDiscreteEffect): its points are the eight independent envelope
  // registers, and a line from an attack rate to a sustain level would draw an interpolation between two
  // different parameters. The band, grid, axis labels and typed glyphs carry the page; the rail's points
  // are the glyphs themselves.
  if (!akseq::edit::isDiscreteEffect(lane.kind) && !isVelocity) {
    if (lane.points.size() == 1) {
      const auto& pt = lane.points.front();
      const int xA = xForTick(pt.tick);
      const int xEnd = std::max(xA, xForTick(lastTick));
      const int py = yForValue(pt.value);
      p.setPen(QPen(theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set), 2.2, Qt::SolidLine,
                    Qt::RoundCap, Qt::RoundJoin));
      p.drawLine(xA, py, xEnd, py);
    } else if (lane.points.size() > 1) {
    for (std::size_t i = 0; i + 1 < lane.points.size(); ++i) {
      const auto& ptA = lane.points[i];
      const auto& ptB = lane.points[i + 1];
      const int xA = xForTick(ptA.tick);
      const int xB = xForTick(ptB.tick);
      const int yA = yForValue(ptA.value);
      const int yB = yForValue(ptB.value);

      if (ptA.fadeStart) {
        // Continuous ramp: bright neon for fade in, deep dark for fade out.
        QColor rampCol;
        if (ptB.value > ptA.value) {
          rampCol = theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn);
        } else if (ptB.value < ptA.value) {
          rampCol = theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
        } else {
          rampCol = theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set);
        }
        p.setPen(QPen(rampCol, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(xA, yA, xB, yB);
      } else {
        // Static set value (hold node type): stays horizontal at set value.
        const QColor holdCol = theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set);
        p.setPen(QPen(holdCol, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(xA, yA, xB, yA);

        // When a value change (jump/step) happens at xB:
        if (yA != yB) {
          const QColor stepCol = (ptB.value > ptA.value)
              ? theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn)
              : theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
          p.setPen(QPen(stepCol, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
          p.drawLine(xB, yA, xB, yB);
        }
      }
    }

    // After the last breakpoint: value stays static to the end of the track.
    const auto& ptLast = lane.points.back();
    const int xLast = xForTick(ptLast.tick);
    const int xEnd = xForTick(lastTick);
    if (xEnd > xLast) {
      const int yLast = yForValue(ptLast.value);
      p.setPen(QPen(theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set), 2.0,
                    Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      p.drawLine(xLast, yLast, xEnd, yLast);
    }
  }
  }

  // THE SELECTED RAMP'S CONNECTION. A fade's two glyphs are one event; when either is selected, the segment
  // between them (and both ends) is drawn in the accent colour, so the pair reads as ONE fade rather than two
  // unrelated dots. A user asked exactly this: "the polygon connecting them should highlight too right?"
  const std::uint32_t rampOffset = selectedRampOffset();
  if (rampOffset != 0xFFFFFFFFu) {
    const EffectPoint* rampStart = nullptr;
    const EffectPoint* rampEnd = nullptr;
    for (const auto& point : lane.points) {
      if (point.offset != rampOffset) continue;
      if (point.fadeStart) rampStart = &point;
      else if (point.fadeEnd) rampEnd = &point;
    }
    if (rampStart != nullptr && rampEnd != nullptr) {
      const int xA = xForTick(rampStart->tick);
      const int xB = xForTick(rampEnd->tick);
      const int yA = yForValue(rampStart->value);
      const int yB = yForValue(rampEnd->value);
      p.setPen(QPen(theme_.accent, 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      p.setBrush(Qt::NoBrush);
      p.drawLine(xA, yA, xB, yB);
      p.setPen(QPen(theme_.accent, 1.6));
      p.drawEllipse(QPointF(xA, yA), 5.0, 5.0);
      p.drawEllipse(QPointF(xB, yB), 5.0, 5.0);
    }
  }

  // A SELECTED ON/OFF COMMAND ring, the same accent treatment the typed nodes get: the point is one command,
  // and the left pane names it.
  if (isSwitchPage()) {
    for (std::size_t i = 0; i < lane.points.size(); ++i) {
      if (!pointSelected(static_cast<int>(i))) continue;
      const auto& point = lane.points[i];
      const int x = xForTick(point.tick);
      const int y = yForValue(point.value);
      p.setPen(QPen(theme_.accent, 1.8));
      p.setBrush(Qt::NoBrush);
      p.drawEllipse(QPointF(x, y), 6.0, 6.0);
    }
  }

  // Breakpoint dots: distinct action colors and crisp node indicators.
  //
  // ON THE VOLUME PAGE THE TYPED GLYPH LAYER REPLACES THESE DOTS (docs/91): the lane paints the same points,
  // and two marks for one breakpoint would read as two nodes - the typed square/circle/triangle is the one that
  // carries the KIND. Main keeps its dots because no glyph layer is drawn there.
  const bool typedLevelNodes = page_ != 0 && (lane.kind == EffectKind::Volume ||
                                              akseq::edit::tabHasEffectNodes(lane.kind));
  for (std::size_t i = 0; i < lane.points.size() && !typedLevelNodes; ++i) {
    const auto& pt = lane.points[i];
    const int x = xForTick(pt.tick);
    if (x < 0) continue;
    if (lane.points.size() <= 64 || isSwitch) {
      QColor dotCol;
      if (isSwitch) {
        dotCol = (pt.value > 0)
            ? theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn)
            : theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
      } else if (pt.fadeStart && i + 1 < lane.points.size()) {
        dotCol = (lane.points[i + 1].value > pt.value)
            ? theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn)
            : theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
      } else if (pt.fadeEnd && i > 0) {
        dotCol = (pt.value > lane.points[i - 1].value)
            ? theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn)
            : theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
      } else if (i > 0 && lane.points[i - 1].value != pt.value) {
        dotCol = (pt.value > lane.points[i - 1].value)
            ? theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn)
            : theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
      } else {
        dotCol = theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set);
      }
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(dotCol);
      p.drawEllipse(QPointF(x, yForValue(pt.value)), 3.0, 3.0);
    }
  }

  p.restore();
}

QRect LaneCanvas::effectBandRect() const {
  // The SAME rectangle paintEvent gives a per-effect band (page != 0): every glyph must sit on the curve's
  // own geometry, so the geometry is stated once here and read by the glyphs, the LFO scope and the hit test.
  //
  // ITEM 4 OF THE 2026-10-20 ROUND REMOVED THE TOP STRIP: the numbers that used to sit above the band ("8
  // nodes: ...") are gone at the user's request, so the band starts at the top of the pane. The left column
  // belongs to the node editor (a real widget child), which is why the band starts at originX_.
  //
  // VERTICAL ZOOM still applies: the band scales about the pane centre (full height at zoom 1), and the
  // widget clips whatever leaves its bounds.
  const int available = std::max(60, height() - kPlotPad);
  const int bandH = std::clamp(static_cast<int>(std::lround(static_cast<double>(available) * verticalZoom_)),
                               kBigLaneHeight / 2, available * 4);
  const int top = (available - bandH) / 2 - scrollY_;
  return QRect(originX_, top, std::max(1, width() - originX_), bandH);
}

double LaneCanvas::ticksPerSecondAt(std::int32_t tick) const {
  // The song's own tempo in force at `tick`, in notation ticks per second: the LFO scope needs it to turn
  // the driver's rate law (Hz) into an x-distance, so the wobble zooms with the shared timeline instead of
  // being drawn at a fixed number of pixels per form step (which is what made zoom do nothing on the Pan
  // tab). `tempo_` holds the song's 0xE8 map and is populated for every page in rebuild(); a song with no
  // tempo event runs at the driver default the Player uses.
  const int ppqn = (seq_ != nullptr && seq_->ppqn > 0) ? seq_->ppqn : 48;
  double bpm = 120.0;
  for (const TempoPoint& point : tempo_) {
    if (point.first > tick) break;
    bpm = point.second;
  }
  return bpm / 60.0 * static_cast<double>(ppqn);
}

int LaneCanvas::yForLevel(int effective, const QRect& band) const {
  // The scalar lane's y, identical to paintLane's non-switch mapping: the bottom of the plot is 0, the top is
  // 127. Antialiasing and rounding are the same lround, so a glyph's y and the line through it cannot differ.
  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);
  const double f = std::clamp(
      static_cast<double>(effective) /
          static_cast<double>(akseq::edit::effectValueMax(kind_)),
      0.0, 1.0);
  return plotBottom - static_cast<int>(std::lround(f * plotH));
}

void LaneCanvas::paintLevelGlyph(QPainter& p, const akseq::edit::LevelNode& node, int x, int y,
                                 bool selected) {
  using akseq::edit::LevelNodeKind;
  using akseq::edit::LevelNodeShape;
  const bool isVolumeSink = node.kind == LevelNodeKind::VolumeSet;
  const bool isExpressionSink = node.kind == LevelNodeKind::ExpressionSet ||
                                node.kind == LevelNodeKind::ExpressionRamp;
  QColor colour = isVolumeSink ? theme_.levelVolume
                 : isExpressionSink ? theme_.levelExpression
                                    : theme_.levelDerived;
  p.save();
  p.setRenderHint(QPainter::Antialiasing, true);
  // THE SHAPE STATES THE KIND. Square = channel volume set; circle = expression set; triangle = a ramp's
  // start (pointing up/down/flat by its derived direction); diamond = a ramp's landing; hollow ring = the
  // driver's start state; X = an interrupted fade's cut. A selected node gets the theme's brightest ring, so
  // "the left pane is describing THIS one" is a mark on the lane, not only a label beside it.
  switch (node.shape) {
    case LevelNodeShape::Set:
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      if (isVolumeSink) {
        p.drawRect(QRectF(x - 3.0, y - 3.0, 6.0, 6.0));
      } else {
        p.drawEllipse(QPointF(x, y), 3.4, 3.4);
      }
      break;
    case LevelNodeShape::RampUp:
    case LevelNodeShape::RampDown: {
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      if (node.rampEnd) {
        // THE LANDING IS A DIAMOND: the same ramp as the triangle, but the handle that edits the TARGET.
        QPolygonF diamond;
        diamond << QPointF(x, y - 4.1) << QPointF(x + 4.1, y) << QPointF(x, y + 4.1)
                << QPointF(x - 4.1, y);
        p.drawPolygon(diamond);
      } else {
        // THE START IS A TRIANGLE; its orientation is the DIRECTION derived from start vs target.
        const double dy = node.shape == LevelNodeShape::RampUp ? -1.0 : 1.0;
        QPolygonF triangle;
        triangle << QPointF(x, y + dy * 4.8) << QPointF(x - 4.1, y - dy * 3.0)
                 << QPointF(x + 4.1, y - dy * 3.0);
        p.drawPolygon(triangle);
      }
      break;
    }
    case LevelNodeShape::RampFlat: {
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      p.drawRect(QRectF(x - 3.4, y - 1.4, 6.8, 2.8));
      break;
    }
    case LevelNodeShape::Default: {
      p.setPen(QPen(colour, 1.3));
      p.setBrush(Qt::NoBrush);
      p.drawEllipse(QPointF(x, y), 3.0, 3.0);
      break;
    }
    case LevelNodeShape::Cut: {
      p.setPen(QPen(colour, 1.4, Qt::SolidLine, Qt::RoundCap));
      p.drawLine(QPointF(x - 3.0, y - 3.0), QPointF(x + 3.0, y + 3.0));
      p.drawLine(QPointF(x - 3.0, y + 3.0), QPointF(x + 3.0, y - 3.0));
      break;
    }
    default:
      // THE MODULATION-ONLY SHAPES (Arm, OneShot, Off, Step) are never produced for a level node; the shared
      // enum makes the compiler ask. Draw the derived ring rather than inventing a mark for a case that
      // cannot occur.
      p.setPen(QPen(colour, 1.2));
      p.setBrush(Qt::NoBrush);
      p.drawEllipse(QPointF(x, y), 3.0, 3.0);
      break;
  }
  if (selected) {
    p.setPen(QPen(theme_.textPrimary, 1.4));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QPointF(x, y), 7.0, 7.0);
  }
  p.restore();
}


// -------------------------------------------------------------------------------------------------
// THE MODULATION PAGES' TYPED NODES (docs/93). Pan first: the same layer docs/91 built for Volume, driven by
// core's EffectNode list, so the glyph, the pane story and the model cannot disagree about what a node is.
// -------------------------------------------------------------------------------------------------

namespace {

// THE PITCH PAGE HAS TWO UNITS ON ONE AXIS (2026-10-21, docs/121 §6.4.1). A Pitch node's `value` is normally in
// semitones - a slide's offset, a standing transpose - and the page's +/-12 layout is that unit. The tuning
// nodes are the exception: `TuningSet`/`TuningAdd` carry the driver's raw playback-rate byte, which the model's
// own law reads as a SIGNED byte spanning one octave (player.cpp `case 0xD8`: semitones = int8(raw) x 0.09375).
// Normalising the raw byte as if it were semitones put a negative detune at the TOP of the graph: raw 250 is
// int8 -6 = -0.56 st, and raw 110 is +10.31 st. This is the one statement of that conversion for the glyph
// layer; the lane half of the same law lives in `effect_lanes.cpp`'s standing-pitch synthesis.
[[nodiscard]] double effectNodeLaneValue(const akseq::edit::EffectNode& node) {
  switch (node.kind) {
    case akseq::edit::EffectNodeKind::TuningSet:
    case akseq::edit::EffectNodeKind::TuningAdd:
      // The node keeps the RAW operand (so the pane and the edit round-trip can print/write the byte), and only
      // this glyph mapping crosses the law. The cast reproduces the driver's register width: an accumulated
      // value beyond the byte reads as the byte it wraps to, exactly as a hardware add would.
      return static_cast<double>(static_cast<std::int8_t>(node.value)) * 0.09375;
    case akseq::edit::EffectNodeKind::TransposeSet:
    case akseq::edit::EffectNodeKind::TransposeAdd:
    default:
      // Everything else on this page is already semitones (a slide's offset, a transpose), and every other
      // tab's lane values are already in its own unit.
      return static_cast<double>(node.value);
  }
}

}  // namespace

int LaneCanvas::yForEffectNode(double value, const QRect& band) const {
  // Same mapping as paintLane for this tab: 0..127 bottom-to-top for the pan/depth lanes, and the bipolar
  // +/-12 semitone layout for the Pitch page (the existing PitchWheel lane's own scale), stated once so a
  // glyph always sits ON the line it describes.
  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);
  if (kind_ == EffectKind::PitchWheel) {
    constexpr double kPitchWheelMax = 12.0;
    const int midY = (plotTop + plotBottom) / 2;
    const double norm = std::clamp(value / kPitchWheelMax, -1.0, 1.0);
    return midY - static_cast<int>(std::lround(norm * (plotH / 2.0)));
  }
  const double f = std::clamp(
      value / static_cast<double>(akseq::edit::effectValueMax(kind_)), 0.0, 1.0);
  return plotBottom - static_cast<int>(std::lround(f * plotH));
}

int LaneCanvas::laneValueAt(std::int32_t tick) const {
  // The page lane's value in force at a tick: the centre a panbrello wobbles about, or the depth level a
  // tremolo/vibrato scope sits on. A fade interpolates; a set holds. This is the same reading the lane's own
  // drawing uses, so the scope cannot drift off the line.
  if (lanes_.empty() || lanes_.front().points.empty()) return 64;
  const EffectLane& lane = lanes_.front();
  int value = lane.points.front().value;
  for (std::size_t i = 0; i < lane.points.size(); ++i) {
    const EffectPoint& pt = lane.points[i];
    if (pt.tick > tick) break;
    if (pt.fadeStart && i + 1 < lane.points.size() && pt.tick < tick) {
      const EffectPoint& next = lane.points[i + 1];
      if (tick < next.tick) {
        const double fraction = static_cast<double>(tick - pt.tick) /
                                static_cast<double>(std::max<std::int32_t>(1, next.tick - pt.tick));
        return pt.value + static_cast<int>(std::lround((next.value - pt.value) * fraction));
      }
    }
    value = pt.value;
  }
  return value;
}

int LaneCanvas::lfoDepthAt(std::int32_t tick, akseq::edit::EffectNodeSink sink) const {
  using akseq::edit::EffectNodeKind;
  using akseq::edit::EffectNodeSink;
  int depth = 0;
  for (const auto& node : effectNodes_) {
    if (node.tick > tick) break;
    if (sink == EffectNodeSink::PanLfo && node.kind == EffectNodeKind::PanLfoDepth) depth = node.value;
    if (sink == EffectNodeSink::Tremolo && node.kind == EffectNodeKind::TremoloDepth) depth = node.value;
    if (sink == EffectNodeSink::Vibrato && node.kind == EffectNodeKind::VibratoDepth) depth = node.value;
    if (node.shape == akseq::edit::NodeShape::Arm && node.sink == sink && node.settings.depth > depth) {
      depth = node.settings.depth;
    }
  }
  return depth;
}

namespace {

// -------------------------------------------------------------------------------------------------
// THE LFO SCOPE'S RANGE QUERY (performance, 2026-10-24).
//
// The scope draws, for every screen pixel of an armed region, the RANGE of LFO-form entries that pixel
// covers. That range used to be approximated by sampling up to 24 entries per pixel, and each pixel also
// re-scanned the lane's points, the node list and the tempo map to read its centre, depth and tempo. The
// cost therefore grew with pixels x armed regions x (form entries + nodes + lane points), which is the
// "when the vibrato wave looks more complex and large it takes a while to render" the user reported: a
// form with a long cycle, a fast rate or a zoomed-out timeline puts many entries in one pixel.
//
// A form is a FIXED table, so the min/max over any run of its entries is a static range query: one sparse
// table per form, built once, answers it in O(1). The lane centre, the depth and the tempo are STEP
// functions over ticks, so their per-pixel lookups become cursors that only move forward (the x loop is
// monotonic in ticks). Together these remove every per-pixel scan from the scope painter; what is left is
// the per-pixel curve evaluation itself.
struct LfoRangeTables {
  bool valid = false;
  const std::int16_t* values = nullptr;  // the form this was built from (identity check)
  std::size_t head = 0;                  // one-time lead-in entries [0, head)
  std::size_t loop = 0;                  // repeating entries [head, head + loop)
  std::int16_t allMin = 0;
  std::int16_t allMax = 0;
  // Sparse tables (level -> (min,max) for windows of 2^level): range over the head, and over the loop
  // stored TWICE so a wrapped range is a contiguous one.
  std::vector<std::vector<std::pair<std::int16_t, std::int16_t>>> headTable;
  std::vector<std::vector<std::pair<std::int16_t, std::int16_t>>> loopTable;
  std::vector<int> headLog;
  std::vector<int> loopLog;

  static void buildSparse(const std::int16_t* data, std::size_t n,
                          std::vector<std::vector<std::pair<std::int16_t, std::int16_t>>>& table,
                          std::vector<int>& logs) {
    logs.assign(n + 1, 0);
    for (std::size_t i = 2; i <= n; ++i) logs[i] = logs[i / 2] + 1;
    table.clear();
    if (n == 0) return;
    table.emplace_back(n);
    for (std::size_t i = 0; i < n; ++i) table[0][i] = {data[i], data[i]};
    for (std::size_t level = 1, span = 2; span <= n; ++level, span <<= 1) {
      const std::size_t half = span >> 1;
      std::vector<std::pair<std::int16_t, std::int16_t>> row(n - span + 1);
      for (std::size_t i = 0; i + span <= n; ++i) {
        const auto a = table[level - 1][i];
        const auto b = table[level - 1][i + half];
        row[i] = {std::min(a.first, b.first), std::max(a.second, b.second)};
      }
      table.push_back(std::move(row));
    }
  }

  [[nodiscard]] static std::pair<std::int16_t, std::int16_t> query(
      const std::vector<std::vector<std::pair<std::int16_t, std::int16_t>>>& table,
      const std::vector<int>& logs, std::size_t left, std::size_t right) {
    const std::size_t length = right - left + 1;
    const int level = logs[length];
    const auto a = table[static_cast<std::size_t>(level)][left];
    const auto b = table[static_cast<std::size_t>(level)][right - (std::size_t{1} << level) + 1];
    return {std::min(a.first, b.first), std::max(a.second, b.second)};
  }
};

LfoRangeTables& lfoRangeTables(unsigned formId, const akseq::play::LfoForm& form) {
  static std::array<LfoRangeTables, 16> cache;
  LfoRangeTables& tables = cache[formId & 0x0FU];
  if (tables.valid && tables.values == form.values) return tables;
  // Rebuild for this form. The sixteen driver tables are static, so the values pointer is a stable identity;
  // the key is the form id the caller already holds (lfoForm() masks it to four bits).
  tables = LfoRangeTables{};
  tables.values = form.values;
  tables.head = form.loopStart;
  tables.loop = (form.count > 3 && form.count >= form.loopStart + 3) ? (form.count - 3 - form.loopStart) : 0;
  if (tables.loop == 0) {
    tables.valid = false;
    return tables;
  }
  LfoRangeTables::buildSparse(form.values, tables.head, tables.headTable, tables.headLog);
  std::vector<std::int16_t> doubled;
  doubled.reserve(tables.loop * 2);
  for (std::size_t i = 0; i < tables.loop * 2; ++i) {
    doubled.push_back(form.values[tables.head + (i % tables.loop)]);
  }
  LfoRangeTables::buildSparse(doubled.data(), doubled.size(), tables.loopTable, tables.loopLog);
  tables.allMin = 32767;
  tables.allMax = -32768;
  for (const std::int16_t value : doubled) {
    tables.allMin = std::min(tables.allMin, value);
    tables.allMax = std::max(tables.allMax, value);
  }
  for (std::size_t i = 0; i < tables.head; ++i) {
    tables.allMin = std::min(tables.allMin, form.values[i]);
    tables.allMax = std::max(tables.allMax, form.values[i]);
  }
  tables.valid = true;
  return tables;
}

// The raw (int16) form-value range over the integer entries [first, last]. `last` is clamped by the caller
// so this never has to walk more than one full cycle; a span covering the whole form returns the global
// range in O(1).
std::pair<int, int> lfoValueRange(const LfoRangeTables& tables, std::uint64_t first, std::uint64_t last) {
  int minValue = 32767;
  int maxValue = -32768;
  auto take = [&](std::pair<std::int16_t, std::int16_t> range) {
    minValue = std::min<int>(minValue, range.first);
    maxValue = std::max<int>(maxValue, range.second);
  };
  if (first < tables.head) {
    const std::uint64_t headLast = std::min<std::uint64_t>(last, tables.head - 1);
    if (first <= headLast) {
      take(LfoRangeTables::query(tables.headTable, tables.headLog, static_cast<std::size_t>(first),
                                 static_cast<std::size_t>(headLast)));
    }
    first = headLast + 1;
  }
  if (first <= last && tables.loop > 0) {
    const std::uint64_t count = last - first + 1;
    if (count >= tables.loop) {
      minValue = std::min<int>(minValue, tables.allMin);
      maxValue = std::max<int>(maxValue, tables.allMax);
    } else {
      const std::size_t offset = static_cast<std::size_t>((first - tables.head) % tables.loop);
      take(LfoRangeTables::query(tables.loopTable, tables.loopLog, offset, offset + count - 1));
    }
  }
  if (minValue > maxValue) {
    minValue = 0;
    maxValue = 0;
  }
  return {minValue, maxValue};
}

}  // namespace

void LaneCanvas::paintLfoScopes(QPainter& p, const QRect& band, const QRect& dirty) {
  // THE LFO SHAPE, FROM THE DRIVER'S OWN TABLE (the user: "The envelopes also need to show the pan LFO shape in
  // the envelope"). For every armed region the page draws the form's own amplitudes as a scope.
  //
  // THE HORIZONTAL SCALE COMES FROM THE TIMELINE (2026-10-20). This used to draw one form step every 9 pixels,
  // deliberately independent of the song's scale, and that is exactly the defect the user reported on the Pan
  // tab: "it's not zooming in and out". A scope drawn in fixed pixels does not respond to the shared timeline
  // zoom at all, so zooming in left the wobble the same size while the lane and grid around it grew. The
  // phase is now computed in TICKS from the driver's own rate law (`lfoRateHzForCode`, the same function the
  // Player uses), so a cycle occupies `ticksPerSecond / rateHz` ticks and stretches/compresses with the
  // timeline exactly like the lane under it. The pane still prints the rate operand and its law badge: a
  // pixel width is never presented as a frequency, it is DERIVED from the frequency the Player uses.
  using akseq::edit::EffectNodeSink;
  using akseq::edit::NodeShape;
  if (seq_ == nullptr || lanes_.empty()) return;
  const int ppqn = (seq_->ppqn > 0) ? seq_->ppqn : 48;

  // THE PER-SINK STEP LISTS. The old painter called `lfoDepthAt()` and `laneValueAt()` once per pixel, and
  // each of those scanned the whole node list / point list. Both are STEP functions of the tick (a value
  // holds until the next node), so they are pre-extracted here once and read by a cursor that only moves
  // forward: per-pixel work becomes O(1).
  struct TickValue {
    std::int32_t tick;
    int value;
  };
  const auto sinkSlot = [](EffectNodeSink sink) {
    return sink == EffectNodeSink::PanLfo ? 0 : sink == EffectNodeSink::Tremolo ? 1 : sink == EffectNodeSink::Vibrato ? 2 : -1;
  };
  std::array<std::vector<TickValue>, 3> explicitDepth;
  std::array<std::vector<TickValue>, 3> armDepth;
  for (const auto& node : effectNodes_) {
    const int slot = sinkSlot(node.sink);
    if (slot < 0) continue;
    const std::size_t list = static_cast<std::size_t>(slot);
    if (node.shape == NodeShape::Arm) armDepth[list].push_back(TickValue{node.tick, node.settings.depth});
    if ((slot == 0 && node.kind == akseq::edit::EffectNodeKind::PanLfoDepth) ||
        (slot == 1 && node.kind == akseq::edit::EffectNodeKind::TremoloDepth) ||
        (slot == 2 && node.kind == akseq::edit::EffectNodeKind::VibratoDepth)) {
      explicitDepth[list].push_back(TickValue{node.tick, node.value});
    }
  }
  const std::vector<EffectPoint>* lanePoints = lanes_.empty() ? nullptr : &lanes_.front().points;
  std::vector<std::int32_t> noteOnTicks;
  if (track_ >= 0 && static_cast<std::size_t>(track_) < seq_->tracks.size()) {
    for (const auto& ev : seq_->tracks[static_cast<std::size_t>(track_)].events) {
      if (ev.category == akseq::codec::akao::Category::Note) {
        noteOnTicks.push_back(ev.tick);
      }
    }
    std::sort(noteOnTicks.begin(), noteOnTicks.end());
  }

  p.save();
  p.setClipRect(band.adjusted(1, 1, -1, -1));
  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);
  const double pixelsPerTick = std::max(1e-9, pixelsPerTick_);
  const auto tickAtX = [&](int x) {
    return static_cast<double>(x + scrollX_ - originX_) / pixelsPerTick;
  };
  for (const auto& node : effectNodes_) {
    if (node.shape != NodeShape::Arm) continue;
    if (node.regionEndTick <= node.tick) continue;
    // ONLY THE DIRTY STRIP. The translucent playhead overlay makes Qt repaint the strip under the bar every
    // frame, so this paint is called with a narrow update rect while playing; evaluating the form for the
    // whole width (every arm, every pixel) was the cost that slowed the VU meter on a dense Vibrato/LFO page.
    // A wider margin keeps the antialiased edges of the drawn band intact when only a strip is requested.
    const int xStart = std::max({band.left() + 1, dirty.left() - 2, xForTick(node.tick)});
    const int xEnd = std::min({band.right() - 1, dirty.right() + 2, xForTick(node.regionEndTick)});
    if (xEnd - xStart < 4) continue;

    const bool isPan = node.sink == EffectNodeSink::PanLfo;
    const EffectKind colourKind =
        isPan ? EffectKind::Pan
              : (node.sink == EffectNodeSink::Tremolo ? EffectKind::TremoloDepth
                                                      : EffectKind::VibratoDepth);
    const QColor colour = theme_.effectColour(colourKind, Theme::EffectSegmentType::Set);
    const akseq::play::LfoForm* form =
        akseq::play::lfoForm(static_cast<unsigned>(node.settings.form));
    const bool usable = form != nullptr && form->count > 3 && form->values != nullptr;
    const std::size_t loopLength = usable ? (form->count - 3 - form->loopStart) : 0;

    if (!usable) {
      // A SHAPE THIS BUILD DOES NOT CARRY IS DRAWN AS A NEUTRAL BAND AND SAID SO IN THE PANE, never as a sine.
      QColor neutral = theme_.textFaint;
      neutral.setAlpha(140);
      p.setPen(QPen(neutral, 1.0, Qt::DashLine));
      const int mid = (band.top() + band.bottom()) / 2;
      p.drawLine(xStart, mid - 6, xEnd, mid - 6);
      p.drawLine(xStart, mid + 6, xEnd, mid + 6);
      continue;
    }
    if (loopLength == 0) continue;
    LfoRangeTables& tables = lfoRangeTables(static_cast<unsigned>(node.settings.form), *form);
    if (!tables.valid) continue;

    // The driver's rate law: the form advances `rateHz * loopLength` entries per second, so one entry per
    // `ticksPerSecond / (rateHz * loopLength)` ticks. `lfoRateHzForCode` is the Player's own function.
    const int rateCode = std::max(1, node.settings.rate);
    const double rateHz = akseq::play::lfoRateHzForCode(rateCode, node.settings.form);
    if (!(rateHz > 0.0)) continue;

    // The amplitude mapping from a normalised form value to a screen y, identical for min and max sampling.
    const auto yForNorm = [&](double norm, int base, int depth) {
      if (isPan) {
        // PAN: the excursion is in PAN UNITS, so the band is the pan position the audio visits. This is the
        // same unit the pan lane draws and the same one 0xBD's depth operand states.
        const int offset = static_cast<int>(std::lround(norm * depth));
        return yForEffectNode(std::clamp(base + offset, 0, 127), band);
      }
      // TREMOLO / VIBRATO: the lane draws the DEPTH PARAMETER, not the modulated level, so a value-unit band
      // would be a category error. Draw the shape at a readable amplitude scaled by depth and keep the
      // numbers (delay/rate/form/depth and the law badge) in the pane. The square root keeps small depths
      // visible; the drawing never claims a unit it does not have.
      const double normalised = std::sqrt(std::clamp(depth / 127.0, 0.0, 1.0));
      const int amplitudePx = static_cast<int>(std::lround(normalised * (plotH * 0.30)));
      const int centreY = yForEffectNode(base, band);
      const int waveY = centreY - static_cast<int>(std::lround(norm * amplitudePx));
      return std::clamp(waveY, band.top() + 2, band.bottom() - 2);
    };

    // ---- the cursors: tempo, lane centre, depth ----
    const double tickStart = tickAtX(xStart);
    std::size_t tempoIndex = 0;
    double bpm = 120.0;
    while (tempoIndex < tempo_.size() && tempo_[tempoIndex].first <= tickStart) {
      bpm = tempo_[tempoIndex].second;
      ++tempoIndex;
    }
    double stepsPerTick = rateHz * static_cast<double>(loopLength) /
                          std::max(1.0, bpm / 60.0 * static_cast<double>(ppqn));

    std::size_t laneIndex = 0;
    bool laneBeforeFirst = true;
    if (lanePoints != nullptr && !lanePoints->empty() && lanePoints->front().tick <= tickStart) {
      laneBeforeFirst = false;
      while (laneIndex + 1 < lanePoints->size() && (*lanePoints)[laneIndex + 1].tick <= tickStart) {
        ++laneIndex;
      }
    }
    const auto laneBaseAt = [&](std::int32_t tick) {
      if (lanePoints == nullptr || lanePoints->empty()) return 64;
      if (laneBeforeFirst) {
        if (lanePoints->front().tick > tick) return lanePoints->front().value;
        laneBeforeFirst = false;
        laneIndex = 0;
      }
      while (laneIndex + 1 < lanePoints->size() && (*lanePoints)[laneIndex + 1].tick <= tick) {
        ++laneIndex;
      }
      const EffectPoint& point = (*lanePoints)[laneIndex];
      if (point.fadeStart && laneIndex + 1 < lanePoints->size() && point.tick < tick) {
        const EffectPoint& next = (*lanePoints)[laneIndex + 1];
        if (tick < next.tick) {
          const double fraction = static_cast<double>(tick - point.tick) /
                                  static_cast<double>(std::max<std::int32_t>(1, next.tick - point.tick));
          return point.value + static_cast<int>(std::lround((next.value - point.value) * fraction));
        }
      }
      return point.value;
    };

    const int slot = sinkSlot(node.sink);
    int explicitValue = 0;
    std::size_t explicitIndex = 0;
    int armValue = 0;
    std::size_t armIndex = 0;
    if (slot >= 0) {
      const std::size_t list = static_cast<std::size_t>(slot);
      while (explicitIndex < explicitDepth[list].size() &&
             explicitDepth[list][explicitIndex].tick <= tickStart) {
        explicitValue = explicitDepth[list][explicitIndex].value;
        ++explicitIndex;
      }
      while (armIndex < armDepth[list].size() && armDepth[list][armIndex].tick <= tickStart) {
        armValue = std::max(armValue, armDepth[list][armIndex].value);
        ++armIndex;
      }
    }
    const auto depthAt = [&](std::int32_t tick) {
      if (slot < 0) return 0;
      const std::size_t list = static_cast<std::size_t>(slot);
      while (explicitIndex < explicitDepth[list].size() &&
             explicitDepth[list][explicitIndex].tick <= tick) {
        explicitValue = explicitDepth[list][explicitIndex].value;
        ++explicitIndex;
      }
      while (armIndex < armDepth[list].size() && armDepth[list][armIndex].tick <= tick) {
        armValue = std::max(armValue, armDepth[list][armIndex].value);
        ++armIndex;
      }
      return std::max(explicitValue, armValue);
    };

    QPolygonF upper;
    QPolygonF lower;
    upper.reserve(xEnd - xStart + 2);
    lower.reserve(xEnd - xStart + 2);
    const int panFadeCs = (isPan && node.settings.fadeCs > 0) ? node.settings.fadeCs : 0;
    const bool retriggerOnNote = (!isPan || panFadeCs > 0) && !noteOnTicks.empty();
    const double delayTicks = node.settings.delay > 0 ? static_cast<double>(node.settings.delay) : 0.0;
    std::size_t noteIndex = 0;
    while (noteIndex + 1 < noteOnTicks.size() && noteOnTicks[noteIndex + 1] <= tickStart) {
      ++noteIndex;
    }
    for (int x = xStart; x <= xEnd; ++x) {
      const double tick0 = tickAtX(x);
      const double tick1 = tickAtX(x + 1);
      // The tempo map is a step function: only re-derive the entries-per-tick factor when the tempo changes.
      while (tempoIndex < tempo_.size() && tempo_[tempoIndex].first <= tick0) {
        bpm = tempo_[tempoIndex].second;
        ++tempoIndex;
        stepsPerTick = rateHz * static_cast<double>(loopLength) /
                       std::max(1.0, bpm / 60.0 * static_cast<double>(ppqn));
      }
      int rawMin = 0;
      int rawMax = 0;
      bool active = true;
      double phaseOriginTick = static_cast<double>(node.tick);
      if (retriggerOnNote) {
        while (noteIndex + 1 < noteOnTicks.size() && noteOnTicks[noteIndex + 1] <= tick0) {
          ++noteIndex;
        }
        if (noteOnTicks[noteIndex] > tick0) {
          active = false;
        } else {
          phaseOriginTick = static_cast<double>(noteOnTicks[noteIndex]) + delayTicks;
          if (tick0 < phaseOriginTick) active = false;
        }
      }
      if (active) {
        const double step0 = std::max(0.0, (tick0 - phaseOriginTick) * stepsPerTick);
        const double step1 = std::max(0.0, (tick1 - phaseOriginTick) * stepsPerTick);
        // ONE PIXEL MAY COVER MANY FORM ENTRIES when the timeline is zoomed out (a fast LFO in a short
        // window). Sampling a fixed handful of them would alias into a slower-looking wobble, which is how a
        // scope lies about a rate; the sparse table answers the exact band of entries the pixel spans.
        // The clamp keeps the index far from the sparse tables' bounds on a degenerate timeline (the old
        // painter clamped to the same 4e9 before its sampling loop).
        const double from = std::clamp(std::min(step0, step1), 0.0, 4.0e9);
        const double to = std::clamp(std::max(step0, step1), 0.0, 4.0e9);
        const std::uint64_t first = static_cast<std::uint64_t>(from);
        const std::uint64_t last = static_cast<std::uint64_t>(to);
        if (last - first + 1 >= tables.head + tables.loop) {
          rawMin = tables.allMin;
          rawMax = tables.allMax;
        } else {
          const auto range = lfoValueRange(tables, first, last);
          rawMin = range.first;
          rawMax = range.second;
        }
      }
      double normMin = std::clamp(static_cast<double>(rawMin) / 32767.0, -1.0, 1.0);
      double normMax = std::clamp(static_cast<double>(rawMax) / 32767.0, -1.0, 1.0);
      if (panFadeCs > 0) {
        const double ticksPerSec = std::max(1.0, bpm / 60.0 * static_cast<double>(ppqn));
        const double fadeTicks = (static_cast<double>(panFadeCs) * 0.01) * ticksPerSec;
        const double panFade =
            fadeTicks > 0.0 ? std::clamp((tick0 - phaseOriginTick) / fadeTicks, 0.0, 1.0) : 1.0;
        normMin *= panFade;
        normMax *= panFade;
      }
      const int base = laneBaseAt(static_cast<std::int32_t>(tick0));
      const int depth = depthAt(static_cast<std::int32_t>(tick0));
      upper.push_back(QPointF(x, yForNorm(normMax, base, depth)));
      lower.push_back(QPointF(x, yForNorm(normMin, base, depth)));
    }
    if (upper.size() < 2) continue;
    // THE BAND IS FILLED AS VERTICAL STRIPS, NOT AS ONE CLOSED POLYGON. The polygon (upper edge, then the
    // lower edge reversed) was the expensive half of this paint: a zoomed-out or fast LFO makes the two
    // edges cross each other many times, and QPainter's antialiased scanline fill of a heavily
    // self-intersecting polygon cost 7+ ms for a single arm on the user's report ("the more depth and speed
    // there is, the longer it takes"). One 1-pixel vertical line per column is the same picture — the
    // columns are adjacent, so they merge into a solid band — and its cost is linear in the pixels.
    QColor fill = colour;
    fill.setAlpha(34);
    QVector<QLineF> strips;
    strips.reserve(upper.size());
    for (int i = 0; i < upper.size(); ++i) {
      const qreal top = std::min(upper[i].y(), lower[i].y());
      const qreal bottom = std::max(upper[i].y(), lower[i].y());
      if (bottom - top < 0.5) continue;  // a readable zoom: the two edges coincide, nothing to fill
      strips.push_back(QLineF(upper[i].x(), top, upper[i].x(), bottom));
    }
    p.setPen(QPen(fill, 1.0, Qt::SolidLine, Qt::FlatCap));
    p.drawLines(strips);
    // The excursion's edge(s). At a readable zoom the two edges coincide into one drawn line - the shape
    // itself; zoomed out they open into the band of positions the audio visits.
    p.setPen(QPen(colour, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    // OUTLINES ARE DRAWN ALIASED, DELIBERATELY. Measured while fixing the user's "the more depth and
    // speed there is, the longer it takes to render": an ANTIALIASED stroke of a dense LFO band is the
    // one pathological cost in this paint (4.1 ms for a single 83-point arm on this machine; the same
    // stroke aliased is 0.7 ms), while the visible result at this 1-pixel width is indistinguishable in a
    // screenshot. The band itself is the strip fill above; these two polylines are its edges.
    p.save();
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(QPen(colour, 1.4, Qt::SolidLine, Qt::FlatCap, Qt::MiterJoin));
    p.drawPolyline(upper);
    p.drawPolyline(lower);
    p.restore();
  }
  p.restore();
}

void LaneCanvas::paintEffectGlyph(QPainter& p, const akseq::edit::EffectNode& node, int x, int y,
                                  bool selected) {
  using akseq::edit::EffectNodeSink;
  using akseq::edit::NodeShape;
  const EffectKind colourKind =
      node.sink == EffectNodeSink::PanLfo     ? EffectKind::Pan  // pan LFO nodes live on the Pan tab
      : node.sink == EffectNodeSink::Tremolo  ? EffectKind::TremoloDepth
      : node.sink == EffectNodeSink::Vibrato  ? EffectKind::VibratoDepth
      : node.sink == EffectNodeSink::Pitch    ? EffectKind::PitchWheel
      : node.sink == EffectNodeSink::Adsr     ? EffectKind::Adsr
                                              : EffectKind::Pan;
  Theme::EffectSegmentType segment = Theme::EffectSegmentType::Set;
  if (node.shape == NodeShape::RampUp) segment = Theme::EffectSegmentType::FadeIn;
  if (node.shape == NodeShape::RampDown) segment = Theme::EffectSegmentType::FadeOut;
  QColor colour = theme_.effectColour(colourKind, segment);
  if (node.readOnly) colour = theme_.levelDerived;
  p.save();
  p.setRenderHint(QPainter::Antialiasing, true);
  // ONE SHAPE VOCABULARY (docs/93 §2): square = set, triangle = ramp start (direction derived), diamond = a
  // ramp's landing/step, circle = an arm, hollow square+slash = off, X = a cut, triangle-right = one-shot.
  switch (node.shape) {
    case NodeShape::Set:
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      p.drawRect(QRectF(x - 3.0, y - 3.0, 6.0, 6.0));
      break;
    case NodeShape::RampUp:
    case NodeShape::RampDown: {
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      if (node.rampEnd) {
        QPolygonF diamond;
        diamond << QPointF(x, y - 4.1) << QPointF(x + 4.1, y) << QPointF(x, y + 4.1)
                << QPointF(x - 4.1, y);
        p.drawPolygon(diamond);
      } else {
        const double dy = node.shape == NodeShape::RampUp ? -1.0 : 1.0;
        QPolygonF triangle;
        triangle << QPointF(x, y + dy * 4.8) << QPointF(x - 4.1, y - dy * 3.0)
                 << QPointF(x + 4.1, y - dy * 3.0);
        p.drawPolygon(triangle);
      }
      break;
    }
    case NodeShape::RampFlat:
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      p.drawRect(QRectF(x - 3.4, y - 1.4, 6.8, 2.8));
      break;
    case NodeShape::Arm:
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      p.drawEllipse(QPointF(x, y), 3.4, 3.4);
      if (node.sink == EffectNodeSink::PanLfo || node.sink == EffectNodeSink::Tremolo ||
          node.sink == EffectNodeSink::Vibrato) {
        QFont labelFont = p.font();
        labelFont.setPixelSize(9);
        labelFont.setBold(true);
        p.setFont(labelFont);
        p.setPen(colour);
        p.drawText(x + 6, y + 3, QStringLiteral("LFO"));
      }
      break;
    case NodeShape::Step: {
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      QPolygonF diamond;
      diamond << QPointF(x, y - 3.4) << QPointF(x + 3.4, y) << QPointF(x, y + 3.4)
              << QPointF(x - 3.4, y);
      p.drawPolygon(diamond);
      break;
    }
    case NodeShape::OneShot: {
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      QPolygonF triangle;
      triangle << QPointF(x + 4.6, y) << QPointF(x - 3.4, y - 3.8) << QPointF(x - 3.4, y + 3.8);
      p.drawPolygon(triangle);
      break;
    }
    case NodeShape::Off:
      p.setPen(QPen(colour, 1.3));
      p.setBrush(Qt::NoBrush);
      p.drawRect(QRectF(x - 2.8, y - 2.8, 5.6, 5.6));
      p.drawLine(QPointF(x - 3.6, y + 3.6), QPointF(x + 3.6, y - 3.6));
      break;
    case NodeShape::Default:
      p.setPen(QPen(colour, 1.3));
      p.setBrush(Qt::NoBrush);
      p.drawEllipse(QPointF(x, y), 3.0, 3.0);
      break;
    case NodeShape::Cut:
      p.setPen(QPen(colour, 1.4, Qt::SolidLine, Qt::RoundCap));
      p.drawLine(QPointF(x - 3.0, y - 3.0), QPointF(x + 3.0, y + 3.0));
      p.drawLine(QPointF(x - 3.0, y + 3.0), QPointF(x + 3.0, y - 3.0));
      break;
  }
  if (selected) {
    p.setPen(QPen(theme_.textPrimary, 1.4));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QPointF(x, y), 7.0, 7.0);
  }
  p.restore();
}

void LaneCanvas::paintEffectNodes(QPainter& p, const QRect& band) {
  if (effectNodes_.empty()) return;
  p.save();
  p.setClipRect(band.adjusted(1, 1, -1, -1));
  // Minimum glyph spacing so a dense pan ramp does not turn into a solid bar; the selected node and the ramp
  // handles always draw, because those are the ones the pane can describe.
  int lastDrawnX = std::numeric_limits<int>::min();
  for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
    const auto& node = effectNodes_[i];
    const int x = xForTick(node.tick);
    if (x < band.left() - 8 || x > band.right() + 8) continue;
    const bool selected = effectNodeSelected(static_cast<int>(i));
    if (!selected && !node.rampEnd && std::abs(x - lastDrawnX) < 3) continue;
    lastDrawnX = x;
    const int y = yForEffectNode(effectNodeLaneValue(node), band);
    paintEffectGlyph(p, node, x, y, selected);
  }
  p.restore();
}

QString LaneCanvas::nodeSummaryText2() const {
  // The strip counts KINDS: "9 nodes: Pan set x3, Pan fade x2, ..." - the tab's whole point is that the
  // breakpoints are different things, so a bare tick:value list would throw the typing away.
  QStringList parts;
  for (const auto& info : akseq::edit::effectNodeInfos()) {
    int count = 0;
    for (const auto& node : effectNodes_) count += node.kind == info.kind ? 1 : 0;
    if (count == 0) continue;
    parts << QStringLiteral("%1 x%2")
                 .arg(QString::fromStdString(akseq::loc::tr(info.nameKey)))
                 .arg(count);
  }
  if (parts.isEmpty()) return QString::fromStdString(akseq::loc::tr("effect.rack.noValues"));
  return QString::fromStdString(akseq::loc::tr(
      "effect.page.nodeCount",
      {{"count", std::to_string(effectNodes_.size())}, {"kinds", parts.join(QStringLiteral(", ")).toStdString()}}));
}

QString LaneCanvas::effectNodeReport() const {
  if (!akseq::edit::tabHasEffectNodes(kind_)) return QString();
  int sets = 0, ramps = 0, arms = 0, steps = 0, offs = 0, cuts = 0;
  for (const auto& node : effectNodes_) {
    // BY SHAPE, not by one kind: a ramp is a ramp whether it is a pan fade, a depth slide, a pitch slide or the
    // crossfade layer's balance fade. (The accounting check needs every node to land in exactly one bucket.)
    if (node.shape == akseq::edit::NodeShape::Set) ++sets;
    else if (node.shape == akseq::edit::NodeShape::Cut) ++cuts;
    else if (node.shape == akseq::edit::NodeShape::Arm) ++arms;
    else if (node.shape == akseq::edit::NodeShape::Step) ++steps;
    else if (node.shape == akseq::edit::NodeShape::Off) ++offs;
    else ++ramps;  // RampUp / RampDown / RampFlat
  }
  // Built in pieces rather than with `%10`: Qt parses a two-digit placeholder, but a reader counting %1..%10
  // should not have to trust that; the string is a TEST READBACK and must be unambiguous. `editorFields` is
  // the item-4 readback: how many controls the left-pane EDITOR built for the selected node (the panes no
  // longer render explanations, so a character count would measure nothing).
  QString report = QStringLiteral("nodes=%1 sets=%2 ramps=%3 arms=%4 steps=%5 offs=%6 cuts=%7 selected=%8 "
                                  "editorFields=%9")
                       .arg(effectNodes_.size())
                       .arg(sets)
                       .arg(ramps)
                       .arg(arms)
                       .arg(steps)
                       .arg(offs)
                       .arg(cuts)
                       .arg(selectedEffectNode_)
                       .arg(editorFieldCount());
  report += QStringLiteral(" modelNodes=%1").arg(effectNodes_.size());
  return report;
}

void LaneCanvas::paintLevelNodes(QPainter& p, const QRect& band) {
  if (levelNodes_.empty()) return;
  p.save();
  p.setClipRect(band.adjusted(1, 1, -1, -1));
  // THE GLYPH LAYER SITS ON THE EFFECTIVE CURVE. `levelNodes_[i]` describes `lanes_.front().points[i]`, and
  // the y comes from the same mapping, so a node is always ON its own line (a node floating off the curve is
  // the "model passed, pixels failed" defect this project has paid for).
  int previousProgram = 0;
  int lastDrawnX = std::numeric_limits<int>::min();
  for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
    const akseq::edit::LevelNode& node = levelNodes_[i];
    const bool inProgram = node.program != 0;
    const bool programStart = inProgram && node.program != previousProgram;
    previousProgram = node.program;
    // A LEVEL PROGRAM COLLAPSES TO ONE GLYPH. FF4's $DC envelope is dozens of back-to-back 0xA9s; the curve
    // still shows every step, but one glyph per event would bury it. The count badge says how many.
    if (inProgram && !programStart && !levelNodeSelected(static_cast<int>(i))) continue;
    const int x = xForTick(node.tick);
    if (x < band.left() - 8 || x > band.right() + 8) continue;
    // DENSE LANES KEEP A MINIMUM GLYPH SPACING, except the selected node: two glyphs painted on the same pixel
    // would read as one event. Three px apart is still one node per 10 ticks at the usual zoom.
    if (std::abs(x - lastDrawnX) < 3 && !levelNodeSelected(static_cast<int>(i))) continue;
    lastDrawnX = x;
    const int y = yForLevel(node.effective, band);
    paintLevelGlyph(p, node, x, y, levelNodeSelected(static_cast<int>(i)));
    if (programStart) {
      p.setPen(theme_.levelExpression);
      p.setFont(theme_.uiFont(-3));
      p.drawText(QPointF(x + 5.0, y - 5.0), QStringLiteral("x%1").arg(node.programLength));
    }
  }
  p.restore();
}

QString LaneCanvas::nodeSummaryText() const {
  using akseq::edit::LevelNodeKind;
  int volumeSets = 0;
  int expressionSets = 0;
  int ramps = 0;
  int derived = 0;
  int programs = 0;
  for (const akseq::edit::LevelNode& node : levelNodes_) {
    switch (node.kind) {
      case LevelNodeKind::VolumeSet:
        ++volumeSets;
        break;
      case LevelNodeKind::ExpressionSet:
        ++expressionSets;
        break;
      case LevelNodeKind::ExpressionRamp:
        if (!node.rampEnd) ++ramps;
        break;
      case LevelNodeKind::DefaultLevel:
      case LevelNodeKind::FadeCut:
        ++derived;
        break;
      case LevelNodeKind::Count:
        break;
    }
    programs = std::max(programs, node.program);
  }
  QString text = QString::fromStdString(akseq::loc::tr(
      "level.page.header", {{"nodes", std::to_string(levelNodes_.size())},
                            {"volume", std::to_string(volumeSets)},
                            {"expression", std::to_string(expressionSets)},
                            {"ramps", std::to_string(ramps)},
                            {"derived", std::to_string(derived)}}));
  if (programs > 0) {
    text += QStringLiteral("; ") + QString::fromStdString(akseq::loc::tr(
        "level.page.program", {{"count", std::to_string(programs)}}));
  }
  return text;
}

QString LaneCanvas::levelNodeReport() const {
  if (kind_ != EffectKind::Volume || levelNodes_.empty()) return QString();
  using akseq::edit::LevelNodeKind;
  int volumeSets = 0;
  int expressionSets = 0;
  int ramps = 0;
  int derived = 0;
  int programs = 0;
  for (const akseq::edit::LevelNode& node : levelNodes_) {
    switch (node.kind) {
      case LevelNodeKind::VolumeSet:
        ++volumeSets;
        break;
      case LevelNodeKind::ExpressionSet:
        ++expressionSets;
        break;
      case LevelNodeKind::ExpressionRamp:
        if (!node.rampEnd) ++ramps;
        break;
      case LevelNodeKind::DefaultLevel:
      case LevelNodeKind::FadeCut:
        ++derived;
        break;
      case LevelNodeKind::Count:
        break;
    }
    programs = std::max(programs, node.program);
  }
  return QStringLiteral(
             "nodes=%1 volumeSets=%2 expressionSets=%3 ramps=%4 derived=%5 programs=%6 selected=%7 "
             "editorFields=%8")
      .arg(static_cast<int>(levelNodes_.size()))
      .arg(volumeSets)
      .arg(expressionSets)
      .arg(ramps)
      .arg(derived)
      .arg(programs)
      .arg(selectedLevelNode_)
      // The item-4 readback: how many controls the left-pane EDITOR built for the selected node. The pane no
      // longer renders explanations, so a text length would measure nothing.
      .arg(editorFieldCount());
}

// -------------------------------------------------------------------------------------------------
// NODE SELECTION AND EDITING (2026-10-20): click selects, drag moves, right-click deletes, and the left
// column is an editor. A ramp's two glyphs are ONE event and therefore ONE selection - clicking either rings
// both, which is the user's "highlight them both when clicking them".
// -------------------------------------------------------------------------------------------------

bool LaneCanvas::levelNodeSelected(int index) const {
  if (index < 0 || index >= static_cast<int>(levelNodes_.size())) return false;
  if (selectedLevelNodes_.count(index) > 0) return true;
  if (selectedLevelNode_ == index) return true;
  if (selectedLevelNode_ >= 0 && selectedLevelNode_ < static_cast<int>(levelNodes_.size())) {
    const akseq::edit::LevelNode& sel = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)];
    const akseq::edit::LevelNode& node = levelNodes_[static_cast<std::size_t>(index)];
    if (sel.offset != 0xFFFFFFFFu && sel.offset == node.offset) return true;
  }
  const akseq::edit::LevelNode& node = levelNodes_[static_cast<std::size_t>(index)];
  if (node.offset != 0xFFFFFFFFu) {
    for (int selIdx : selectedLevelNodes_) {
      if (selIdx >= 0 && selIdx < static_cast<int>(levelNodes_.size())) {
        if (levelNodes_[static_cast<std::size_t>(selIdx)].offset == node.offset) return true;
      }
    }
  }
  return false;
}

bool LaneCanvas::effectNodeSelected(int index) const {
  if (index < 0 || index >= static_cast<int>(effectNodes_.size())) return false;
  if (selectedEffectNodes_.count(index) > 0) return true;
  if (selectedEffectNode_ == index) return true;
  if (selectedEffectNode_ >= 0 && selectedEffectNode_ < static_cast<int>(effectNodes_.size())) {
    const auto& sel = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)];
    const auto& node = effectNodes_[static_cast<std::size_t>(index)];
    if (sel.offset != 0xFFFFFFFFu && sel.offset == node.offset) return true;
  }
  const auto& node = effectNodes_[static_cast<std::size_t>(index)];
  if (node.offset != 0xFFFFFFFFu) {
    for (int selIdx : selectedEffectNodes_) {
      if (selIdx >= 0 && selIdx < static_cast<int>(effectNodes_.size())) {
        if (effectNodes_[static_cast<std::size_t>(selIdx)].offset == node.offset) return true;
      }
    }
  }
  return false;
}

std::vector<std::uint32_t> LaneCanvas::selectedNodeOffsets() const {
  std::vector<std::uint32_t> offsets;
  const auto addUnique = [&offsets](std::uint32_t off) {
    if (off != 0xFFFFFFFFu && std::find(offsets.begin(), offsets.end(), off) == offsets.end()) {
      offsets.push_back(off);
    }
  };
  if (page_ == 1) {
    for (int idx : selectedTempoNodes_) {
      if (idx >= 0 && idx < static_cast<int>(tempoNodes_.size())) {
        addUnique(tempoNodes_[static_cast<std::size_t>(idx)].offset);
      }
    }
    if (offsets.empty() && selectedTempoNode_ >= 0 &&
        selectedTempoNode_ < static_cast<int>(tempoNodes_.size())) {
      addUnique(tempoNodes_[static_cast<std::size_t>(selectedTempoNode_)].offset);
    }
    return offsets;
  }
  if (page_ != 2) return offsets;
  if (usesLanePointsSelection()) {
    if (!lanes_.empty()) {
      const auto& points = lanes_.front().points;
      for (int idx : selectedSwitchPoints_) {
        if (idx >= 0 && idx < static_cast<int>(points.size())) {
          addUnique(points[static_cast<std::size_t>(idx)].offset);
        }
      }
      if (offsets.empty() && selectedPoint_ >= 0 && selectedPoint_ < static_cast<int>(points.size())) {
        addUnique(points[static_cast<std::size_t>(selectedPoint_)].offset);
      }
    }
    return offsets;
  }
  if (kind_ == EffectKind::Volume) {
    for (int idx : selectedLevelNodes_) {
      if (idx >= 0 && idx < static_cast<int>(levelNodes_.size())) {
        const auto& node = levelNodes_[static_cast<std::size_t>(idx)];
        if (!node.readOnly) addUnique(node.offset);
      }
    }
    if (offsets.empty() && selectedLevelNode_ >= 0 && selectedLevelNode_ < static_cast<int>(levelNodes_.size())) {
      const auto& node = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)];
      if (!node.readOnly) addUnique(node.offset);
    }
    return offsets;
  }
  for (int idx : selectedEffectNodes_) {
    if (idx >= 0 && idx < static_cast<int>(effectNodes_.size())) {
      const auto& node = effectNodes_[static_cast<std::size_t>(idx)];
      if (!node.readOnly) addUnique(node.offset);
    }
  }
  if (offsets.empty() && selectedEffectNode_ >= 0 && selectedEffectNode_ < static_cast<int>(effectNodes_.size())) {
    const auto& node = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)];
    if (!node.readOnly) addUnique(node.offset);
  }
  return offsets;
}

bool LaneCanvas::selectedNodeIsRampEnd() const {
  if (page_ != 2 || isSwitchPage()) return false;
  if (kind_ == EffectKind::Volume) {
    if (selectedLevelNode_ < 0 || selectedLevelNode_ >= static_cast<int>(levelNodes_.size())) return false;
    const auto& node = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)];
    return node.kind == akseq::edit::LevelNodeKind::ExpressionRamp && node.rampEnd;
  }
  if (selectedEffectNode_ < 0 || selectedEffectNode_ >= static_cast<int>(effectNodes_.size())) return false;
  const auto& node = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)];
  return node.rampEnd;
}

std::int32_t LaneCanvas::selectedNodeStartTick() const {
  if (page_ != 2) return 0;
  if (isSwitchPage()) {
    if (!lanes_.empty() && selectedPoint_ >= 0 &&
        selectedPoint_ < static_cast<int>(lanes_.front().points.size())) {
      return lanes_.front().points[static_cast<std::size_t>(selectedPoint_)].tick;
    }
    return 0;
  }
  if (kind_ == EffectKind::Volume) {
    if (selectedLevelNode_ < 0 || selectedLevelNode_ >= static_cast<int>(levelNodes_.size())) return 0;
    const auto& node = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)];
    for (const auto& other : levelNodes_) {
      if (other.offset == node.offset && !other.rampEnd) return other.tick;
    }
    return node.tick;
  }
  if (selectedEffectNode_ < 0 || selectedEffectNode_ >= static_cast<int>(effectNodes_.size())) return 0;
  const auto& node = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)];
  for (const auto& other : effectNodes_) {
    if (other.offset == node.offset && !other.rampEnd) return other.tick;
  }
  return node.tick;
}

std::uint32_t LaneCanvas::selectedRampOffset() const {
  if (page_ != 2) return 0xFFFFFFFFu;
  if (kind_ == EffectKind::Volume) {
    if (selectedLevelNode_ < 0 || selectedLevelNode_ >= static_cast<int>(levelNodes_.size())) return 0xFFFFFFFFu;
    const auto& node = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)];
    if (node.kind != akseq::edit::LevelNodeKind::ExpressionRamp) return 0xFFFFFFFFu;
    return node.offset;
  }
  if (selectedEffectNode_ < 0 || selectedEffectNode_ >= static_cast<int>(effectNodes_.size())) return 0xFFFFFFFFu;
  const auto& node = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)];
  switch (node.kind) {
    case akseq::edit::EffectNodeKind::PanRamp:
    case akseq::edit::EffectNodeKind::TremoloSlide:
    case akseq::edit::EffectNodeKind::VibratoSlide:
    case akseq::edit::EffectNodeKind::PitchSlide:
    case akseq::edit::EffectNodeKind::CrossfadeBalanceFade:
      return node.offset;
    default:
      return 0xFFFFFFFFu;
  }
}

void LaneCanvas::rememberSelectionForRebuild() {
  rememberSelection_ = true;
  rememberTick_ = 0;
  rememberOffset_ = 0xFFFFFFFFu;
  rememberIsTempo_ = (page_ == 1);
  rememberIsLevel_ = (page_ == 2 && kind_ == EffectKind::Volume);
  rememberIsSwitch_ = (page_ == 2 && usesLanePointsSelection());
  rememberRampEnd_ = selectedNodeIsRampEnd();
  rememberPointOffset_ = 0xFFFFFFFFu;
  if (rememberIsSwitch_ && !lanes_.empty() && selectedPoint_ >= 0 &&
      selectedPoint_ < static_cast<int>(lanes_.front().points.size())) {
    rememberPointOffset_ = lanes_.front().points[static_cast<std::size_t>(selectedPoint_)].offset;
  }
  const auto offsets = selectedNodeOffsets();
  if (!offsets.empty()) rememberOffset_ = offsets.front();
  // The selection identity is the source event; the tick is a tie-breaker for a save where an event was moved.
  if (rememberIsTempo_) {
    if (selectedTempoNode_ >= 0 && selectedTempoNode_ < static_cast<int>(tempoNodes_.size())) {
      rememberTick_ = tempoNodes_[static_cast<std::size_t>(selectedTempoNode_)].tick;
    }
  } else if (rememberIsLevel_) {
    if (selectedLevelNode_ >= 0 && selectedLevelNode_ < static_cast<int>(levelNodes_.size())) {
      rememberTick_ = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)].tick;
    }
  } else if (selectedEffectNode_ >= 0 && selectedEffectNode_ < static_cast<int>(effectNodes_.size())) {
    rememberTick_ = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)].tick;
  }
}

bool LaneCanvas::restoreSelectionAfterRebuild() {
  if (!rememberSelection_) return false;
  rememberSelection_ = false;
  if (rememberIsTempo_ != (page_ == 1)) return false;
  if (rememberIsTempo_) {
    const std::uint32_t hintFrom = movedHintFrom_;
    const std::uint32_t hintTo = movedHintTo_;
    movedHintFrom_ = 0;
    movedHintTo_ = 0;
    const bool movedUnderUs =
        hintFrom != 0 && hintFrom != 0xFFFFFFFFu && hintTo != 0 && rememberOffset_ == hintFrom;
    if (rememberOffset_ != 0xFFFFFFFFu) {
      for (std::size_t i = 0; i < tempoNodes_.size(); ++i) {
        if (tempoNodes_[i].offset != rememberOffset_) continue;
        selectedTempoNode_ = static_cast<int>(i);
        selectedTempoNodes_.insert(selectedTempoNode_);
        return true;
      }
      if (movedUnderUs) {
        for (std::size_t i = 0; i < tempoNodes_.size(); ++i) {
          if (tempoNodes_[i].offset != hintTo) continue;
          selectedTempoNode_ = static_cast<int>(i);
          selectedTempoNodes_.insert(selectedTempoNode_);
          return true;
        }
      }
    }
    return false;
  }
  if (rememberOffset_ == 0xFFFFFFFFu) return false;
  if (rememberIsLevel_ != (kind_ == EffectKind::Volume)) return false;
  if (rememberIsSwitch_ != usesLanePointsSelection()) return false;
  if (rememberIsSwitch_) {
    if (lanes_.empty() || rememberPointOffset_ == 0xFFFFFFFFu) return false;
    const std::uint32_t hintFrom = movedHintFrom_;
    const std::uint32_t hintTo = movedHintTo_;
    movedHintFrom_ = 0;
    movedHintTo_ = 0;
    const bool movedUnderUs =
        hintFrom != 0 && hintFrom != 0xFFFFFFFFu && hintTo != 0 && rememberPointOffset_ == hintFrom;
    for (std::size_t i = 0; i < lanes_.front().points.size(); ++i) {
      if (lanes_.front().points[i].offset != rememberPointOffset_) continue;
      selectedPoint_ = static_cast<int>(i);
      selectedSwitchPoints_.insert(selectedPoint_);
      return true;
    }
    if (movedUnderUs) {
      for (std::size_t i = 0; i < lanes_.front().points.size(); ++i) {
        if (lanes_.front().points[i].offset != hintTo) continue;
        selectedPoint_ = static_cast<int>(i);
        selectedSwitchPoints_.insert(selectedPoint_);
        return true;
      }
    }
    return false;
  }
  // THE MOVED EVENT CHANGED BYTE ADDRESS. A drag is a byte reorder (22df8bb made Event::offset follow it,
  // which the export needs), so the remembered offset no longer names the dragged node and the exact
  // matches below would miss it — the editor would silently re-select the first node and show a tick the
  // user did not drag to (the shipped `--selftest-ui` caught exactly that). The shell reports where the
  // moved event landed (from → to); a remembered selection at `from` re-selects at `to`.
  const std::uint32_t hintFrom = movedHintFrom_;
  const std::uint32_t hintTo = movedHintTo_;
  movedHintFrom_ = 0;
  movedHintTo_ = 0;
  const bool movedUnderUs =
      hintFrom != 0 && hintFrom != 0xFFFFFFFFu && hintTo != 0 && rememberOffset_ == hintFrom;
  // THE SAME HANDLE, not merely the same event: a ramp's two glyphs share one offset, so matching only the offset
  // would move the selection to the START after the user dragged the LANDING (and the editor would look stale).
  if (rememberIsLevel_) {
    for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
      if (levelNodes_[i].offset != rememberOffset_ || levelNodes_[i].rampEnd != rememberRampEnd_) continue;
      selectedLevelNode_ = static_cast<int>(i);
      return true;
    }
    for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
      if (levelNodes_[i].offset != rememberOffset_) continue;
      selectedLevelNode_ = static_cast<int>(i);
      return true;
    }
    if (movedUnderUs) {
      for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
        if (levelNodes_[i].offset != hintTo) continue;
        selectedLevelNode_ = static_cast<int>(i);
        return true;
      }
    }
    return false;
  }
  for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
    if (effectNodes_[i].offset != rememberOffset_ || effectNodes_[i].rampEnd != rememberRampEnd_) continue;
    selectedEffectNode_ = static_cast<int>(i);
    return true;
  }
  for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
    if (effectNodes_[i].offset != rememberOffset_) continue;
    selectedEffectNode_ = static_cast<int>(i);
    return true;
  }
  if (movedUnderUs) {
    for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
      if (effectNodes_[i].offset != hintTo) continue;
      selectedEffectNode_ = static_cast<int>(i);
      return true;
    }
  }
  return false;
}

int LaneCanvas::hitLevelNodeAt(const QPoint& pos) const {
  if (kind_ != EffectKind::Volume || levelNodes_.empty()) return -1;
  const QRect band = effectBandRect();
  if (pos.x() < band.left() - 8 || pos.x() > band.right() + 8) return -1;
  int best = -1;
  long long bestDistance = 18LL * 18LL;  // a node is a small mark; 18 px is "on it" on both axes
  for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
    const int x = xForTick(levelNodes_[i].tick);
    const int y = yForLevel(levelNodes_[i].effective, band);
    const long long dx = x - pos.x();
    const long long dy = y - pos.y();
    const long long distance = dx * dx + dy * dy;
    if (distance <= bestDistance) {
      bestDistance = distance;
      best = static_cast<int>(i);
    }
  }
  return best;
}

bool LaneCanvas::selectLevelNodeAt(const QPoint& pos) {
  const int best = hitLevelNodeAt(pos);
  if (best < 0) return false;
  selectSingleNode(best);
  update();
  return true;
}

int LaneCanvas::hitSwitchPointAt(const QPoint& pos) const {
  if ((!isSwitchPage() && kind_ != EffectKind::ReverbDepth) || lanes_.empty()) return -1;
  const QRect band = effectBandRect();
  if (!band.contains(pos) && (pos.x() < band.left() - 8 || pos.x() > band.right() + 8)) return -1;
  int best = -1;
  long long bestDistance = 18LL * 18LL;
  for (std::size_t i = 0; i < lanes_.front().points.size(); ++i) {
    const auto& point = lanes_.front().points[i];
    const int x = xForTick(point.tick);
    const int y = yForEffectNode(point.value, band);
    const long long dx = x - pos.x();
    const long long dy = y - pos.y();
    const long long distance = dx * dx + dy * dy;
    if (distance <= bestDistance) {
      bestDistance = distance;
      best = static_cast<int>(i);
    }
  }
  return best;
}

bool LaneCanvas::selectSwitchPointAt(const QPoint& pos) {
  const int best = hitSwitchPointAt(pos);
  if (best < 0) return false;
  selectSingleNode(best);
  update();
  return true;
}

bool LaneCanvas::selectVelocityPointAt(const QPoint& pos) {
  if (!isVelocityPage()) return false;
  const QRect band = effectBandRect();
  if (pos.x() < band.left() - 8 || pos.x() > band.right() + 8) return false;
  int best = -1;
  long long bestDistance = 14LL * 14LL;
  for (std::size_t i = 0; i < lanes_.front().points.size(); ++i) {
    const auto& point = lanes_.front().points[i];
    const int x = xForTick(point.tick);
    const int y = yForLevel(point.value, band);
    const long long dx = x - pos.x();
    const long long dy = y - pos.y();
    const long long distance = dx * dx + dy * dy;
    if (distance <= bestDistance) {
      bestDistance = distance;
      best = static_cast<int>(i);
    }
  }
  if (best < 0) return false;
  selectedPoint_ = best;
  update();
  return true;
}

int LaneCanvas::hitEffectNodeAt(const QPoint& pos) const {
  if (effectNodes_.empty()) return -1;
  const QRect band = effectBandRect();
  if (!band.contains(pos)) return -1;
  int best = -1;
  int bestDistance = std::numeric_limits<int>::max();
  for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
    const auto& node = effectNodes_[i];
    const int x = xForTick(node.tick);
    const int y = yForEffectNode(effectNodeLaneValue(node), band);
    const int distance = std::abs(pos.x() - x) + std::abs(pos.y() - y) / 2;
    if (distance < bestDistance && std::abs(pos.x() - x) <= 8 && std::abs(pos.y() - y) <= 14) {
      bestDistance = distance;
      best = static_cast<int>(i);
    }
  }
  return best;
}

bool LaneCanvas::selectEffectNodeAt(const QPoint& pos) {
  const int best = hitEffectNodeAt(pos);
  if (best < 0) return false;
  selectSingleNode(best);
  update();
  return true;
}

bool LaneCanvas::selectMarqueeForCheck(const QRect& box) {
  selectingMarquee_ = true;
  marqueeStart_ = box.topLeft();
  marqueeRect_ = box.normalized();
  clearNodeSelection();
  if (page_ == 1) {
    const QRect band = tempoPageBandRect();
    for (std::size_t i = 0; i < tempoNodes_.size(); ++i) {
      const int x = xForTick(tempoNodes_[i].tick);
      const int y = yForBpmOnPage(tempoNodes_[i].bpm, band);
      const QRect nodeBox(x - 8, y - 8, 16, 16);
      if (marqueeRect_.intersects(nodeBox)) {
        selectedTempoNodes_.insert(static_cast<int>(i));
        selectedTempoNode_ = static_cast<int>(i);
      }
    }
  } else {
    const QRect band = effectBandRect();
    if (usesLanePointsSelection()) {
      if (!lanes_.empty()) {
        const auto& points = lanes_.front().points;
        for (std::size_t i = 0; i < points.size(); ++i) {
          const int x = xForTick(points[i].tick);
          const int y = yForEffectNode(points[i].value, band);
          const QRect nodeBox(x - 8, y - 8, 16, 16);
          if (marqueeRect_.intersects(nodeBox)) {
            selectedSwitchPoints_.insert(static_cast<int>(i));
            selectedPoint_ = static_cast<int>(i);
          }
        }
      }
    } else if (kind_ == EffectKind::Volume) {
      for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
        const int x = xForTick(levelNodes_[i].tick);
        const int y = yForLevel(levelNodes_[i].effective, band);
        const QRect nodeBox(x - 8, y - 8, 16, 16);
        if (marqueeRect_.intersects(nodeBox)) {
          selectedLevelNodes_.insert(static_cast<int>(i));
          selectedLevelNode_ = static_cast<int>(i);
        }
      }
    } else {
      for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
        const auto& node = effectNodes_[i];
        const int x = xForTick(node.tick);
        const int y = yForEffectNode(effectNodeLaneValue(node), band);
        const QRect nodeBox(x - 8, y - 8, 16, 16);
        if (marqueeRect_.intersects(nodeBox)) {
          selectedEffectNodes_.insert(static_cast<int>(i));
          selectedEffectNode_ = static_cast<int>(i);
        }
      }
    }
  }
  selectingMarquee_ = false;
  marqueeRect_ = QRect();
  updateEditor();
  update();
  return selectedNodeCount() > 0;
}

namespace {

struct SnesEchoTemplate {
  int id;
  const char* label;
  bool enabled;
  std::uint8_t delay;
  std::int8_t feedback;
  std::uint8_t volume;
  std::array<std::int8_t, 8> fir;
};

constexpr SnesEchoTemplate kSnesEchoTemplates[] = {
    {1, "FF4 Default (EDL 4, EFB -90)", true, 4, -90, 64, {12, 32, 48, 36, 0, 0, 0, 0}},
    {2, "FF5 Default (EDL 5, EFB 64)", true, 5, 64, 56, {127, 0, 0, 0, 0, 0, 0, 0}},
    {3, "FF6 / CT (EDL 4, EFB 64)", true, 4, 64, 52, {127, 0, 0, 0, 0, 0, 0, 0}},
    {4, "Warm Lowpass (EDL 4, EFB 72)", true, 4, 72, 60, {24, 32, 24, 16, 12, 8, 6, 4}},
    {5, "Bright Slapback (EDL 2, EFB 48)", true, 2, 48, 64, {96, 32, -16, 0, 0, 0, 0, 0}},
    {6, "Off (Dry)", false, 0, 0, 0, {127, 0, 0, 0, 0, 0, 0, 0}},
};

}  // namespace

// The node's kind as the user should read it: the registry's name, plus "start"/"landing" when the node is one
// handle of a two-handle ramp (the two glyphs are one event, and the pane edits different numbers for them).
QString LaneCanvas::editorTitleForSelection() const {
  if (selectedNodeCount() > 1) {
    return QStringLiteral("%1 nodes selected").arg(selectedNodeCount());
  }
  if (page_ == 1) {
    if (selectedTempoNode_ < 0 || selectedTempoNode_ >= static_cast<int>(tempoNodes_.size())) return QString();
    return QString::fromStdString(akseq::loc::tr("rack.tempo"));
  }
  if (page_ == 3) {
    if (selectedLoopRegion_ < 0 || selectedLoopRegion_ >= static_cast<int>(loopRegions_.size())) return QString();
    return QString::fromStdString(akseq::loc::tr("effect.markers.title"));
  }
  const auto suffix = [this](bool rampEnd) {
    if (!rampEnd) return QString();
    return QStringLiteral(" ") + QString::fromStdString(akseq::loc::tr("effect.edit.landing"));
  };
  if (kind_ == EffectKind::Volume) {
    if (selectedLevelNode_ < 0 || selectedLevelNode_ >= static_cast<int>(levelNodes_.size())) return QString();
    const auto& node = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)];
    const auto& info = akseq::edit::levelNodeInfo(node.kind);
    QString name = QString::fromStdString(akseq::loc::tr(info.nameKey));
    if (node.kind == akseq::edit::LevelNodeKind::ExpressionRamp) name += suffix(node.rampEnd);
    return name;
  }
  if (kind_ == EffectKind::ReverbDepth) {
    if (targetDriverId_ == QStringLiteral("n64")) {
      return QString::fromStdString(akseq::loc::tr("effect.page.n64ReverbSettings"));
    }
    // WHICH HARDWARE'S WORD: the page is the running driver's effect (Echo on SNES, Reverb on PS1), and the
    // tab and the View menu use the same word; only the "settings" half is a catalog string.
    return QString::fromStdString(akseq::loc::tr(
        family_ == akseq::edit::EffectNameFamily::SuperFamicom ? "effect.page.echoSettings"
                                                               : "effect.page.reverbSettings"));
  }
  if (selectedEffectNode_ < 0 || selectedEffectNode_ >= static_cast<int>(effectNodes_.size())) return QString();
  const auto& node = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)];
  const auto& info = akseq::edit::effectNodeInfo(node.kind);
  QString name = QString::fromStdString(akseq::loc::tr(info.nameKey));
  name += suffix(node.rampEnd);
  return name;
}

std::vector<EditorField> LaneCanvas::editorFieldsForSelection() const {
  std::vector<EditorField> fields;
  if (selectedNodeCount() > 1) return fields;
  const auto text = [](const char* key) { return QString::fromStdString(akseq::loc::tr(key)); };
  const auto addInt = [&](const char* id, const char* labelKey, int value, int min, int max) {
    EditorField f;
    f.id = id;
    f.isTick = (std::string_view(id) == "tick" || std::string_view(id) == "endTick");
    f.label = text(f.isTick ? "effect.edit.position" : labelKey);
    f.value = value;
    f.min = min;
    f.max = max;
    fields.push_back(std::move(f));
  };
  const auto addReadOnly = [&](const char* id, const char* labelKey, int value, int min, int max) {
    EditorField f;
    f.id = id;
    f.isTick = (std::string_view(id) == "tick" || std::string_view(id) == "endTick");
    f.label = text(f.isTick ? "effect.edit.position" : labelKey);
    f.value = value;
    f.min = min;
    f.max = max;
    f.readOnly = true;
    fields.push_back(std::move(f));
  };
  // A RAMP's fields, in the order a user reads them: where it starts (or ends), where it comes FROM and goes TO,
  // how long it takes, the direction the pair implies (a drop-down that writes the target), and the resulting rate
  // per 100 ticks - "length but what determines the speed" answered by showing both numbers that determine it.
  const auto addRampFields = [&](bool landing, int nodeTick, int from, int to, int length, int targetMin,
                                 int targetMax) {
    if (landing) addReadOnly("endTick", "effect.edit.tick", nodeTick, 0, 1000000);
    addReadOnly("from", "effect.edit.from", from, -128, 127);
    addInt("target", "effect.edit.to", to, targetMin, targetMax);
    addInt("length", "effect.edit.length", length, 1, 256);
    const int direction = to > from ? 1 : (to < from ? -1 : 0);
    EditorField f;
    f.id = "direction";
    f.label = text("effect.edit.direction");
    f.value = direction;
    f.combo = true;
    f.optionValues = {-1, 0, 1};
    f.options = QStringList{text("level.page.direction.down"), text("level.page.direction.flat"),
                            text("level.page.direction.up")};
    fields.push_back(std::move(f));
    const int rate = length > 0 ? static_cast<int>(std::lround(std::abs(to - from) * 100.0 / length)) : 0;
    addReadOnly("rate100", "effect.edit.rate100", rate, 0, 1000000);
  };
  const auto addProgram = [&](const char* id, const char* labelKey, int value) {
    EditorField f;
    f.id = id;
    f.label = text(labelKey);
    f.value = value;
    f.combo = true;
    for (int program = 0; program < 128; ++program) {
      f.optionValues.push_back(program);
      const QString name = program < programLabels_.size() ? programLabels_[program].trimmed() : QString();
      f.options << (name.isEmpty() ? QString::number(program)
                                   : QStringLiteral("%1: %2").arg(program).arg(name));
    }
    fields.push_back(std::move(f));
  };
  const auto addFormPicker = [&](const char* id, const char* labelKey, int value) {
    EditorField f;
    f.id = id;
    f.label = text(labelKey);
    f.value = value;
    f.formPicker = true;
    fields.push_back(std::move(f));
  };
  const auto addCombo = [&](const char* id, const char* labelKey, int value,
                            std::vector<int> values, QStringList labels) {
    EditorField f;
    f.id = id;
    f.label = text(labelKey);
    f.value = value;
    f.combo = true;
    f.optionValues = std::move(values);
    f.options = std::move(labels);
    fields.push_back(std::move(f));
  };

  if (page_ == 1) {
    if (selectedTempoNode_ < 0 || selectedTempoNode_ >= static_cast<int>(tempoNodes_.size())) return fields;
    const auto& node = tempoNodes_[static_cast<std::size_t>(selectedTempoNode_)];
    const int minBpm = std::max(20, static_cast<int>(std::ceil(driverTempoMin_)));
    const int maxBpm = std::min(400, static_cast<int>(std::floor(driverTempoMax_)));
    const int bpmInt = std::clamp(static_cast<int>(std::lround(node.bpm)), minBpm, maxBpm);
    if (node.offset != 0xFFFFFFFFu) {
      addInt("tick", "effect.edit.tick", node.tick, 0, 1000000);
      addInt("bpm", "effect.edit.bpm", bpmInt, minBpm, maxBpm);
    } else {
      addReadOnly("tick", "effect.edit.tick", node.tick, 0, 1000000);
      addReadOnly("bpm", "effect.edit.bpm", bpmInt, 20, 400);
    }
    return fields;
  }

  if (page_ == 3) {
    if (selectedLoopRegion_ < 0 || selectedLoopRegion_ >= static_cast<int>(loopRegions_.size())) return fields;
    const auto& r = loopRegions_[static_cast<std::size_t>(selectedLoopRegion_)];
    addReadOnly("track", "effect.edit.track", static_cast<int>(r.track) + 1, 1, 64);
    addInt("tick", "effect.edit.tick", r.modelStartTick, 0, 1000000);
    addReadOnly("endTick", "effect.edit.endTick", r.modelEndTick, 0, 1000000);
    if (!r.uncounted) {
      addInt("repeatCount", "effect.edit.repeatCount", r.count, 1, 256);
    }
    return fields;
  }

  if (kind_ == EffectKind::Volume) {
    if (selectedLevelNode_ < 0 || selectedLevelNode_ >= static_cast<int>(levelNodes_.size())) return fields;
    const auto& node = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)];
    if (node.offset == 0xFFFFFFFFu || node.readOnly) return fields;
    if (!node.rampEnd) addInt("tick", "effect.edit.tick", node.tick, 0, 1000000);
    if (!node.rampEnd &&
        (node.kind == akseq::edit::LevelNodeKind::VolumeSet ||
         node.kind == akseq::edit::LevelNodeKind::ExpressionSet ||
         node.kind == akseq::edit::LevelNodeKind::ExpressionRamp)) {
      const int curType = node.kind == akseq::edit::LevelNodeKind::VolumeSet
                              ? 0
                              : (node.kind == akseq::edit::LevelNodeKind::ExpressionSet ? 1 : 2);
      const QStringList typeNames = {
          text(akseq::edit::levelNodeInfo(akseq::edit::LevelNodeKind::VolumeSet).nameKey),
          text(akseq::edit::levelNodeInfo(akseq::edit::LevelNodeKind::ExpressionSet).nameKey),
          text(akseq::edit::levelNodeInfo(akseq::edit::LevelNodeKind::ExpressionRamp).nameKey)};
      addCombo("levelKind", "effect.edit.type", curType, {0, 1, 2}, typeNames);
    }
    switch (node.kind) {
      case akseq::edit::LevelNodeKind::VolumeSet:
      {
        const bool fullByteDialect =
            seq_ != nullptr &&
            (seq_->driver == akseq::codec::akao::SourceDriver::NinSnes ||
             seq_->driver == akseq::codec::akao::SourceDriver::CapcomSnes);
        addInt("value", "effect.edit.value", node.volume, 0, fullByteDialect ? 255 : 127);
        break;
      }
      case akseq::edit::LevelNodeKind::ExpressionSet:
      {
        const bool fullByteDialect =
            seq_ != nullptr &&
            (seq_->driver == akseq::codec::akao::SourceDriver::NinSnes ||
             seq_->driver == akseq::codec::akao::SourceDriver::CapcomSnes);
        addInt("value", "effect.edit.value", node.expression, 0, fullByteDialect ? 255 : 127);
        break;
      }
      case akseq::edit::LevelNodeKind::ExpressionRamp: {
        const akseq::edit::LevelNode* start = nullptr;
        for (const auto& other : levelNodes_) {
          if (other.offset == node.offset && !other.rampEnd) start = &other;
        }
        if (start == nullptr) start = &node;
        addRampFields(node.rampEnd, node.tick, start->effective, node.targetExpression,
                      node.lengthTicks, 0, 127);
        break;
      }
      case akseq::edit::LevelNodeKind::DefaultLevel:
      case akseq::edit::LevelNodeKind::FadeCut:
      case akseq::edit::LevelNodeKind::Count:
        break;
    }
    return fields;
  }

  if (kind_ == EffectKind::ReverbDepth) {
    if (!lanes_.empty() && selectedPoint_ >= 0 &&
        selectedPoint_ < static_cast<int>(lanes_.front().points.size())) {
      const auto& pt = lanes_.front().points[static_cast<std::size_t>(selectedPoint_)];
      bool isSwitchEvent = (pt.value <= 1);
      bool hasEditableEvent = (pt.offset != 0xFFFFFFFFu);
      if (seq_ != nullptr && track_ >= 0 && track_ < static_cast<int>(seq_->tracks.size()) &&
          pt.offset != 0xFFFFFFFFu) {
        for (const auto& ev : seq_->tracks[static_cast<std::size_t>(track_)].events) {
          if (ev.offset == pt.offset) {
            isSwitchEvent = (ev.opcode == 0xC2 || ev.opcode == 0xC3 || ev.operandBytes == 0);
            break;
          }
        }
      }
      if (hasEditableEvent) {
        addInt("tick", "effect.edit.tick", pt.tick, 0, 1000000);
        if (isSwitchEvent) {
          addCombo("switchState", "effect.edit.switchState", pt.value != 0 ? 1 : 0, {0, 1},
                   QStringList{text("effect.switch.off"), text("effect.switch.on")});
        } else {
          addInt("value", "effect.edit.depth", pt.value, 0, 127);
        }
      }
    }
    if (targetDriverId_ == QStringLiteral("n64")) {
      const auto sys = hasN64ReverbParams_ ? n64ReverbParams_.system : n64ReverbSystem_;
      akseq::play::N64ReverbParameters p = hasN64ReverbParams_ ? n64ReverbParams_ : [&]() {
        if (akseq::play::n64ReverbSystemUsesAuxBus(sys)) {
          akseq::play::N64ReverbParameters auxiliary;
          auxiliary.system = sys;
          return auxiliary;
        }
        const int defIdx = akseq::play::n64ReverbDefaultPresetIndex(sys);
        const auto* preset = akseq::play::n64ReverbPreset(sys, defIdx);
        return preset != nullptr ? preset->parameters : akseq::play::N64ReverbParameters{};
      }();
      QStringList systemNames;
      std::vector<int> systemValues;
      for (int i = static_cast<int>(akseq::play::N64ReverbSystem::Sm64);
           i <= static_cast<int>(akseq::play::N64ReverbSystem::MusyX); ++i) {
        systemValues.push_back(i);
        systemNames << QString::fromLatin1(
            akseq::play::n64ReverbSystemDisplayName(static_cast<akseq::play::N64ReverbSystem>(i)));
      }
      const auto addMusyxFields = [&]() {
        if (musyxFx_ == nullptr) return;
        addReadOnly("musyxReverbOn", "effect.edit.musyxReverbOn",
                    musyxFx_->reverb.present ? 1 : 0, 0, 1);
        addReadOnly("musyxReverbDelayMs", "effect.edit.musyxReverbDelayMs",
                    musyxFx_->reverb.delayMs, 0, 1000);
        addReadOnly("musyxReverbTapGain", "effect.edit.musyxReverbTapGain",
                    musyxFx_->reverb.tapGainQ15, 0, 32768);
        addReadOnly("musyxReverbFirGain", "effect.edit.musyxReverbFirGain",
                    musyxFx_->reverb.firGainQ15, 0, 32768);
        addReadOnly("musyxLfoCount", "effect.edit.musyxLfoCount",
                    static_cast<int>(musyxFx_->lfos.size()), 0, 4096);
        addReadOnly("musyxVibratoOps", "effect.edit.musyxVibratoOps",
                    musyxFx_->vibratoOps, 0, 65535);
        addReadOnly("musyxPitchRampOps", "effect.edit.musyxPitchRampOps",
                    musyxFx_->pitchRampOps, 0, 65535);
        addReadOnly("musyxControllerSineOps", "effect.edit.musyxControllerSineOps",
                    musyxFx_->controllerSineOps, 0, 65535);
        addReadOnly("musyxControllerPushOps", "effect.edit.musyxControllerPushOps",
                    musyxFx_->controllerPushOps, 0, 65535);
        addReadOnly("musyxPanSweeps", "effect.edit.musyxPanSweeps",
                    musyxFx_->panSweepOps, 0, 65535);
        addReadOnly("musyxVolumeRamps", "effect.edit.musyxVolumeRamps",
                    musyxFx_->volumeRampOps, 0, 65535);
        addReadOnly("musyxBendEvents", "effect.edit.musyxBendEvents",
                    musyxFx_->bendEvents, 0, 1000000);
        addReadOnly("musyxModWheelEvents", "effect.edit.musyxModWheelEvents",
                    musyxFx_->modWheelEvents, 0, 1000000);
      };
      addCombo("n64ReverbSystem", "effect.edit.n64System",
               static_cast<int>(p.system), std::move(systemValues), std::move(systemNames));
      if (p.system == akseq::play::N64ReverbSystem::MusyX) {
        addMusyxFields();
        return fields;
      }
      if (akseq::play::n64ReverbSystemUsesAuxBus(p.system)) {
        if (n64AuxBus_ != nullptr) {
          addReadOnly("n64AuxBus0Sections", "effect.edit.n64AuxBus0Sections",
                      n64AuxBus_->bus[0].sectionCount, 0, 1024);
          addReadOnly("n64AuxBus0Length", "effect.edit.n64AuxBus0Length",
                      n64AuxBus_->bus[0].lengthSamples, 0, 65536);
          addReadOnly("n64AuxBus1Sections", "effect.edit.n64AuxBus1Sections",
                      n64AuxBus_->bus[1].sectionCount, 0, 1024);
          addReadOnly("n64AuxBus1Length", "effect.edit.n64AuxBus1Length",
                      n64AuxBus_->bus[1].lengthSamples, 0, 65536);
        }
        return fields;
      }
      const int count = akseq::play::n64ReverbPresetCount(p.system);
      QStringList presetNames;
      std::vector<int> presetValues;
      for (int i = 0; i < count; ++i) {
        const auto* preset = akseq::play::n64ReverbPreset(p.system, i);
        if (preset == nullptr) continue;
        presetValues.push_back(i);
        presetNames << QStringLiteral("%1: %2").arg(i).arg(QString::fromStdString(preset->name));
      }
      if (!presetValues.empty()) {
        const int cur = n64ReverbPreset_ >= 0 ? n64ReverbPreset_
                                              : akseq::play::n64ReverbDefaultPresetIndex(p.system);
        addCombo("n64ReverbPreset", "reverb.col.preset", cur, std::move(presetValues), std::move(presetNames));
      }
      addInt("n64ReverbWindow", "effect.edit.n64Window", p.windowSamples, 64, 16384);
      addInt("n64ReverbRate", "effect.edit.n64Rate", p.nativeSampleRate, 8000, 48000);
      addCombo("n64ReverbDownsample", "effect.edit.n64Downsample", std::clamp(p.downsampleRate, 1, 2),
               {1, 2}, QStringList{QStringLiteral("1x"), QStringLiteral("2x")});
      addInt("n64ReverbFeedback", "effect.edit.n64Feedback",
             static_cast<int>(std::lround(p.feedbackGain * 100.0f)), 0, 100);
      addInt("n64ReverbOutputGain", "effect.edit.n64OutputGain",
             static_cast<int>(std::lround(p.outputGain * 100.0f)), 0, 100);
      addInt("n64ReverbLeakLtr", "effect.edit.n64LeakLtr",
             static_cast<int>(std::lround(p.leakLeftToRight * 100.0f)), -100, 100);
      addInt("n64ReverbLeakRtl", "effect.edit.n64LeakRtl",
             static_cast<int>(std::lround(p.leakRightToLeft * 100.0f)), -100, 100);
      addInt("n64ReverbLowpass", "effect.edit.n64Lowpass", std::clamp(p.lowpassCutoff, 0, 15), 0, 15);
      if (musyxFx_ != nullptr) {
        // FACTOR 5 MUSYX: when the song runs its own REE (system MusyX) the early return above
        // shows only its fields; this branch keeps the same report available beside another unit.
        addMusyxFields();
      }
    } else if (family_ == akseq::edit::EffectNameFamily::PlayStation) {
      const int currentReverbType = (seq_ != nullptr) ? static_cast<int>(seq_->reverbType) : 0;
      QStringList presetNames = {
          QStringLiteral("0: None / Off"),
          QStringLiteral("1: Studio Small"),
          QStringLiteral("2: Studio Medium"),
          QStringLiteral("3: Studio Large"),
          QStringLiteral("4: Hall"),
          QStringLiteral("5: Space Echo"),
          QStringLiteral("6: Half Echo")};
      std::vector<int> presetValues = {0, 1, 2, 3, 4, 5, 6};
      addCombo("reverbPreset", "reverb.col.preset", currentReverbType, std::move(presetValues),
               std::move(presetNames));
    } else {
      const bool echoOn = (seq_ != nullptr) ? seq_->snesEcho.enabled : false;
      const int edl = (seq_ != nullptr) ? (seq_->snesEcho.delay & 0x0F) : 0;
      const int efb = (seq_ != nullptr) ? static_cast<int>(static_cast<std::int8_t>(seq_->snesEcho.feedback)) : 0;
      const int evol = (seq_ != nullptr) ? (seq_->snesEcho.volume & 0x7F) : 0;
      int curTpl = 0;
      for (const auto& tpl : kSnesEchoTemplates) {
        bool match = (echoOn == tpl.enabled && edl == tpl.delay && efb == tpl.feedback && evol == tpl.volume);
        if (match && seq_ != nullptr) {
          for (int t = 0; t < 8; ++t) {
            if (static_cast<std::int8_t>(seq_->snesEcho.fir[static_cast<std::size_t>(t)]) != tpl.fir[t]) {
              match = false;
              break;
            }
          }
        }
        if (match) {
          curTpl = tpl.id;
          break;
        }
      }
      QStringList tplNames = {QStringLiteral("0: Custom / Current")};
      std::vector<int> tplValues = {0};
      for (const auto& tpl : kSnesEchoTemplates) {
        tplValues.push_back(tpl.id);
        tplNames << QString::fromLatin1(tpl.label);
      }
      addCombo("echoTemplate", "effect.edit.echoTemplate", curTpl, std::move(tplValues), std::move(tplNames));
      addCombo("echoEnabled", "effect.edit.echoEnabled", echoOn ? 1 : 0, {0, 1},
               QStringList{text("effect.switch.off"), text("effect.switch.on")});
      addInt("echoDelay", "effect.edit.delay", edl, 0, 15);
      addInt("echoFeedback", "effect.edit.rate", efb, -128, 127);
      addInt("echoVolume", "effect.edit.value", evol, 0, 127);
      for (int t = 0; t < 8; ++t) {
        EditorField firField;
        firField.id = "echoFir" + std::to_string(t);
        firField.label = QString::fromStdString(akseq::loc::tr("effect.edit.echoFir", {{"tap", std::to_string(t)}}));
        firField.value = seq_ != nullptr
                             ? static_cast<int>(static_cast<std::int8_t>(seq_->snesEcho.fir[static_cast<std::size_t>(t)]))
                             : (t == 0 ? 127 : 0);
        firField.min = -128;
        firField.max = 127;
        fields.push_back(std::move(firField));
      }
    }
    return fields;
  }

  if (selectedEffectNode_ < 0 || selectedEffectNode_ >= static_cast<int>(effectNodes_.size())) return fields;
  const auto& node = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)];
  if (node.offset == 0xFFFFFFFFu || node.readOnly) return fields;
  // THE ADSR PAGE'S KNOBS. The user: "the ADSR tab is far too basic, it should have knobs in the left pane that
  // allow the user to modify ADSR settings." The five envelope amounts are shown for EVERY ADSR command,
  // latched from the last command of each field at or before the selected one - selecting any ADSR point
  // shows the envelope in force there, and turning a knob writes that field's own command (undoably, through
  // the same request a typed field uses).
  const auto isAdsrKind = [](akseq::edit::EffectNodeKind kind) {
    switch (kind) {
      case akseq::edit::EffectNodeKind::AdsrAttackRate:
      case akseq::edit::EffectNodeKind::AdsrDecayRate:
      case akseq::edit::EffectNodeKind::AdsrSustainLevel:
      case akseq::edit::EffectNodeKind::AdsrDecayAndSustain:
      case akseq::edit::EffectNodeKind::AdsrSustainRate:
      case akseq::edit::EffectNodeKind::AdsrReleaseRate:
      case akseq::edit::EffectNodeKind::AdsrReset:
      case akseq::edit::EffectNodeKind::AdsrAttackMode:
      case akseq::edit::EffectNodeKind::AdsrSustainMode:
      case akseq::edit::EffectNodeKind::AdsrReleaseMode:
        return true;
      default:
        return false;
    }
  };
  if (isAdsrKind(node.kind)) {
    const auto addKnob = [&](const char* id, const char* labelKey, int value, int max,
                             akseq::edit::EffectNodeKind command) {
      EditorField f;
      f.id = id;
      f.label = text(labelKey);
      f.value = value;
      f.min = 0;
      f.max = max;
      f.knob = true;
      // No command of this field at or before the selected node -> nothing to write: show the value, disable the
      // knob (the shell's write would be refused anyway, and a knob that does nothing is worse than a grey one).
      f.readOnly = adsrLatchOffset(command) == 0xFFFFFFFFu;
      fields.push_back(std::move(f));
    };
    addInt("tick", "effect.edit.tick", node.tick, 0, 1000000);
    addKnob("adsrAttack", "effect.edit.adsrAttack",
            adsrLatchValue(akseq::edit::EffectNodeKind::AdsrAttackRate), 127,
            akseq::edit::EffectNodeKind::AdsrAttackRate);
    addKnob("adsrDecay", "effect.edit.adsrDecay", adsrLatchValue(akseq::edit::EffectNodeKind::AdsrDecayRate), 15,
            akseq::edit::EffectNodeKind::AdsrDecayRate);
    // 0xB0 packs decay AND sustain level in one command; either latch position answers for its own nibble.
    int sustainLevel = adsrLatchValue(akseq::edit::EffectNodeKind::AdsrSustainLevel);
    for (const auto& other : effectNodes_) {
      if (other.kind == akseq::edit::EffectNodeKind::AdsrDecayAndSustain) sustainLevel = other.secondValue;
    }
    addKnob("adsrSustainLevel", "effect.edit.adsrSustainLevel", sustainLevel, 15,
            akseq::edit::EffectNodeKind::AdsrDecayAndSustain);
    addKnob("adsrSustainRate", "effect.edit.adsrSustainRate",
            adsrLatchValue(akseq::edit::EffectNodeKind::AdsrSustainRate), 127,
            akseq::edit::EffectNodeKind::AdsrSustainRate);
    addKnob("adsrRelease", "effect.edit.adsrRelease",
            adsrLatchValue(akseq::edit::EffectNodeKind::AdsrReleaseRate), 127,
            akseq::edit::EffectNodeKind::AdsrReleaseRate);
    if (node.kind == akseq::edit::EffectNodeKind::AdsrAttackMode ||
        node.kind == akseq::edit::EffectNodeKind::AdsrSustainMode ||
        node.kind == akseq::edit::EffectNodeKind::AdsrReleaseMode) {
      addCombo("mode", "effect.edit.mode", node.value, {0, 1, 3, 5, 7},
               QStringList{QStringLiteral("0"), QStringLiteral("1"), QStringLiteral("3"),
                           QStringLiteral("5"), QStringLiteral("7")});
    }
    return fields;
  }
  if (!node.rampEnd) addInt("tick", "effect.edit.tick", node.tick, 0, 1000000);
  switch (node.kind) {
    case akseq::edit::EffectNodeKind::PanSet:
      addInt("value", "effect.edit.value", node.value, 0, 127);
      break;
    case akseq::edit::EffectNodeKind::PanRamp: {
      const akseq::edit::EffectNode* start = nullptr;
      for (const auto& other : effectNodes_) {
        if (other.offset == node.offset && !other.rampEnd) start = &other;
      }
      if (start == nullptr) start = &node;
      addRampFields(node.rampEnd, node.tick, start->value, node.target, node.lengthTicks, 0, 127);
      break;
    }
    case akseq::edit::EffectNodeKind::PanLfoArm:
      addInt("rate", "effect.edit.rate", node.settings.rate, 0, 127);
      addFormPicker("form", "effect.edit.form", node.settings.form);
      break;
    case akseq::edit::EffectNodeKind::PanLfoDepth:
      addInt("value", "effect.edit.depth", node.value, 0, 127);
      // Show the governing PanLfoArm's rate and LFO waveform when the user clicks the stacked 0xBD
      // node (which sits at the same tick as 0xBC).
      for (auto it = effectNodes_.rbegin(); it != effectNodes_.rend(); ++it) {
        if (it->kind == akseq::edit::EffectNodeKind::PanLfoArm && it->tick <= node.tick) {
          addInt("armRate", "effect.edit.rate", it->settings.rate, 0, 127);
          fields.back().readOnly = true;
          addFormPicker("armForm", "effect.edit.form", it->settings.form);
          fields.back().readOnly = true;
          break;
        }
      }
      break;
    case akseq::edit::EffectNodeKind::TremoloArm:
    case akseq::edit::EffectNodeKind::VibratoArm:
      addInt("delay", "effect.edit.delay", node.settings.delay, 0, 255);
      addInt("rate", "effect.edit.rate", node.settings.rate, 0, 255);
      addFormPicker("form", "effect.edit.form", node.settings.form);
      break;
    case akseq::edit::EffectNodeKind::TremoloDepth:
      addInt("value", "effect.edit.depth", node.value, 0, 127);
      break;
    case akseq::edit::EffectNodeKind::VibratoDepth:
      addInt("depth", "effect.edit.depth", node.settings.depth, 0, 127);
      addCombo("range", "effect.edit.range", node.settings.depthRange > 0 ? 1 : 0, {0, 1},
               QStringList{text("effect.page.depthRangeNarrow"), text("effect.page.depthRangeWide")});
      break;
    case akseq::edit::EffectNodeKind::TremoloSlide:
    case akseq::edit::EffectNodeKind::VibratoSlide: {
      const akseq::edit::EffectNode* start = nullptr;
      for (const auto& other : effectNodes_) {
        if (other.offset == node.offset && !other.rampEnd) start = &other;
      }
      if (start == nullptr) start = &node;
      addRampFields(node.rampEnd, node.tick, start->value, node.target, node.lengthTicks, 0, 127);
      break;
    }
    case akseq::edit::EffectNodeKind::TremoloOff:
    case akseq::edit::EffectNodeKind::VibratoOff:
    case akseq::edit::EffectNodeKind::PanLfoOff:
    case akseq::edit::EffectNodeKind::AdsrReset:
    case akseq::edit::EffectNodeKind::PortamentoOff:
      break;
    case akseq::edit::EffectNodeKind::PitchSlide: {
      const akseq::edit::EffectNode* start = nullptr;
      for (const auto& other : effectNodes_) {
        if (other.offset == node.offset && !other.rampEnd) start = &other;
      }
      if (start == nullptr) start = &node;
      addRampFields(node.rampEnd, node.tick, start->value, node.target, node.lengthTicks, -128, 127);
      break;
    }
    case akseq::edit::EffectNodeKind::PitchReset:
      break;
    case akseq::edit::EffectNodeKind::PortamentoArm:
      addInt("speed", "effect.edit.speed", node.settings.rate, 0, 255);
      break;
    case akseq::edit::EffectNodeKind::CrossfadeArm:
      addProgram("programA", "effect.edit.programPrimary", node.value);
      addProgram("programB", "effect.edit.programOverlay", node.secondValue);
      break;
    case akseq::edit::EffectNodeKind::CrossfadeOff:
      break;
    case akseq::edit::EffectNodeKind::CrossfadeBalance:
      addInt("value", "effect.edit.value", node.value, 0, 127);
      break;
    case akseq::edit::EffectNodeKind::CrossfadeBalanceFade: {
      const akseq::edit::EffectNode* start = nullptr;
      for (const auto& other : effectNodes_) {
        if (other.offset == node.offset && !other.rampEnd) start = &other;
      }
      if (start == nullptr) start = &node;
      addRampFields(node.rampEnd, node.tick, start->value, node.target, node.lengthTicks, 0, 127);
      break;
    }
    case akseq::edit::EffectNodeKind::AdsrAttackRate:
    case akseq::edit::EffectNodeKind::AdsrSustainRate:
    case akseq::edit::EffectNodeKind::AdsrReleaseRate:
      addInt("value", "effect.edit.value", node.value, 0, 127);
      break;
    case akseq::edit::EffectNodeKind::AdsrDecayRate:
    case akseq::edit::EffectNodeKind::AdsrSustainLevel:
      addInt("value", "effect.edit.value", node.value, 0, 15);
      break;
    case akseq::edit::EffectNodeKind::AdsrDecayAndSustain:
      addInt("decay", "effect.edit.decay", node.value, 0, 15);
      addInt("sustain", "effect.edit.sustain", node.secondValue, 0, 15);
      break;
    case akseq::edit::EffectNodeKind::AdsrAttackMode:
    case akseq::edit::EffectNodeKind::AdsrSustainMode:
    case akseq::edit::EffectNodeKind::AdsrReleaseMode:
      addCombo("mode", "effect.edit.mode", node.value, {0, 1, 3, 5, 7},
               QStringList{QStringLiteral("0"), QStringLiteral("1"), QStringLiteral("3"),
                           QStringLiteral("5"), QStringLiteral("7")});
      break;
    case akseq::edit::EffectNodeKind::Count:
      break;
  }
  return fields;
}

bool LaneCanvas::requestFieldEdit(const std::string& fieldId, int value) {
  if (page_ == 3) {
    if (selectedLoopRegion_ < 0 || selectedLoopRegion_ >= static_cast<int>(loopRegions_.size()) ||
        rackView_ == nullptr) {
      return false;
    }
    const auto& r = loopRegions_[static_cast<std::size_t>(selectedLoopRegion_)];
    if (fieldId == "tick") {
      rackView_->requestRegionMove(r.track, r.modelStartTick, r.modelEndTick,
                                   std::max<std::int32_t>(0, value));
      return true;
    }
    if (fieldId == "repeatCount") {
      rackView_->requestRegionRepeat(r.track, r.modelStartTick, r.modelEndTick,
                                     std::clamp(value, 1, 256));
      return true;
    }
    return false;
  }

  if (page_ == 2 && kind_ == EffectKind::ReverbDepth && rackView_ != nullptr) {
    if (fieldId == "reverbPreset") {
      rackView_->setReverbTypeRequested(value);
      return true;
    }
    if (fieldId == "n64ReverbPreset") {
      n64ReverbPreset_ = value;
      hasN64ReverbParams_ = false;
      rackView_->setN64ReverbPresetRequested(value);
      return true;
    }
    if (fieldId == "n64ReverbSystem") {
      const auto newSys = static_cast<akseq::play::N64ReverbSystem>(value);
      if (akseq::play::n64ReverbSystemUsesAuxBus(newSys)) {
        akseq::play::N64ReverbParameters next =
            hasN64ReverbParams_ ? n64ReverbParams_ : akseq::play::N64ReverbParameters{};
        next.system = newSys;
        n64ReverbSystem_ = newSys;
        n64ReverbPreset_ = -1;
        n64ReverbParams_ = next;
        hasN64ReverbParams_ = true;
        rackView_->setN64ReverbParametersRequested(next);
        return true;
      }
      const int defIdx = akseq::play::n64ReverbDefaultPresetIndex(newSys);
      const auto* defPreset = akseq::play::n64ReverbPreset(newSys, defIdx);
      akseq::play::N64ReverbParameters next =
          defPreset != nullptr ? defPreset->parameters : akseq::play::N64ReverbParameters{};
      next.system = newSys;
      n64ReverbSystem_ = newSys;
      n64ReverbPreset_ = defIdx;
      n64ReverbParams_ = next;
      hasN64ReverbParams_ = true;
      rackView_->setN64ReverbParametersRequested(next);
      return true;
    }
    if (fieldId == "n64ReverbWindow" || fieldId == "n64ReverbRate" || fieldId == "n64ReverbDownsample" ||
        fieldId == "n64ReverbFeedback" || fieldId == "n64ReverbOutputGain" ||
        fieldId == "n64ReverbLeakLtr" || fieldId == "n64ReverbLeakRtl" || fieldId == "n64ReverbLowpass") {
      akseq::play::N64ReverbParameters next = hasN64ReverbParams_ ? n64ReverbParams_ : [&]() {
        const int defIdx = akseq::play::n64ReverbDefaultPresetIndex(n64ReverbSystem_);
        const auto* defPreset = akseq::play::n64ReverbPreset(n64ReverbSystem_, defIdx);
        return defPreset != nullptr ? defPreset->parameters : akseq::play::N64ReverbParameters{};
      }();
      if (fieldId == "n64ReverbWindow") {
        next.windowSamples = std::clamp(value, 64, 16384);
      } else if (fieldId == "n64ReverbRate") {
        next.nativeSampleRate = std::clamp(value, 8000, 48000);
      } else if (fieldId == "n64ReverbDownsample") {
        next.downsampleRate = std::clamp(value, 1, 2);
      } else if (fieldId == "n64ReverbFeedback") {
        next.feedbackGain = static_cast<float>(std::clamp(value, 0, 100)) / 100.0f;
      } else if (fieldId == "n64ReverbOutputGain") {
        next.outputGain = static_cast<float>(std::clamp(value, 0, 100)) / 100.0f;
      } else if (fieldId == "n64ReverbLeakLtr") {
        next.leakLeftToRight = static_cast<float>(std::clamp(value, -100, 100)) / 100.0f;
      } else if (fieldId == "n64ReverbLeakRtl") {
        next.leakRightToLeft = static_cast<float>(std::clamp(value, -100, 100)) / 100.0f;
      } else if (fieldId == "n64ReverbLowpass") {
        next.lowpassCutoff = std::clamp(value, 0, 15);
      }
      n64ReverbParams_ = next;
      n64ReverbSystem_ = next.system;
      hasN64ReverbParams_ = true;
      rackView_->setN64ReverbParametersRequested(next);
      return true;
    }
    if (fieldId == "echoTemplate") {
      for (const auto& tpl : kSnesEchoTemplates) {
        if (tpl.id != value) continue;
        akseq::codec::akao::SnesEchoState next = seq_ != nullptr ? seq_->snesEcho : akseq::codec::akao::SnesEchoState{};
        next.present = true;
        next.enabled = tpl.enabled;
        next.delay = tpl.delay;
        next.feedback = static_cast<std::uint8_t>(tpl.feedback);
        next.volume = tpl.volume;
        for (int t = 0; t < 8; ++t) {
          next.fir[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>(tpl.fir[t]);
        }
        rackView_->setSnesEchoRequested(next);
        return true;
      }
      return false;
    }
    if (fieldId == "echoEnabled" || fieldId == "echoDelay" || fieldId == "echoFeedback" ||
        fieldId == "echoVolume" || fieldId.rfind("echoFir", 0) == 0) {
      akseq::codec::akao::SnesEchoState next = seq_ != nullptr ? seq_->snesEcho : akseq::codec::akao::SnesEchoState{};
      next.present = true;
      if (fieldId == "echoEnabled") {
        next.enabled = (value != 0);
      } else if (fieldId == "echoDelay") {
        next.delay = static_cast<std::uint8_t>(std::clamp(value, 0, 15));
      } else if (fieldId == "echoFeedback") {
        next.feedback = static_cast<std::uint8_t>(static_cast<std::int8_t>(std::clamp(value, -128, 127)));
      } else if (fieldId == "echoVolume") {
        next.volume = static_cast<std::uint8_t>(std::clamp(value, 0, 127));
      } else {
        const int tap = std::atoi(fieldId.c_str() + 7);
        if (tap < 0 || tap >= 8) return false;
        next.fir[static_cast<std::size_t>(tap)] =
            static_cast<std::uint8_t>(static_cast<std::int8_t>(std::clamp(value, -128, 127)));
      }
      rackView_->setSnesEchoRequested(next);
      return true;
    }
  }

  const auto offsets = selectedNodeOffsets();
  if (offsets.empty() || editHandler_ == nullptr) return false;
  RackNodeEdit request;
  request.track = track_;
  request.offsets = offsets;

  if (page_ == 1) {
    if (selectedTempoNode_ < 0 || selectedTempoNode_ >= static_cast<int>(tempoNodes_.size())) return false;
    const auto& node = tempoNodes_[static_cast<std::size_t>(selectedTempoNode_)];
    if (node.offset == 0xFFFFFFFFu) return false;
    request.track = node.track;
    request.offsets = {node.offset};
    if (fieldId == "tick") {
      request.action = RackNodeEdit::Action::Move;
      request.targetTick = std::max<std::int32_t>(0, value);
      rememberSelectionForRebuild();
      return editHandler_(request);
    }
    if (fieldId == "bpm") {
      const int ppqn = (seq_ != nullptr && seq_->ppqn > 0) ? seq_->ppqn : 48;
      const double minBpm = std::max(20.0, driverTempoMin_);
      const double maxBpm = std::min(400.0, driverTempoMax_);
      const double clampedBpm = std::clamp(static_cast<double>(value), minBpm, maxBpm);
      const std::uint16_t period = akseq::edit::periodForBpm(clampedBpm, ppqn);
      request.action = RackNodeEdit::Action::SetOperands;
      request.opcode = 0xE8;
      request.operands = {static_cast<std::uint8_t>(period & 0xFFu),
                          static_cast<std::uint8_t>((period >> 8) & 0xFFu)};
      rememberSelectionForRebuild();
      return editHandler_(request);
    }
    return false;
  }

  // THE ADSR KNOBS: each one writes the LAST command of its own field at or before the selected node, not the
  // selected command (which may be a different field's). That is what makes the knob bank a bank.
  if (fieldId == "adsrAttack" || fieldId == "adsrDecay" || fieldId == "adsrSustainLevel" ||
      fieldId == "adsrSustainRate" || fieldId == "adsrRelease") {
    akseq::edit::EffectNodeKind kind = akseq::edit::EffectNodeKind::AdsrAttackRate;
    if (fieldId == "adsrDecay") kind = akseq::edit::EffectNodeKind::AdsrDecayRate;
    else if (fieldId == "adsrSustainLevel") kind = akseq::edit::EffectNodeKind::AdsrSustainLevel;
    else if (fieldId == "adsrSustainRate") kind = akseq::edit::EffectNodeKind::AdsrSustainRate;
    else if (fieldId == "adsrRelease") kind = akseq::edit::EffectNodeKind::AdsrReleaseRate;
    const std::uint32_t target = adsrLatchOffset(kind);
    if (target == 0xFFFFFFFFu) return false;
    int operand = 0;
    int byte = value;
    if (fieldId == "adsrDecay" || fieldId == "adsrSustainLevel") {
      byte = value & 0x0F;
      if (fieldId == "adsrSustainLevel") operand = 1;
    } else {
      byte = value & 0x7F;
    }
    request.action = RackNodeEdit::Action::SetOperand;
    request.offsets = {target};
    request.operand = operand;
    request.value = byte;
    rememberSelectionForRebuild();
    return editHandler_(request);
  }

  if (fieldId == "tick") {
    request.action = RackNodeEdit::Action::Move;
    request.targetTick = std::max<std::int32_t>(0, value);
    rememberSelectionForRebuild();
    return editHandler_(request);
  }
  // Field -> (operand index, raw byte). The view owns the opcode layout and the masks; the shell only writes
  // the byte into the event.
  int operand = 0;
  int byte = value;

  // A RAMP'S TWO DERIVED CONTROLS. `endTick` types where the fade should LAND (the event stores a length, so the
  // byte written is the new length). `direction` is derived from FROM and TO, so choosing a direction writes the
  // target that implies - the magnitude is kept (or a sensible default span when the ramp is flat). This is what
  // makes "how do I change the type" a drop-down instead of a puzzle.
  if (fieldId == "endTick" || fieldId == "direction") {
    const std::int32_t startTick = selectedNodeStartTick();
    if (fieldId == "endTick") {
      const int length = std::clamp(static_cast<int>(value - startTick), 1, 256);
      request.action = RackNodeEdit::Action::SetOperand;
      request.operand = 0;
      request.value = length >= 256 ? 0 : length;
      rememberSelectionForRebuild();
      return editHandler_(request);
    }
    // direction
    int from = 0;
    int to = 0;
    bool pitch = false;
    if (kind_ == EffectKind::Volume) {
      const akseq::edit::LevelNode* start = nullptr;
      if (selectedLevelNode_ >= 0 && selectedLevelNode_ < static_cast<int>(levelNodes_.size())) {
        const auto& node = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)];
        for (const auto& other : levelNodes_) {
          if (other.offset == node.offset && !other.rampEnd) start = &other;
        }
        from = start != nullptr ? start->effective : node.effective;
        to = node.targetExpression;
      }
    } else if (selectedEffectNode_ >= 0 && selectedEffectNode_ < static_cast<int>(effectNodes_.size())) {
      const auto& node = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)];
      const akseq::edit::EffectNode* start = nullptr;
      for (const auto& other : effectNodes_) {
        if (other.offset == node.offset && !other.rampEnd) start = &other;
      }
      from = start != nullptr ? start->value : node.value;
      to = node.target;
      pitch = node.kind == akseq::edit::EffectNodeKind::PitchSlide;
    } else {
      return false;
    }
    const int span = to != from ? std::abs(to - from) : (pitch ? 12 : 64);
    int target = from;
    if (value > 0) target = from + span;
    if (value < 0) target = from - span;
    if (pitch) {
      target = std::clamp(target, -128, 127);
      const int delta = std::clamp(target - from, -128, 127);
      request.action = RackNodeEdit::Action::SetOperand;
      request.operand = 1;
      request.value = static_cast<std::uint8_t>(static_cast<std::int8_t>(delta));
      rememberSelectionForRebuild();
      return editHandler_(request);
    }
    target = std::clamp(target, 0, 127);
    request.action = RackNodeEdit::Action::SetOperand;
    request.operand = 1;
    request.value = target & 0x7F;
    rememberSelectionForRebuild();
    return editHandler_(request);
  }
  if (kind_ == EffectKind::Volume) {
    if (selectedLevelNode_ < 0 || selectedLevelNode_ >= static_cast<int>(levelNodes_.size())) return false;
    const auto& node = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)];
    const bool fullByteDialect =
        seq_ != nullptr &&
        (seq_->driver == akseq::codec::akao::SourceDriver::NinSnes ||
         seq_->driver == akseq::codec::akao::SourceDriver::CapcomSnes);
    const int levelMax = fullByteDialect ? 255 : 127;
    if (fieldId == "levelKind") {
      request.action = RackNodeEdit::Action::Replace;
      const std::uint8_t levelByte =
          static_cast<std::uint8_t>(std::clamp(node.volume, 0, levelMax));
      if (value == 0) {
        request.opcode = 0xA3;
        request.operands = {levelByte};
        request.mnemonic = "Volume";
      } else if (value == 1) {
        request.opcode = 0xA8;
        request.operands = {levelByte};
        request.mnemonic = "Expression";
      } else if (value == 2) {
        request.opcode = 0xA9;
        request.operands = {24, levelByte};
        request.mnemonic = "ExpressionFade";
      } else {
        return false;
      }
      rememberSelectionForRebuild();
      return editHandler_(request);
    }
    if (fieldId == "target") {
      operand = 1;
      byte = std::clamp(value, 0, levelMax);
    } else if (fieldId == "length") {
      operand = 0;
      byte = value >= 256 ? 0 : std::clamp(value, 1, 255);
    } else if (fieldId == "value") {
      operand = 0;
      byte = std::clamp(value, 0, levelMax);
    } else {
      return false;
    }
  } else if (kind_ == EffectKind::ReverbDepth) {
    if (fieldId == "switchState") {
      request.action = RackNodeEdit::Action::Replace;
      request.opcode = value > 0 ? 0xC2 : 0xC3;
      request.operands.clear();
      request.mnemonic = value > 0 ? "ReverbOn" : "ReverbOff";
      rememberSelectionForRebuild();
      return editHandler_(request);
    }
    if (fieldId == "value") {
      operand = 0;
      byte = value & 0x7F;
    } else {
      return false;
    }
  } else {
    if (selectedEffectNode_ < 0 || selectedEffectNode_ >= static_cast<int>(effectNodes_.size())) return false;
    const auto& node = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)];
    const auto lengthByte = [](int v) { return v >= 256 ? 0 : std::clamp(v, 1, 255); };
    switch (node.kind) {
      case akseq::edit::EffectNodeKind::PanSet:
      case akseq::edit::EffectNodeKind::PanLfoDepth:
      case akseq::edit::EffectNodeKind::TremoloDepth:
        operand = 0;
        byte = value & 0x7F;
        break;
      case akseq::edit::EffectNodeKind::PanRamp:
      case akseq::edit::EffectNodeKind::TremoloSlide:
      case akseq::edit::EffectNodeKind::VibratoSlide:
        if (fieldId == "target") {
          operand = 1;
          byte = value & 0x7F;
        } else if (fieldId == "length") {
          operand = 0;
          byte = lengthByte(value);
        } else {
          return false;
        }
        break;
      case akseq::edit::EffectNodeKind::PanLfoArm:
        if (fieldId == "rate") {
          operand = 0;
          byte = value & 0x7F;
        } else if (fieldId == "form") {
          operand = 1;
          byte = value & 0x0F;
        } else {
          return false;
        }
        break;
      case akseq::edit::EffectNodeKind::TremoloArm:
      case akseq::edit::EffectNodeKind::VibratoArm:
        if (fieldId == "delay") {
          operand = 0;
          byte = value & 0xFF;
        } else if (fieldId == "rate") {
          operand = 1;
          byte = value & 0xFF;
        } else if (fieldId == "form") {
          operand = 2;
          byte = value & 0x0F;
        } else {
          return false;
        }
        break;
      case akseq::edit::EffectNodeKind::VibratoDepth:
        if (fieldId == "depth") {
          operand = 0;
          byte = (value & 0x7F) | (node.settings.depthRange > 0 ? 0x80 : 0);
        } else if (fieldId == "range") {
          operand = 0;
          byte = (node.settings.depth & 0x7F) | (value > 0 ? 0x80 : 0);
        } else {
          return false;
        }
        break;
      case akseq::edit::EffectNodeKind::PitchSlide:
        if (fieldId == "length") {
          operand = 0;
          byte = lengthByte(value);
        } else if (fieldId == "target") {
          const akseq::edit::EffectNode* start = nullptr;
          for (const auto& other : effectNodes_) {
            if (other.offset == node.offset && !other.rampEnd) start = &other;
          }
          if (start == nullptr) return false;
          const int delta = value - start->value;
          if (delta < -128 || delta > 127) return false;
          operand = 1;
          byte = static_cast<std::uint8_t>(static_cast<std::int8_t>(delta));
        } else {
          return false;
        }
        break;
      case akseq::edit::EffectNodeKind::CrossfadeArm:
        if (fieldId == "programA") {
          operand = 0;
          byte = value & 0x7F;
        } else if (fieldId == "programB") {
          operand = 1;
          byte = value & 0x7F;
        } else {
          return false;
        }
        break;
      case akseq::edit::EffectNodeKind::CrossfadeBalance:
        if (fieldId != "value") return false;
        operand = 0;
        byte = value & 0x7F;
        break;
      case akseq::edit::EffectNodeKind::CrossfadeBalanceFade:
        if (fieldId == "target") {
          operand = 1;
          byte = value & 0x7F;
        } else if (fieldId == "length") {
          operand = 0;
          byte = lengthByte(value);
        } else {
          return false;
        }
        break;
      case akseq::edit::EffectNodeKind::PortamentoArm:
        operand = 0;
        byte = value & 0xFF;
        break;
      case akseq::edit::EffectNodeKind::AdsrAttackRate:
      case akseq::edit::EffectNodeKind::AdsrSustainRate:
      case akseq::edit::EffectNodeKind::AdsrReleaseRate:
        operand = 0;
        byte = value & 0x7F;
        break;
      case akseq::edit::EffectNodeKind::AdsrDecayRate:
      case akseq::edit::EffectNodeKind::AdsrSustainLevel:
        operand = 0;
        byte = value & 0x0F;
        break;
      case akseq::edit::EffectNodeKind::AdsrDecayAndSustain:
        if (fieldId == "decay") {
          // 0xB0 stores the decay rate in the LOW byte and the sustain level in the HIGH byte; each field is a
          // nibble of its own byte, so writing one never touches the other.
          operand = 0;
          byte = value & 0x0F;
        } else if (fieldId == "sustain") {
          operand = 1;
          byte = value & 0x0F;
        } else {
          return false;
        }
        break;
      case akseq::edit::EffectNodeKind::AdsrAttackMode:
      case akseq::edit::EffectNodeKind::AdsrSustainMode:
      case akseq::edit::EffectNodeKind::AdsrReleaseMode:
        operand = 0;
        byte = value & 0x0F;
        break;
      default:
        return false;
    }
  }
  request.action = RackNodeEdit::Action::SetOperand;
  request.operand = operand;
  request.value = byte;
  rememberSelectionForRebuild();
  return editHandler_(request);
}

void LaneCanvas::updateEditor() {
  if (editor_ == nullptr) return;
  if (suppressEditorRefresh_) return;
  // AN ON/OFF PAGE'S LEFT PANE: a diagram and one sentence instead of a form. Its nodes are still selectable
  // and deletable (nothing here touches those gestures).
  if (isSwitchPage()) {
    editor_->clear();
    editor_->hide();
    updateSwitchInfo();
    return;
  }
  if (switchInfo_ != nullptr) switchInfo_->hide();
  const bool editablePage =
      (page_ == 1 && selectedTempoNode_ >= 0) ||
      (page_ == 3 && selectedLoopRegion_ >= 0) ||
      (page_ == 2 && (kind_ == EffectKind::Volume || kind_ == EffectKind::ReverbDepth ||
                      akseq::edit::tabHasEffectNodes(kind_)));
  const QString title = editablePage ? editorTitleForSelection() : QString();
  if (!editablePage || title.isEmpty()) {
    editor_->clear();
    editor_->hide();
    return;
  }
  int tpb = 48, num = 4, den = 4;
  if (seq_ != nullptr) (void)akseq::edit::findTimeSignature(*seq_, &tpb, &num, &den);
  editor_->setMeter(tpb, num);
  const std::vector<EditorField> fields = editorFieldsForSelection();
  positionEditor();
  editor_->setRows(title, fields, [this](const std::string& id, int value) {
    // The field's commit goes through the SAME request path the self-test seam uses. The shell rebuilds the
    // page synchronously inside this widget's signal, so the editor must not repopulate until the signal has
    // returned - `suppressEditorRefresh_` plus one deferred refresh does that.
    suppressEditorRefresh_ = true;
    const bool ok = setSelectedField(id, value);
    QTimer::singleShot(0, this, [this, ok]() {
      suppressEditorRefresh_ = false;
      if (!ok) {
        // A refused edit leaves the model alone; rebuild the editor from the model so the widget shows the
        // value that is actually in force rather than the one the user typed.
        updateEditor();
      }
    });
  });
  editor_->show();
  editor_->raise();
}

void LaneCanvas::positionEditor() {
  if (editor_ == nullptr) return;
  editor_->setGeometry(1, 1, std::max(60, originX_ - 8), std::max(0, height() - 2));
}

void LaneCanvas::positionSwitchInfo() {
  if (switchInfo_ == nullptr) return;
  switchInfo_->setGeometry(1, 1, std::max(60, originX_ - 8), std::max(0, height() - 2));
}

int LaneCanvas::adsrLatchValue(akseq::edit::EffectNodeKind kind) const {
  int value = 0;
  std::int32_t selectedTick = 0;
  if (selectedEffectNode_ >= 0 && selectedEffectNode_ < static_cast<int>(effectNodes_.size())) {
    selectedTick = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)].tick;
  }
  for (const auto& node : effectNodes_) {
    if (node.kind != kind || node.tick > selectedTick) continue;
    value = node.value;
  }
  return value;
}

std::uint32_t LaneCanvas::adsrLatchOffset(akseq::edit::EffectNodeKind kind) const {
  if (selectedEffectNode_ < 0 || selectedEffectNode_ >= static_cast<int>(effectNodes_.size())) {
    return 0xFFFFFFFFu;
  }
  const std::int32_t selectedTick = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)].tick;
  std::uint32_t offset = 0xFFFFFFFFu;
  std::int32_t bestTick = -1;
  for (const auto& node : effectNodes_) {
    if (node.kind != kind || node.tick > selectedTick) continue;
    if (node.tick >= bestTick) {
      bestTick = node.tick;
      offset = node.offset;
    }
  }
  return offset;
}

void LaneCanvas::updateSwitchInfo() {
  if (switchInfo_ == nullptr) return;
  bool on = false;
  std::int32_t tick = 0;
  bool hasSelection = false;
  if (!lanes_.empty() && selectedPoint_ >= 0 &&
      selectedPoint_ < static_cast<int>(lanes_.front().points.size())) {
    const auto& point = lanes_.front().points[static_cast<std::size_t>(selectedPoint_)];
    hasSelection = true;
    tick = point.tick;
    on = point.value != 0;
  }
  switchInfo_->setInfo(kind_, on, tick, hasSelection);
  if (kind_ == EffectKind::PitchMod && seq_ != nullptr) {
    const auto sampleFor = [this](int program) {
      if (program >= 0 && program < programLabels_.size() && !programLabels_[program].trimmed().isEmpty()) {
        return programLabels_[program].trimmed();
      }
      return QString::fromStdString(
          akseq::loc::tr("effect.switch.program", {{"program", std::to_string(program)}}));
    };
    const int carrierProgram =
        akseq::edit::programInForce(*seq_, static_cast<std::uint8_t>(std::max(0, track_)), tick);
    const int modulatorTrack = track_ - 1;
    if (modulatorTrack >= 0) {
      const int modulatorProgram =
          akseq::edit::programInForce(*seq_, static_cast<std::uint8_t>(modulatorTrack), tick);
      switchInfo_->setPitchModPair(track_ + 1, sampleFor(carrierProgram), modulatorTrack + 1,
                                   sampleFor(modulatorProgram));
    } else {
      switchInfo_->setPitchModPair(track_ + 1, sampleFor(carrierProgram), 0, QString());
    }
  }
  positionSwitchInfo();
  switchInfo_->show();
  switchInfo_->raise();
}

bool LaneCanvas::setSelectedField(const std::string& fieldId, int value) {
  return requestFieldEdit(fieldId, value);
}

bool LaneCanvas::moveSelectedNode(std::int32_t tick) {
  const auto offsets = selectedNodeOffsets();
  if (offsets.empty() || editHandler_ == nullptr) return false;
  RackNodeEdit request;
  request.track = track_;
  if (page_ == 1 && selectedTempoNode_ >= 0 &&
      selectedTempoNode_ < static_cast<int>(tempoNodes_.size())) {
    request.track = tempoNodes_[static_cast<std::size_t>(selectedTempoNode_)].track;
  }
  request.offsets = offsets;
  if (selectedNodeIsRampEnd()) {
    // Moving a ramp's LANDING is editing the fade's LENGTH: the start is where the event is, and the landing
    // is derived from tick + length. A landing cannot move without the start moving, unless the length
    // changes - so the drag writes the length the new landing implies.
    const std::int32_t start = selectedNodeStartTick();
    const int length = std::clamp(static_cast<int>(tick - start), 1, 256);
    request.action = RackNodeEdit::Action::SetOperand;
    request.operand = 0;
    request.value = length >= 256 ? 0 : length;
  } else {
    request.action = RackNodeEdit::Action::Move;
    request.targetTick = std::max<std::int32_t>(0, tick);
  }
  rememberSelectionForRebuild();
  return editHandler_(request);
}

bool LaneCanvas::deleteSelectedNode() {
  const auto offsets = selectedNodeOffsets();
  if (offsets.empty() || editHandler_ == nullptr) return false;
  RackNodeEdit request;
  request.track = track_;
  if (page_ == 1 && selectedTempoNode_ >= 0 &&
      selectedTempoNode_ < static_cast<int>(tempoNodes_.size())) {
    request.track = tempoNodes_[static_cast<std::size_t>(selectedTempoNode_)].track;
  }
  request.offsets = offsets;
  request.action = RackNodeEdit::Action::Delete;
  // The selection cannot be restored: the node is going away. Clear it so the editor shows the next node.
  rememberSelection_ = false;
  clearNodeSelection();
  const bool ok = editHandler_(request);
  if (!ok) {
    // Refused (e.g. a branch targets the bytes): restore the selection so the user can see what was refused.
    rememberSelection_ = false;
    updateEditor();
  }
  return ok;
}

QString LaneCanvas::editorReport() const {
  // NO isVisible() GATE. The self-test reads the report of a page it selected with `selectTab`, but a page in a
  // QStackedWidget is not "visible" unless it is the CURRENT page, so a visibility gate made the report of a
  // populated editor come back empty for every page the check was not standing on. The editor's own row list
  // is the truth: it is cleared when the page has no editable selection.
  if (editor_ == nullptr || editor_->fieldCount() <= 0) return QString();
  return editor_->report();
}

int LaneCanvas::editorFieldCount() const {
  if (editor_ == nullptr) return 0;
  return editor_->fieldCount();
}

QString LaneCanvas::mainRowsReport() const {
  if (page_ != 0) return QString();
  QStringList rows;
  if (!tempo_.empty()) rows << QString::fromStdString(akseq::loc::tr("rack.tempo"));
  for (const EffectLane& lane : lanes_) rows << effectName(lane.kind);
  return rows.join(QStringLiteral(","));
}

int LaneCanvas::snapTick(int rawTick) const {
  int tick = std::max(0, rawTick);
  if (snapToNote_) {
    if (seq_ != nullptr && track_ >= 0 && track_ < static_cast<int>(seq_->tracks.size())) {
      int bestTick = -1;
      int bestDist = 1000000;
      for (const auto& ev : seq_->tracks[track_].events) {
        if (ev.category == akseq::codec::akao::Category::Note) {
          const int dist = std::abs(ev.tick - tick);
          if (dist < bestDist) {
            bestDist = dist;
            bestTick = ev.tick;
          }
        }
      }
      if (bestTick >= 0 && bestDist <= 48) {
        return bestTick;
      }
    }
  }
  if (gridSnapTicks_ > 1) {
    tick = ((tick + gridSnapTicks_ / 2) / gridSnapTicks_) * gridSnapTicks_;
    return std::max(0, tick);
  }
  if (rackView_ != nullptr && rackView_->snapGrid().enabled) {
    return rackView_->snapGrid().snapTick(tick, rackView_->snapTicksPerBeat(),
                                          rackView_->snapBeatsPerMeasure(), rackView_->snapBpm(),
                                          rackView_->pixelsPerTick());
  }
  return std::max(0, tick);
}

int LaneCanvas::effectiveSnapStep() const {
  if (gridSnapTicks_ > 1) return gridSnapTicks_;
  if (rackView_ != nullptr && rackView_->snapGrid().enabled) {
    return std::max(1, rackView_->snapGrid().stepTicks(rackView_->snapTicksPerBeat(),
                                                        rackView_->snapBeatsPerMeasure(),
                                                        rackView_->snapBpm(), rackView_->pixelsPerTick()));
  }
  return 12;
}

QRect LaneCanvas::tempoPageBandRect() const {
  const int bandW = std::max(1, width() - originX_);
  const int bandTop = kHeaderHeight;
  const int bandH = std::max(60, height() - bandTop - kPlotPad);
  return QRect(originX_, bandTop, bandW, bandH);
}

double LaneCanvas::bpmForY(int y, const QRect& band) const {
  const double dispMin = (driverTempoMin_ > 0.0) ? driverTempoMin_ : 20.0;
  const double dispMax = (driverTempoMax_ > dispMin) ? driverTempoMax_ : 400.0;
  const double span = std::max(1.0, dispMax - dispMin);
  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);
  const double f = std::clamp(static_cast<double>(plotBottom - y) / plotH, 0.0, 1.0);
  return dispMin + f * span;
}

int LaneCanvas::yForBpmOnPage(double bpm, const QRect& band) const {
  const double dispMin = (driverTempoMin_ > 0.0) ? driverTempoMin_ : 20.0;
  const double dispMax = (driverTempoMax_ > dispMin) ? driverTempoMax_ : 400.0;
  const double span = std::max(1.0, dispMax - dispMin);
  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);
  const double f = std::clamp((bpm - dispMin) / span, 0.0, 1.0);
  return plotBottom - static_cast<int>(std::lround(f * plotH));
}

int LaneCanvas::hitTempoNodeAt(const QPoint& pos) const {
  if (tempoNodes_.empty()) return -1;
  const QRect band = tempoPageBandRect();
  if (pos.x() < band.left() - 8 || pos.x() > band.right() + 8) return -1;
  int best = -1;
  long long bestDist = 14LL * 14LL;
  for (std::size_t i = 0; i < tempoNodes_.size(); ++i) {
    const int x = xForTick(tempoNodes_[i].tick);
    const int y = yForBpmOnPage(tempoNodes_[i].bpm, band);
    const long long dx = x - pos.x();
    const long long dy = y - pos.y();
    const long long dist = dx * dx + dy * dy;
    if (dist <= bestDist) {
      bestDist = dist;
      best = static_cast<int>(i);
    }
  }
  return best;
}

bool LaneCanvas::selectTempoNodeAt(const QPoint& pos) {
  const int best = hitTempoNodeAt(pos);
  if (best < 0) return false;
  selectSingleNode(best);
  update();
  return true;
}

bool LaneCanvas::isDrawableStrokePage() const {
  // A SOURCE-BYTE DOCUMENT'S STROKE IS A RUN OF ITS OWN COMMANDS (2026-11-20): the shell adds the page's
  // dialect command per stroke point, so a drawn curve is a stepped curve the writer can re-emit. The TEMPO page
  // is the exception: a tempo change is one dialog (`Insert > Tempo Change`), not a freehand run of commands.
  const bool sourceDocument = seq_ != nullptr && seq_->driver != akseq::codec::akao::SourceDriver::Akao;
  if (page_ == 1) return !sourceDocument;
  if (page_ == 2) {
    return kind_ == EffectKind::Volume || kind_ == EffectKind::Pan ||
           kind_ == EffectKind::PitchWheel || kind_ == EffectKind::VibratoDepth ||
           kind_ == EffectKind::TremoloDepth;
  }
  return false;
}

void LaneCanvas::addStrokePoint(int tick, int value) {
  const int step = std::max(1, effectiveSnapStep());
  if (strokePoints_.empty()) {
    strokePoints_.push_back({tick, value});
    return;
  }
  const int prevTick = strokePoints_.back().first;
  const int prevValue = strokePoints_.back().second;
  if (tick == prevTick) {
    strokePoints_.back().second = value;
    return;
  }
  const int delta = tick - prevTick;
  const int dir = delta > 0 ? 1 : -1;
  const int steps = std::min(128, std::abs(delta) / step);
  for (int s = 1; s < steps; ++s) {
    const int t = std::max(0, prevTick + dir * s * step);
    const double frac = static_cast<double>(s) / static_cast<double>(steps);
    const int v = static_cast<int>(std::lround(prevValue + frac * (value - prevValue)));
    auto it = std::find_if(strokePoints_.begin(), strokePoints_.end(),
                           [t](const std::pair<int, int>& pt) { return pt.first == t; });
    if (it != strokePoints_.end()) {
      it->second = v;
    } else {
      strokePoints_.push_back({t, v});
    }
  }
  auto it = std::find_if(strokePoints_.begin(), strokePoints_.end(),
                         [tick](const std::pair<int, int>& pt) { return pt.first == tick; });
  if (it != strokePoints_.end()) {
    it->second = value;
  } else {
    strokePoints_.push_back({tick, value});
  }
}

void LaneCanvas::rebuildLineStrokePoints() {
  strokePoints_.clear();
  const int step = std::max(1, effectiveSnapStep());
  const int t0 = std::min(lineStartTick_, lineEndTick_);
  const int t1 = std::max(lineStartTick_, lineEndTick_);
  if (t1 == t0) {
    strokePoints_.push_back({lineStartTick_, lineEndValue_});
    return;
  }
  int count = 0;
  for (int t = t0; t <= t1 && count < 256; t += step, ++count) {
    const int snapped = snapTick(t);
    const double frac = (lineEndTick_ == lineStartTick_)
                            ? 0.0
                            : std::clamp(static_cast<double>(snapped - lineStartTick_) /
                                             static_cast<double>(lineEndTick_ - lineStartTick_),
                                         0.0, 1.0);
    const int v = static_cast<int>(std::lround(lineStartValue_ + frac * (lineEndValue_ - lineStartValue_)));
    if (strokePoints_.empty() || strokePoints_.back().first != snapped) {
      strokePoints_.push_back({snapped, v});
    } else {
      strokePoints_.back().second = v;
    }
  }
  if (strokePoints_.empty() || strokePoints_.back().first != lineEndTick_) {
    strokePoints_.push_back({lineEndTick_, lineEndValue_});
  }
}

void LaneCanvas::commitStrokePoints() {
  if (strokePoints_.empty() || editHandler_ == nullptr || seq_ == nullptr) {
    strokePoints_.clear();
    return;
  }
  if (seq_ != nullptr && seq_->driver != akseq::codec::akao::SourceDriver::Akao && page_ == 1) {
    // The tempo page's stroke would be a run of the DIALECT's tempo command, which is a single song-level
    // change; the Insert dialog owns it.
    strokePoints_.clear();
    return;
  }

  std::sort(strokePoints_.begin(), strokePoints_.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
  strokePoints_.erase(std::unique(strokePoints_.begin(), strokePoints_.end(),
                                  [](const auto& a, const auto& b) { return a.first == b.first; }),
                      strokePoints_.end());

  RackNodeEdit edit;
  edit.action = RackNodeEdit::Action::BatchInsert;
  edit.kind = kind_;
  if (page_ == 1) {
    const int targetTrack = !tempoNodes_.empty() ? tempoNodes_.front().track : std::max(0, track_);
    if (targetTrack < 0 || targetTrack >= static_cast<int>(seq_->tracks.size())) {
      strokePoints_.clear();
      return;
    }
    const int ppqn = seq_->ppqn > 0 ? seq_->ppqn : 48;
    const double minBpm = std::max(20.0, driverTempoMin_);
    const double maxBpm = std::min(400.0, driverTempoMax_);
    edit.track = targetTrack;
    for (const auto& [t, v] : strokePoints_) {
      const double clampedBpm = std::clamp(static_cast<double>(v), minBpm, maxBpm);
      const std::uint16_t period = akseq::edit::periodForBpm(clampedBpm, ppqn);
      RackNodeEdit::BatchPoint bp;
      bp.targetTick = std::max<std::int32_t>(0, t);
      bp.opcode = 0xE8;
      bp.operands = {static_cast<std::uint8_t>(period & 0xFFu),
                     static_cast<std::uint8_t>((period >> 8) & 0xFFu)};
      bp.mnemonic = "Tempo";
      edit.batch.push_back(std::move(bp));
    }
  } else {
    if (track_ < 0 || track_ >= static_cast<int>(seq_->tracks.size())) {
      strokePoints_.clear();
      return;
    }
    edit.track = track_;
    const int slide = gridSnapTicks_ > 0 ? gridSnapTicks_ : 24;
    for (const auto& [t, v] : strokePoints_) {
      akseq::edit::EffectEvent chosen;
      if (!akseq::edit::effectValueEvent(kind_, v, slide, &chosen)) continue;
      RackNodeEdit::BatchPoint bp;
      bp.targetTick = std::max<std::int32_t>(0, t);
      bp.opcode = chosen.opcode;
      bp.operands.assign(chosen.operands, chosen.operands + chosen.count);
      bp.mnemonic = chosen.mnemonic;
      edit.batch.push_back(std::move(bp));
    }
  }
  strokePoints_.clear();
  if (!edit.batch.empty()) {
    editHandler_(edit);
  }
}

QRect LaneCanvas::loopRegionRect(int index, std::size_t pass) const {
  if (index < 0 || index >= static_cast<int>(loopRegions_.size())) return QRect();
  const auto& r = loopRegions_[static_cast<std::size_t>(index)];
  if (pass >= r.passes.size()) return QRect();
  const int viewW = width();
  const int bandW = std::max(1, viewW - originX_);
  const QRect band(originX_, kHeaderHeight, bandW, std::max(60, height() - kHeaderHeight - kPlotPad));
  const bool hasMarkers = seq_ != nullptr && !seq_->markers.empty();
  const int regionsTop = (hasMarkers ? (band.top() + 36) : (band.top() + 8)) - scrollY_;
  const int rowH = 18;
  const int rowGap = 4;
  const int y = regionsTop + index * (rowH + rowGap);
  const auto [startTick, endTick] = r.passes[pass];
  const int x0 = xForTick(startTick);
  const int x1 = std::max(x0 + 18, xForTick(endTick));
  return QRect(x0, y, x1 - x0, rowH);
}

int LaneCanvas::hitLoopRegionAt(const QPoint& pos, bool* onBadge) const {
  if (onBadge != nullptr) *onBadge = false;
  for (int i = 0; i < static_cast<int>(loopRegions_.size()); ++i) {
    const auto& r = loopRegions_[static_cast<std::size_t>(i)];
    for (std::size_t pIdx = 0; pIdx < r.passes.size(); ++pIdx) {
      const QRect rect = loopRegionRect(i, pIdx);
      if (!rect.isValid() || !rect.contains(pos)) continue;
      if (onBadge != nullptr && pIdx == 0 && !r.uncounted) {
        const QRect badgeHit(rect.right() - 28, rect.top(), 28, rect.height());
        *onBadge = badgeHit.contains(pos);
      }
      return i;
    }
  }
  return -1;
}

int LaneCanvas::valueForY(int y) const {
  const QRect band = effectBandRect();
  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);
  if (akseq::edit::isSwitchEffect(kind_)) {
    return y < (plotTop + plotBottom) / 2 ? 1 : 0;
  }
  if (kind_ == akseq::edit::EffectKind::PitchWheel) {
    const int midY = (plotTop + plotBottom) / 2;
    const double norm = std::clamp(static_cast<double>(midY - y) / (plotH / 2.0), -1.0, 1.0);
    return static_cast<int>(std::lround(norm * 12.0));
  }
  const double f = std::clamp(static_cast<double>(plotBottom - y) / plotH, 0.0, 1.0);
  const int maxValue = akseq::edit::effectValueMax(kind_);
  return std::clamp(static_cast<int>(std::lround(f * maxValue)), 0, maxValue);
}

void LaneCanvas::insertNodeAt(int tick, int val) {
  if (editHandler_ == nullptr || track_ < 0) return;
  // A SOURCE-BYTE DOCUMENT INSERTS ITS OWN DIALECT'S COMMAND (2026-11-20 input-driver audit). The opcode table
  // below speaks AKAO, and a source stream cannot carry those bytes (AKAO's 0xC6 PitchModOn is N-SPC's tie
  // byte), so for a source document the request carries the page's FAMILY and the shell writes the command that
  // family actually has (`addSourceEffect`). The TEMPO page has no family: its change is the Insert dialog's.
  const bool sourceDocument = seq_ != nullptr && seq_->driver != akseq::codec::akao::SourceDriver::Akao;
  if (sourceDocument && page_ == 1) return;
  RackNodeEdit edit;
  edit.action = RackNodeEdit::Action::Insert;
  edit.track = track_;
  edit.targetTick = tick;
  edit.value = val;
  edit.kind = kind_;  // a source-byte document inserts this family's own dialect command

  // THE EVENTS COME FROM THE CORE'S ONE TABLE (2026-11-06 note-tools audit). This function used to carry
  // its own opcode list, and several of its entries did not mean what AKAO VERSION_1_0 means by them:
  // 0xC2 was written as "SlurOn" although 0xC2 IS ReverbOn, 0xC4 as "LegatoOn" although it is NoiseOn,
  // 0xBE as "SustainingOn" although it is PanLfoOff, 0xE0 as "Volume" although the decoder does not
  // implement it, and the Reverb switch wrote a DEPTH event instead of the switch. A click could therefore
  // switch a different effect than the page it was made on - the user's "the reverb effect is turned on but
  // does not apply to that channel".
  //
  // A SWITCH PAGE CLICKS THE SWITCH ITSELF (`effectOnEvents`/`effectOffEvents`); a CONTINUOUS PAGE CLICKS
  // ONE VALUE POINT (`effectValueEvent`); the overlay page's arm is its own insert event. Nothing here
  // invents an opcode: a kind with no single insert event does not insert, rather than writing something
  // the format does not mean.
  const int program = seq_ != nullptr
                          ? static_cast<int>(akseq::edit::programInForce(
                                *seq_, static_cast<std::uint8_t>(track_), tick))
                          : -1;
  akseq::edit::EffectEvent chosen;
  if (akseq::edit::isSwitchEffect(kind_)) {
    const auto events = val > 0 ? akseq::edit::effectOnEvents(kind_, program)
                                : akseq::edit::effectOffEvents(kind_, program);
    if (events.empty()) return;
    chosen = events.front();
  } else if (kind_ == EffectKind::Crossfade) {
    // The overlay arm is an event of its own; a value click on this page arms the layer.
    const auto events = akseq::edit::effectInsertEvents(kind_, program);
    if (events.empty()) return;
    chosen = events.front();
  } else {
    const int slide = gridSnapTicks_ > 0 ? gridSnapTicks_ : 24;
    if (!akseq::edit::effectValueEvent(kind_, val, slide, &chosen)) return;
  }
  edit.opcode = chosen.opcode;
  edit.operands.assign(chosen.operands, chosen.operands + chosen.count);
  edit.mnemonic = chosen.mnemonic;

  editHandler_(edit);
}

void LaneCanvas::handleQuickAddClick(const QPoint& pos) {
  if (track_ < 0 || rackView_ == nullptr) return;
  const int tileW = 96;
  const int tileH = 26;
  const int tileGap = 8;
  const int totalW = 5 * tileW + 4 * tileGap;
  const int tileStartX = std::max(originX_ + 8, (width() + originX_ - totalW) / 2);
  const int tileY = kTempoHeight + kLaneGap + 36;

  for (int i = 0; i < 5; ++i) {
    const QRect tileRect(tileStartX + i * (tileW + tileGap), tileY, tileW, tileH);
    if (tileRect.contains(pos)) {
      if (i == 0) rackView_->openEffectDirect(EffectKind::Volume);
      else if (i == 1) rackView_->openEffectDirect(EffectKind::Pan);
      else if (i == 2) rackView_->openEffectDirect(EffectKind::ReverbDepth);
      else if (i == 3) rackView_->openEffectDirect(EffectKind::VibratoDepth);
      else if (i == 4) rackView_->openAddEffectDialog();
      return;
    }
  }
}

void LaneCanvas::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
    if (hasSelection()) {
      (void)deleteSelectedNode();
      event->accept();
      return;
    }
  }
  QWidget::keyPressEvent(event);
}

void LaneCanvas::mousePressEvent(QMouseEvent* event) {
  const QPoint pos = event->position().toPoint();
  if (event->button() == Qt::MiddleButton) {
    auto* popup = new ToolPopupWidget(theme_, [this](PianoRollTool t) { setTool(t); }, currentTool_,
                                      this, /*includeLineTool=*/true);
    popup->move(event->globalPosition().toPoint());
    popup->show();
    return;
  }
  if (page_ == 0) {
    if (lanes_.empty() && event->button() == Qt::LeftButton) {
      handleQuickAddClick(pos);
    }
    QWidget::mousePressEvent(event);
    return;
  }

  if (page_ == 3) {
    if (event->button() == Qt::LeftButton || event->button() == Qt::RightButton) {
      bool onBadge = false;
      const int hit = hitLoopRegionAt(pos, &onBadge);
      if (hit >= 0) {
        selectSingleNode(hit);
        updateEditor();
        const auto& r = loopRegions_[static_cast<std::size_t>(hit)];
        if (event->button() == Qt::RightButton && !r.uncounted && rackView_ != nullptr) {
          const int nextCount = r.count > 1 ? r.count - 1 : 1;
          rackView_->requestRegionRepeat(r.track, r.modelStartTick, r.modelEndTick, nextCount);
          return;
        }
        if (onBadge && !r.uncounted && rackView_ != nullptr) {
          const int nextCount = (r.count % 8) + 1;
          rackView_->requestRegionRepeat(r.track, r.modelStartTick, r.modelEndTick, nextCount);
          return;
        }
        if (event->button() == Qt::LeftButton && loopRegionRect(hit, 0).contains(pos)) {
          draggingLoop_ = true;
          dragMoved_ = false;
          dragLoopIndex_ = hit;
          dragLoopStartX_ = pos.x();
          dragLoopWantStartTick_ = r.modelStartTick;
          setCursor(Qt::SizeHorCursor);
        }
        update();
        return;
      }
      if (event->button() == Qt::LeftButton) {
        clearNodeSelection();
        updateEditor();
        update();
      }
    }
    QWidget::mousePressEvent(event);
    return;
  }

  if (page_ == 1) {
    const QRect band = tempoPageBandRect();
    const auto tempoValForY = [&](int y) {
      const int minBpm = std::max(20, static_cast<int>(std::ceil(driverTempoMin_)));
      const int maxBpm = std::min(400, static_cast<int>(std::floor(driverTempoMax_)));
      return std::clamp(static_cast<int>(std::lround(bpmForY(y, band))), minBpm, maxBpm);
    };

    if (event->button() == Qt::RightButton) {
      const int hit = hitTempoNodeAt(pos);
      if (hit >= 0) {
        if (!tempoNodeSelected(hit)) selectSingleNode(hit);
        updateEditor();
        (void)deleteSelectedNode();
      }
      return;
    }
    if (event->button() != Qt::LeftButton) {
      QWidget::mousePressEvent(event);
      return;
    }
    if (currentTool_ == PianoRollTool::Delete) {
      const int hit = hitTempoNodeAt(pos);
      if (hit >= 0) {
        if (!tempoNodeSelected(hit)) selectSingleNode(hit);
        updateEditor();
        (void)deleteSelectedNode();
      }
      return;
    }
    if (currentTool_ == PianoRollTool::Line && pos.x() >= originX_ && isDrawableStrokePage()) {
      lineDrawing_ = true;
      strokePoints_.clear();
      lineStartTick_ = snapTick(tickForX(pos.x()));
      lineStartValue_ = tempoValForY(pos.y());
      lineEndTick_ = lineStartTick_;
      lineEndValue_ = lineStartValue_;
      rebuildLineStrokePoints();
      update();
      return;
    }
    if (currentTool_ == PianoRollTool::Select) {
      const int hit = hitTempoNodeAt(pos);
      const bool shift = (event->modifiers() & Qt::ShiftModifier) != 0;
      if (hit >= 0) {
        if (shift) {
          toggleNodeSelected(hit);
        } else {
          selectSingleNode(hit);
        }
        updateEditor();
        if (!shift && tempoNodes_[static_cast<std::size_t>(hit)].offset != 0xFFFFFFFFu) {
          dragging_ = true;
          dragMoved_ = false;
          dragStartX_ = pos.x();
          dragTargetTick_ = tempoNodes_[static_cast<std::size_t>(hit)].tick;
          setCursor(Qt::SizeHorCursor);
        }
        update();
        return;
      }
      selectingMarquee_ = true;
      marqueeStart_ = pos;
      marqueeRect_ = QRect(pos, pos);
      if (!shift) {
        clearNodeSelection();
        updateEditor();
      }
      update();
      return;
    }
    if (selectTempoNodeAt(pos)) {
      updateEditor();
      if (tempoNodes_[static_cast<std::size_t>(selectedTempoNode_)].offset != 0xFFFFFFFFu) {
        dragging_ = true;
        dragMoved_ = false;
        dragStartX_ = pos.x();
        dragTargetTick_ = tempoNodes_[static_cast<std::size_t>(selectedTempoNode_)].tick;
        setCursor(Qt::SizeHorCursor);
      }
      update();
      return;
    }
    if (currentTool_ == PianoRollTool::Pencil && pos.x() >= originX_ && isDrawableStrokePage()) {
      pencilDrawing_ = true;
      strokePoints_.clear();
      addStrokePoint(snapTick(tickForX(pos.x())), tempoValForY(pos.y()));
      update();
      return;
    }
    clearNodeSelection();
    updateEditor();
    update();
    return;
  }

  // Right-click: delete action!
  if (event->button() == Qt::RightButton) {
    int hit = -1;
    if (usesLanePointsSelection()) {
      hit = hitSwitchPointAt(pos);
    } else if (kind_ == EffectKind::Volume) {
      hit = hitLevelNodeAt(pos);
    } else {
      hit = hitEffectNodeAt(pos);
    }
    if (hit >= 0) {
      bool alreadySelected = false;
      if (usesLanePointsSelection()) alreadySelected = pointSelected(hit);
      else if (kind_ == EffectKind::Volume) alreadySelected = levelNodeSelected(hit);
      else alreadySelected = effectNodeSelected(hit);

      if (!alreadySelected) {
        selectSingleNode(hit);
      }
      updateEditor();
      (void)deleteSelectedNode();
    }
    return;
  }

  if (event->button() != Qt::LeftButton) {
    QWidget::mousePressEvent(event);
    return;
  }

  // Delete tool: click a node to delete it (or all selected nodes if clicked node is in selection)
  if (currentTool_ == PianoRollTool::Delete) {
    int hit = -1;
    if (usesLanePointsSelection()) {
      hit = hitSwitchPointAt(pos);
    } else if (kind_ == EffectKind::Volume) {
      hit = hitLevelNodeAt(pos);
    } else {
      hit = hitEffectNodeAt(pos);
    }
    if (hit >= 0) {
      bool alreadySelected = false;
      if (usesLanePointsSelection()) alreadySelected = pointSelected(hit);
      else if (kind_ == EffectKind::Volume) alreadySelected = levelNodeSelected(hit);
      else alreadySelected = effectNodeSelected(hit);

      if (!alreadySelected) {
        selectSingleNode(hit);
      }
      updateEditor();
      (void)deleteSelectedNode();
    }
    return;
  }

  // Line tool: drag to draw a linear ramp of snapped nodes
  if (currentTool_ == PianoRollTool::Line && pos.x() >= originX_ && isDrawableStrokePage()) {
    lineDrawing_ = true;
    strokePoints_.clear();
    lineStartTick_ = snapTick(tickForX(pos.x()));
    lineStartValue_ = valueForY(pos.y());
    lineEndTick_ = lineStartTick_;
    lineEndValue_ = lineStartValue_;
    rebuildLineStrokePoints();
    update();
    return;
  }

  // Select tool: click node to select (or toggle with Shift), click empty grid to begin square (marquee) selection
  if (currentTool_ == PianoRollTool::Select) {
    int hit = -1;
    if (usesLanePointsSelection()) {
      hit = hitSwitchPointAt(pos);
    } else if (kind_ == EffectKind::Volume) {
      hit = hitLevelNodeAt(pos);
    } else {
      hit = hitEffectNodeAt(pos);
    }

    const bool shift = (event->modifiers() & Qt::ShiftModifier) != 0;
    if (hit >= 0) {
      if (shift) {
        toggleNodeSelected(hit);
      } else {
        selectSingleNode(hit);
      }
      updateEditor();
      update();
      return;
    }

    // Clicked empty space with Select tool starts drawing a square marquee
    selectingMarquee_ = true;
    marqueeStart_ = pos;
    marqueeRect_ = QRect(pos, pos);
    if (!shift) {
      clearNodeSelection();
      updateEditor();
    }
    update();
    return;
  }

  if (isSwitchPage()) {
    const bool hit = selectSwitchPointAt(pos);
    if (!hit) {
      dragging_ = false;
      if (currentTool_ == PianoRollTool::Pencil && pos.x() >= originX_) {
        const int targetTick = snapTick(tickForX(pos.x()));
        const int val = valueForY(pos.y());
        insertNodeAt(targetTick, val);
        return;
      }
      clearNodeSelection();
      updateEditor();
      QWidget::mousePressEvent(event);
      return;
    }
    updateEditor();
    dragging_ = true;
    dragMoved_ = false;
    dragStartX_ = pos.x();
    dragTargetTick_ = lanes_.front().points[static_cast<std::size_t>(selectedPoint_)].tick;
    setCursor(Qt::SizeHorCursor);
    update();
    return;
  }

  // A VELOCITY BAR: left-drag vertically sets that note's velocity. There is no insert/delete/move gesture on
  // this page (a velocity belongs to a note that already exists), so the generic node gestures are skipped.
  if (kind_ == EffectKind::Velocity) {
    if (!selectVelocityPointAt(pos)) {
      dragging_ = false;
      QWidget::mousePressEvent(event);
      return;
    }
    updateEditor();
    dragging_ = true;
    dragMoved_ = false;
    dragStartX_ = pos.x();
    dragStartValue_ = selectedVelocityValue();
    dragValue_ = dragStartValue_;
    if (selectedPoint_ >= 0 && !lanes_.empty() &&
        selectedPoint_ < static_cast<int>(lanes_.front().points.size())) {
      dragTargetTick_ = lanes_.front().points[static_cast<std::size_t>(selectedPoint_)].tick;
    }
    setCursor(Qt::SizeVerCursor);
    update();
    return;
  }

  bool hit = false;
  if (kind_ == EffectKind::Volume) {
    hit = selectLevelNodeAt(pos);
  } else if (kind_ == EffectKind::ReverbDepth) {
    hit = selectSwitchPointAt(pos);
    if (hit) selectSingleNode(selectedPoint_);
  } else {
    hit = selectEffectNodeAt(pos);
  }
  if (!hit) {
    dragging_ = false;
    if (currentTool_ == PianoRollTool::Pencil && pos.x() >= originX_) {
      if (isDrawableStrokePage()) {
        pencilDrawing_ = true;
        strokePoints_.clear();
        addStrokePoint(snapTick(tickForX(pos.x())), valueForY(pos.y()));
        update();
        return;
      }
      const int targetTick = snapTick(tickForX(pos.x()));
      const int val = valueForY(pos.y());
      insertNodeAt(targetTick, val);
      return;
    }
    clearNodeSelection();
    updateEditor();
    QWidget::mousePressEvent(event);
    return;
  }
  updateEditor();
  dragging_ = true;
  dragMoved_ = false;
  dragStartX_ = pos.x();
  if (kind_ == EffectKind::Volume) {
    dragTargetTick_ = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)].tick;
  } else if (kind_ == EffectKind::ReverbDepth) {
    dragTargetTick_ = lanes_.front().points[static_cast<std::size_t>(selectedPoint_)].tick;
  } else {
    dragTargetTick_ = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)].tick;
  }
  setCursor(Qt::SizeHorCursor);
  update();
}

void LaneCanvas::mouseMoveEvent(QMouseEvent* event) {
  const QPoint pos = event->position().toPoint();
  if (lineDrawing_) {
    lineEndTick_ = snapTick(tickForX(pos.x()));
    if (page_ == 1) {
      const QRect band = tempoPageBandRect();
      const int minBpm = std::max(20, static_cast<int>(std::ceil(driverTempoMin_)));
      const int maxBpm = std::min(400, static_cast<int>(std::floor(driverTempoMax_)));
      lineEndValue_ = std::clamp(static_cast<int>(std::lround(bpmForY(pos.y(), band))), minBpm, maxBpm);
    } else {
      lineEndValue_ = valueForY(pos.y());
    }
    rebuildLineStrokePoints();
    update();
    return;
  }
  if (pencilDrawing_) {
    const int tick = snapTick(tickForX(pos.x()));
    int val = 0;
    if (page_ == 1) {
      const QRect band = tempoPageBandRect();
      const int minBpm = std::max(20, static_cast<int>(std::ceil(driverTempoMin_)));
      const int maxBpm = std::min(400, static_cast<int>(std::floor(driverTempoMax_)));
      val = std::clamp(static_cast<int>(std::lround(bpmForY(pos.y(), band))), minBpm, maxBpm);
    } else {
      val = valueForY(pos.y());
    }
    addStrokePoint(tick, val);
    update();
    return;
  }
  if (draggingLoop_) {
    if (std::abs(pos.x() - dragLoopStartX_) > 2) dragMoved_ = true;
    if (dragMoved_ && dragLoopIndex_ >= 0 &&
        dragLoopIndex_ < static_cast<int>(loopRegions_.size())) {
      const auto& r = loopRegions_[static_cast<std::size_t>(dragLoopIndex_)];
      const int deltaTicks = tickForX(pos.x()) - tickForX(dragLoopStartX_);
      dragLoopWantStartTick_ = snapTick(std::max<std::int32_t>(0, r.modelStartTick + deltaTicks));
      update();
    }
    return;
  }
  if (!dragging_ && !selectingMarquee_) {
    if ((page_ >= 1 && page_ != 3) && pos.x() >= originX_) {
      updateCursor();
    } else {
      unsetCursor();
    }
    QWidget::mouseMoveEvent(event);
    return;
  }

  if (selectingMarquee_) {
    marqueeRect_ = QRect(marqueeStart_, pos).normalized();
    if (!(event->modifiers() & Qt::ShiftModifier)) {
      selectedLevelNodes_.clear();
      selectedEffectNodes_.clear();
      selectedSwitchPoints_.clear();
      selectedTempoNodes_.clear();
      selectedLevelNode_ = -1;
      selectedEffectNode_ = -1;
      selectedPoint_ = -1;
      selectedTempoNode_ = -1;
    }
    if (page_ == 1) {
      const QRect band = tempoPageBandRect();
      for (std::size_t i = 0; i < tempoNodes_.size(); ++i) {
        const int x = xForTick(tempoNodes_[i].tick);
        const int y = yForBpmOnPage(tempoNodes_[i].bpm, band);
        const QRect nodeBox(x - 8, y - 8, 16, 16);
        if (marqueeRect_.intersects(nodeBox)) {
          selectedTempoNodes_.insert(static_cast<int>(i));
          selectedTempoNode_ = static_cast<int>(i);
        }
      }
      updateEditor();
      update();
      return;
    }
    const QRect band = effectBandRect();
    if (usesLanePointsSelection()) {
      if (!lanes_.empty()) {
        const auto& points = lanes_.front().points;
        for (std::size_t i = 0; i < points.size(); ++i) {
          const int x = xForTick(points[i].tick);
          const int y = yForEffectNode(points[i].value, band);
          const QRect nodeBox(x - 8, y - 8, 16, 16);
          if (marqueeRect_.intersects(nodeBox)) {
            selectedSwitchPoints_.insert(static_cast<int>(i));
            selectedPoint_ = static_cast<int>(i);
          }
        }
      }
    } else if (kind_ == EffectKind::Volume) {
      for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
        const int x = xForTick(levelNodes_[i].tick);
        const int y = yForLevel(levelNodes_[i].effective, band);
        const QRect nodeBox(x - 8, y - 8, 16, 16);
        if (marqueeRect_.intersects(nodeBox)) {
          selectedLevelNodes_.insert(static_cast<int>(i));
          selectedLevelNode_ = static_cast<int>(i);
        }
      }
    } else {
      for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
        const auto& node = effectNodes_[i];
        const int x = xForTick(node.tick);
        const int y = yForEffectNode(effectNodeLaneValue(node), band);
        const QRect nodeBox(x - 8, y - 8, 16, 16);
        if (marqueeRect_.intersects(nodeBox)) {
          selectedEffectNodes_.insert(static_cast<int>(i));
          selectedEffectNode_ = static_cast<int>(i);
        }
      }
    }
    updateEditor();
    update();
    return;
  }

  if (std::abs(pos.x() - dragStartX_) > 2) dragMoved_ = true;
  if (kind_ == EffectKind::Velocity) {
    // Vertical drag: the bar's value follows the cursor. `valueForY` is the same mapping the paint uses, so the
    // bar under the cursor and the value committed on release cannot disagree.
    const int value = std::clamp(valueForY(pos.y()), akseq::edit::NoteVelocities::kMin,
                                 akseq::edit::NoteVelocities::kMax);
    if (value != dragValue_) {
      dragValue_ = value;
      dragMoved_ = true;
      update();
    }
    return;
  }
  if (dragMoved_) {
    dragTargetTick_ = snapTick(std::max<std::int32_t>(0, tickForX(pos.x())));
    update();
  }
}

void LaneCanvas::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && (pencilDrawing_ || lineDrawing_)) {
    pencilDrawing_ = false;
    lineDrawing_ = false;
    commitStrokePoints();
    update();
    return;
  }
  if (event->button() == Qt::LeftButton && draggingLoop_) {
    draggingLoop_ = false;
    unsetCursor();
    if (dragMoved_ && dragLoopIndex_ >= 0 &&
        dragLoopIndex_ < static_cast<int>(loopRegions_.size()) && rackView_ != nullptr) {
      const auto& r = loopRegions_[static_cast<std::size_t>(dragLoopIndex_)];
      if (dragLoopWantStartTick_ != r.modelStartTick) {
        rackView_->requestRegionMove(r.track, r.modelStartTick, r.modelEndTick, dragLoopWantStartTick_);
      }
    }
    dragLoopIndex_ = -1;
    dragMoved_ = false;
    update();
    return;
  }
  if (selectingMarquee_) {
    selectingMarquee_ = false;
    marqueeRect_ = QRect();
    updateEditor();
    update();
    return;
  }
  if (event->button() != Qt::LeftButton || !dragging_) {
    QWidget::mouseReleaseEvent(event);
    return;
  }
  if (kind_ == EffectKind::Velocity) {
    dragging_ = false;
    unsetCursor();
    const bool hasPoint = selectedPoint_ >= 0 && !lanes_.empty() &&
                          selectedPoint_ < static_cast<int>(lanes_.front().points.size());
    if (dragMoved_ && hasPoint && dragValue_ > 0 && velocityEditHandler_ != nullptr) {
      const std::uint32_t offset =
          lanes_.front().points[static_cast<std::size_t>(selectedPoint_)].offset;
      (void)velocityEditHandler_(track_, offset, dragValue_);
    }
    dragValue_ = -1;
    dragStartValue_ = -1;
    update();
    return;
  }
  dragging_ = false;
  unsetCursor();
  if (dragMoved_) (void)moveSelectedNode(dragTargetTick_);
  update();
}

int LaneCanvas::totalContentHeight() const {
  if (page_ == 0) {
    int total = (!tempo_.empty() ? (kTempoHeight + kLaneGap) : 0);
    const int bandH = std::clamp(static_cast<int>(std::lround(kLaneHeight * verticalZoom_)), 18, 220);
    total += static_cast<int>(lanes_.size()) * (bandH + kLaneGap);
    return total;
  }
  if (page_ == 3) {
    const bool hasMarkers = seq_ != nullptr && !seq_->markers.empty();
    const int topPad = kHeaderHeight + (hasMarkers ? 36 : 8);
    return topPad + static_cast<int>(loopRegions_.size()) * 22 + kPlotPad;
  }
  const int available = std::max(60, height() - kPlotPad);
  const int bandH = std::clamp(static_cast<int>(std::lround(static_cast<double>(available) * verticalZoom_)),
                               kBigLaneHeight / 2, available * 4);
  return bandH;
}

void LaneCanvas::wheelEvent(QWheelEvent* event) {
  if (event->modifiers() & Qt::ControlModifier) {
    const int numDegrees = event->angleDelta().y() / 8;
    const int numSteps = numDegrees / 15;
    if (numSteps != 0 && rackView_ != nullptr) {
      rackView_->setVerticalZoom(rackView_->verticalZoom() * (numSteps > 0 ? 1.15 : 0.85));
    }
    event->accept();
    return;
  }
  const int delta = event->angleDelta().y();
  if (rackView_ != nullptr && rackView_->verticalScrollBar() != nullptr) {
    QScrollBar* bar = rackView_->verticalScrollBar();
    bar->setValue(bar->value() - delta / 2);
    event->accept();
    return;
  }
  QWidget::wheelEvent(event);
}

void LaneCanvas::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  positionEditor();
  positionSwitchInfo();
}

void LaneCanvas::paintEvent(QPaintEvent* event) {
  QElapsedTimer timer;
  timer.start();

  QPainter p(this);
  p.fillRect(event->rect(), theme_.paneBg);
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setRenderHint(QPainter::TextAntialiasing, true);
  p.setFont(theme_.uiFont(-1));

  // The "nothing here" states are distinguished, because they mean different things: no track chosen is a
  // UI state, and a track that uses no effects is a fact about the song.
  if (seq_ == nullptr) {
    p.setPen(theme_.textFaint);
    p.drawText(rect(), Qt::AlignCenter,
               QString::fromStdString(akseq::loc::tr("status.nothing.loaded")));
    paintSnapGuide(p);
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }

  // PAGE 1: DEDICATED FULL-HEIGHT TEMPO TAB
  if (page_ == 1) {
    const int viewW = width();
    const int bandW = std::max(1, viewW - originX_);

    // Value header strip at the top:
    p.setPen(theme_.textDim);
    p.drawText(QRect(metrics::kPad, 0, std::max(40, originX_ - metrics::kPad * 2), kHeaderHeight),
               Qt::AlignLeft | Qt::AlignVCenter,
               QString::fromStdString(akseq::loc::tr("rack.tempo")));
    p.setPen(theme_.textPrimary);
    p.drawText(QRect(originX_, 0, bandW - metrics::kPad, kHeaderHeight),
               Qt::AlignLeft | Qt::AlignVCenter, pageValues());

    // Full-height band spanning the vertical pane:
    const QRect band = tempoPageBandRect();
    paintFullTempoPage(p, band);

    if (dragging_ && dragMoved_) {
      const int ghostX = xForTick(dragTargetTick_);
      if (ghostX >= originX_ && ghostX < width()) {
        p.setPen(QPen(theme_.accent, 1.4, Qt::DashLine));
        p.drawLine(ghostX, 0, ghostX, height());
        const QString readout = QString::fromStdString(
            akseq::loc::tr("effect.drag.tick", {{"tick", std::to_string(dragTargetTick_)}}));
        p.setFont(theme_.uiFont(-3, true));
        const QFontMetrics metrics(theme_.uiFont(-3, true));
        const int textW = metrics.horizontalAdvance(readout) + 8;
        const int textX = std::clamp(ghostX + 4, originX_ + 2, std::max(originX_ + 2, width() - textW - 2));
        const QRect box(textX, 2, textW, 14);
        p.fillRect(box, theme_.windowBg);
        p.setPen(theme_.accent);
        p.drawText(box, Qt::AlignCenter, readout);
        p.setFont(theme_.uiFont(-1));
      }
    }

    p.setPen(theme_.border);
    p.drawLine(originX_ - 1, 0, originX_ - 1, height());

    if (selectingMarquee_ && !marqueeRect_.isEmpty()) {
      p.save();
      p.setPen(QPen(theme_.accent, 1, Qt::DashLine));
      QColor mFill = theme_.accent;
      mFill.setAlpha(45);
      p.setBrush(mFill);
      p.drawRect(marqueeRect_);
      p.restore();
    }

    paintSnapGuide(p);
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }

  // PAGE 3: DEDICATED FULL-HEIGHT MARKERS TAB
  if (page_ == 3) {
    paintMarkersPage(p);
    paintSnapGuide(p);
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }

  const int viewW = width();
  // ITEM 5 OF THE 2026-10-20 ROUND: ON MAIN THE TEMPO LANE IS THE **TOP ROW** OF THE ROWS, not a band pinned
  // to the bottom of the pane. It is drawn first; the effect rows follow, one row per in-use tab (rebuild()
  // builds that list). With more rows than fit, the lower rows are clipped - the pane has never been a scroll
  // area, and that is unchanged.
  int y = -scrollY_;
  if (page_ == 0 && !tempo_.empty()) {
    const QRect tempoRow(originX_, y, std::max(1, viewW - originX_), kTempoHeight);
    paintTempoRow(p, tempoRow);
    y += kTempoHeight + kLaneGap;
  }
  if (track_ < 0) {
    p.setPen(theme_.textFaint);
    p.drawText(QRect(0, y, width(), std::max(0, height() - y)), Qt::AlignCenter,
               QString::fromStdString(akseq::loc::tr("status.track.none")));
    p.setPen(theme_.border);
    p.drawLine(originX_ - 1, 0, originX_ - 1, height());
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }
  if (lanes_.empty()) {
    p.setPen(theme_.textFaint);
    // Two different statements, and they must not be collapsed into one blank band: a track that touches no
    // effects at all, versus an effect that is inserted but has written no breakpoints yet.
    const QString none =
        page_ == 0
            ? QString::fromStdString(
                  akseq::loc::tr("lanes.none", {{"track", std::to_string(track_ + 1)}}))
            : QString::fromStdString(akseq::loc::tr("rack.no.values",
                                                    {{"effect", effectName(kind_).toStdString()}}));
    // THE TEMPO ROW KEEPS ITS PLACE ON MAIN even when the track touches no effects: it is the first row, and
    // the message sits in the room below it (not over it).
    if (page_ == 0) {
      p.drawText(QRect(0, y + 10, width(), 22), Qt::AlignCenter, none);
      const int tileW = 96;
      const int tileH = 26;
      const int tileGap = 8;
      const int totalW = 5 * tileW + 4 * tileGap;
      const int tileStartX = std::max(originX_ + 8, (width() + originX_ - totalW) / 2);
      const int tileY = y + 36;
      // The effect names are the core's identifiers (L-10: the same class as an opcode and the word the tab
      // strip uses), so they stay as they are; the hardware effect's name and "More..." are catalog strings.
      const QString tileLabels[5] = {
          QStringLiteral("+ Volume"),
          QStringLiteral("+ Pan"),
          QStringLiteral("+ ") + QString::fromStdString(akseq::loc::tr(
              family_ == akseq::edit::EffectNameFamily::SuperFamicom ? "effect.name.snes" : "effect.name.psx")),
          QStringLiteral("+ Vibrato"),
          QString::fromStdString(akseq::loc::tr("effect.add.more"))
      };
      QFont tf = p.font();
      tf.setBold(true);
      tf.setPixelSize(10);
      p.setFont(tf);
      for (int i = 0; i < 5; ++i) {
        const QRect tileRect(tileStartX + i * (tileW + tileGap), tileY, tileW, tileH);
        p.setPen(QPen(theme_.border, 1.0));
        p.setBrush(theme_.controlBg);
        p.drawRoundedRect(tileRect, 5.0, 5.0);
        p.setPen(theme_.textPrimary);
        p.drawText(tileRect, Qt::AlignCenter, tileLabels[i]);
      }
    } else {
      p.drawText(QRect(0, y, width(), std::max(0, height() - y)), Qt::AlignCenter, none);
    }
    p.setPen(theme_.border);
    p.drawLine(originX_ - 1, 0, originX_ - 1, height());
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }
  for (const auto& lane : lanes_) {
    // MAIN stacks its summary rows at kLaneHeight x the rack's vertical zoom. A PER-EFFECT TAB has ONE band,
    // and `effectBandRect` is the single statement of its zoom-aware geometry (full pane at zoom 1).
    const int bandH = std::clamp(static_cast<int>(std::lround(kLaneHeight * verticalZoom_)), 18, 220);
    const int bandW = std::max(1, viewW - originX_);
    const QRect band = page_ == 0 ? QRect(originX_, y, bandW, bandH) : effectBandRect();
    if (band.top() > height()) break;

    paintLane(p, lane, band);
    if (page_ != 0 && lane.kind == EffectKind::Volume) {
      paintLevelNodes(p, band);
    } else if (page_ != 0 && lane.kind == EffectKind::Adsr) {
      // THE ADSR COMMAND RAIL: no curve (the fields are independent registers), one typed glyph per command.
      paintEffectNodes(p, band);
    } else if (page_ != 0 && akseq::edit::tabHasEffectNodes(lane.kind)) {
      // The LFO REGION first (it is a band behind the curve), then the typed glyphs on top of the curve.
      paintLfoScopes(p, band, event->rect());
      paintEffectNodes(p, band);
    }
    if (page_ == 0) y += bandH + kLaneGap;
  }

  // THE DRAG GHOST: a dashed line at the tick the node would land on, plus the number the drag would WRITE: the
  // new tick for a start/set node, or the new LENGTH for a ramp landing (whose tick is derived from the length).
  // The value is computed from the same rule the commit uses, so the picture cannot promise a different edit.
  if (dragging_ && dragMoved_) {
    const int ghostX = xForTick(dragTargetTick_);
    if (ghostX >= originX_ && ghostX < width()) {
      p.setPen(QPen(theme_.accent, 1.4, Qt::DashLine));
      p.drawLine(ghostX, 0, ghostX, height());
      QString readout;
      if (page_ == 2) {
        bool landing = false;
        std::int32_t startTick = 0;
        if (kind_ == EffectKind::Volume && selectedLevelNode_ >= 0 &&
            selectedLevelNode_ < static_cast<int>(levelNodes_.size())) {
          landing = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)].rampEnd;
        } else if (selectedEffectNode_ >= 0 && selectedEffectNode_ < static_cast<int>(effectNodes_.size())) {
          landing = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)].rampEnd;
        }
        startTick = selectedNodeStartTick();
        if (landing) {
          const int length = std::clamp(static_cast<int>(dragTargetTick_ - startTick), 1, 256);
          readout = QString::fromStdString(
              akseq::loc::tr("effect.drag.length", {{"length", std::to_string(length)}}));
        } else {
          readout = QString::fromStdString(
              akseq::loc::tr("effect.drag.tick", {{"tick", std::to_string(dragTargetTick_)}}));
        }
      }
      if (!readout.isEmpty()) {
        p.setFont(theme_.uiFont(-3, true));
        const QFontMetrics metrics(theme_.uiFont(-3, true));
        const int textW = metrics.horizontalAdvance(readout) + 8;
        const int textX = std::clamp(ghostX + 4, originX_ + 2, std::max(originX_ + 2, width() - textW - 2));
        const QRect box(textX, 2, textW, 14);
        p.fillRect(box, theme_.windowBg);
        p.setPen(theme_.accent);
        p.drawText(box, Qt::AlignCenter, readout);
        p.setFont(theme_.uiFont(-1));
      }
    }
  }

  if ((pencilDrawing_ || lineDrawing_) && !strokePoints_.empty() && page_ == 2) {
    const QRect band = effectBandRect();
    const int plotTop = band.top() + kPlotPad;
    const int plotBottom = band.bottom() - kPlotPad;
    const int plotH = std::max(1, plotBottom - plotTop);
    const auto yForStrokeVal = [&](int v) {
      if (kind_ == akseq::edit::EffectKind::PitchWheel) {
        const double f = std::clamp((v + 12.0) / 24.0, 0.0, 1.0);
        return plotBottom - static_cast<int>(std::lround(f * plotH));
      }
      const double f = std::clamp(
          static_cast<double>(v) / static_cast<double>(akseq::edit::effectValueMax(kind_)), 0.0,
          1.0);
      return plotBottom - static_cast<int>(std::lround(f * plotH));
    };
    p.save();
    p.setClipRect(band.adjusted(1, 1, -1, -1));
    std::vector<std::pair<int, int>> sorted = strokePoints_;
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    QPainterPath strokePath;
    for (std::size_t i = 0; i < sorted.size(); ++i) {
      const QPoint pt(xForTick(sorted[i].first), yForStrokeVal(sorted[i].second));
      if (i == 0) strokePath.moveTo(pt);
      else strokePath.lineTo(pt);
    }
    p.setPen(QPen(theme_.accentHover, 1.6, Qt::DashLine));
    p.setBrush(Qt::NoBrush);
    p.drawPath(strokePath);
    p.setPen(QPen(theme_.windowBg, 1.0));
    p.setBrush(theme_.accent);
    for (const auto& sp : sorted) {
      p.drawEllipse(QPointF(xForTick(sp.first), yForStrokeVal(sp.second)), 3.2, 3.2);
    }
    p.restore();
  }

  // The label column's right edge, drawn last so no lane paints over it. The left column itself belongs to the
  // node EDITOR (item 4); nothing is painted there any more - the explanations are gone.
  p.setPen(theme_.border);
  p.drawLine(originX_ - 1, 0, originX_ - 1, height());

  if (selectingMarquee_ && !marqueeRect_.isEmpty()) {
    p.save();
    p.setPen(QPen(theme_.accent, 1, Qt::DashLine));
    QColor fill = theme_.accent;
    fill.setAlpha(45);
    p.setBrush(fill);
    p.drawRect(marqueeRect_);
    p.restore();
  }

  paintSnapGuide(p);

  lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
}

// The tempo row itself: a STEP plot, whichever page it is drawn on. On Main it is the FIRST ROW of the stack
// (item 5, 2026-10-20); the Tempo tab still uses the full-height painter below.
void LaneCanvas::paintTempoRow(QPainter& p, const QRect& band) {
  {
    p.fillRect(band, theme_.windowBg);
    p.setPen(theme_.border);
    p.drawLine(band.left(), band.top(), band.right(), band.top());

    // The label column: the row's name at the top and the range it is drawn at at the bottom, so the plot is
    // readable without hovering and the two texts do not overlap.
    const double dispMin = (driverTempoMin_ > 0.0) ? driverTempoMin_ : 20.0;
    const double dispMax = (driverTempoMax_ > dispMin) ? driverTempoMax_ : 400.0;
    p.setPen(theme_.textDim);
    p.drawText(QRect(metrics::kPad, band.top() + 2, std::max(40, originX_ - metrics::kPad * 2),
                     band.height() - 4),
               Qt::AlignLeft | Qt::AlignTop,
               QString::fromStdString(akseq::loc::tr("rack.tempo")));
    p.setPen(theme_.textFaint);
    p.drawText(QRect(metrics::kPad, band.top() + 2, std::max(40, originX_ - metrics::kPad * 2),
                     band.height() - 4),
               Qt::AlignLeft | Qt::AlignBottom,
               QStringLiteral("%1-%2").arg(static_cast<int>(dispMin + 0.5))
                   .arg(static_cast<int>(dispMax + 0.5)));

    const double span = std::max(1.0, dispMax - dispMin);
    const int plotTop = band.top() + 4;
    const int plotBottom = band.bottom() - 3;
    const int plotH = std::max(1, plotBottom - plotTop);
    const auto yForBpm = [&](double bpm) {
      const double f = std::clamp((bpm - dispMin) / span, 0.0, 1.0);
      return plotBottom - static_cast<int>(std::lround(f * plotH));
    };
    p.setClipRect(band.adjusted(0, 1, 0, 0));
    p.setPen(QPen(theme_.accentHover, 1.6));
    p.setBrush(Qt::NoBrush);
    std::int32_t lastTick = 0;  // the song's own end, so the final tempo holds to the right edge
    for (const auto& track : seq_->tracks) lastTick = std::max(lastTick, track.endTick);

    // Draw tempo map as pure HOLD / JUMP node interpolation (never diagonal lines):
    // The BPM holds horizontally, then jumps vertically at each tempo change.
    QPainterPath steps;
    int prevX = -1;
    int prevPy = -1;

    for (const TempoPoint& point : tempo_) {
      const int x = xForTick(point.first);
      const int py = yForBpm(point.second);
      if (prevX < 0) {
        steps.moveTo(x, py);
      } else {
        // HOLD at the previous BPM horizontally until this tick:
        steps.lineTo(x, prevPy);
        // JUMP vertically to the new BPM:
        if (py != prevPy) {
          steps.lineTo(x, py);
        }
      }
      prevX = x;
      prevPy = py;
    }
    if (prevX >= 0) {
      // Hold at final BPM horizontally to end of song:
      steps.lineTo(xForTick(lastTick), prevPy);
    }
    p.setPen(QPen(theme_.accentHover, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPath(steps);
    p.setPen(Qt::NoPen);
    p.setBrush(theme_.accent);
    for (const TempoPoint& point : tempo_) {
      p.drawEllipse(QPointF(xForTick(point.first), yForBpm(point.second)), 2.5, 2.5);
    }
    p.setClipRect(QRect(), Qt::NoClip);
  }
}

void LaneCanvas::paintFullTempoPage(QPainter& p, const QRect& band) {
  p.fillRect(band, theme_.windowBg);
  p.setPen(theme_.border);
  p.drawLine(band.left(), band.top(), band.right(), band.top());

  // Vertical measure grid lines:
  for (std::int32_t measureTick : measureTicks_) {
    const int x = xForTick(measureTick);
    if (x < band.left() + 1 || x > band.right()) continue;
    p.setPen(theme_.gridLine);
    p.drawLine(x, band.top() + 1, x, band.bottom());
  }

  const double dispMin = (driverTempoMin_ > 0.0) ? driverTempoMin_ : 20.0;
  const double dispMax = (driverTempoMax_ > dispMin) ? driverTempoMax_ : 400.0;
  const double span = std::max(1.0, dispMax - dispMin);
  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);

  // BPM guide labels in the left column (hidden when the node editor occupies the left column):
  if (selectedTempoNode_ < 0) {
    p.setFont(theme_.uiFont(-3, true));
    p.setPen(theme_.textFaint);
    const int leftGutterW = originX_ - metrics::kPad * 2;
    p.drawText(QRect(metrics::kPad, plotTop - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("%1 BPM").arg(static_cast<int>(dispMax + 0.5)));
    p.drawText(QRect(metrics::kPad, (plotTop + plotBottom) / 2 - 7, leftGutterW, 14),
               Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("%1 BPM").arg(static_cast<int>((dispMin + dispMax) / 2.0 + 0.5)));
    p.drawText(QRect(metrics::kPad, plotBottom - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("%1 BPM").arg(static_cast<int>(dispMin + 0.5)));
    p.setFont(theme_.uiFont(-1));
  }

  const auto yForBpm = [&](double bpm) {
    const double f = std::clamp((bpm - dispMin) / span, 0.0, 1.0);
    return plotBottom - static_cast<int>(std::lround(f * plotH));
  };

  p.save();
  p.setClipRect(band.adjusted(1, 1, -1, -1));

  // Centre reference guide:
  p.setPen(theme_.rowLine);
  p.drawLine(band.left() + 1, (plotTop + plotBottom) / 2, band.right() - 1, (plotTop + plotBottom) / 2);

  std::int32_t lastTick = 0;
  if (seq_ != nullptr) {
    for (const auto& trk : seq_->tracks) lastTick = std::max(lastTick, trk.endTick);
  }

  // Draw tempo step plot with bottom fill:
  QPainterPath steps;
  QPainterPath fillPath;
  int prevX = -1;
  int prevPy = -1;

  for (const TempoPoint& point : tempo_) {
    const int x = xForTick(point.first);
    const int py = yForBpm(point.second);
    if (prevX < 0) {
      steps.moveTo(x, py);
      fillPath.moveTo(x, plotBottom);
      fillPath.lineTo(x, py);
    } else {
      steps.lineTo(x, prevPy);
      fillPath.lineTo(x, prevPy);
      if (py != prevPy) {
        steps.lineTo(x, py);
        fillPath.lineTo(x, py);
      }
    }
    prevX = x;
    prevPy = py;
  }

  const int endX = xForTick(lastTick);
  if (prevX >= 0 && endX > prevX) {
    steps.lineTo(endX, prevPy);
    fillPath.lineTo(endX, prevPy);
    fillPath.lineTo(endX, plotBottom);
    fillPath.closeSubpath();
  } else if (prevX >= 0) {
    fillPath.lineTo(prevX, plotBottom);
    fillPath.closeSubpath();
  }

  QColor fill = theme_.accent;
  fill.setAlpha(46);
  p.setPen(Qt::NoPen);
  p.setBrush(fill);
  p.drawPath(fillPath);

  p.setPen(QPen(theme_.accentHover, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  p.setBrush(Qt::NoBrush);
  p.drawPath(steps);

  for (std::size_t i = 0; i < tempoNodes_.size(); ++i) {
    const bool sel = tempoNodeSelected(static_cast<int>(i));
    const QPointF pt(xForTick(tempoNodes_[i].tick), yForBpm(tempoNodes_[i].bpm));
    if (sel) {
      p.setPen(QPen(theme_.textPrimary, 1.5));
      p.setBrush(Qt::NoBrush);
      p.drawEllipse(pt, 6.0, 6.0);
    }
    p.setPen(QPen(theme_.windowBg, 1.0));
    p.setBrush(sel ? theme_.accentHover : theme_.accent);
    p.drawEllipse(pt, sel ? 4.2 : 3.2, sel ? 4.2 : 3.2);
  }

  if ((pencilDrawing_ || lineDrawing_) && !strokePoints_.empty()) {
    std::vector<std::pair<int, int>> sorted = strokePoints_;
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    QPainterPath preview;
    for (std::size_t i = 0; i < sorted.size(); ++i) {
      const QPointF pt(xForTick(sorted[i].first), yForBpm(sorted[i].second));
      if (i == 0) preview.moveTo(pt);
      else preview.lineTo(pt);
    }
    p.setPen(QPen(theme_.accentHover, 1.6, Qt::DashLine));
    p.setBrush(Qt::NoBrush);
    p.drawPath(preview);
    p.setPen(QPen(theme_.windowBg, 1.0));
    p.setBrush(theme_.accent);
    for (const auto& sp : sorted) {
      p.drawEllipse(QPointF(xForTick(sp.first), yForBpm(sp.second)), 3.2, 3.2);
    }
  }

  p.restore();
}

void LaneCanvas::paintMarkersPage(QPainter& p) {
  const int viewW = width();
  const int bandW = std::max(1, viewW - originX_);

  // Header strip
  p.setPen(theme_.textDim);
  p.drawText(QRect(metrics::kPad, 0, std::max(40, originX_ - metrics::kPad * 2), kHeaderHeight),
             Qt::AlignLeft | Qt::AlignVCenter,
             QString::fromStdString(akseq::loc::tr("effect.markers.title")));

  p.setPen(theme_.textPrimary);
  p.drawText(QRect(originX_, 0, bandW - metrics::kPad, kHeaderHeight),
             Qt::AlignLeft | Qt::AlignVCenter, pageValues());

  p.setPen(theme_.border);
  p.drawLine(originX_ - 1, 0, originX_ - 1, height());

  const QRect band(originX_, kHeaderHeight, bandW, std::max(60, height() - kHeaderHeight - kPlotPad));
  p.fillRect(band, theme_.windowBg);
  p.setPen(theme_.border);
  p.drawLine(band.left(), band.top(), band.right(), band.top());

  // Vertical measure grid lines:
  for (std::int32_t measureTick : measureTicks_) {
    const int x = xForTick(measureTick);
    if (x < band.left() + 1 || x > band.right()) continue;
    p.setPen(theme_.gridLine);
    p.drawLine(x, band.top() + 1, x, band.bottom());
  }

  const bool hasMarkers = seq_ != nullptr && !seq_->markers.empty();
  if (!hasMarkers && loopRegions_.empty()) {
    p.setPen(theme_.textFaint);
    p.drawText(band, Qt::AlignCenter, QString::fromStdString(akseq::loc::tr("effect.markers.empty")));
    return;
  }

  p.save();
  p.setClipRect(band.adjusted(1, 1, -1, -1));

  if (hasMarkers) {
    int rowY = band.top() + 12;
    const int badgeH = 22;
    QFont markerFont = p.font();
    markerFont.setPixelSize(10);
    p.setFont(markerFont);

    for (const auto& marker : seq_->markers) {
      const int x = xForTick(marker.tick);
      if (x >= band.left() && x <= band.right()) {
        p.setPen(QPen(theme_.accent, 1.5, Qt::DashLine));
        p.drawLine(x, band.top(), x, band.bottom());
      }

      const QString name = QString::fromStdString(marker.name);
      const QString desc = QString::fromStdString(marker.description);
      const QString label =
          desc.isEmpty()
              ? QString::fromStdString(akseq::loc::tr("effect.markers.badge",
                                                      {{"name", name.toStdString()},
                                                       {"tick", std::to_string(marker.tick)}}))
              : QString::fromStdString(akseq::loc::tr("effect.markers.badge.described",
                                                      {{"name", name.toStdString()},
                                                       {"desc", desc.toStdString()},
                                                       {"tick", std::to_string(marker.tick)}}));

      const int textW = p.fontMetrics().horizontalAdvance(label);
      const int badgeX = std::max(band.left() + 4, x);
      const QRect badgeRect(badgeX, rowY, textW + 12, badgeH);

      p.fillRect(badgeRect, theme_.accent.darker(160));
      p.setPen(theme_.accent);
      p.drawRect(badgeRect);
      p.setPen(theme_.textPrimary);
      p.drawText(badgeRect, Qt::AlignCenter, label);

      rowY += badgeH + 6;
      if (rowY + badgeH > band.bottom() - 8) {
        rowY = band.top() + 12;
      }
    }
  }

  if (!loopRegions_.empty()) {
    QFont regFont = p.font();
    regFont.setPixelSize(10);
    p.setFont(regFont);
    for (int i = 0; i < static_cast<int>(loopRegions_.size()); ++i) {
      const auto& r = loopRegions_[static_cast<std::size_t>(i)];
      const bool sel = (i == selectedLoopRegion_);
      const QColor tc = theme_.trackColour(static_cast<int>(r.track));
      for (std::size_t pIdx = 0; pIdx < r.passes.size(); ++pIdx) {
        const QRect rect = loopRegionRect(i, pIdx);
        if (!rect.isValid()) continue;
        QColor fill = tc;
        fill.setAlpha(pIdx == 0 ? (sel ? 110 : 75) : (sel ? 60 : 38));
        p.fillRect(rect, fill);
        p.fillRect(QRect(rect.left(), rect.top(), std::min(3, rect.width()), rect.height()), tc);
        p.setPen(QPen(sel ? theme_.textPrimary : tc, pIdx == 0 && sel ? 1.5 : 1.0,
                      pIdx == 0 ? Qt::SolidLine : Qt::DashLine));
        p.drawRect(rect);

        if (pIdx == 0) {
          const QString badge =
              r.uncounted
                  ? QStringLiteral("T%1 %2")
                        .arg(r.track + 1)
                        .arg(QString::fromStdString(akseq::loc::tr("arrangement.region.loopBadge")))
                  : QStringLiteral("T%1 x%2").arg(r.track + 1).arg(r.count);
          p.setPen(theme_.textPrimary);
          p.drawText(rect.adjusted(5, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, badge);
        }
      }
      if (draggingLoop_ && dragMoved_ && dragLoopIndex_ == i && !r.passes.empty()) {
        const int gx = xForTick(dragLoopWantStartTick_);
        const QRect pass0 = loopRegionRect(i, 0);
        const QRect ghost(gx, pass0.top(), pass0.width(), pass0.height());
        p.setPen(QPen(theme_.accentHover, 1.5, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawRect(ghost);
      }
    }
  }

  p.restore();
}

// -------------------------------------------------------------------------------------------------
// RackTabBar — tabs with each effect's distinctive colour (Main + per-effect tabs).
// -------------------------------------------------------------------------------------------------
class RackTabBar : public QTabBar {
 public:
  explicit RackTabBar(QWidget* parent = nullptr) : QTabBar(parent) {
    setMouseTracking(true);
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }

  void setKinds(const std::vector<EffectKind>& kinds) {
    kinds_ = kinds;
    update();
  }

  [[nodiscard]] QSize tabSizeHint(int index) const override {
    QFont tabFont = font();
    tabFont.setPixelSize(8);
    tabFont.setBold(true);
    QFontMetrics fm(tabFont);
    const int textW = fm.horizontalAdvance(tabText(index));
    return QSize(textW + 18, 20);
  }

  [[nodiscard]] QSize minimumTabSizeHint(int index) const override {
    return tabSizeHint(index);
  }

 protected:
  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    QFont tabFont = font();
    tabFont.setPixelSize(8);
    tabFont.setBold(true);
    p.setFont(tabFont);

    const int cur = currentIndex();
    const QPoint mousePos = mapFromGlobal(QCursor::pos());

    for (int i = 0; i < count(); ++i) {
      const QRect r = tabRect(i);
      if (!r.isValid() || r.isEmpty()) continue;

      const bool selected = (i == cur);
      const bool hovered = r.contains(mousePos) && !selected;

      QColor col;
      if (i == 0) {
        col = theme_.accent;
      } else if (i == 1) {
        col = theme_.accentHover;
      } else if (i == 2) {
        col = theme_.effectVibrato;
      } else if (i - 3 < static_cast<int>(kinds_.size())) {
        col = theme_.effectColour(kinds_[i - 3], Theme::EffectSegmentType::Set);
      } else {
        col = theme_.effectUnknown;
      }

      const QRect fillRect = r.adjusted(1, 2, -1, -2);
      if (selected) {
        p.setPen(QPen(col, 1.2));
        QColor bg = col;
        bg.setAlpha(55);
        p.setBrush(bg);
        p.drawRoundedRect(fillRect, 4.5, 4.5);

        // Top accent indicator bar in the effect color
        p.fillRect(QRect(fillRect.left() + 2, fillRect.top(), fillRect.width() - 4, 2), col);

        p.setPen(theme_.textPrimary);
        p.drawText(fillRect, Qt::AlignCenter, tabText(i));
      } else {
        p.setPen(hovered ? theme_.borderStrong : theme_.border);
        p.setBrush(hovered ? theme_.controlBgHover : theme_.windowBg);
        p.drawRoundedRect(fillRect, 4.0, 4.0);

        // Top accent indicator bar in the effect color
        p.fillRect(QRect(fillRect.left() + 3, fillRect.top(), fillRect.width() - 6, 2), col);

        // Label in the effect color
        p.setPen(hovered ? theme_.textPrimary : col);
        p.drawText(fillRect.adjusted(0, 1, 0, 0), Qt::AlignCenter, tabText(i));
      }
    }
  }

 public:
  using ContextMenuCallback = std::function<void(int, const QPoint&)>;
  void setContextMenuCallback(ContextMenuCallback cb) {
    contextMenuCallback_ = std::move(cb);
  }

 protected:
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::RightButton) {
      const int idx = tabAt(event->position().toPoint());
      if (idx >= 3 && contextMenuCallback_) {
        contextMenuCallback_(idx, event->globalPosition().toPoint());
        return;
      }
    }
    QTabBar::mousePressEvent(event);
  }

 private:
  Theme theme_ = Theme::dark();
  std::vector<EffectKind> kinds_;
  ContextMenuCallback contextMenuCallback_;
};

// -------------------------------------------------------------------------------------------------
// AddEffectDialog — popup modal offering effects supported by the active driver
// -------------------------------------------------------------------------------------------------
class AddEffectDialog : public QDialog {
 public:
  AddEffectDialog(const Theme& theme, akseq::edit::EffectNameFamily family,
                  const std::vector<EffectKind>& existingKinds, QWidget* parent = nullptr,
                  bool supportsSlur = true, const QString& driverId = QStringLiteral("ff7"))
      : QDialog(parent), theme_(theme) {
    setWindowTitle(QString::fromStdString(akseq::loc::tr("effect.add.dialog.title")));
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setModal(true);
    setFixedSize(360, 400);
    setStyleSheet(theme_.dialogStyleSheet());

    auto* col = new QVBoxLayout(this);
    col->setContentsMargins(18, 16, 18, 18);
    col->setSpacing(10);

    auto* topRow = new QHBoxLayout();
    topRow->setContentsMargins(0, 0, 0, 0);
    auto* title = new QLabel(QString::fromStdString(akseq::loc::tr("effect.add.dialog.title")), this);
    title->setObjectName(QStringLiteral("dialogHeaderTitle"));
    topRow->addWidget(title);
    topRow->addStretch(1);
    auto* closeBtn = makeModalCloseButton(this);
    topRow->addWidget(closeBtn);
    col->addLayout(topRow);

    auto* prompt = new QLabel(QString::fromStdString(akseq::loc::tr("effect.add.dialog.prompt")), this);
    prompt->setObjectName(QStringLiteral("dialogNote"));
    col->addWidget(prompt);

    listWidget_ = new QListWidget(this);
    // THE SHARED SHEET ALREADY OWNS THIS LIST. This widget used to carry its own QSS, and the fill it chose
    // was `paneBg` #13161d - the near-black that filled 47% of the Add Effect modal in the before
    // screenshots (the user's "black boxes ... remove the black colour"). The dialog's
    // `Theme::dialogStyleSheet()` now styles every QListWidget in a modal as a `panelAltBg` card with a
    // controlBg selection, so a second copy of those rules here would only be a place for the two to drift
    // apart. Removed rather than recoloured, which also keeps this file free of colour decisions.

    std::vector<EffectKind> candidates;
    if (driverId == QStringLiteral("n64")) {
      candidates.push_back(EffectKind::Volume);
      candidates.push_back(EffectKind::Pan);
      candidates.push_back(EffectKind::PitchWheel);
      candidates.push_back(EffectKind::ReverbDepth);
      candidates.push_back(EffectKind::VibratoDepth);
      candidates.push_back(EffectKind::Legato);
    } else {
      candidates.push_back(EffectKind::Volume);
      candidates.push_back(EffectKind::Pan);
      candidates.push_back(EffectKind::PitchWheel);
      candidates.push_back(EffectKind::ReverbDepth);
      candidates.push_back(EffectKind::VibratoDepth);
      candidates.push_back(EffectKind::TremoloDepth);
      if (family == akseq::edit::EffectNameFamily::PlayStation &&
          (driverId == QStringLiteral("ff7") || driverId == QStringLiteral("ff8") ||
           driverId == QStringLiteral("ff9"))) {
        candidates.push_back(EffectKind::Crossfade);
      }
      if (family == akseq::edit::EffectNameFamily::PlayStation &&
          (driverId == QStringLiteral("ff7") || driverId == QStringLiteral("ff8") ||
           driverId == QStringLiteral("ff9") || driverId == QStringLiteral("it"))) {
        candidates.push_back(EffectKind::SampleOffset);
      }
      if (family == akseq::edit::EffectNameFamily::PlayStation &&
          driverId == QStringLiteral("ff7")) {
        candidates.push_back(EffectKind::Sustaining);
      }
      if (family == akseq::edit::EffectNameFamily::SuperFamicom) {
        candidates.push_back(EffectKind::PitchMod);
      }
      // THE LIST IS WHAT CAN ACTUALLY BE INSERTED (2026-11-06 note-tools audit). `effectInsertEvents` returns
      // no events for the ADSR envelope (eight independent absolute fields - there is no "switch the envelope
      // on" command) and for the sustain pedal (the model's 0xFB event is not an AKAO VERSION_1_0 byte, so
      // writing one into this document would desync the stream). Offering them here is how a user reached
      // "I created a tab and the effect was not applied"; they are not offered, and their tabs still appear
      // when the song itself carries their commands.
      candidates.push_back(EffectKind::Noise);
      if (supportsSlur) {
        candidates.push_back(EffectKind::Slur);
      }
      candidates.push_back(EffectKind::Legato);
    }

    for (EffectKind cand : candidates) {
      bool already = false;
      for (EffectKind ek : existingKinds) {
        if (ek == cand) { already = true; break; }
      }
      if (already) continue;

      const QString name = effectDisplayName(cand, family);
      auto* item = new QListWidgetItem(name, listWidget_);
      item->setData(Qt::UserRole, static_cast<int>(cand));
    }
    col->addWidget(listWidget_, 1);

    auto* btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto* cancelBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("dialog.cancel")), this);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    btnRow->addWidget(cancelBtn);

    auto* addBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("effect.add.dialog.confirm")), this);
    addBtn->setObjectName(QStringLiteral("primaryButton"));
    connect(addBtn, &QPushButton::clicked, this, [this]() {
      auto* item = listWidget_->currentItem();
      if (item != nullptr) {
        chosenKind_ = static_cast<EffectKind>(item->data(Qt::UserRole).toInt());
        accept();
      }
    });
    btnRow->addWidget(addBtn);
    col->addLayout(btnRow);

    connect(listWidget_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
      if (item != nullptr) {
        chosenKind_ = static_cast<EffectKind>(item->data(Qt::UserRole).toInt());
        accept();
      }
    });
    if (listWidget_->count() > 0) listWidget_->setCurrentRow(0);
  }

  [[nodiscard]] EffectKind chosenKind() const noexcept { return chosenKind_; }

 protected:
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && event->position().y() < 36 &&
        windowHandle() != nullptr) {
      windowHandle()->startSystemMove();
      event->accept();
      return;
    }
    QDialog::mousePressEvent(event);
  }

 private:
  Theme theme_;
  QListWidget* listWidget_ = nullptr;
  EffectKind chosenKind_ = EffectKind::Volume;
};

// -------------------------------------------------------------------------------------------------
// ConfirmDeleteDialog — confirmation modal when removing an effect from a track
// -------------------------------------------------------------------------------------------------
class ConfirmDeleteDialog : public QDialog {
 public:
  ConfirmDeleteDialog(const Theme& theme, const QString& effectName, int trackNum, QWidget* parent = nullptr)
      : QDialog(parent), theme_(theme) {
    setWindowTitle(QString::fromStdString(akseq::loc::tr("effect.delete.confirm.title")));
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setModal(true);
    setFixedSize(380, 160);
    setStyleSheet(theme_.dialogStyleSheet());

    auto* col = new QVBoxLayout(this);
    col->setContentsMargins(18, 16, 18, 18);
    col->setSpacing(12);

    auto* topRow = new QHBoxLayout();
    auto* title = new QLabel(QString::fromStdString(akseq::loc::tr("effect.delete.confirm.title")), this);
    title->setObjectName(QStringLiteral("dialogHeaderTitle"));
    topRow->addWidget(title);
    topRow->addStretch(1);
    auto* closeBtn = makeModalCloseButton(this);
    topRow->addWidget(closeBtn);
    col->addLayout(topRow);

    const QString promptText = QString::fromStdString(akseq::loc::tr(
        "effect.delete.confirm.prompt",
        {{"effect", effectName.toStdString()}, {"track", std::to_string(trackNum)}}));
    auto* prompt = new QLabel(promptText, this);
    prompt->setWordWrap(true);
    col->addWidget(prompt);
    col->addStretch(1);

    auto* btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto* cancelBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("dialog.cancel")), this);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    btnRow->addWidget(cancelBtn);

    auto* deleteBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("effect.delete.confirm.action")), this);
    deleteBtn->setStyleSheet(QStringLiteral(
        "QPushButton { background: %1; color: %2; border: 1px solid %1; font-weight: bold; }")
        .arg(theme_.danger.name(), theme_.textOnAccent.name()));
    connect(deleteBtn, &QPushButton::clicked, this, &QDialog::accept);
    btnRow->addWidget(deleteBtn);
    col->addLayout(btnRow);
  }

 protected:
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && event->position().y() < 36 &&
        windowHandle() != nullptr) {
      windowHandle()->startSystemMove();
      event->accept();
      return;
    }
    QDialog::mousePressEvent(event);
  }

 private:
  Theme theme_;
};

// -------------------------------------------------------------------------------------------------
// EffectRackView
// -------------------------------------------------------------------------------------------------

EffectRackView::EffectRackView(QWidget* parent) : QWidget(parent) {
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);

  headerBar_ = new QWidget(this);
  headerBar_->setFixedHeight(24);
  headerBar_->setObjectName(QStringLiteral("effectRackHeader"));
  auto* headerLayout = new QHBoxLayout(headerBar_);
  headerLayout->setContentsMargins(8, 1, 8, 1);
  headerLayout->setSpacing(8);

  auto* titleLabel = new QLabel(QString::fromStdString(akseq::loc::tr("effect.rack.automation")), headerBar_);
  titleLabel->setFont(theme_.uiFont(-3, true));
  titleLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.textDim.name()));
  headerLayout->addWidget(titleLabel);
  // Kept for `retranslate()`: the bar's caption is a caption, and a caption that only resolves in the
  // constructor would stay in the launch language after F2.
  automationLabel_ = titleLabel;
  headerLayout->addStretch(1);

  snapToNoteBtn_ = new QToolButton(headerBar_);
  snapToNoteBtn_->setCheckable(true);
  snapToNoteBtn_->setChecked(snapToNote_);
  snapToNoteBtn_->setText(QString::fromStdString(akseq::loc::tr("effect.snap.notes")));
  snapToNoteBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("effect.snap.notes.hint")));
  snapToNoteBtn_->setFont(theme_.uiFont(-3));
  snapToNoteBtn_->setStyleSheet(QStringLiteral(
      "QToolButton { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 1px 6px; font-weight: bold; }"
      "QToolButton:checked { background: %4; color: %5; border: 1px solid %4; }")
      .arg(theme_.controlBg.name(), theme_.textPrimary.name(), theme_.border.name(), theme_.accent.name(),
           theme_.textOnAccent.name()));
  connect(snapToNoteBtn_, &QToolButton::toggled, this, [this](bool on) {
    setSnapToNote(on);
  });
  headerLayout->addWidget(snapToNoteBtn_);

  snapGridCombo_ = new QComboBox(headerBar_);
  snapGridCombo_->setFont(theme_.uiFont(-3));
  // The grid captions are catalog strings: the level names are musical notation (1/16, Bar) and must read the
  // same in both languages, but the surrounding words are prose.
  snapGridCombo_->addItem(QString::fromStdString(akseq::loc::tr("rack.grid.off")), 0);
  snapGridCombo_->addItem(QString::fromStdString(akseq::loc::tr("rack.grid.sixteenth")), 12);
  snapGridCombo_->addItem(QString::fromStdString(akseq::loc::tr("rack.grid.eighth")), 24);
  snapGridCombo_->addItem(QString::fromStdString(akseq::loc::tr("rack.grid.quarter")), 48);
  snapGridCombo_->addItem(QString::fromStdString(akseq::loc::tr("rack.grid.bar")), 192);
  connect(snapGridCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() {
    const int gridTicks = snapGridCombo_->currentData().toInt();
    setGridSnapTicks(gridTicks);
  });
  headerLayout->addWidget(snapGridCombo_);

  // THE MARKERS PAGE'S LOOP POLICIES (docs/175 WP-H). The user's requirement: the sequencer must SHOW every
  // loop point but IGNORE them for playback by default -- play straight through the entire song -- with the
  // loop control exposed as a Markers-tab setting that simulates the game's own loop management. This is
  // that setting: a real checkbox in the header strip, visible only while the Markers page is selected (the
  // header strip is shared by every page, so an always-visible control would sit above the tempo/effect
  // pages too). The shell owns the Player value: `setFollowSongLoops` mirrors it and `followSongLoopsChanged`
  // reports the user's toggle.
  followLoopsCheck_ =
      new QCheckBox(QString::fromStdString(akseq::loc::tr("effect.markers.followLoops")), headerBar_);
  followLoopsCheck_->setFont(theme_.uiFont(-3));
  followLoopsCheck_->setToolTip(
      QString::fromStdString(akseq::loc::tr("effect.markers.followLoops.hint")));
  followLoopsCheck_->setChecked(followSongLoops_);
  connect(followLoopsCheck_, &QCheckBox::toggled, this, [this](bool on) {
    followSongLoops_ = on;
    emit followSongLoopsChanged(on);
  });
  followLoopsCheck_->setVisible(false);
  headerLayout->addWidget(followLoopsCheck_);
  layout->addWidget(headerBar_, 0);

  auto* centerRow = new QWidget(this);
  auto* centerLayout = new QHBoxLayout(centerRow);
  centerLayout->setContentsMargins(0, 0, 0, 0);
  centerLayout->setSpacing(0);

  stack_ = new QStackedWidget(centerRow);
  centerLayout->addWidget(stack_, 1);

  vScrollBar_ = new QScrollBar(Qt::Vertical, centerRow);
  vScrollBar_->setSingleStep(20);
  centerLayout->addWidget(vScrollBar_, 0);

  connect(vScrollBar_, &QScrollBar::valueChanged, this, [this](int val) {
    for (LaneCanvas* page : pages_) {
      if (page != nullptr) page->setScrollY(val);
    }
  });

  layout->addWidget(centerRow, 1);

  tabs_ = new RackTabBar(this);
  tabs_->setExpanding(false);
  tabs_->setDrawBase(false);
  tabs_->setUsesScrollButtons(true);

  auto* rackTabs = static_cast<RackTabBar*>(tabs_);
  rackTabs->setContextMenuCallback([this](int tabIdx, const QPoint& /*globalPos*/) {
    confirmDeleteEffectTab(tabIdx);
  });

  // Bottom row contains the tab strip, the '+' add-tab button, and the zoom widget.
  auto* bottomRow = new QWidget(this);
  auto* bottomLayout = new QHBoxLayout(bottomRow);
  bottomLayout->setContentsMargins(4, 1, 4, 1);
  bottomLayout->setSpacing(4);
  tabs_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  bottomLayout->addWidget(tabs_, 0);

  addTabBtn_ = new QToolButton(bottomRow);
  addTabBtn_->setText(QStringLiteral("+"));
  addTabBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("effect.add.tab.hint")));
  addTabBtn_->setFixedSize(20, 20);
  addTabBtn_->setFont(theme_.uiFont(-1, true));
  addTabBtn_->setStyleSheet(QStringLiteral(
      "QToolButton { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; font-weight: bold; padding: 0px; }"
      "QToolButton:hover { background: %4; color: %5; border-color: %4; }")
      .arg(theme_.controlBg.name(), theme_.textPrimary.name(), theme_.border.name(), theme_.accent.name(),
           theme_.textOnAccent.name()));
  connect(addTabBtn_, &QToolButton::clicked, this, &EffectRackView::openAddEffectDialog);
  bottomLayout->addWidget(addTabBtn_, 0);
  bottomLayout->addStretch(1);

  vZoomWidget_ = new CakewalkZoomWidget(Qt::Vertical, bottomRow);
  vZoomWidget_->setTheme(theme_);
  vZoomWidget_->setZoomRange(0.5, 3.0);
  vZoomWidget_->setZoomQuery([this]() { return verticalZoom_; });
  vZoomWidget_->setZoomStep([this](bool zoomIn) {
    setVerticalZoom(zoomIn ? verticalZoom_ * 1.25 : verticalZoom_ / 1.25);
  });
  vZoomWidget_->setZoomContinuous([this](double z) {
    setVerticalZoom(z);
  });
  bottomLayout->addWidget(vZoomWidget_, 0, Qt::AlignRight | Qt::AlignBottom);

  layout->addWidget(bottomRow, 0);

  // Horizontal timeline scrollbar + zoom widget at the very bottom (serving Piano Roll + Effect Rack).
  hScrollRow_ = new QWidget(this);
  hScrollRow_->setFixedHeight(metrics::kScrollBarThickness);
  auto* hScrollRowLayout = new QHBoxLayout(hScrollRow_);
  hScrollRowLayout->setContentsMargins(0, 0, 0, 0);
  hScrollRowLayout->setSpacing(0);

  hScrollBar_ = new QScrollBar(Qt::Horizontal, hScrollRow_);
  hScrollBar_->setObjectName(QStringLiteral("effectRackHScrollBar"));
  hScrollBar_->setFixedHeight(metrics::kScrollBarThickness);
  hScrollRowLayout->addWidget(hScrollBar_, 1);

  hZoomWidget_ = new CakewalkZoomWidget(Qt::Horizontal, hScrollRow_);
  hZoomWidget_->setObjectName(QStringLiteral("effectRackHZoom"));
  hZoomWidget_->setTheme(theme_);
  hZoomWidget_->setZoomRange(0.0001, 10.0);
  hZoomWidget_->setZoomQuery([this]() {
    if (linkedRoll_ == nullptr) return 0.1;
    const double ppt = linkedRoll_->axisPixelsPerTick();
    return ppt > 0.0 ? ppt : linkedRoll_->effectivePixelsPerTick();
  });
  hZoomWidget_->setZoomStep([this](bool zoomIn) {
    if (linkedRoll_ != nullptr) linkedRoll_->zoomBy(zoomIn ? 1.25 : 1.0 / 1.25);
  });
  hZoomWidget_->setZoomContinuous([this](double newPpt) {
    if (linkedRoll_ != nullptr) linkedRoll_->setScalePixelsPerTick(newPpt);
  });
  hScrollRowLayout->addWidget(hZoomWidget_, 0);
  layout->addWidget(hScrollRow_, 0);

  connect(hScrollBar_, &QScrollBar::valueChanged, this, [this](int val) {
    if (linkedRoll_ == nullptr || linkedRoll_->horizontalScrollBar() == nullptr) return;
    if (linkedRoll_->horizontalScrollBar()->value() != val) {
      linkedRoll_->horizontalScrollBar()->setValue(val);
    }
  });

  connect(tabs_, &QTabBar::currentChanged, this, [this](int index) {
    if (stack_ != nullptr) stack_->setCurrentIndex(index);
    // The loop-policy box belongs to the Markers page alone (docs/175 WP-H); the strip is shared.
    if (followLoopsCheck_ != nullptr) followLoopsCheck_->setVisible(index == 2);
    emit tabChanged(index);
  });

  rebuildTabs();
  ensureLinkedRoll();
}

void EffectRackView::retranslate() {
  // THE WIDGETS, NOT THE PAGES. Every page resolves its own strings in its paint code (catalog lookup at
  // paint time), and a language switch already repaints; what did NOT follow was this constructor-built
  // furniture: the AUTOMATION caption, the two snap controls, the + button's tooltip, the three built-in tab
  // names, and (since the follow-up round made effect names UI text) one tab per inserted effect.
  if (automationLabel_ != nullptr) {
    automationLabel_->setText(QString::fromStdString(akseq::loc::tr("effect.rack.automation")));
  }
  if (snapToNoteBtn_ != nullptr) {
    snapToNoteBtn_->setText(QString::fromStdString(akseq::loc::tr("effect.snap.notes")));
    snapToNoteBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("effect.snap.notes.hint")));
  }
  if (snapGridCombo_ != nullptr) {
    static const char* const kGridKeys[] = {"rack.grid.off", "rack.grid.sixteenth", "rack.grid.eighth",
                                            "rack.grid.quarter", "rack.grid.bar"};
    const int gridCount = static_cast<int>(sizeof(kGridKeys) / sizeof(kGridKeys[0]));
    const int count = std::min(snapGridCombo_->count(), gridCount);
    for (int i = 0; i < count; ++i) {
      snapGridCombo_->setItemText(i, QString::fromStdString(akseq::loc::tr(kGridKeys[i])));
    }
  }
  if (followLoopsCheck_ != nullptr) {
    followLoopsCheck_->setText(QString::fromStdString(akseq::loc::tr("effect.markers.followLoops")));
    followLoopsCheck_->setToolTip(
        QString::fromStdString(akseq::loc::tr("effect.markers.followLoops.hint")));
  }
  if (addTabBtn_ != nullptr) {
    addTabBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("effect.add.tab.hint")));
  }
  if (tabs_ != nullptr) {
    if (tabs_->count() > 0) tabs_->setTabText(0, QString::fromStdString(akseq::loc::tr("fx.tab.main")));
    if (tabs_->count() > 1) tabs_->setTabText(1, QString::fromStdString(akseq::loc::tr("rack.tempo")));
    if (tabs_->count() > 2) {
      tabs_->setTabText(2, QString::fromStdString(akseq::loc::tr("effect.markers.title")));
    }
    for (int i = 0; i < static_cast<int>(kinds_.size()); ++i) {
      const int tabIndex = 3 + i;
      if (tabIndex >= tabs_->count()) break;
      tabs_->setTabText(tabIndex, effectDisplayName(kinds_[static_cast<std::size_t>(i)], effectNameFamily_));
    }
  }
  update();
}

void EffectRackView::setTheme(const Theme& theme) {
  theme_ = theme;
  auto* rackTabs = static_cast<RackTabBar*>(tabs_);
  if (rackTabs != nullptr) {
    rackTabs->setTheme(theme_);
  }
  if (vZoomWidget_ != nullptr) {
    vZoomWidget_->setTheme(theme_);
  }
  if (hZoomWidget_ != nullptr) {
    hZoomWidget_->setTheme(theme_);
  }
  if (headerBar_ != nullptr) {
    // The bar is blank, so its only job is to read as the pane's own chrome: the theme's window tone with a
    // one-pixel bottom seam. Colours come from the Theme, never a literal here (product convention).
    headerBar_->setStyleSheet(
        QStringLiteral("QWidget#effectRackHeader { background: %1; border-bottom: 1px solid %2; }")
            .arg(theme_.windowBg.name(), theme_.border.name()));
  }
  applyTheme();
}

void EffectRackView::applyTheme() {
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setTheme(theme_);
  }
}

void EffectRackView::setSequence(const akseq::codec::akao::Sequence* seq) {
  seq_ = seq;
  if (seq_ == nullptr) {
    hubTrack_.reset();
    for (LaneCanvas* page : pages_) {
      if (page != nullptr) page->setHubTrackQuiet(nullptr);
    }
  }
  applySequence();
  // The Markers tab follows the DOCUMENT, so a load can change whether it is offered. Called here as well as
  // in rebuildTabs because a load does not necessarily rebuild the tab list (`setTabs` is a no-op when the
  // in-use set is unchanged), and a hidden tab left behind would be offered for a song that has no markers.
  applyMarkersTabVisibility();
}

void EffectRackView::setHubTrack(const akseq::hub::HubTrack* track) {
  hubTrack_ = track != nullptr
                  ? std::make_shared<const akseq::hub::HubTrack>(*track)
                  : std::shared_ptr<const akseq::hub::HubTrack>{};
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setHubTrack(hubTrack_);
  }
  // NO INSERT ON A HUB-DRIVEN SONG: its display model is synthesized from the hub and is never re-encoded, so an
  // inserted AKAO effect would draw a lane the audio does not play. The tabs still show what the hub states.
  if (addTabBtn_ != nullptr) addTabBtn_->setVisible(hubTrack_ == nullptr);
}

// THE MARKERS TAB EXISTS ONLY WHEN THERE IS A MARKER TO SHOW.
//
// The user's audit, 2026-10-25, on an N-SPC sound effect: "markers is showing but no markers in". The rack's
// three fixed pages (Main, Tempo, Markers) are kept as tab INDEXES so every index the shell and the
// self-tests already use stays valid; this hides the Markers one rather than removing it, which would shift
// every later effect tab's index.
//
// WHICH DOCUMENTS: an N-SPC document (`SourceDriver::NinSnes`) with an empty `Sequence::markers`. The N-SPC
// decoder writes the DRIVER'S PLAYLIST LOOP as the "Loop Start"/"Loop End" pair and nothing else, so a song
// that loops keeps its Markers tab and a song that does not (or a sound effect, which has no playlist loop)
// hides it. A Standard song's `$C8`/`$C9` are TIE and REST - they cannot become markers, which is why the
// user saw the tab offered with nothing in it before the loop markers landed. Every other driver keeps its
// Markers tab exactly as before (its markers may come from elsewhere, and its tab behaviour is not this
// round's subject).
void EffectRackView::applyMarkersTabVisibility() {
  if (tabs_ == nullptr || tabs_->count() <= 2) return;
  const bool ninSpc = seq_ != nullptr && seq_->driver == akseq::codec::akao::SourceDriver::NinSnes;
  const bool hasMarkers = seq_ != nullptr && !seq_->markers.empty();
  const bool show = !ninSpc || hasMarkers || !loopRegions_.empty();
  if (tabs_->isTabVisible(2) == show) return;
  tabs_->setTabVisible(2, show);
  // A tab that becomes hidden must not stay current: the user would be looking at a page whose tab is gone.
  if (!show && currentTab() == 2) selectTab(0);
}

void EffectRackView::applySequence() {
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setModel(seq_, track_);
  }
  update();
}

void EffectRackView::setTrack(int track) {
  if (track_ == track) return;
  track_ = track;
  // THE TABS FOLLOW THE TRACK. Which effects are inserted is a fact about the selected channel, so a tab
  // list that did not follow the selection would offer a tab for an effect this track does not use.
  rebuildTabs();
}

void EffectRackView::applyTrack() {
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setModel(seq_, track_);
  }
}

void EffectRackView::setVerticalZoom(double factor) {
  const double clamped = std::clamp(factor, 0.4, 4.0);
  if (clamped == verticalZoom_) return;
  verticalZoom_ = clamped;
  // EVERY page, including ones created later: `rebuildTabs` reads `verticalZoom_`, so a tab added after a
  // zoom opens at the zoom rather than at the default.
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setVerticalZoom(verticalZoom_);
  }
  if (vZoomWidget_ != nullptr) vZoomWidget_->update();
  updateScrollBars();
  update();
}

void EffectRackView::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  updateScrollBars();
}

void EffectRackView::ensureLinkedRoll() {
  PianoRollView* sibling =
      parentWidget() != nullptr
          ? parentWidget()->findChild<PianoRollView*>(QString(), Qt::FindDirectChildrenOnly)
          : nullptr;
  if (sibling == nullptr) return;
  if (linkedRoll_ != sibling) {
    linkedRoll_ = sibling;
    if (QScrollBar* src = linkedRoll_->horizontalScrollBar()) {
      connect(src, &QScrollBar::valueChanged, this, [this](int) { syncHorizontalScrollFromRoll(); });
      connect(src, &QScrollBar::rangeChanged, this, [this](int, int) { syncHorizontalScrollFromRoll(); });
    }
    connect(linkedRoll_, &PianoRollView::horizontalScrollMetricsChanged, this,
            [this]() { syncHorizontalScrollFromRoll(); });
    connect(linkedRoll_, &PianoRollView::scaleChanged, this, [this]() { syncHorizontalScrollFromRoll(); });
  }
  if (!isHidden()) {
    linkedRoll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  }
  syncHorizontalScrollFromRoll();
}

void EffectRackView::syncHorizontalScrollFromRoll() {
  if (linkedRoll_ == nullptr || hScrollBar_ == nullptr) return;
  if (QScrollBar* src = linkedRoll_->horizontalScrollBar()) {
    const QSignalBlocker block(hScrollBar_);
    hScrollBar_->setRange(src->minimum(), src->maximum());
    hScrollBar_->setPageStep(src->pageStep());
    hScrollBar_->setSingleStep(src->singleStep());
    hScrollBar_->setValue(src->value());
    hScrollBar_->setEnabled(src->maximum() > src->minimum());
  }
  if (hZoomWidget_ != nullptr) hZoomWidget_->update();
}

void EffectRackView::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  ensureLinkedRoll();
  if (linkedRoll_ != nullptr) {
    linkedRoll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    syncHorizontalScrollFromRoll();
  }
}

void EffectRackView::hideEvent(QHideEvent* event) {
  QWidget::hideEvent(event);
  // Restore the Piano Roll's own horizontal scrollbar only when the rack itself is explicitly hidden
  // (e.g. View > Effect lanes toggle), not when a parent page switch hides both together.
  if (isHidden() && linkedRoll_ != nullptr) {
    linkedRoll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
  }
}

void EffectRackView::changeEvent(QEvent* event) {
  QWidget::changeEvent(event);
  if (event != nullptr && event->type() == QEvent::ParentChange) {
    ensureLinkedRoll();
  }
}

void EffectRackView::updateScrollBars() {
  if (vScrollBar_ == nullptr || stack_ == nullptr) return;
  int maxContentH = 0;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) maxContentH = std::max(maxContentH, page->totalContentHeight());
  }
  const int viewH = stack_->height();
  const int range = std::max(0, maxContentH - viewH);
  vScrollBar_->setRange(0, range);
  vScrollBar_->setPageStep(viewH > 0 ? viewH : 100);
}

void EffectRackView::setSnapGrid(const akseq::ui::SnapGrid& grid, int ticksPerBeat, int beatsPerMeasure,
                                 double bpm) {
  const int nextTpb = std::max(1, ticksPerBeat);
  const int nextBeats = std::max(1, beatsPerMeasure);
  const double nextBpm = bpm > 0.0 ? bpm : 120.0;
  if (snapGrid_ == grid && snapTicksPerBeat_ == nextTpb &&
      snapBeatsPerMeasure_ == nextBeats && std::abs(snapBpm_ - nextBpm) < 1e-6) {
    return;
  }
  snapGrid_ = grid;
  snapTicksPerBeat_ = nextTpb;
  snapBeatsPerMeasure_ = nextBeats;
  snapBpm_ = nextBpm;
  if (!grid.enabled && snapGuideTick_ != -1) {
    snapGuideTick_ = -1;
    emit snapGuideChanged(-1);
  }
  // EVERY PAGE IS TOLD, so switching tabs never leaves a stale line on the page that is drawn next.
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setSnapGuide(snapGrid_.enabled, snapGuideTick_);
  }
}

std::int32_t EffectRackView::tickForX(int x) const {
  const double ppt = pixelsPerTick_ > 0.0 ? pixelsPerTick_ : 1.0;
  const double tick = static_cast<double>(x + scrollX_ - originX_) / ppt;
  return static_cast<std::int32_t>(std::max(0.0, tick));
}

void EffectRackView::updateSnapGuide(int x) {
  auto clearGuide = [this]() {
    if (snapGuideTick_ != -1) {
      snapGuideTick_ = -1;
      for (LaneCanvas* page : pages_) {
        if (page != nullptr) page->setSnapGuide(false, -1);
      }
      emit snapGuideChanged(-1);
    }
  };
  const int drawLeft = std::max(originX_, originX_ - scrollX_);
  if (!snapGrid_.enabled || x < drawLeft) {
    clearGuide();
    return;
  }
  const std::int32_t raw = tickForX(x);
  const int step = snapGrid_.stepTicks(snapTicksPerBeat_, snapBeatsPerMeasure_, snapBpm_, pixelsPerTick_);
  const std::int32_t snapped = step > 1 ? (raw / step) * step : raw;
  if (snapped == snapGuideTick_) return;
  snapGuideTick_ = snapped;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setSnapGuide(true, snapGuideTick_);
  }
  emit snapGuideChanged(snapGuideTick_);
}

void EffectRackView::setSyncedSnapGuide(std::int32_t tick) {
  const std::int32_t next = (snapGrid_.enabled && tick >= 0) ? tick : -1;
  if (next == snapGuideTick_) return;
  snapGuideTick_ = next;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setSnapGuide(next >= 0, next);
  }
}

std::int32_t EffectRackView::snapGuideForCheck(int x) {
  updateSnapGuide(x);
  return snapGuideTick_;
}

// THE PAGES OWN THE POINTER (they carry the node gestures), so the rack listens to them rather than fighting them
// for the events: a move is translated into the rack's own coordinates and used for the guide, then passed on
// untouched so every existing gesture behaves exactly as it did.
bool EffectRackView::eventFilter(QObject* watched, QEvent* event) {
  if (event->type() == QEvent::MouseMove) {
    auto* widget = qobject_cast<QWidget*>(watched);
    if (widget != nullptr) {
      auto* me = static_cast<QMouseEvent*>(event);
      const QPoint inRack = widget->mapTo(this, me->position().toPoint());
      updateSnapGuide(inRack.x());
    }
  } else if (event->type() == QEvent::Leave) {
    if (snapGuideTick_ != -1) {
      snapGuideTick_ = -1;
      for (LaneCanvas* page : pages_) {
        if (page != nullptr) page->setSnapGuide(false, -1);
      }
      emit snapGuideChanged(-1);
    }
  }
  return QWidget::eventFilter(watched, event);
}

void EffectRackView::setTimeline(int originX, double pixelsPerTick, int scrollX) {
  originX_ = originX;
  pixelsPerTick_ = pixelsPerTick;
  scrollX_ = scrollX;
  applyTimeline();
  if (hZoomWidget_ != nullptr) hZoomWidget_->update();
}

void EffectRackView::applyTimeline() {
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setTimeline(originX_, pixelsPerTick_, scrollX_);
  }
}

void EffectRackView::setTabs(const std::vector<EffectKind>& kinds) {
  std::vector<EffectKind> filtered;
  filtered.reserve(kinds.size());
  for (const EffectKind kind : kinds) {
    if (!supportsSlur_ && kind == EffectKind::Slur) continue;
    filtered.push_back(kind);
  }
  // A MODEL EDIT CALLS THIS THROUGH `refreshEffectRack` EVERY TIME, with the same list when the set of
  // in-use effects did not change. Rebuilding the pages then would destroy the page whose node is selected
  // while the shell is inside that page's own edit, so a move would always jump the selection back to the
  // first node. An unchanged list is a no-op; `setSequence` is what replays the model into the pages.
  if (filtered == kinds_) return;
  kinds_ = std::move(filtered);
  rebuildTabs();
}

void EffectRackView::setProgramLabels(const QStringList& labels) {
  programLabels_ = labels;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setProgramLabels(programLabels_);
  }
}

void EffectRackView::setNodeEditHandler(RackNodeEditHandler handler) {
  editHandler_ = std::move(handler);
  // EVERY page gets it, including the ones a later rebuild creates (rebuildTabs re-pushes it), so a tab opened
  // after the shell installed the handler is editable without any extra wiring.
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setNodeEditHandler(editHandler_);
  }
}

void EffectRackView::setVelocityEditHandler(VelocityEditHandler handler) {
  velocityEditHandler_ = std::move(handler);
  applyNoteVelocities();
}

void EffectRackView::setNoteVelocities(const akseq::edit::NoteVelocities* velocities) {
  velocities_ = velocities;
  applyNoteVelocities();
}

void EffectRackView::applyNoteVelocities() {
  // EVERY page, including the ones a later `rebuildTabs` creates (it calls this at the end), so a tab opened
  // after an IT import draws its Velocity bars without any further wiring.
  for (LaneCanvas* page : pages_) {
    if (page == nullptr) continue;
    page->setVelocityEditHandler(velocityEditHandler_);
    page->setNoteVelocities(velocities_);
  }
  update();
}

QString EffectRackView::velocityPageReport(int index) const {
  LaneCanvas* page = pageAt(index);
  if (page == nullptr) return QString();
  const int count = page->velocityPointCount();
  const int selected = page->selectedVelocityValue();
  return QStringLiteral("points=%1 selected=%2 value=%3")
      .arg(count)
      .arg(selected >= 0 ? QString::number(selected) : QStringLiteral("none"))
      .arg(selected);
}

bool EffectRackView::selectFirstVelocityPointForCheck(int index) {
  LaneCanvas* page = pageAt(index);
  return page != nullptr && page->selectFirstVelocityPoint();
}

bool EffectRackView::setSelectedVelocityForCheck(int index, int velocity) {
  LaneCanvas* page = pageAt(index);
  return page != nullptr && page->setSelectedVelocity(velocity);
}

int EffectRackView::mainRowCount() const { return pages_.empty() ? 0 : pages_.front()->mainRowCountForCheck(); }

QString EffectRackView::mainRowsReport() const {
  return pages_.empty() ? QString() : pages_.front()->mainRowsReport();
}

bool EffectRackView::moveSelectedNodeForCheck(std::int32_t tick) {
  LaneCanvas* page = pageAt(currentTab());
  return page != nullptr && page->moveSelectedNode(tick);
}

void EffectRackView::noteMovedEvent(std::uint32_t fromOffset, std::uint32_t toOffset) {
  // BROADCAST, not routed: the shell knows the rack, not which page remembers the selection (the move
  // happens on the current tab's page, and only that page has `rememberSelection_` set — the rest ignore
  // a hint whose `from` is not their remembered offset).
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setMovedEventHint(fromOffset, toOffset);
  }
}

void LaneCanvas::setTool(PianoRollTool tool) {
  if (currentTool_ == tool) return;
  currentTool_ = tool;
  updateCursor();
  update();
  if (rackView_ != nullptr && rackView_->currentTool() != tool) {
    rackView_->setTool(tool);
  }
}

bool EffectRackView::deleteSelectedNodeForCheck() {
  return deleteSelectedNodes();
}

bool EffectRackView::deleteSelectedNodes() {
  LaneCanvas* page = pageAt(currentTab());
  return page != nullptr && page->deleteSelectedNode();
}

bool EffectRackView::hasSelectedNodes() const {
  const LaneCanvas* page = pageAt(currentTab());
  return page != nullptr && page->hasSelection();
}

std::size_t EffectRackView::selectedNodeCount() const {
  const LaneCanvas* page = pageAt(currentTab());
  return page != nullptr ? page->selectedNodeCount() : 0;
}

bool EffectRackView::hasFocusOrChildFocus() const {
  if (hasFocus()) return true;
  for (const LaneCanvas* page : pages_) {
    if (page != nullptr && page->hasFocus()) return true;
  }
  return false;
}

void EffectRackView::setTool(PianoRollTool tool) {
  if (currentTool_ == tool) return;
  currentTool_ = tool;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setTool(tool);
  }
  emit toolChanged(tool);
}

PianoRollTool EffectRackView::currentTool() const noexcept {
  return currentTool_;
}

bool EffectRackView::selectMarqueeForCheck(int tabIndex, const QRect& box) {
  LaneCanvas* page = pageAt(tabIndex);
  return page != nullptr && page->selectMarqueeForCheck(box);
}

bool EffectRackView::selectMarqueeForCheck(const QRect& box) {
  return selectMarqueeForCheck(currentTab(), box);
}

bool EffectRackView::setSelectedFieldForCheck(const char* fieldId, int value) {
  LaneCanvas* page = pageAt(currentTab());
  return page != nullptr && fieldId != nullptr && page->setSelectedField(fieldId, value);
}

QString EffectRackView::selectedNodeEditorReport(int index) const {
  if (index < 0 || index >= static_cast<int>(pages_.size()) || pages_[static_cast<std::size_t>(index)] == nullptr) {
    return QString();
  }
  return pages_[static_cast<std::size_t>(index)]->editorReport();
}

bool EffectRackView::selectFirstSwitchPointForCheck(int index) {
  LaneCanvas* page = pageAt(index);
  return page != nullptr && page->selectFirstSwitchPointForCheck();
}

QString EffectRackView::switchPointReportForCheck(int index) const {
  if (index < 0 || index >= static_cast<int>(pages_.size()) || pages_[static_cast<std::size_t>(index)] == nullptr) {
    return QString();
  }
  return pages_[static_cast<std::size_t>(index)]->switchPointReport();
}

bool EffectRackView::selectFirstCrossfadeNodeForCheck(int index) {
  LaneCanvas* page = pageAt(index);
  return page != nullptr && page->selectFirstCrossfadeNodeForCheck();
}

QString EffectRackView::switchInfoReportForCheck(int index) const {
  if (index < 0 || index >= static_cast<int>(pages_.size()) || pages_[static_cast<std::size_t>(index)] == nullptr) {
    return QString();
  }
  return pages_[static_cast<std::size_t>(index)]->switchInfoReport();
}

bool EffectRackView::selectFirstAdsrNodeForCheck(int index) {
  LaneCanvas* page = pageAt(index);
  return page != nullptr && page->selectFirstAdsrNodeForCheck();
}

bool EffectRackView::selectFirstRampNodeForCheck(int index) {
  LaneCanvas* page = pageAt(index);
  return page != nullptr && page->selectFirstRampNodeForCheck();
}

bool EffectRackView::selectFirstFormNodeForCheck(int index) {
  LaneCanvas* page = pageAt(index);
  return page != nullptr && page->selectFirstFormNodeForCheck();
}

QString EffectRackView::formPickerReportForCheck(int index) const {
  if (index < 0 || index >= static_cast<int>(pages_.size()) || pages_[static_cast<std::size_t>(index)] == nullptr) {
    return QString();
  }
  return pages_[static_cast<std::size_t>(index)]->formPickerReport();
}

bool EffectRackView::writeFormPickerDialogShotForCheck(const QString& path, int currentForm) const {
  return akseq::ui::writeLfoPickerDialogShotForCheck(theme_, currentForm, path);
}

bool EffectRackView::writeFormGridForCheck(const QString& path) const {
  // The modal lists rendered shapes; this writes the SAME paint code's grid to a PNG so the round can LOOK at
  // what the picker shows without driving a mouse. Only called when a check asks for it.
  const QImage image = renderLfoFormGridForCheck(theme_, QSize(92, 58), 4);
  return !image.isNull() && image.save(path, "PNG");
}

void EffectRackView::setLevelTarget(akseq::edit::LevelTargetFamily family,
                                    const QString& driverLabel) {
  if (levelTargetFamily_ == family && levelTargetDriver_ == driverLabel) return;
  levelTargetFamily_ = family;
  levelTargetDriver_ = driverLabel;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setLevelTarget(family, driverLabel);
  }
  update();
}

void EffectRackView::setDriverTempoRange(double minBpm, double maxBpm) {
  if (driverTempoMin_ == minBpm && driverTempoMax_ == maxBpm) return;
  driverTempoMin_ = minBpm;
  driverTempoMax_ = maxBpm;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setDriverTempoRange(minBpm, maxBpm);
  }
  update();
}

QString EffectRackView::pageLevelNodeReport(int index) const {
  if (index < 0 || index >= static_cast<int>(pages_.size()) || pages_[index] == nullptr) return QString();
  return pages_[index]->levelNodeReport();
}

QString EffectRackView::pageEffectNodeReport(int index) const {
  if (index < 0 || index >= static_cast<int>(pages_.size()) || pages_[index] == nullptr) return QString();
  return pages_[index]->effectNodeReport();
}

void EffectRackView::setEffectNameFamily(akseq::edit::EffectNameFamily family) {
  if (effectNameFamily_ == family) return;
  effectNameFamily_ = family;
  // The tab strip AND the pages carry the name, so they change together: a tab reading "Reverb" over a page
  // headed "Echo" is exactly the split this function exists to prevent. `rebuildTabs` recreates both from
  // the stored family and keeps the current page.
  rebuildTabs();
}

void EffectRackView::setSnesSlideIsV4(bool v4) {
  if (snesSlideIsV4_ == v4) return;
  snesSlideIsV4_ = v4;
  // Pages already on screen take it live; pages built later read the member in rebuildTabs.
  for (LaneCanvas* page : pages_) page->setSnesSlideIsV4(v4);
}

void EffectRackView::setSupportsSlur(bool supportsSlur) {
  if (supportsSlur_ == supportsSlur) return;
  supportsSlur_ = supportsSlur;
  if (!supportsSlur_) {
    std::vector<EffectKind> filtered;
    filtered.reserve(kinds_.size());
    for (const EffectKind kind : kinds_) {
      if (kind != EffectKind::Slur) filtered.push_back(kind);
    }
    if (filtered != kinds_) {
      kinds_ = std::move(filtered);
      rebuildTabs();
    }
  }
}

void EffectRackView::rebuildTabs() {
  const int keep = currentTab();

  // Tear the pages and the tabs down together, so the two lists cannot disagree about which effect a page
  // belongs to even for one frame.
  const QSignalBlocker block(tabs_);
  while (tabs_->count() > 0) tabs_->removeTab(0);
  for (LaneCanvas* page : pages_) {
    stack_->removeWidget(page);
    page->deleteLater();
  }
  pages_.clear();

  // PAGE 0 IS "Main": every effect the selected track touches, each on its own lane.
  tabs_->addTab(QString::fromStdString(akseq::loc::tr("fx.tab.main")));
  auto* main = new LaneCanvas(0, stack_);
  main->installEventFilter(this);
  main->setTheme(theme_);
  main->setEffectNameFamily(effectNameFamily_);
  main->setSnesSlideIsV4(snesSlideIsV4_);
  main->setLevelTarget(levelTargetFamily_, levelTargetDriver_);
  main->setDriverTempoRange(driverTempoMin_, driverTempoMax_);
  main->setHubTrackQuiet(hubTrack_);
  main->setModel(seq_, track_);
  main->setVerticalZoom(verticalZoom_);
  main->setTimeline(originX_, pixelsPerTick_, scrollX_);
  stack_->addWidget(main);
  main->setNodeEditHandler(editHandler_);
  pages_.push_back(main);

  // PAGE 1 IS "Tempo": dedicated full-height tempo envelope tab.
  tabs_->addTab(QString::fromStdString(akseq::loc::tr("rack.tempo")));
  auto* tempoPage = new LaneCanvas(1, stack_);
  tempoPage->installEventFilter(this);
  tempoPage->setTheme(theme_);
  tempoPage->setEffectNameFamily(effectNameFamily_);
  tempoPage->setSnesSlideIsV4(snesSlideIsV4_);
  tempoPage->setLevelTarget(levelTargetFamily_, levelTargetDriver_);
  tempoPage->setDriverTempoRange(driverTempoMin_, driverTempoMax_);
  tempoPage->setHubTrackQuiet(hubTrack_);
  tempoPage->setModel(seq_, track_);
  tempoPage->setVerticalZoom(verticalZoom_);
  tempoPage->setTimeline(originX_, pixelsPerTick_, scrollX_);
  stack_->addWidget(tempoPage);
  tempoPage->setNodeEditHandler(editHandler_);
  pages_.push_back(tempoPage);

  // PAGE 2 IS "Markers": dedicated timeline markers tab.
  tabs_->addTab(QString::fromStdString(akseq::loc::tr("effect.markers.title")));
  auto* markerPage = new LaneCanvas(3, stack_);
  markerPage->installEventFilter(this);
  markerPage->setTheme(theme_);
  markerPage->setEffectNameFamily(effectNameFamily_);
  markerPage->setSnesSlideIsV4(snesSlideIsV4_);
  markerPage->setLevelTarget(levelTargetFamily_, levelTargetDriver_);
  markerPage->setDriverTempoRange(driverTempoMin_, driverTempoMax_);
  markerPage->setHubTrackQuiet(hubTrack_);
  markerPage->setModel(seq_, track_);
  markerPage->setVerticalZoom(verticalZoom_);
  markerPage->setTimeline(originX_, pixelsPerTick_, scrollX_);
  stack_->addWidget(markerPage);
  markerPage->setNodeEditHandler(editHandler_);
  pages_.push_back(markerPage);

  // AND ONE TAB PER INSERTED EFFECT, beside Main, Tempo and Markers, in the order the shell gave.
  for (const EffectKind kind : kinds_) {
    tabs_->addTab(effectDisplayName(kind, effectNameFamily_));
    auto* page = new LaneCanvas(2, stack_);
    page->setTheme(theme_);
    page->setEffectNameFamily(effectNameFamily_);
    page->setSnesSlideIsV4(snesSlideIsV4_);
    page->setLevelTarget(levelTargetFamily_, levelTargetDriver_);
    page->setTargetDriverId(targetDriverId_);
    if (hasN64ReverbParams_) {
      page->setN64ReverbState(n64ReverbSystem_, n64ReverbPreset_, n64ReverbParams_);
    } else {
      page->setN64ReverbPreset(n64ReverbPreset_);
    }
    page->setN64AuxBusState(n64AuxBus_);
    page->setMusyxFx(musyxFx_);
    page->setDriverTempoRange(driverTempoMin_, driverTempoMax_);
    // THE MODEL FIRST. `setKind` rebuilds the page's lanes immediately; doing that before the new track's
    // model is attached meant a PitchWheel page could rebuild against the previous track/sequence (the MM9
    // pitch page crashed on a second-track selection when this order was reversed).
    page->setHubTrackQuiet(hubTrack_);
    page->setModel(seq_, track_);
    page->setKind(kind);
    page->setVerticalZoom(verticalZoom_);
    page->setTimeline(originX_, pixelsPerTick_, scrollX_);
    stack_->addWidget(page);
    page->setNodeEditHandler(editHandler_);
    pages_.push_back(page);
  }

  // EVERY page gets the current program names (a tab opened later must have them too).
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) {
      page->setProgramLabels(programLabels_);
      page->setRackView(this);
      page->setTool(currentTool_);
      page->setSnapToNote(snapToNote_);
      page->setGridSnapTicks(gridSnapTicks_);
      page->setLoopRegions(loopRegions_);
      page->setTargetDriverId(targetDriverId_);
      if (hasN64ReverbParams_) {
        page->setN64ReverbState(n64ReverbSystem_, n64ReverbPreset_, n64ReverbParams_);
      } else {
        page->setN64ReverbPreset(n64ReverbPreset_);
      }
      page->setN64AuxBusState(n64AuxBus_);
      page->setMusyxFx(musyxFx_);
    }
  }

  const int index = std::clamp(keep, 0, std::max(0, tabs_->count() - 1));
  tabs_->setCurrentIndex(index);
  stack_->setCurrentIndex(index);
  auto* rackTabs = static_cast<RackTabBar*>(tabs_);
  if (rackTabs != nullptr) {
    rackTabs->setKinds(kinds_);
    rackTabs->setTheme(theme_);
  }
  // THE VELOCITY TABLE AND ITS HANDLER GO INTO THE PAGES A REBUILD JUST CREATED (docs/138 §4.6). Placed at
  // the end so every page exists; a tab opened later than the shell's `setNoteVelocities` still draws its bars
  // and still commits a drag.
  applyNoteVelocities();
  // THE MARKERS TAB IS HIDDEN WHEN THERE IS NOTHING IN IT (the user's audit, 2026-10-25: "markers is showing
  // but no markers in"). See applyMarkersTabVisibility for which documents that is.
  applyMarkersTabVisibility();
  updateScrollBars();
  lastPaintMs_ = 0.0;
}

void EffectRackView::setSnapToNote(bool on) {
  snapToNote_ = on;
  if (snapToNoteBtn_ != nullptr && snapToNoteBtn_->isChecked() != on) {
    snapToNoteBtn_->setChecked(on);
  }
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setSnapToNote(on);
  }
}

void EffectRackView::setFollowSongLoops(bool on) {
  // MIRRORED, NOT ECHOED: `setChecked` fires `toggled`, and that signal is the USER's report to the shell. A
  // programmatic set (a load, or the shell pushing the Player's state back) must not be mistaken for a click,
  // or every load would write the default back over the user's choice -- so the state is assigned first and
  // the widget is updated with the signal blocked.
  followSongLoops_ = on;
  if (followLoopsCheck_ != nullptr) {
    const QSignalBlocker blocker(followLoopsCheck_);
    followLoopsCheck_->setChecked(on);
    followLoopsCheck_->setText(QString::fromStdString(akseq::loc::tr("effect.markers.followLoops")));
    followLoopsCheck_->setToolTip(
        QString::fromStdString(akseq::loc::tr("effect.markers.followLoops.hint")));
  }
}

void EffectRackView::setGridSnapTicks(int ticks) {
  gridSnapTicks_ = ticks;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setGridSnapTicks(ticks);
  }
}

void EffectRackView::openAddEffectDialog() {
  if (track_ < 0) return;
  AddEffectDialog dlg(theme_, effectNameFamily_, kinds_, this, supportsSlur_, targetDriverId_);
  if (dlg.exec() == QDialog::Accepted) {
    openEffectDirect(dlg.chosenKind());
  }
}

void EffectRackView::openEffectDirect(EffectKind kind) {
  if (track_ < 0) return;
  for (std::size_t i = 0; i < kinds_.size(); ++i) {
    if (kinds_[i] == kind) {
      selectTab(static_cast<int>(i) + 3);
      return;
    }
  }
  emit effectAddRequested(kind);
}

void EffectRackView::confirmDeleteEffectTab(int tabIndex) {
  const int effectIdx = tabIndex - 3;
  if (effectIdx < 0 || effectIdx >= static_cast<int>(kinds_.size())) return;
  const EffectKind kind = kinds_[static_cast<std::size_t>(effectIdx)];
  const QString name = effectDisplayName(kind, effectNameFamily_);

  QMenu menu(this);
  menu.setStyleSheet(theme_.dialogStyleSheet());
  auto* delAction = menu.addAction(QString::fromStdString(
      akseq::loc::tr("effect.delete.tab.named", {{"effect", name.toStdString()}})));
  QPoint mousePos = QCursor::pos();
  auto* picked = menu.exec(mousePos);
  if (picked == delAction) {
    ConfirmDeleteDialog dlg(theme_, name, track_ + 1, this);
    if (dlg.exec() == QDialog::Accepted) {
      emit effectDeleteRequested(kind);
    }
  }
}

bool EffectRackView::requestDeleteEffectTabForCheck(int tabIndex) {
  const int effectIdx = tabIndex - 3;
  if (effectIdx < 0 || effectIdx >= static_cast<int>(kinds_.size())) return false;
  emit effectDeleteRequested(kinds_[static_cast<std::size_t>(effectIdx)]);
  return true;
}
void EffectRackView::setReverbTypeRequested(int type) {
  emit reverbTypeChanged(type);
}

void EffectRackView::setTargetDriverId(const QString& driverId) {
  targetDriverId_ = driverId;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setTargetDriverId(driverId);
  }
}

void EffectRackView::setN64ReverbPreset(int preset) {
  n64ReverbPreset_ = preset;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setN64ReverbPreset(preset);
  }
}

void EffectRackView::setN64ReverbState(akseq::play::N64ReverbSystem system, int preset,
                                       const akseq::play::N64ReverbParameters& params) {
  n64ReverbSystem_ = system;
  n64ReverbPreset_ = preset;
  n64ReverbParams_ = params;
  hasN64ReverbParams_ = true;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setN64ReverbState(system, preset, params);
  }
}

void EffectRackView::setN64AuxBusState(
    std::shared_ptr<const akseq::codec::n64::ConkerFxParameters> bus) {
  n64AuxBus_ = bus;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setN64AuxBusState(bus);
  }
}

void EffectRackView::setMusyxFx(
    std::shared_ptr<const akseq::codec::n64::MusyxEffects> fx) {
  musyxFx_ = std::move(fx);
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setMusyxFx(musyxFx_);
  }
}

void EffectRackView::setN64ReverbPresetRequested(int preset) {
  n64ReverbPreset_ = preset;
  hasN64ReverbParams_ = false;
  emit n64ReverbPresetChanged(preset);
}

void EffectRackView::setN64ReverbParametersRequested(const akseq::play::N64ReverbParameters& params) {
  n64ReverbSystem_ = params.system;
  n64ReverbParams_ = params;
  hasN64ReverbParams_ = true;
  emit n64ReverbParametersChanged(params);
}

void EffectRackView::setSnesEchoRequested(const akseq::codec::akao::SnesEchoState& echo) {
  emit snesEchoChanged(echo);
}

void EffectRackView::setLoopRegions(std::vector<RackLoopRegion> regions) {
  loopRegions_ = std::move(regions);
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setLoopRegions(loopRegions_);
  }
  applyMarkersTabVisibility();
}

void EffectRackView::requestRegionRepeat(std::size_t track, std::int32_t modelStartTick,
                                         std::int32_t modelEndTick, int nextCount) {
  emit regionRepeatRequested(track, modelStartTick, modelEndTick, nextCount);
}

void EffectRackView::requestRegionMove(std::size_t track, std::int32_t modelStartTick,
                                       std::int32_t modelEndTick, std::int32_t newStartTick) {
  emit regionMoveRequested(track, modelStartTick, modelEndTick, newStartTick);
}

bool EffectRackView::verticalButtonsReady() const {
  if (vZoomWidget_ == nullptr) return false;
  if (!vZoomWidget_->isEnabled()) return false;
  return vZoomWidget_->parentWidget() != nullptr && vZoomWidget_->parentWidget() != tabs_;
}

double EffectRackView::verticalZoomRoundTrip() {
  if (vZoomWidget_ == nullptr) return -1.0;
  const double before = verticalZoom_;
  vZoomWidget_->triggerZoomIn();
  const double zoomedIn = verticalZoom_;
  vZoomWidget_->triggerZoomOut();
  const double back = verticalZoom_;
  vZoomWidget_->triggerZoomIn();
  vZoomWidget_->triggerZoomOut();
  (void)zoomedIn;
  return back == before ? before : -back;
}

int EffectRackView::tabCount() const { return tabs_ == nullptr ? 0 : tabs_->count(); }

int EffectRackView::currentTab() const { return tabs_ == nullptr ? 0 : tabs_->currentIndex(); }

QString EffectRackView::tabText(int index) const {
  if (tabs_ == nullptr || index < 0 || index >= tabs_->count()) return QString();
  return tabs_->tabText(index);
}

int EffectRackView::laneCount() const {
  return pages_.empty() ? 0 : pages_.front()->laneCount();
}

QString EffectRackView::pageValues(int index) const {
  if (index < 0 || index >= static_cast<int>(pages_.size())) return QString();
  return pages_[static_cast<std::size_t>(index)]->pageValues();
}

int EffectRackView::pageLaneCount(int index) const {
  if (index < 0 || index >= static_cast<std::size_t>(pages_.size())) return 0;
  return pages_[static_cast<std::size_t>(index)]->laneCount();
}

int EffectRackView::pageBandHeight(int index) const {
  if (index < 0 || index >= static_cast<std::size_t>(pages_.size()) ||
      pages_[static_cast<std::size_t>(index)] == nullptr) {
    return 0;
  }
  return pages_[static_cast<std::size_t>(index)]->levelBandHeightForCheck();
}

LaneCanvas* EffectRackView::pageAt(int index) const {
  if (index < 0 || index >= static_cast<int>(pages_.size())) return nullptr;
  return pages_[static_cast<std::size_t>(index)];
}

void EffectRackView::selectTab(int index) {
  if (tabs_ == nullptr || index < 0 || index >= tabs_->count()) return;
  tabs_->setCurrentIndex(index);
  // THE STACK FOLLOWS EXPLICITLY. A user's click reaches the page through the tab bar's signal, but a
  // programmatic `setCurrentIndex` (the `--rack-tab` screenshot seam) left the tab strip on the new tab
  // while the page below still showed the old one - measured: `--rack-tab 8` logged current=8 and the
  // image still showed the Markers page.
  if (stack_ != nullptr) stack_->setCurrentIndex(index);
}

double EffectRackView::lastPaintMs() const {
  double worst = 0.0;
  for (const LaneCanvas* page : pages_) {
    if (page != nullptr) worst = std::max(worst, page->lastPaintMs());
  }
  return worst;
}

QDialog* makeAddEffectDialogForCheck(const Theme& theme, QWidget* parent, const QString& driverId,
                                     akseq::edit::EffectNameFamily family) {
  // The capture has no session track, so no existing kinds: the dialog's LIST is
  // what the photograph is for, and it is the same widget `openAddEffectDialog` builds.
  return new AddEffectDialog(theme, family, {}, parent, true, driverId);
}

QDialog* makeConfirmDeleteEffectDialogForCheck(const Theme& theme, QWidget* parent) {
  return new ConfirmDeleteDialog(
      theme, effectDisplayName(akseq::edit::EffectKind::Volume, akseq::edit::EffectNameFamily::PlayStation), 1,
      parent);
}

}  // namespace akseq::ui
