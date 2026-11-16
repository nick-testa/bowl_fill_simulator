#include "report_dialog.hh"
#include "qt_text.hh"
#include "theme.hh"
#include "units.hh"

#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QTextStream>
#include <QVBoxLayout>

#include <cmath>

namespace bowlfill {
namespace {

/// Short status for the table's Legacy column; the sentence goes in the detail pane.
QString legacy_tag(const RecipeAudit &r)
{
    if (r.customer_built) return "customer-built";
    switch (r.legacy.verdict) {
    case Verdict::OverAtStart: return "overflows";
    case Verdict::OverWhileRamping: return "ramps over";
    case Verdict::Saturated: return "never fills";
    case Verdict::NoFloor: return r.legacy.crossed_at_g ? "over, no floor" : "no floor";
    case Verdict::FitsMassBound: return "fits";
    }
    return {};
}

QString volume_tag(const RecipeAudit &r)
{
    if (r.customer_built) return "\u2014";
    switch (r.volume.status) {
    case VolumeFillStatus::FilledToLimit:
        return r.volume.passes_up > 0 ? "filled to limit" : "fits as written";
    case VolumeFillStatus::AtMax: return "at max, under";
    case VolumeFillStatus::SteppedDown: return "stepped down";
    case VolumeFillStatus::StillOver: return "still over";
    }
    return {};
}

QColor severity_colour(const RecipeAudit &r)
{
    const theme::Palette &pal = theme::palette();
    if (r.customer_built) return pal.ink_faint;
    return r.severity() >= 3 ? pal.over : r.severity() > 0 ? pal.ink_soft : pal.ink;
}

QTableWidgetItem *cell(const QString &text, const QColor &fg,
                       Qt::Alignment align = Qt::AlignLeft)
{
    auto *it = new QTableWidgetItem(text);
    it->setForeground(fg);
    it->setTextAlignment(align | Qt::AlignVCenter);
    it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    return it;
}

}  // namespace

ReportDialog::ReportDialog(const BrandAudit &audit, const QString &assumptions,
                           double risk_limit, QWidget *parent)
    : QDialog(parent), audit_(audit), risk_limit_(risk_limit)
{
    setWindowTitle(QString("Recipe feasibility — %1").arg(qs(audit_.brand)));
    setStyleSheet(theme::stylesheet());
    resize(1320, 620);

    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(18, 16, 18, 16);
    v->setSpacing(10);

    auto *head = new QLabel(qs(audit_.headline()));
    head->setFont(theme::font(theme::Text::Heading, true));
    head->setWordWrap(true);
    v->addWidget(head);

    auto *note = new QLabel(assumptions);
    note->setObjectName("note");
    note->setWordWrap(true);
    v->addWidget(note);

    table_ = new QTableWidget(this);
    table_->setColumnCount(10);
    table_->setHorizontalHeaderLabels(
        {"Recipe", "Kind", "Pins", "As written (g)",
         QString("As written (%1)").arg(units::suffix()), "Legacy portioning", "Legacy P(over)",
         "Volume fill", "Volume P(over)", "Portioner cups"});
    if (QTableWidgetItem *h = table_->horizontalHeaderItem(9))
        h->setToolTip("The most portioner cups any one ingredient takes at Volume Fill's "
                      "dispensed grams. More than one means its station cannot fill ahead of "
                      "the bowl.");
    if (QTableWidgetItem *h = table_->horizontalHeaderItem(6))
        h->setToolTip("Chance a real bowl overfills the food room (the bowl less cups and "
                      "chunk clearance), from ingredient scatter, curve uncertainty and "
                      "dispense variation.");
    if (QTableWidgetItem *h = table_->horizontalHeaderItem(8))
        h->setToolTip(table_->horizontalHeaderItem(6)->toolTip());
    table_->verticalHeader()->setVisible(false);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(false);
    table_->setFont(theme::font(theme::Text::Body));
    v->addWidget(table_, 1);

    detail_ = new QLabel;
    detail_->setWordWrap(true);
    detail_->setMinimumHeight(56);
    detail_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    v->addWidget(detail_);

    populate();

    auto *buttons = new QDialogButtonBox(this);
    auto *open = buttons->addButton("Open in simulator", QDialogButtonBox::ActionRole);
    open->setObjectName("primary");
    auto *full = buttons->addButton("Full report…", QDialogButtonBox::ActionRole);
    full->setToolTip("Sweep every orderable combination of bases, proteins and toppings "
                     "against every recipe in this brand, and save it as CSV.");
    auto *copy = buttons->addButton("Copy CSV", QDialogButtonBox::ActionRole);
    auto *save = buttons->addButton("Save CSV…", QDialogButtonBox::ActionRole);
    buttons->addButton(QDialogButtonBox::Close);
    v->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(full, &QPushButton::clicked, this, [this] { emit full_report_requested(); });
    connect(copy, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(qs(audit_.to_csv()));
    });
    connect(save, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(
            this, "Save feasibility report",
            QString("%1-feasibility.csv").arg(qs(audit_.brand).replace(' ', '-').toLower()),
            "CSV (*.csv)");
        if (path.isEmpty()) return;
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QMessageBox::warning(this, "Could not save", QString("Cannot write %1").arg(path));
            return;
        }
        QTextStream(&f) << qs(audit_.to_csv());
    });

    auto emit_current = [this] {
        const int row = table_->currentRow();
        if (row < 0 || row >= static_cast<int>(audit_.rows.size())) return;
        emit recipe_chosen(qs(audit_.rows[row].recipe));
        accept();
    };
    connect(open, &QPushButton::clicked, this, emit_current);
    connect(table_, &QTableWidget::itemDoubleClicked, this, emit_current);
    connect(table_, &QTableWidget::currentCellChanged, this,
            [this](int row, int, int, int) { show_detail(row); });

    if (!audit_.rows.empty()) table_->selectRow(0);
}

void ReportDialog::populate()
{
    table_->setRowCount(static_cast<int>(audit_.rows.size()));
    for (int i = 0; i < static_cast<int>(audit_.rows.size()); ++i) {
        const RecipeAudit &r = audit_.rows[i];
        const QColor fg = severity_colour(r);
        // The selection highlight overrides the foreground, so severity is carried in
        // weight as well as colour.
        QFont row_font = theme::font(theme::Text::Body, r.severity() >= 3);
        const QString kind = r.customer_built ? "customer-built"
                             : r.complete_bowl ? "complete"
                                               : "partial";
        table_->setItem(i, 0, cell(qs(r.recipe), fg));
        table_->setItem(i, 1, cell(kind, theme::palette().ink_soft));
        table_->setItem(i, 2, cell(QString::number(r.pinned), fg, Qt::AlignRight));
        table_->setItem(i, 3, cell(r.customer_built ? "—" : QString::number(r.nominal_g, 'f', 0) + " g",
                                   fg, Qt::AlignRight));
        table_->setItem(i, 4, cell(r.customer_built ? "—" : units::volume(r.nominal_oz), fg,
                                   Qt::AlignRight));
        auto odds = [&](const FillUncertainty &u) {
            if (r.customer_built || !u.valid) return cell("—", fg, Qt::AlignRight);
            const double p = u.p_over_room * 100;
            QTableWidgetItem *c = cell(p < 1 && p > 0 ? QString("<1%")
                                       : p > 99 && p < 100 ? QString(">99%")
                                                           : QString("%1%").arg(std::round(p)),
                                       u.p_over_room > risk_limit_ ? theme::palette().over : fg,
                                       Qt::AlignRight);
            const double ml = CurveSet::kMlPerFlOz;
            c->setToolTip(QString("80% of bowls: %1 to %2 ml (median %3 ml) against %4 ml of "
                                  "food room; %5% over the rim")
                              .arg(u.p10_oz * ml, 0, 'f', 0).arg(u.p90_oz * ml, 0, 'f', 0)
                              .arg(u.median_oz * ml, 0, 'f', 0).arg(u.room_oz * ml, 0, 'f', 0)
                              .arg(std::round(u.p_over_rim * 100)));
            return c;
        };
        table_->setItem(i, 5, cell(legacy_tag(r), fg));
        table_->setItem(i, 6, odds(r.legacy.fill));
        table_->setItem(i, 7, cell(volume_tag(r), fg));
        table_->setItem(i, 8, odds(r.volume.sim.fill));
        {
            QString text = "\u2014";
            QColor colour = fg;
            if (!r.customer_built && r.portioner_cups > 0) {
                if (!r.portioner.empty()) {
                    QStringList names;
                    for (const PortionerCheck &c : r.portioner) names << qs(c.ingredient);
                    text = QString("%1: %2").arg(r.portioner_cups).arg(names.join(", "));
                    colour = theme::palette().over;
                } else {
                    text = r.portioner_at_max.empty() ? "1" : "1 (2+ at max)";
                }
            }
            QTableWidgetItem *c = cell(text, colour);
            if (!r.portioner.empty()) c->setToolTip(qs(portioner_summary(r.portioner)));
            else if (!r.portioner_at_max.empty())
                c->setToolTip("At max dispense: " + qs(portioner_summary(r.portioner_at_max)));
            table_->setItem(i, 9, c);
        }
        for (int c = 0; c < table_->columnCount(); ++c) table_->item(i, c)->setFont(row_font);
    }
    table_->resizeColumnsToContents();
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
}

void ReportDialog::show_detail(int row)
{
    if (row < 0 || row >= static_cast<int>(audit_.rows.size())) {
        detail_->clear();
        return;
    }
    const RecipeAudit &r = audit_.rows[row];
    const theme::Palette &pal = theme::palette();
    QString html = QString("<b style='color:%1'>%2</b><br>")
                       .arg(severity_colour(r).name(), qs(r.recipe).toHtmlEscaped());
    html += QString("<span style='color:%1'>Legacy portioning — %2</span><br>")
                .arg(pal.ink.name(), qs(r.legacy_summary()).toHtmlEscaped());
    if (!r.customer_built)
        html += QString("<span style='color:%1'>Volume fill — %2</span>")
                    .arg(pal.ink_soft.name(), qs(r.volume_summary()).toHtmlEscaped());
    if (!r.portioner.empty())
        html += QString("<br><span style='color:%1'>\u26a0 Portioner cups — %2. Not filled ahead "
                        "of the bowl.</span>")
                    .arg(pal.over.name(), qs(portioner_summary(r.portioner)).toHtmlEscaped());
    if (!r.portioner_at_max.empty())
        html += QString("<br><span style='color:%1'>At its max dispense weight, a ramp could "
                        "take %2 past one portioner cup.</span>")
                    .arg(pal.ink_soft.name(), qs(portioner_summary(r.portioner_at_max)).toHtmlEscaped());
    if (!r.customer_built && !r.complete_bowl)
        html += QString("<br><span style='color:%1'>Pins only %2 ingredient%3, so this is "
                        "a modifier rather than a finished bowl.</span>")
                    .arg(pal.ink_faint.name())
                    .arg(r.pinned)
                    .arg(r.pinned == 1 ? "" : "s");
    detail_->setText(html);
}

}  // namespace bowlfill
