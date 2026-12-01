#include "main_window.hh"

#include "core/bowl_data.hh"
#include "core/fitted_curves.hh"
#include "core/manual_entry.hh"
#include "core/measurements.hh"
#include "core/portioner.hh"
#include "core/step_table.hh"
#include "core/text.hh"

#include "bowl_diagram.hh"
#include "ingredient_colours.hh"
#include "manual_entry_settings.hh"
#include "qt_text.hh"
#include "chip_picker.hh"
#include "curve_chart.hh"
#include "ramp_chart.hh"
#include "mapping_dialog.hh"
#include "theme.hh"
#include "units.hh"
#include "bowl_size_prefs.hh"

#include <QApplication>
#include <QBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QIcon>
#include <functional>
#include <map>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUrl>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QLineEdit>
#include <QMenu>
#include "report_dialog.hh"
#include "sweep_dialog.hh"
#include "core/feasibility.hh"
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QSplitter>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QRegularExpression>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <numeric>
#include <optional>
#include <utility>

namespace bowlfill {
namespace {

const char *const kIntroText =
    "Build a bowl from a menu's ingredients by how much of the bowl each should fill, "
    "and see it in grams, volume and food cost. <b>Dynamic Portioning</b> then shows "
    "what the robot does to that bowl: legacy portioning steps every ingredient until "
    "the bowl clears a <i>mass</i> floor, while bowls fail at the lidder on "
    "<i>volume</i>, which Volume fill steers by. Menus are read from "
    "<code>menus/</code>; mass→volume is <code>%1 = K·g^p</code>, fitted to the "
    "measured bowls.";

/// The Dynamic Portioning recipe that stands for the Bowl Builder's bowl. Not a name
/// any menu could give a recipe.
const QString kBuilderRecipe = QStringLiteral("\x01builder");

namespace space = theme::space;

/// Every input and button is this tall, so rows of mixed controls line up.
constexpr int kControlHeight = 32;

/// Space between a scroll area's edge and the panels inside it; see build_controls().
constexpr int kEdgeInset = 2;

QLabel *make_label(const QString &text, const char *role)
{
    auto *l = new QLabel(text);
    l->setObjectName(role);
    l->setWordWrap(true);
    l->setTextFormat(Qt::RichText);
    return l;
}

/// A small uppercase label that heads a group of controls inside a panel.
QLabel *section_label(const QString &text)
{
    auto *l = new QLabel(text.toUpper());
    l->setObjectName("section");
    return l;
}

QFrame *make_panel(const char *role = "panel")
{
    auto *f = new QFrame;
    f->setObjectName(role);
    return f;
}

/// A panel with a heading, returning the layout its content goes into. Every panel
/// in the window uses the same padding and heading, which is most of what makes the
/// page read as one system.
QFrame *titled_panel(const QString &title, QVBoxLayout *&body)
{
    QFrame *panel = make_panel();
    body = new QVBoxLayout(panel);
    body->setContentsMargins(space::lg, space::lg, space::lg, space::lg);
    body->setSpacing(space::md);
    if (!title.isEmpty()) body->addWidget(make_label(title, "heading"));
    return panel;
}

QDoubleSpinBox *make_spin(double lo, double hi, double step, int decimals)
{
    auto *s = new QDoubleSpinBox;
    s->setRange(lo, hi);
    s->setSingleStep(step);
    s->setDecimals(decimals);
    s->setKeyboardTracking(false);
    theme::bare_spin(s);
    s->setFixedHeight(kControlHeight);
    // A spin box asks for room to show its whole range; in a row of four that is
    // wider than the sidebar. Let the layout decide the width instead.
    s->setMinimumWidth(48);
    s->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    return s;
}

QWidget *field(const QString &caption, QWidget *w)
{
    auto *box = new QWidget;
    box->setObjectName("clear");
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(space::xs);
    auto *l = new QLabel(caption);
    l->setObjectName("label");
    v->addWidget(l);
    v->addWidget(w);
    return box;
}

/// Lays several fields out side by side at equal widths.
QHBoxLayout *field_row(std::initializer_list<QWidget *> fields)
{
    auto *row = new QHBoxLayout;
    row->setSpacing(space::sm);
    for (QWidget *f : fields) row->addWidget(f, 1);
    return row;
}

QPushButton *make_toggle(const QString &text)
{
    auto *b = new QPushButton(text);
    b->setCheckable(true);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

/// A segmented control: mutually exclusive options sharing one outline.
QFrame *segment(const std::vector<QPushButton *> &buttons)
{
    auto *frame = new QFrame;
    frame->setObjectName("segment");
    auto *h = new QHBoxLayout(frame);
    h->setContentsMargins(2, 2, 2, 2);
    h->setSpacing(2);
    for (QPushButton *b : buttons) h->addWidget(b, 1);
    frame->setFixedHeight(kControlHeight + 2);
    return frame;
}

/// A combo box that never asks for more width than its column gives it. By default
/// a combo is as wide as its longest entry, and two side by side ("Brown Rice and
/// Lentils") overflow the sidebar; long names are elided instead.
QComboBox *make_combo()
{
    auto *c = new QComboBox;
    c->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    c->setMinimumContentsLength(6);
    c->setFixedHeight(kControlHeight);
    return c;
}

QString fmt(double v, int dp = 1) { return QString::number(v, 'f', dp); }

QString capitalised(QString s)
{
    if (!s.isEmpty()) s[0] = s[0].toUpper();
    return s;
}

/// Item data roles in the finished-bowl table.
constexpr int kFieldRole = Qt::UserRole;        ///< Field, on an editable cell
constexpr int kValueRole = Qt::UserRole + 1;    ///< the number its editor starts from
constexpr int kNameRole = Qt::UserRole + 2;     ///< the ingredient, on the name cell

QIcon swatch_icon(const QColor &colour)
{
    const qreal dpr = qApp->devicePixelRatio();
    QPixmap pm(QSize(14, 14) * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    if (colour.isValid()) {
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(colour);
        p.drawRoundedRect(QRectF(1, 1, 12, 12), 3, 3);
    }
    return QIcon(pm);
}

///
/// Edits a portion cell in place with a number box. The commit is handed to the
/// window, which records the edit and recomputes; the table itself is rebuilt from
/// the result, so the delegate never writes the cell.
///
class PortionDelegate : public QStyledItemDelegate {
public:
    using Commit = std::function<void(int row, int column, double value)>;
    explicit PortionDelegate(Commit commit, QObject *parent)
        : QStyledItemDelegate(parent), commit_(std::move(commit)) {}

    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &,
                          const QModelIndex &index) const override
    {
        const auto field = static_cast<Field>(index.data(kFieldRole).toInt());
        if (field == Field::None) return nullptr;
        auto *spin = new QDoubleSpinBox(parent);
        theme::bare_spin(spin);
        spin->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        spin->setRange(0, field == Field::Rate ? 6000 : field == Field::Step ? 100 : 2000);
        spin->setDecimals(field == Field::Step ? 2 : field == Field::Rate ? 1 : 0);
        spin->setSingleStep(field == Field::Step ? 0.1 : 1);
        return spin;
    }
    void setEditorData(QWidget *editor, const QModelIndex &index) const override
    {
        auto *spin = static_cast<QDoubleSpinBox *>(editor);
        spin->setValue(index.data(kValueRole).toDouble());
        spin->selectAll();
    }
    void setModelData(QWidget *editor, QAbstractItemModel *,
                      const QModelIndex &index) const override
    {
        auto *spin = static_cast<QDoubleSpinBox *>(editor);
        spin->interpretText();
        // Leaving a cell untouched is not an edit: it must not pin the menu's value.
        if (std::fabs(spin->value() - index.data(kValueRole).toDouble()) < 1e-9) return;
        commit_(index.row(), index.column(), spin->value());
    }
    // An editable cell looks like an input: a sunk, outlined box behind its number.
    // Drawn here because the stylesheet's ::item rule overrides item backgrounds.
    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        if (static_cast<Field>(index.data(kFieldRole).toInt()) != Field::None) {
            const theme::Palette &pal = theme::palette();
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setPen(QPen(pal.rule, 1));
            painter->setBrush(pal.panel_sunk);
            painter->drawRoundedRect(QRectF(option.rect).adjusted(4.5, 5.5, -2.5, -5.5), 4, 4);
            painter->restore();
        }
        QStyledItemDelegate::paint(painter, option, index);
    }
    void updateEditorGeometry(QWidget *editor, const QStyleOptionViewItem &option,
                              const QModelIndex &) const override
    {
        editor->setGeometry(option.rect.adjusted(2, 4, -2, -4));
    }

private:
    Commit commit_;
};

/// The width the ingredient-name column needs for its longest name and swatch, with the
/// item padding either side and a little air before the first number.
int breakdown_name_width(const QTableWidget *table)
{
    const QFontMetrics fm(theme::font(theme::Text::Body));
    int name_w = table->horizontalHeader()->sectionSizeHint(0);
    for (int r = 0; r < table->rowCount(); ++r)
        if (const QTableWidgetItem *it = table->item(r, 0))
            name_w = std::max(name_w, fm.horizontalAdvance(it->text()) + table->iconSize().width()
                                          + theme::space::sm);
    return name_w + theme::space::lg + theme::space::xl;
}

///
/// Sizes the name column to the table's width. With room to spare it stretches; without,
/// it keeps the names' own width and the table scrolls sideways, rather than the stretch
/// squeezing the names to nothing in a narrow window. The table is sized to its rows,
/// and to the scrollbar when it shows.
///
void fit_breakdown_names(QTableWidget *table)
{
    QHeaderView *header = table->horizontalHeader();
    const int names = breakdown_name_width(table);
    int numbers = 0;
    for (int c = 1; c < table->columnCount(); ++c) numbers += table->columnWidth(c);
    const bool fits = table->width() - 2 * table->frameWidth() >= names + numbers;
    header->setSectionResizeMode(0, fits ? QHeaderView::Stretch : QHeaderView::Interactive);
    if (!fits) header->resizeSection(0, names);
    table->setHorizontalScrollBarPolicy(fits ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAlwaysOn);
    const int bar = fits ? 0 : table->horizontalScrollBar()->sizeHint().height();
    table->setFixedHeight(header->sizeHint().height()
                          + table->verticalHeader()->defaultSectionSize() * table->rowCount() + 2
                          + bar);
}

///
/// Fills the finished-bowl table, which doubles as the bowl diagram's legend (each
/// name carries the swatch of its band) and is where a chef edits portions: cells
/// with a field are editable, tinted, and show the user's own values in the accent.
/// The last column is a per-row reset. The table is sized to its rows so the page
/// scrolls as one, rather than the table scrolling inside the page.
///
void fill_breakdown(QTableWidget *table, const QStringList &headers,
                    const std::map<int, QString> &header_tips,
                    const std::vector<BreakdownRow> &rows)
{
    const theme::Palette &pal = theme::palette();
    const QSignalBlocker block(table);
    const int columns = headers.size() + 1;   // and the reset column
    table->setColumnCount(columns);
    QStringList all = headers;
    all << QString();
    table->setHorizontalHeaderLabels(all);
    table->setRowCount(static_cast<int>(rows.size()));
    table->setIconSize(QSize(14, 14));
    for (int c = 0; c < headers.size(); ++c)
        if (QTableWidgetItem *h = table->horizontalHeaderItem(c))
            h->setTextAlignment((c == 0 ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter);
    for (const auto &[c, tip] : header_tips)
        if (QTableWidgetItem *h = table->horizontalHeaderItem(c)) h->setToolTip(tip);
    QFont edited_font = theme::font(theme::Text::Body, true);
    QColor editable_bg = pal.panel_sunk;
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const BreakdownRow &row = rows[i];
        auto *name = new QTableWidgetItem(swatch_icon(row.swatch), row.name);
        name->setToolTip(row.kind);
        name->setData(kNameRole, row.key);
        name->setFlags(Qt::ItemIsEnabled);
        if (row.colour.isValid()) name->setForeground(row.colour);
        table->setItem(i, 0, name);
        for (size_t c = 0; c < row.cells.size(); ++c) {
            const TableCell &cell = row.cells[c];
            auto *v = new QTableWidgetItem(cell.text);
            v->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            v->setData(kFieldRole, static_cast<int>(cell.field));
            if (cell.field == Field::None) {
                v->setFlags(Qt::ItemIsEnabled);
            } else {
                v->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable);
                v->setData(kValueRole, cell.value);
                v->setBackground(editable_bg);
                v->setToolTip(cell.edited ? "Your value. Click to change it; ↺ resets "
                                            "the row to the menu."
                                          : "Click to edit.");
                if (cell.edited) {
                    v->setForeground(pal.accent);
                    v->setFont(edited_font);
                }
            }
            table->setItem(i, static_cast<int>(c) + 1, v);
        }
        auto *reset = new QTableWidgetItem(row.edited ? QString::fromUtf8("↺") : QString());
        reset->setFlags(Qt::ItemIsEnabled);
        reset->setTextAlignment(Qt::AlignCenter);
        reset->setForeground(pal.ink_soft);
        if (row.edited) reset->setToolTip("Reset this ingredient to the menu's values");
        table->setItem(i, columns - 1, reset);
    }
    // Numeric columns are sized by hand: resizeColumnsToContents() reserves room in
    // each header for a sort arrow the table never shows, and in a narrow window that
    // slack is taken from the ingredient names. Editable columns get room for a box.
    const QFontMetrics body(theme::font(theme::Text::Body, true));
    const QFontMetrics head(theme::font(theme::Text::Caption, true));
    for (int c = 1; c < headers.size(); ++c) {
        int w = head.horizontalAdvance(headers[c]);
        bool editable = false;
        for (int i = 0; i < table->rowCount(); ++i)
            if (const QTableWidgetItem *it = table->item(i, c)) {
                w = std::max(w, body.horizontalAdvance(it->text()));
                editable |= it->flags().testFlag(Qt::ItemIsEditable);
            }
        table->setColumnWidth(c, std::max(w + theme::space::lg + theme::space::sm,
                                          editable ? 64 : 0));
    }
    table->setColumnWidth(columns - 1, 28);
    fit_breakdown_names(table);
}

/// The width the table needs to show every column at its content width, the
/// ingredient names included. Anything wider is whitespace in the name column.
int breakdown_natural_width(const QTableWidget *table)
{
    int w = breakdown_name_width(table);
    for (int c = 1; c < table->columnCount(); ++c) w += table->columnWidth(c);
    return w + 2 * table->frameWidth();
}

}  // namespace

///
/// A reference photo drawn at whatever height the layout asks for, keeping its aspect
/// ratio. A QLabel pixmap is fixed at the size it was scaled to; this rescales.
///
class PhotoLabel : public QWidget {
public:
    PhotoLabel() { setObjectName("clear"); }

    void set_source(const QPixmap &pm)
    {
        source_ = pm;
        set_photo_height(height_);
        update();
    }
    bool has_photo() const { return !source_.isNull(); }

    int width_at(int h) const
    {
        const double aspect =
            has_photo() ? double(source_.width()) / std::max(1, source_.height()) : 0.75;
        return static_cast<int>(std::round(h * aspect));
    }
    void set_photo_height(int h)
    {
        height_ = h;
        setFixedSize(width_at(h), h);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        if (!has_photo()) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        QPainterPath clip;
        clip.addRoundedRect(QRectF(rect()), 6, 6);
        p.setClipPath(clip);
        p.drawPixmap(rect(), source_);
    }

private:
    QPixmap source_;
    int height_ = 120;
};

namespace {

///
/// The finished-bowl card's arrangement. Three layouts, widest first:
///   wide     bowl | table | photos   (photos large, table at its content width)
///   medium   bowl over photos | table
///   stacked  bowl beside photos, table below
/// Re-decided on resize and whenever the table or the photos change, since both
/// change width with the brand, the model and the units.
///
class BowlCard : public QWidget {
public:
    enum class Mode { Unset, Wide, Medium, Stacked, Narrow };
    static constexpr int kBigPhoto = 250, kSmallPhoto = 120;

    BowlCard(QWidget *bowl, int bowl_width, QWidget *photos, QWidget *table,
             std::function<int()> table_width, std::function<int(int)> photos_width,
             std::function<void(int)> set_photo_height)
        : bowl_width_(bowl_width), photos_(photos), table_(table),
          table_width_(std::move(table_width)), photos_width_(std::move(photos_width)),
          set_photo_height_(std::move(set_photo_height))
    {
        setObjectName("clear");
        // The card picks its layout from the width it is given, so its widest layout
        // must not set a minimum it could otherwise get out of by stacking.
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        left_ = new QWidget;
        left_->setObjectName("clear");
        left_->setFixedWidth(bowl_width_);
        left_layout_ = new QVBoxLayout(left_);
        left_layout_->setContentsMargins(0, 0, 0, 0);
        left_layout_->setSpacing(theme::space::md);
        left_layout_->addWidget(bowl);

        grid_ = new QGridLayout(this);
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setHorizontalSpacing(theme::space::xl);
        grid_->setVerticalSpacing(theme::space::lg);
    }

    void relayout()
    {
        const int gap = theme::space::xl;
        const int table_w = table_width_();
        const int big = photos_width_(kBigPhoto);
        Mode want = Mode::Stacked;
        if (big > 0 && width() >= bowl_width_ + gap + big + gap + table_w)
            want = Mode::Wide;
        else if (width() >= bowl_width_ + gap + table_w)
            want = Mode::Medium;
        else if (width() < bowl_width_ + gap + photos_width_(kSmallPhoto))
            want = Mode::Narrow;
        // Wide pins the table to its content width, so the name column carries no
        // slack; the other layouts let it fill what is left. Reapplied even when
        // the mode holds, because the content width follows the model and units.
        table_->setMinimumWidth(want == Mode::Wide ? table_w : 0);
        table_->setMaximumWidth(want == Mode::Wide ? table_w : QWIDGETSIZE_MAX);
        set_photo_height_(want == Mode::Wide ? kBigPhoto : kSmallPhoto);
        if (want == mode_) return;
        mode_ = want;

        for (QWidget *w : {static_cast<QWidget *>(left_), photos_, table_}) grid_->removeWidget(w);
        left_layout_->removeWidget(photos_);
        for (int i = 0; i < 3; ++i) grid_->setColumnStretch(i, 0);

        switch (mode_) {
        case Mode::Wide:
            // The table is the diagram's legend, so the two sit together; the photos
            // are reference material and take the far edge. Spare width opens up
            // between the table and the photos, never between bowl and legend.
            grid_->addWidget(left_, 0, 0, Qt::AlignTop);
            grid_->addWidget(table_, 0, 1, Qt::AlignTop);
            grid_->addWidget(photos_, 0, 2, Qt::AlignTop | Qt::AlignRight);
            grid_->setColumnStretch(2, 1);
            break;
        case Mode::Medium:
            left_layout_->addWidget(photos_, 0, Qt::AlignHCenter);
            grid_->addWidget(left_, 0, 0, Qt::AlignTop);
            grid_->addWidget(table_, 0, 1, Qt::AlignTop);
            grid_->setColumnStretch(1, 1);
            break;
        case Mode::Stacked:
        case Mode::Unset:
            // The bowl and its photos share the top row, so neither sits beside dead
            // space; the table, the widest thing on the card, takes the row below.
            grid_->addWidget(left_, 0, 0, Qt::AlignTop);
            grid_->addWidget(photos_, 0, 1, Qt::AlignTop | Qt::AlignLeft);
            grid_->addWidget(table_, 1, 0, 1, 3);
            grid_->setColumnStretch(2, 1);
            break;
        case Mode::Narrow:
            // Too narrow for the photos beside the bowl: they go under it, and the
            // table under both.
            left_layout_->addWidget(photos_, 0, Qt::AlignHCenter);
            grid_->addWidget(left_, 0, 0, Qt::AlignTop | Qt::AlignHCenter);
            grid_->addWidget(table_, 1, 0);
            grid_->setColumnStretch(0, 1);
            break;
        }
    }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        relayout();
    }

private:
    int bowl_width_;
    QWidget *left_ = nullptr, *photos_, *table_;
    QVBoxLayout *left_layout_ = nullptr;
    QGridLayout *grid_ = nullptr;
    std::function<int()> table_width_;
    std::function<int(int)> photos_width_;
    std::function<void(int)> set_photo_height_;
    Mode mode_ = Mode::Unset;
};

}  // namespace

//
// ############################################################################
//

MainWindow::MainWindow(const QString &asset_dir, QWidget *parent)
    : QMainWindow(parent), asset_dir_(asset_dir)
{
    std::string map_err;
    if (!load_name_mappings(ss(mappings_path()), name_maps_, &map_err))
        load_warnings_ << qs(map_err);
    if (!load_piece_heights(ss(pieces_path()), pieces_, &map_err)) load_warnings_ << qs(map_err);
    if (!load_mound_slopes(ss(mounds_path()), mound_slopes_, &map_err)) load_warnings_ << qs(map_err);
    if (!load_roll_off(ss(rolloff_path()), roll_off_, &map_err)) load_warnings_ << qs(map_err);
    if (!load_ingredient_groups(ss(groups_path()), groups_, &map_err)) load_warnings_ << qs(map_err);
    if (QString colour_err; !load_ingredient_colours(colours_path(), colours_, &colour_err))
        load_warnings_ << colour_err;
    theme::set_food_colours(colours_);
    LoadResult loaded = load_menus(ss(asset_dir_ + "/menus"), &name_maps_, &pieces_);
    menus_ = std::move(loaded.menus);
    load_warnings_ << qsl(loaded.warnings);
    menu_issues_ = qsl(loaded.issues);
    manual_ = load_manual_entry();
    rebuild_manual_menu();

    std::string cost_err;
    if (!costs_.load_csv(ss(asset_dir_ + "/data/ingredient_costs.csv"), &cost_err))
        load_warnings_ << QString("ingredient_costs.csv: %1").arg(qs(cost_err));
    {
        std::string err;
        if (!takt_.load_dispense_csv(ss(asset_dir_ + "/data/dispense_times.csv"), &err))
            load_warnings_ << QString("dispense_times.csv: %1").arg(qs(err));
        if (!takt_.load_transit_csv(ss(asset_dir_ + "/data/station_transit.csv"), &err))
            load_warnings_ << QString("station_transit.csv: %1").arg(qs(err));
        if (!takt_.load_aliases_csv(ss(asset_dir_ + "/data/dispense_time_aliases.csv"), &err))
            load_warnings_ << QString("dispense_time_aliases.csv: %1").arg(qs(err));
    }

    // Restore the display preferences before the first paint, so nothing is built
    // in one unit and relabelled in the other.
    QSettings prefs;
    if (prefs.contains("units/metric") && !units::chosen_on_cli())
        units::set(prefs.value("units/metric").toBool() ? units::Volume::Millilitres
                                                        : units::Volume::FluidOunces);
    if (prefs.contains("theme/dark")) theme::set_dark(prefs.value("theme/dark").toBool());

    build_ui();
    reload_theme();
    load_tuned();
    // After build_ui: the status line it updates lives there.
    load_warnings_ << reload_measurements();
    populate_brand();
    // The builder's first bowl was proportioned before the curves above were loaded.
    builder_->restart();
    mark_settings();
    show_view(View::Builder);

    // Stale menu data is shown in the header, where it stays visible without
    // blocking every launch. Only a file that could not be read stops the user.
    if (!load_warnings_.isEmpty())
        QMessageBox::warning(this, "Some files could not be loaded",
                             load_warnings_.join("\n"));
}

void MainWindow::select(const QString &brand, const QString &recipe)
{
    builder_->select_brand(brand, recipe);
    select_portioning(brand, recipe);
}

void MainWindow::select_portioning(const QString &brand, const QString &recipe)
{
    if (const int i = brand_->findData(brand); i >= 0) brand_->setCurrentIndex(i);
    if (recipe.isEmpty()) return;
    if (const int i = recipe_->findData(recipe); i >= 0) recipe_->setCurrentIndex(i);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Resize && watched == centralWidget()) {
        constexpr int kMaxPage = 1808;   // the builder's 1760 of content, plus the margins
        const int side = std::max(static_cast<int>(space::xl),
                                  (centralWidget()->width() - kMaxPage) / 2 + space::xl);
        centralWidget()->layout()->setContentsMargins(side, space::lg, side, space::lg);
    }
    if (event->type() == QEvent::Resize && watched == breakdown_) fit_breakdown_names(breakdown_);
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::build_ui()
{
    setWindowTitle("Crystal Bowl");
    resize(1440, 940);

    auto *central = new QWidget;
    central->setObjectName("clear");
    auto *root = new QVBoxLayout(central);
    root->setContentsMargins(space::xl, space::lg, space::xl, space::lg);
    root->setSpacing(space::lg);
    root->addWidget(build_header());

    // Three views of the window body: the Bowl Builder, Dynamic Portioning (the recipe
    // beside its results), and the settings, which take the whole width when open so no
    // control is cramped. A line at the top of the settings keeps the current bowl in view.
    body_ = new QStackedWidget;
    body_->setObjectName("clear");
    body_->addWidget(build_portioning());
    body_->addWidget(build_settings());
    // Last: it computes a bowl as it is built, from the settings above.
    BuilderContext ctx;
    ctx.menus = &menus_;
    ctx.costs = &costs_;
    ctx.make_item = [this](const Ingredient &ing) { return menu_item(ing); };
    ctx.settings = [this] { return legacy_settings(); };
    ctx.max_fill = [this](const Menu &m) { return max_fill(m); };
    ctx.max_fill_source = [this](const Menu &m) { return max_fill_source(m); };
    ctx.risk_limit = [this] { return risk_pct_->value() / 100.0; };
    ctx.portioner = [this] { return portioner_settings(); };
    ctx.bowl_time = [this](const Menu &m, const std::vector<BowlItem> &items, const QStringList &sauces) {
        return bowl_time_for(m, items, sauces);
    };
    builder_ = new BowlBuilder(std::move(ctx));
    connect(builder_, &BowlBuilder::brand_shown, this, &MainWindow::alert_portioner);
    body_->insertWidget(static_cast<int>(View::Builder), builder_);
    root->addWidget(body_, 1);

    setCentralWidget(central);
    // On a very wide screen the page stops growing and centres, header and all, so the
    // layout keeps its proportions rather than stretching them.
    central->installEventFilter(this);
}

QWidget *MainWindow::build_header()
{
    auto *header = new QWidget;
    header->setObjectName("clear");
    auto *h = new QHBoxLayout(header);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(space::md);

    // The app's mark, leading the title and as tall as the title block beside it.
    {
        constexpr int kMark = 56;
        auto *mark = new QLabel;
        mark->setObjectName("clear");
        const qreal dpr = devicePixelRatioF();
        QPixmap px = QPixmap(":/better_crystal_bowl.png")
                         .scaled(QSize(kMark, kMark) * dpr, Qt::KeepAspectRatio,
                                 Qt::SmoothTransformation);
        px.setDevicePixelRatio(dpr);
        mark->setPixmap(px);
        mark->setFixedSize(kMark, kMark);
        mark->setToolTip("Crystal Bowl");
        h->addWidget(mark, 0, Qt::AlignVCenter);
        h->addSpacing(-space::xs);   // tie the mark to its title
    }

    auto *titles = new QVBoxLayout;
    titles->setSpacing(0);
    auto *title = new QLabel("Crystal Bowl");
    title->setObjectName("title");
    titles->addWidget(title);
    QLabel *subtitle = make_label("Lab37 · assembly line portioning", "subtitle");
    subtitle->setWordWrap(false);
    titles->addWidget(subtitle);
    h->addLayout(titles);
    h->addStretch(1);

    unit_oz_ = make_toggle("fl oz");
    unit_ml_ = make_toggle("ml");
    unit_oz_->setToolTip("Show volumes in US fluid ounces");
    unit_ml_->setToolTip("Show volumes in millilitres (1 fl oz = 29.5735 ml)");
    unit_oz_->setChecked(!units::metric());
    unit_ml_->setChecked(units::metric());
    connect(unit_oz_, &QPushButton::clicked, this, [this] { set_units(false); });
    connect(unit_ml_, &QPushButton::clicked, this, [this] { set_units(true); });
    h->addWidget(segment({unit_oz_, unit_ml_}));

    // The robot's bowl, as lab37's BowlSize; each size's measurements are in the drawer.
    {
        const QString picked = bowl_prefs::selected_name();
        const auto &sizes = compiled_bowl_sizes();
        std::vector<QPushButton *> buttons;
        for (int i = 0; i < static_cast<int>(sizes.size()); ++i) {
            QPushButton *b = make_toggle(qs(sizes[i].label));
            b->setToolTip(QString("Plan for the %1 bowl (%2), as a robot whose bowl_size is "
                                  "%2. Its bowl and lid are under Settings → Bowl & lid.")
                              .arg(qs(sizes[i].label), qs(sizes[i].name)));
            if (qs(sizes[i].name) == picked) bowl_index_ = i;
            connect(b, &QPushButton::clicked, this, [this, i] { set_bowl_size(i); });
            buttons.push_back(b);
        }
        for (int i = 0; i < static_cast<int>(buttons.size()); ++i)
            buttons[i]->setChecked(i == bowl_index_);
        bowl_buttons_ = buttons;
        h->addWidget(segment(buttons));
    }
    h->addSpacing(space::sm);

    issues_ = new QPushButton;
    issues_->setObjectName("issues");
    issues_->setCursor(Qt::PointingHandCursor);
    issues_->setVisible(!menu_issues_.isEmpty());
    issues_->setText(QString("%1 menu issue%2")
                         .arg(menu_issues_.size())
                         .arg(menu_issues_.size() == 1 ? "" : "s"));
    issues_->setToolTip(menu_issues_.join("\n"));
    connect(issues_, &QPushButton::clicked, this, &MainWindow::show_issues);
    h->addWidget(issues_);

    // Loud on purpose: least-squares or out-of-date curves change every number shown.
    fit_state_ = new QPushButton;
    fit_state_->setObjectName("issues");
    fit_state_->setCursor(Qt::PointingHandCursor);
    fit_state_->setVisible(false);
    connect(fit_state_, &QPushButton::clicked, this, &MainWindow::show_fit_state);
    h->addWidget(fit_state_);

    // As loud: a tuned curve changes every bowl it is in, and is easy to forget.
    tuned_state_ = new QPushButton;
    tuned_state_->setObjectName("issues");
    tuned_state_->setCursor(Qt::PointingHandCursor);
    tuned_state_->setVisible(false);
    connect(tuned_state_, &QPushButton::clicked, this,
            [this] { show_settings_page(measurements_page_); });
    h->addWidget(tuned_state_);

    estimates_ = new QPushButton;
    estimates_->setObjectName("estimates");
    estimates_->setCursor(Qt::PointingHandCursor);
    estimates_->setVisible(false);
    connect(estimates_, &QPushButton::clicked, this, [this] {
        QMenu menu(this);
        QAction *title = menu.addAction("This bowl rests on these estimates:");
        title->setEnabled(false);
        menu.addSeparator();
        for (const Estimate &e : estimates_list_) {
            QAction *a = menu.addAction(e.text);
            if (e.go) connect(a, &QAction::triggered, this, e.go);
            else a->setEnabled(false);
        }
        menu.exec(estimates_->mapToGlobal(QPoint(0, estimates_->height())));
    });
    h->addWidget(estimates_);

    portioning_ = new QPushButton("Dynamic Portioning  →");
    portioning_->setObjectName("primary");
    portioning_->setToolTip("See how the robot portions this bowl: legacy portioning, which "
                            "tops it up to a weight floor, and Volume fill, which fills it by "
                            "volume.");
    connect(portioning_, &QPushButton::clicked, this, &MainWindow::show_dynamic_portioning);
    h->addWidget(portioning_);

    settings_ = make_toggle("⚙  Settings");
    settings_->setToolTip("Bowl and lid, dispense variation, mounding, compression, "
                          "measurement data and ingredient names.");
    connect(settings_, &QPushButton::clicked, this, [this](bool on) { open_settings(on); });
    h->addWidget(settings_);

    about_ = new QPushButton("About");
    about_->setObjectName("quiet");
    about_->setToolTip(QString(kIntroText).arg(units::suffix()));
    connect(about_, &QPushButton::clicked, this, [this] {
        QMessageBox box(this);
        box.setWindowTitle("About Crystal Bowl");
        box.setTextFormat(Qt::RichText);
        box.setText(QString(kIntroText).arg(units::suffix()));
        box.exec();
    });
    h->addWidget(about_);

    theme_ = new QPushButton("Theme");
    theme_->setObjectName("quiet");
    theme_->setToolTip("Switch between the light and dark palettes");
    connect(theme_, &QPushButton::clicked, this, &MainWindow::toggle_theme);
    h->addWidget(theme_);
    return header;
}

void MainWindow::show_fit_state()
{
    QMessageBox box(this);
    box.setWindowTitle("Fitted curves");
    box.setIcon(QMessageBox::Warning);
    box.setText(fit_message_);
    box.setInformativeText(QString("From the project folder, run:\n\n    %1\n\nthen press Reload under "
                                   "Settings \u2192 Measurements (or restart). The fit takes about a minute "
                                   "and needs Python with the project's dev dependencies (uv sync).")
                               .arg(qs(refit_command())));
    box.exec();
}

void MainWindow::load_fitted()
{
    FittedCurves fitted;
    std::string err;
    if (!load_fitted_curves(ss(asset_dir_ + "/data/fitted_curves.json"), fitted, &err))
        fit_message_ = qs(err);
    curves_.set_fitted(fitted);
    const FitStatus status = fit_status(curves_);
    if (err.empty()) fit_message_ = qs(fit_status_message(status, curves_.fitted()));
    if (!fit_state_) return;
    fit_state_->setVisible(!fit_message_.isEmpty());
    fit_state_->setText(status.state == FitState::Stale ? "Fitted curves out of date"
                                                        : "Curves not fitted");
    fit_state_->setToolTip(fit_message_);
}

void MainWindow::load_tuned()
{
    std::map<std::string, TunedCurve> tuned;
    const QVariantMap saved = QSettings().value("curves/tuned").toMap();
    for (auto it = saved.begin(); it != saved.end(); ++it) {
        const QVariantList v = it.value().toList();
        if (v.size() == 2)
            tuned[ss(it.key())] = {v[0].toDouble() / CurveSet::kMlPerFlOz, v[1].toDouble()};
    }
    curves_.set_tuned(std::move(tuned));
}

void MainWindow::store_tuned(std::map<std::string, TunedCurve> tuned)
{
    QVariantMap saved;   // in ml, as the Catalog and the Curve Tuner give them
    for (const auto &[name, t] : tuned)
        saved[qs(name)] = QVariantList{t.K * CurveSet::kMlPerFlOz, t.p};
    QSettings().setValue("curves/tuned", saved);
    curves_.set_tuned(std::move(tuned));
    update_tuned_state();
    mark_settings();
    recompute();
}

void MainWindow::update_tuned_state()
{
    int n = 0;
    for (const auto &[name, t] : curves_.tuned())
        if (const Fit *f = curves_.fit(name); f && f->tuned) ++n;
    tuned_state_->setVisible(n > 0);
    tuned_state_->setText(n == 1 ? QString("1 curve tuned by hand")
                                 : QString("%1 curves tuned by hand").arg(n));
    tuned_state_->setToolTip("Every bowl uses these in place of the fitted curves. "
                             "Settings \u2192 Measurements resets them.");
}

void MainWindow::fill_tuned_rows()
{
    // A fresh grid each time; the old one may hold the button that asked for this.
    auto *layout = tuned_rows_->layout();
    while (QLayoutItem *item = layout->takeAt(0)) {
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }
    auto *grid_host = new QWidget;
    grid_host->setObjectName("clear");
    auto *grid = new QGridLayout(grid_host);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(space::sm);
    grid->setVerticalSpacing(space::xs);
    grid->setColumnStretch(0, 1);
    layout->addWidget(grid_host);

    const QStringList headers = {"Ingredient", "ml_at_1_g", "volume_exponent", "Fitted", ""};
    for (int c = 0; c < headers.size(); ++c)
        grid->addWidget(section_label(headers[c]), 0, c);

    // Every ingredient with a curve of its own, then any unmeasured one tuned on its
    // group's typical curve (from the Curve Tuner).
    std::vector<std::string> names = curves_.ingredients();
    for (const auto &[name, t] : curves_.tuned())
        if (!curves_.untuned_fit(name)) names.push_back(name);

    int r = 1;
    for (const std::string &name : names) {
        const Fit *base = curves_.tuning_base(name);
        const Fit *now = curves_.fit(name);
        if (!base || !now) continue;
        auto *label = new QLabel(qs(name));
        auto *k = make_spin(0.001, 100, 0.01, 4);
        k->setValue(now->K * CurveSet::kMlPerFlOz);
        k->setToolTip("ml at 1 g: the curve's scale");
        auto *p = make_spin(0.1, 3, 0.005, 4);
        p->setValue(now->p);
        p->setToolTip("How volume grows with mass: 1 is proportional, below 1 compacts");
        auto *fitted = make_label(QString("%1 · %2")
                                      .arg(base->K * CurveSet::kMlPerFlOz, 0, 'f', 4)
                                      .arg(base->p, 0, 'f', 4),
                                  "note");
        const bool measured = curves_.untuned_fit(name) != nullptr;
        fitted->setToolTip(!measured ? QString("Nothing measured: the typical %1 curve")
                                           .arg(qs(curves_.group_of(name)))
                           : base->fitted ? QString("From data/fitted_curves.json")
                                          : QString("Least squares on this ingredient's own points"));
        auto *reset = new QPushButton(QString::fromUtf8("↺"));
        reset->setObjectName("quiet");
        reset->setToolTip("Back to the fitted curve");
        reset->setVisible(now->tuned);

        // Back at the fitted values, to the boxes' precision, the curve is untuned.
        auto apply = [this, name, k, p, reset, label] {
            const Fit *base = curves_.tuning_base(name);
            if (!base) return;
            auto tuned = curves_.tuned();
            std::erase_if(tuned, [&](const auto &e) { return iequals(e.first, name); });
            const bool same = std::abs(k->value() - base->K * CurveSet::kMlPerFlOz) < 5e-5
                              && std::abs(p->value() - base->p) < 5e-5;
            if (!same) tuned[name] = {k->value() / CurveSet::kMlPerFlOz, p->value()};
            reset->setVisible(!same);
            label->setStyleSheet(same ? QString() : QString("color: %1").arg(theme::palette().accent.name()));
            store_tuned(std::move(tuned));
        };
        connect(k, &QDoubleSpinBox::valueChanged, this, apply);
        connect(p, &QDoubleSpinBox::valueChanged, this, apply);
        connect(reset, &QPushButton::clicked, this, [this, name] {
            auto tuned = curves_.tuned();
            std::erase_if(tuned, [&](const auto &e) { return iequals(e.first, name); });
            store_tuned(std::move(tuned));
            fill_tuned_rows();
        });
        if (now->tuned) label->setStyleSheet(QString("color: %1").arg(theme::palette().accent.name()));

        grid->addWidget(label, r, 0);
        grid->addWidget(k, r, 1);
        grid->addWidget(p, r, 2);
        grid->addWidget(fitted, r, 3);
        grid->addWidget(reset, r, 4);
        ++r;
    }
    update_tuned_state();
}

void MainWindow::paste_tuned()
{
    // One JSON object per line, as the Curve Tuner's "Edited curves" box gives them; a
    // JSON array of the same objects works too.
    const QString text = QApplication::clipboard()->text().trimmed();
    QList<QJsonObject> objects;
    if (const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8()); doc.isArray()) {
        for (const QJsonValue &v : doc.array())
            if (v.isObject()) objects << v.toObject();
    } else {
        for (const QString &line : text.split('\n', Qt::SkipEmptyParts)) {
            const QJsonDocument d = QJsonDocument::fromJson(line.trimmed().toUtf8());
            if (d.isObject()) objects << d.object();
        }
    }

    auto tuned = curves_.tuned();
    QStringList taken, skipped;
    for (const QJsonObject &o : objects) {
        const std::string name = ss(o.value("name").toString());
        const double ml = o.value("ml_at_1_g").toDouble(), exponent = o.value("volume_exponent").toDouble();
        if (name.empty() || !(ml > 0) || !(exponent > 0)) continue;
        // Under the app's own spelling, so the row shows it.
        std::string key = name;
        for (const std::string &n : curves_.ingredients())
            if (iequals(n, name)) key = n;
        if (!curves_.tuning_base(key)) {
            skipped << qs(name);
            continue;
        }
        std::erase_if(tuned, [&](const auto &e) { return iequals(e.first, key); });
        tuned[key] = {ml / CurveSet::kMlPerFlOz, exponent};
        taken << qs(key);
    }
    if (taken.isEmpty() && skipped.isEmpty()) {
        QMessageBox::information(this, "Nothing to paste",
                                 "The clipboard holds no curves. In the Curve Tuner, press Copy "
                                 "under Edited curves, then paste here.");
        return;
    }
    store_tuned(std::move(tuned));
    fill_tuned_rows();
    if (!skipped.isEmpty())
        QMessageBox::warning(this, "Some curves were not tuned",
                             QString("No curve in the app goes by %1, so %2 left as %3. Tuned: %4.")
                                 .arg(skipped.join(", "),
                                      skipped.size() == 1 ? "it was" : "they were",
                                      skipped.size() == 1 ? "it is" : "they are",
                                      taken.isEmpty() ? QString("none") : taken.join(", ")));
}

void MainWindow::show_issues()
{
    QMessageBox box(this);
    box.setWindowTitle("Menu issues");
    box.setIcon(QMessageBox::Information);
    box.setText("These menus loaded, but some of their data looks stale. The items "
                "listed were left out of the simulation.");
    box.setInformativeText("Fix them in the menu export; the notice clears once the "
                           "export stops producing them.");
    box.setDetailedText(menu_issues_.join("\n"));
    box.exec();
}

QWidget *MainWindow::build_controls()
{
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setMinimumWidth(360);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *host = new QWidget;
    host->setObjectName("clear");
    auto *col = new QVBoxLayout(host);
    // A panel border sitting exactly on the scroll area's edge can lose its outer
    // pixel column to rounding at fractional display scales, which shows on the
    // coloured verdict border. A small inset keeps every border inside the viewport.
    col->setContentsMargins(kEdgeInset, kEdgeInset, space::md, kEdgeInset);
    col->setSpacing(space::md);

    // ---- the recipe: what goes in the bowl. Everything a chef plans with is here
    // or in the finished-bowl table; the model's settings are in the drawer.
    QVBoxLayout *v = nullptr;
    col->addWidget(titled_panel("Recipe", v));

    brand_ = make_combo();
    connect(brand_, &QComboBox::currentIndexChanged, this, &MainWindow::on_brand_changed);
    v->addWidget(field("Brand", brand_));

    recipe_ = make_combo();
    connect(recipe_, &QComboBox::currentIndexChanged, this, &MainWindow::on_recipe_changed);
    v->addWidget(field("Recipe", recipe_));
    recipe_note_ = make_label("", "note");
    v->addWidget(recipe_note_);

    for (int i = 0; i < 2; ++i) {
        QComboBox *&box = (i == 0 ? base1_ : base2_);
        box = make_combo();
        connect(box, &QComboBox::currentIndexChanged, this,
                &MainWindow::on_selection_changed);
    }
    v->addLayout(field_row({field("Base", base1_), field("Second base", base2_)}));
    split_ = new QCheckBox("Split the two bases 50:50");
    split_->setChecked(true);
    split_->setToolTip("The menu's ProportionalReductionForPortionTarget rule: halve each "
                       "base, then floor it at per_portion_minimum_weight_g. Off, both "
                       "bases start at their full portion. The real rule only fires for "
                       "the menu items it lists.");
    connect(split_, &QCheckBox::toggled, this, &MainWindow::on_selection_changed);
    v->addWidget(split_);

    // Ingredients as chips; "+ Add" offers only what this brand's menu carries.
    auto picker = [&](const QString &caption, const QString &noun, ChipPicker *&out,
                      QStringList *picked) {
        v->addSpacing(space::xs);
        v->addWidget(section_label(caption));
        out = new ChipPicker(noun);
        out->set_swatches([](const QString &name) { return theme::food_colour(name, 2); });
        connect(out, &ChipPicker::changed, this, [this, picked](const QStringList &now) {
            *picked = now;
            on_selection_changed();
        });
        v->addWidget(out);
    };
    picker("Proteins \u00B7 up to 2", "protein", protein_chips_, &picked_proteins_);
    picker("Toppings", "topping", topping_chips_, &picked_toppings_);
    // Sauces go in cups, never into the bowl: each one picked is a cup that takes
    // room from the food.
    picker(QString("Sauces \u00B7 up to %1 \u00B7 one cup each").arg(SauceCups::kMax),
           "sauce", sauce_chips_, &picked_sauces_);
    sauce_chips_->set_limit(SauceCups::kMax);

    // ---- the dispense model's one recipe-level input ----------------------
    QFrame *model_panel = titled_panel("Legacy portioning", v);
    floor_panel_title_ = model_panel->findChild<QLabel *>();
    floor_ = make_spin(0, 5000, 5, 0);
    floor_->setToolTip("The weight the bowl is topped up to (minimum_product_weight_g), "
                       "matched from the menu's rules. A value you type stays until you "
                       "change brand or go back to the menu's.");
    // Programmatic updates are signal-blocked, so this only fires for typed values.
    connect(floor_, &QDoubleSpinBox::valueChanged, this, [this](double val) {
        floor_override_ = val;
        apply_floor();
        recompute();
    });
    // Volume Fill goes by volume alone, so the floor is hidden while it runs.
    floor_fields_ = new QWidget;
    floor_fields_->setObjectName("clear");
    auto *ffl = new QVBoxLayout(floor_fields_);
    ffl->setContentsMargins(0, 0, 0, 0);
    ffl->setSpacing(space::md);
    ffl->addWidget(field("Weight floor (g)", floor_));
    auto *floor_row = new QHBoxLayout;
    floor_note_ = make_label("", "note");
    floor_row->addWidget(floor_note_, 1);
    floor_reset_ = new QPushButton("Use the menu's");
    floor_reset_->setObjectName("quiet");
    floor_reset_->setVisible(false);
    connect(floor_reset_, &QPushButton::clicked, this, [this] {
        floor_override_.reset();
        apply_floor();
        recompute();
    });
    floor_row->addWidget(floor_reset_, 0, Qt::AlignTop);
    ffl->addLayout(floor_row);
    v->addWidget(floor_fields_);

    // Volume Fill's two knobs: what counts as fitting, and how far it may step down.
    volume_fields_ = new QWidget;
    volume_fields_->setObjectName("clear");
    auto *vfl = new QVBoxLayout(volume_fields_);
    vfl->setContentsMargins(0, space::xs, 0, 0);
    vfl->setSpacing(space::md);
    {
        QSettings prefs;
        fit_pct_ = make_spin(50, 110, 1, 0);
        fit_pct_->setSuffix(" %");
        fit_pct_->setValue(prefs.value("volume_fill/fit_pct", 100).toDouble());
        fit_pct_->setToolTip("How full the food may get: 100% is the whole food room. Lower "
                             "it to leave headroom when real bowls run fuller than predicted.");
        min_pct_ = make_spin(0, 100, 5, 0);
        min_pct_->setSuffix(" %");
        min_pct_->setValue(prefs.value("volume_fill/min_pct", 70).toDouble());
        min_pct_->setToolTip("When a bowl is over, bases and toppings step down by their "
                             "step_g but never below this share of their recipe portion. "
                             "Proteins are never stepped down.");
        connect(fit_pct_, &QDoubleSpinBox::valueChanged, this, [this](double val) {
            QSettings().setValue("volume_fill/fit_pct", val);
            recompute();
        });
        connect(min_pct_, &QDoubleSpinBox::valueChanged, this, [this](double val) {
            QSettings().setValue("volume_fill/min_pct", val);
            recompute();
        });
    }
    vfl->addLayout(field_row({field("Fit within (food room)", fit_pct_),
                              field("Step down no lower than", min_pct_)}));
    volume_fields_->setVisible(false);
    v->addWidget(volume_fields_);
    col->addWidget(model_panel);

    col->addStretch(1);
    scroll->setWidget(host);
    return scroll;
}

QWidget *MainWindow::build_settings()
{
    auto *pane = new QWidget;
    pane->setObjectName("clear");
    auto *outer = new QVBoxLayout(pane);
    outer->setContentsMargins(kEdgeInset, kEdgeInset, kEdgeInset, kEdgeInset);
    outer->setSpacing(0);
    QFrame *panel = make_panel();
    outer->addWidget(panel);
    auto *pv = new QVBoxLayout(panel);
    pv->setContentsMargins(space::xl, space::lg, space::xl, space::lg);
    pv->setSpacing(space::lg);
    auto *head = new QHBoxLayout;
    head->setSpacing(space::lg);
    auto *titles = new QVBoxLayout;
    titles->setSpacing(space::xs);
    titles->addWidget(make_label("Settings", "heading"));
    settings_summary_ = make_label("", "note");
    settings_summary_->setToolTip("The bowl on screen, recomputed as you change settings.");
    titles->addWidget(settings_summary_);
    head->addLayout(titles, 1);
    auto *back = new QPushButton("←  Back");
    back->setObjectName("primary");
    connect(back, &QPushButton::clicked, this, [this] { open_settings(false); });
    head->addWidget(back, 0, Qt::AlignTop);
    pv->addLayout(head);

    auto *body = new QHBoxLayout;
    body->setSpacing(space::xl);
    auto *nav = new QVBoxLayout;
    nav->setSpacing(2);
    auto *pages = new QStackedWidget;
    pages->setObjectName("clear");
    body->addLayout(nav);
    body->addWidget(pages, 1);
    pv->addLayout(body, 1);

    // One page per concern: a nav button, a scrolling body, and a reset for the
    // page's settings. Returns the layout the page's content goes into.
    auto add_page = [&](const QString &title, const QString &blurb,
                        const QString &nav_title = {}) {
        const int index = pages->count();
        auto *button = new QPushButton(
            QString(nav_title.isEmpty() ? title : nav_title).replace("&", "&&"));
        button->setObjectName("nav");
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        connect(button, &QPushButton::clicked, this, [this, pages, index] {
            pages->setCurrentIndex(index);
            for (size_t i = 0; i < settings_nav_.size(); ++i)
                settings_nav_[i]->setChecked(static_cast<int>(i) == index);
            QSettings().setValue("ui/settings_page", index);
        });
        nav->addWidget(button);
        settings_nav_.push_back(button);

        auto *scroll = new QScrollArea;
        scroll->setObjectName("drawerPage");
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *host = new QWidget;
        host->setObjectName("clear");
        auto *v = new QVBoxLayout(host);
        v->setContentsMargins(0, 0, space::sm, 0);
        // A readable measure: fields stay a comfortable width on a wide screen.
        host->setMaximumWidth(820);
        v->setSpacing(space::md);
        auto *top = new QHBoxLayout;
        top->addWidget(make_label(QString(title).replace("&", "&amp;"), "heading"), 1);
        auto *reset = new QPushButton("Reset");
        reset->setObjectName("quiet");
        reset->setToolTip("Put this page's settings back to their defaults");
        connect(reset, &QPushButton::clicked, this, [this, index] { reset_settings(index); });
        top->addWidget(reset);
        settings_resets_.push_back(reset);
        v->addLayout(top);
        if (!blurb.isEmpty()) v->addWidget(make_label(blurb, "note"));
        scroll->setWidget(host);
        pages->addWidget(scroll);
        return std::pair{v, index};
    };
    nav->addStretch(1);   // re-added below, after the buttons

    // A setting the drawer can mark as changed and put back. `fallback` gives the
    // default at the time it is asked for, so a unit switch cannot make it stale.
    auto track = [this](int page, QWidget *w, std::function<bool()> changed,
                        std::function<void()> restore) {
        settings_tracked_.push_back({page, std::move(changed), std::move(restore)});
        if (auto *sp = qobject_cast<QDoubleSpinBox *>(w))
            connect(sp, &QDoubleSpinBox::valueChanged, this, [this] { mark_settings(); });
        else if (auto *cb = qobject_cast<QCheckBox *>(w))
            connect(cb, &QCheckBox::toggled, this, [this] { mark_settings(); });
        else if (auto *b = qobject_cast<QPushButton *>(w))
            connect(b, &QPushButton::toggled, this, [this] { mark_settings(); });
    };
    // Compared at the box's own precision: 32 oz shows as 946 ml, not 946.35.
    auto track_spin = [&](int page, QDoubleSpinBox *sp, std::function<double()> fallback) {
        track(page, sp,
              [sp, fallback] {
                  const double scale = std::pow(10.0, sp->decimals());
                  return std::fabs(sp->value() - std::round(fallback() * scale) / scale) > 1e-9;
              },
              [sp, fallback] { sp->setValue(fallback()); });
    };
    auto track_check = [&](int page, QCheckBox *cb, bool fallback) {
        track(page, cb, [cb, fallback] { return cb->isChecked() != fallback; },
              [cb, fallback] { cb->setChecked(fallback); });
    };
    QSettings prefs;
    // Spin boxes that remember themselves under `key`.
    auto dim = [&](const QString &key, double def, double lo, double hi, int dp,
                   const char *suffix) {
        QDoubleSpinBox *sp = make_spin(lo, hi, dp ? 0.5 : 1, dp);
        sp->setSuffix(suffix);
        sp->setValue(prefs.value(key, def).toDouble());
        connect(sp, &QDoubleSpinBox::valueChanged, this, [this, key](double val) {
            QSettings().setValue(key, val);
            recompute();
        });
        return sp;
    };
    const BowlGeometry measured;

    // ---- Bowl & lid --------------------------------------------------------
    {
        auto [v, page] = add_page("Bowl & lid",
                                  "Each bowl size's bowl and lid, and the sauce cups they share. "
                                  "Pick the size on the main page. The functional fill is the "
                                  "line food is judged against.");
        heights_ = new QCheckBox("Judge fit by height under the lid");
        heights_->setChecked(prefs.value("geometry/enabled", true).toBool());
        heights_->setToolTip("Chunky pieces need room below the lid, not just their volume. "
                             "Each sauce cup takes its whole charge either way.");
        v->addWidget(heights_);
        track_check(page, heights_, true);
        connect(heights_, &QCheckBox::toggled, this, [this](bool on) {
            QSettings().setValue("geometry/enabled", on);
            recompute();
        });
        geometry_note_ = make_label("", "note");
        v->addWidget(geometry_note_);

        // One section per lab37 BowlSize, its fields named as in the Catalog's
        // volume_settings/bowls/<BowlSize> entry.
        for (const BowlSize &compiled : compiled_bowl_sizes()) {
            const BowlSize saved = bowl_prefs::saved(compiled);
            BowlSizeControls c{.compiled = compiled};
            auto size_dim = [&](const char *f, double saved_mm, double def, double hi,
                                const QString &tip) {
                QDoubleSpinBox *sp = make_spin(0, hi, 0.5, 1);
                sp->setSuffix(" mm");
                sp->setValue(saved_mm);
                sp->setToolTip(tip.arg(def));
                const QString key = bowl_prefs::key(compiled, f);
                connect(sp, &QDoubleSpinBox::valueChanged, this, [this, key](double val) {
                    QSettings().setValue(key, val);
                    recompute();
                });
                track_spin(page, sp, [def] { return def; });
                return sp;
            };
            v->addWidget(section_label(QString("%1 bowl (%2)").arg(qs(compiled.label),
                                                                   qs(compiled.name))));
            const bool metric = units::metric();
            c.capacity = make_spin(1, 6000, metric ? 25 : 1, metric ? 0 : 1);
            c.capacity->setValue(units::from_oz(saved.capacity_oz));
            c.capacity->setToolTip(
                QString("How full a %1 bowl is meant to be: its nominal %1, a fill line a "
                        "little below the rim. Food is judged against this line; the rim "
                        "is the hard limit. lab37 compiles it per bowl size.")
                    .arg(qs(compiled.label)));
            {
                const QString key = bowl_prefs::key(compiled, "capacity_oz");
                // Saved in fl oz, whatever unit is shown; a unit switch blocks this.
                connect(c.capacity, &QDoubleSpinBox::valueChanged, this,
                        [this, key](double val) {
                            QSettings().setValue(key, units::to_oz(val));
                            recompute();
                        });
                const double def_oz = compiled.capacity_oz;
                track_spin(page, c.capacity, [def_oz] { return units::from_oz(def_oz); });
            }
            auto *cap_field = field(QString("Functional fill (%1)").arg(metric ? "ml" : "fl oz"),
                                    c.capacity);
            c.capacity_label = cap_field->findChild<QLabel *>();
            v->addWidget(cap_field);

            c.depth = size_dim("depth_mm", saved.depth_mm, compiled.depth_mm, 200,
                               "Inside depth, floor to rim (measured: %1 mm).");
            c.rim_d = size_dim("rim_diameter_mm", saved.rim_diameter_mm,
                               compiled.rim_diameter_mm, 400,
                               "Inside diameter at the rim (measured: %1 mm).");
            c.floor_d = size_dim("floor_diameter_mm", saved.floor_diameter_mm,
                                 compiled.floor_diameter_mm, 400,
                                 "Inside diameter at the floor (measured: %1 mm).");
            v->addLayout(field_row({field("Depth", c.depth), field("Rim diameter", c.rim_d),
                                    field("Floor diameter", c.floor_d)}));
            c.lid_rise = size_dim("lid_rise_mm", saved.lid_rise_mm, compiled.lid_rise_mm, 50,
                                  "How far the inside of the lid rises above the rim in its "
                                  "centre (measured: about %1 mm).");
            c.lid_plateau_d = size_dim("lid_plateau_diameter_mm",
                                       saved.lid_plateau_diameter_mm,
                                       compiled.lid_plateau_diameter_mm, 400,
                                       "Across the lid's raised centre (measured: about %1 mm).");
            v->addLayout(field_row({field("Lid rises", c.lid_rise),
                                    field("Over a centre of", c.lid_plateau_d)}));
            bowl_sizes_.push_back(c);
        }

        v->addWidget(section_label("Sauce cup"));
        cup_charge_ = dim("cups/charge_ml", SauceCups{}.cup_ml, 0, 250, 0, " ml");
        cup_charge_->setToolTip("Room each sauce cup takes from the food. A lidded cup "
                                "measures about 70 ml; the default 100 ml adds a 30 ml "
                                "reserve, since cups land on top of the food, tilted or on "
                                "edge. lab37 reads it from the Catalog's "
                                "volume_settings.sauce_cup_ml. Scans still count a cup as "
                                "the 70 ml the camera sees.");
        v->addWidget(field("Charge per cup", cup_charge_));
        cup_h_ = dim("cups/height_mm", measured.cup_height_mm, 0, 100, 1, " mm");
        cup_h_->setToolTip("Sauce cup height with its lid on (measured: 30 mm). Only draws "
                           "the cups; the charge sets the room they take.");
        cup_d_ = dim("cups/top_diameter_mm", measured.cup_diameter_mm, 0, 150, 1, " mm");
        cup_d_->setToolTip("Across the lid (measured: 65 mm). The cup tapers to its base. "
                           "Only draws the cups.");
        cup_base_d_ = dim("cups/base_diameter_mm", measured.cup_base_diameter_mm, 0, 150, 1,
                          " mm");
        cup_base_d_->setToolTip("Across the base (measured: 45 mm). Only draws the cups.");
        v->addLayout(field_row({field("Height", cup_h_), field("Lid diameter", cup_d_),
                                field("Base diameter", cup_base_d_)}));
        const std::pair<QDoubleSpinBox *, double> dims[] = {
            {cup_h_, measured.cup_height_mm},
            {cup_d_, measured.cup_diameter_mm}, {cup_base_d_, measured.cup_base_diameter_mm},
            {cup_charge_, SauceCups{}.cup_ml}};
        for (const auto &[sp, def] : dims) track_spin(page, sp, [def] { return def; });
        v->addStretch(1);
    }

    // ---- Dispense ---------------------------------------------------------
    {
        auto [v, page] = add_page("Dispense", "How far the robot misses its targets, and the "
                                              "overfill chance bowls are reported against.");

        v->addWidget(section_label("Overfill risk"));
        risk_pct_ = make_spin(1, 50, 1, 0);
        risk_pct_->setSuffix(" %");
        risk_pct_->setValue(QSettings().value("report/overfill_risk_pct", 10).toDouble());
        risk_pct_->setToolTip("The chance of overfilling the food room a bowl may have before "
                              "it is flagged, in the bowl panel and the brand report. For "
                              "reporting only: Volume Fill still fills to its fit target.");
        connect(risk_pct_, &QDoubleSpinBox::valueChanged, this, [this](double val) {
            QSettings().setValue("report/overfill_risk_pct", val);
            recompute();
        });
        v->addWidget(field("Flag bowls more likely than this to overfill", risk_pct_));
        track_spin(page, risk_pct_, [] { return 10.0; });

        v->addWidget(section_label("Dispense variation"));
        const DispenseVariation def;
        auto pct = [&](const char *key, double fallback, double lo = 0) {
            QDoubleSpinBox *sp = make_spin(lo, 50, 0.5, 1);
            sp->setSuffix(" %");
            // Kept under dispense/, so the measured defaults replaced the placeholders
            // an earlier version saved under uncertainty/.
            sp->setValue(prefs.value(QString("dispense/") + key, fallback * 100).toDouble());
            connect(sp, &QDoubleSpinBox::valueChanged, this, [this, key](double val) {
                QSettings().setValue(QString("dispense/") + key, val);
                recompute();
            });
            track_spin(page, sp, [fallback] { return fallback * 100; });
            return sp;
        };
        disp_base_ = pct("base_pct", def.base);
        disp_protein_ = pct("protein_pct", def.protein);
        disp_topping_ = pct("topping_pct", def.topping);
        for (QDoubleSpinBox *sp : {disp_base_, disp_protein_, disp_topping_})
            sp->setToolTip("One standard deviation of the robot's miss, as a share of the "
                           "target weight.");
        v->addLayout(field_row({field("Base ±", disp_base_), field("Protein ±", disp_protein_),
                                field("Topping ±", disp_topping_)}));
        bias_base_ = pct("base_bias_pct", def.base_bias, -50);
        bias_protein_ = pct("protein_bias_pct", def.protein_bias, -50);
        bias_topping_ = pct("topping_bias_pct", def.topping_bias, -50);
        for (QDoubleSpinBox *sp : {bias_base_, bias_protein_, bias_topping_})
            sp->setToolTip("How far over (or, negative, under) its target the robot "
                           "dispenses on average. Shifts the median bowl and its range; "
                           "the ramp and Volume fill still plan on the targets.");
        v->addLayout(field_row({field("Base bias", bias_base_),
                                field("Protein bias", bias_protein_),
                                field("Topping bias", bias_topping_)}));
        v->addWidget(make_label("Defaults from 90 days of production dispenses (to "
                                "2026-10-12), leaving out spinach and frozen peas, whose "
                                "targets look wrong.", "note"));
        v->addStretch(1);
    }

    // ---- Mounding & chunks --------------------------------------------------
    {
        auto [v, page] = add_page("Mounding & chunks",
                                  "How food piles when it lands, and how far chunky pieces "
                                  "stick up above the food. Turn mounding on from the "
                                  "finished bowl.");
        mound_slope_ = dim("mound/slope_deg", BowlGeometry::kPlaceholderMoundSlope, 0, 80, 0,
                           "°");
        mound_slope_->setToolTip("How steep a pile's sides are, the food's angle of repose; "
                                 "0° is a level fill. Read it off a side-on triage photo. "
                                 "Ingredients can set their own under Ingredients.");
        // Saved as geometry/chunk_proud_pct before the setting took lab37's name.
        piece_share_ = dim("geometry/piece_above_food_pct",
                           prefs.value("geometry/chunk_proud_pct",
                                       BowlGeometry::kPlaceholderPieceAboveFoodShare * 100)
                               .toDouble(),
                           0, 100, 0, " %");
        piece_share_->setToolTip("Share of a chunky piece's height that sticks up above the "
                                 "food around it, which the lid must clear. lab37 reads it "
                                 "from the Catalog's volume_settings.piece_above_food_share.");
        v->addLayout(field_row({field("Default mound slope", mound_slope_),
                                field("Pieces stand above the food by", piece_share_)}));
        track_spin(page, mound_slope_, [] { return BowlGeometry::kPlaceholderMoundSlope; });
        track_spin(page, piece_share_,
                   [] { return BowlGeometry::kPlaceholderPieceAboveFoodShare * 100; });
        auto *per = new QPushButton("Per-ingredient slopes and piece heights…");
        connect(per, &QPushButton::clicked, this, &MainWindow::show_mappings);
        v->addWidget(per);
        v->addStretch(1);
    }

    // ---- Compression --------------------------------------------------------
    {
        auto [v, page] = add_page("Compression",
                                  "Whether the bases are squeezed by what is dispensed on "
                                  "top of them.");
        compress_ = new QCheckBox("Compress the base under the load above it");
        compress_->setChecked(true);
        connect(compress_, &QCheckBox::toggled, this, &MainWindow::on_selection_changed);
        v->addWidget(compress_);
        track_check(page, compress_, true);
        load_transfer_ = make_spin(0, kMaxLoadTransfer, 0.05, 2);
        load_transfer_->setValue(1.0);
        load_transfer_->setToolTip("Share of the topping weight that bears on the base. 1 is "
                                   "the weight alone; above 1 is fitted from scanned bowls, "
                                   "where lid, cups and the drop squash more than weight "
                                   "explains.");
        connect(load_transfer_, &QDoubleSpinBox::valueChanged, this, [this] { recompute(); });
        v->addWidget(field("Load transfer", load_transfer_));
        track_spin(page, load_transfer_, [] { return 1.0; });
        compress_note_ = make_label("", "note");
        v->addWidget(compress_note_);
        v->addStretch(1);
    }

    // ---- Measurements -------------------------------------------------------
    {
        auto [v, page] = add_page("Measurements",
                                  "Every reading lives as a file in data/measurements. "
                                  "Edit or delete files there and reload to correct data.");
        auto *row = new QHBoxLayout;
        row->setSpacing(space::sm);
        auto *upload = new QPushButton("Upload curve CSV…");
        upload->setToolTip("One row per measurement: ingredient, g, ml. The file is copied "
                           "into data/measurements and loaded from there from now on.");
        connect(upload, &QPushButton::clicked, this, &MainWindow::on_upload_csv);
        row->addWidget(upload, 1);
        auto *help = new QPushButton("Format");
        help->setToolTip(qs(CurveSet::format_help()));
        connect(help, &QPushButton::clicked, this, &MainWindow::show_csv_help);
        row->addWidget(help);
        v->addLayout(row);

        auto *bowl_row = new QHBoxLayout;
        bowl_row->setSpacing(space::sm);
        auto *bowls = new QPushButton("Upload bowl data…");
        bowls->setToolTip("One row per scanned bowl: grams per ingredient in dispense "
                          "order, then ml. Single-ingredient rows extend the curves; mixed "
                          "rows check the ranges.");
        connect(bowls, &QPushButton::clicked, this, &MainWindow::on_upload_bowl_data);
        bowl_row->addWidget(bowls, 1);
        auto *bowl_help = new QPushButton("Format");
        bowl_help->setToolTip(qs(bowl_data_format_help()));
        connect(bowl_help, &QPushButton::clicked, this, &MainWindow::show_bowl_help);
        bowl_row->addWidget(bowl_help);
        v->addLayout(bowl_row);

        auto *store_row = new QHBoxLayout;
        store_row->setSpacing(space::sm);
        auto *reload = new QPushButton("Reload");
        reload->setToolTip("Re-read every file in data/measurements, after editing or "
                           "removing data by hand.");
        connect(reload, &QPushButton::clicked, this, &MainWindow::on_reset_curves);
        store_row->addWidget(reload, 1);
        auto *open_dir = new QPushButton("Open folder");
        open_dir->setToolTip("Open data/measurements in the file manager.");
        connect(open_dir, &QPushButton::clicked, this, [this] {
            QDir().mkpath(measurements_dir());
            QDesktopServices::openUrl(QUrl::fromLocalFile(measurements_dir()));
        });
        store_row->addWidget(open_dir, 1);
        v->addLayout(store_row);

        // The camera's zero: what an empty bowl reads. Every scanned volume is
        // corrected by it, so small portions are not under-counted by a fixed few ml.
        empty_bowl_ml_ = make_spin(-30, 30, 0.5, 1);
        empty_bowl_ml_->setSuffix(" ml");
        empty_bowl_ml_->setValue(
            prefs.value("measurements/empty_bowl_ml", kDefaultEmptyBowlMl).toDouble());
        empty_bowl_ml_->setToolTip("What volume-vision reads for an empty bowl (usually -4 "
                                   "to -8 ml). Subtracted from every scanned bowl before "
                                   "curves are fitted. Files with ingredient, g, ml rows are "
                                   "taken as given.");
        connect(empty_bowl_ml_, &QDoubleSpinBox::valueChanged, this, [this](double val) {
            QSettings().setValue("measurements/empty_bowl_ml", val);
            const QStringList problems = reload_measurements();
            if (!problems.isEmpty())
                QMessageBox::warning(this, "Some measurement files could not be loaded",
                                     problems.join("\n"));
            recompute();
        });
        v->addWidget(field("Empty-bowl reading (camera zero)", empty_bowl_ml_));
        track_spin(page, empty_bowl_ml_, [] { return kDefaultEmptyBowlMl; });

        // Both only change how the stored readings are read; the files are never
        // edited, so turning one off brings every reading back.
        auto measurement_toggle = [this](const QString &label, const char *key,
                                         const QString &tip) {
            auto *cb = new QCheckBox(label);
            cb->setChecked(QSettings().value(key, false).toBool());
            cb->setToolTip(tip);
            connect(cb, &QCheckBox::toggled, this, [this, key](bool on) {
                QSettings().setValue(key, on);
                const QStringList problems = reload_measurements();
                if (!problems.isEmpty())
                    QMessageBox::warning(this, "Some measurement files could not be loaded",
                                         problems.join("\n"));
                recompute();
            });
            return cb;
        };
        backfill_ = measurement_toggle(
            "Backfill readings from the test-beans calibration", "measurements/backfill",
            "Rigid test beans cannot compress, so their true volume is proportional to their "
            "mass; any bend in their readings is the camera's. Inverting that bend corrects "
            "every other camera scan (most at small readings, none at the deepest). Needs a "
            "\"test ...\" ladder of at least 5 readings in data/measurements.");
        v->addWidget(backfill_);
        track_check(page, backfill_, false);
        drop_impossible_ = measurement_toggle(
            "Ignore impossible readings", "measurements/drop_impossible",
            "Leave out of the fits any scan reading less than the food's own solid volume "
            "(mass / 1.05 g/ml): a pile cannot take up less room than it is made of. The "
            "test beans are exempt. The files are not changed.");
        v->addWidget(drop_impossible_);
        track_check(page, drop_impossible_, false);
        curve_note_ = make_label("", "note");
        v->addWidget(curve_note_);

        auto *curve_head = new QHBoxLayout;
        curve_head->addWidget(section_label("Measured mass → volume curves"));
        curve_head->addStretch(1);
        curve_filter_ = new CurveFilter;
        curve_head->addWidget(curve_filter_);
        v->addLayout(curve_head);
        curve_chart_ = new CurveChart;
        curve_chart_->setMinimumHeight(300);
        v->addWidget(curve_chart_);
        connect(curve_filter_, &CurveFilter::changed, curve_chart_, &CurveChart::set_hidden);

        measurements_page_ = page;
        auto *tuned_head = new QHBoxLayout;
        tuned_head->addWidget(section_label("Tuned curves"));
        tuned_head->addStretch(1);
        auto *paste = new QPushButton("Paste from Curve Tuner");
        paste->setObjectName("quiet");
        paste->setToolTip("Tune the curves in the Curve Tuner's \"Edited curves\" lines on the "
                          "clipboard: one {\"name\", \"ml_at_1_g\", \"volume_exponent\"} per line.");
        connect(paste, &QPushButton::clicked, this, &MainWindow::paste_tuned);
        tuned_head->addWidget(paste);
        auto *untune = new QPushButton("Reset all");
        untune->setObjectName("quiet");
        untune->setToolTip("Put every curve back to its fitted values");
        connect(untune, &QPushButton::clicked, this, [this] {
            store_tuned({});
            fill_tuned_rows();
        });
        tuned_head->addWidget(untune);
        v->addLayout(tuned_head);
        v->addWidget(make_label("Change an ingredient's ml_at_1_g or volume_exponent to try a curve "
                                "of your own: every bowl uses it in place of the fitted one until "
                                "you reset it. Tuned curves are kept on this computer only, never "
                                "in data/, so refits and --export-volume-fill ignore them.",
                                "note"));
        auto *holder = new QWidget;
        holder->setObjectName("clear");
        auto *hv = new QVBoxLayout(holder);
        hv->setContentsMargins(0, 0, 0, 0);
        v->addWidget(holder);
        tuned_rows_ = holder;
        track(page, holder, [this] { return !curves_.tuned().empty(); },
              [this] {
                  store_tuned({});
                  fill_tuned_rows();
              });
        v->addStretch(1);
    }

    // ---- Ingredients & menu ---------------------------------------------------
    {
        auto [v, page] = add_page("Ingredients & menu",
                                  "How each brand's ingredient names map onto shared names, "
                                  "and what this brand's menu export carries.");
        settings_resets_[page]->setVisible(false);   // nothing here has a default
        auto *names = new QPushButton("Names, kinds, piece heights and slopes…");
        names->setToolTip("Map each menu's spelling of an ingredient onto a common name, "
                          "so brands that call it different things share its cost and "
                          "curve; correct its kind; give chunky ingredients a piece height "
                          "and any ingredient its own mound slope.");
        connect(names, &QPushButton::clicked, this, &MainWindow::show_mappings);
        v->addWidget(names);
        mapping_note_ = make_label("", "note");
        v->addWidget(mapping_note_);
        update_mapping_note();
        v->addWidget(section_label("This brand's menu"));
        brand_note_ = make_label("", "note");
        v->addWidget(brand_note_);
        v->addStretch(1);
    }

    // ---- Robot-dispensed ingredients ---------------------------------------------
    {
        auto [v, page] = add_page(
            "Robot-dispensed ingredients",
            "What is loaded on the robot, station by station, and the sauces it serves. "
            "These make up the <b>Manual Entry</b> brand, where any of them can go in a "
            "bowl as whatever it is set to serve as. Pick a name any brand uses, or type "
            "one in; a name no menu carries takes typical ramp settings for its kind.",
            "Robot stations");

        auto *use = new QPushButton("Build bowls with Manual Entry");
        use->setObjectName("primary");
        use->setToolTip("Switch the Bowl Builder to Manual Entry");
        connect(use, &QPushButton::clicked, this, [this] {
            builder_->select_brand(qs(kManualEntryBrand));
            show_builder();
        });
        auto *top = new QHBoxLayout;
        top->addWidget(use);
        top->addStretch(1);
        v->addLayout(top);

        v->addWidget(section_label("Stations"));
        auto *grid = new QGridLayout;
        grid->setHorizontalSpacing(space::md);
        grid->setVerticalSpacing(space::xs);
        grid->setColumnStretch(1, 1);
        grid->addWidget(make_label("Station", "note"), 0, 0);
        grid->addWidget(make_label("Ingredient", "note"), 0, 1);
        grid->addWidget(make_label("Serves as", "note"), 0, 2);
        station_rows_.assign(ManualEntry::kStations, {});
        for (int i = 0; i < ManualEntry::kStations; ++i) {
            auto *num = make_label(QString::number(i + 1), "note");
            num->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            auto *name = make_combo();
            name->setEditable(true);
            name->setInsertPolicy(QComboBox::NoInsert);
            name->setMaxVisibleItems(20);
            name->lineEdit()->setPlaceholderText("Empty");
            name->completer()->setCompletionMode(QCompleter::PopupCompletion);
            name->completer()->setFilterMode(Qt::MatchContains);
            name->completer()->setCaseSensitivity(Qt::CaseInsensitive);
            auto *kind = make_combo();
            for (const std::string &k : kMappingKinds) kind->addItem(capitalised(qs(k)), qs(k));
            kind->setFixedWidth(130);
            station_rows_[i] = {name, kind};
            grid->addWidget(num, i + 1, 0);
            grid->addWidget(name, i + 1, 1);
            grid->addWidget(kind, i + 1, 2);

            // A new name takes the kind the brands give it; the kind can then be
            // changed on its own.
            auto commit_name = [this, i] {
                const StationRow &row = station_rows_[i];
                const QString text = row.name->currentText().trimmed();
                ManualStation &st = manual_.stations[i];
                if (ss(text) == st.name) return;
                st.name = ss(text);
                st.kind = text.isEmpty() ? std::string() : catalog_kind(menus_, ss(text));
                const QSignalBlocker block(row.kind);
                row.kind->setCurrentIndex(text.isEmpty() ? -1
                                                         : std::max(0, row.kind->findData(qs(st.kind))));
                row.kind->setEnabled(!text.isEmpty());
                row.name->setToolTip(!text.isEmpty() && !contains(ingredient_catalog(menus_), ss(text))
                                         ? "Written in: no brand carries this name, so it "
                                           "takes typical ramp settings for its kind"
                                         : QString());
                apply_manual_entry();
            };
            connect(name, &QComboBox::activated, this, commit_name);
            connect(name->lineEdit(), &QLineEdit::editingFinished, this, commit_name);
            connect(kind, &QComboBox::activated, this, [this, i, kind] {
                if (manual_.stations[i].name.empty()) return;
                manual_.stations[i].kind = ss(kind->currentData().toString());
                apply_manual_entry();
            });
        }
        v->addLayout(grid);

        auto *clear = new QPushButton("Clear all stations…");
        clear->setObjectName("quiet");
        connect(clear, &QPushButton::clicked, this, [this] {
            if (QMessageBox::question(this, "Clear all stations",
                                      "Empty all 19 stations? The sauces and floor stay.")
                != QMessageBox::Yes)
                return;
            manual_.stations.assign(ManualEntry::kStations, {});
            refresh_station_catalog();
            apply_manual_entry();
        });
        auto *clear_row = new QHBoxLayout;
        clear_row->addWidget(clear);
        clear_row->addStretch(1);
        v->addLayout(clear_row);

        v->addWidget(section_label("Sauces"));
        v->addWidget(make_label("Served in cups rather than from a station. A station set "
                                "to serve as a sauce is offered as one too.", "note"));
        manual_sauces_ = new ChipPicker("sauce");
        manual_sauces_->set_write_in(true);
        connect(manual_sauces_, &ChipPicker::changed, this, [this](const QStringList &picked) {
            manual_.sauces = ssl(picked);
            apply_manual_entry();
        });
        v->addWidget(manual_sauces_);

        v->addWidget(section_label("Weight floor"));
        v->addWidget(make_label("The weight every Manual Entry bowl ramps up to under legacy "
                                "portioning. None leaves bowls as built. Volume fill goes "
                                "by volume alone and ignores it.",
                                "note"));
        auto *floor = make_spin(0, 3000, 10, 0);
        floor->setSuffix(" g");
        floor->setSpecialValueText("None");
        floor->setValue(manual_.floor_g);
        floor->setFixedWidth(130);
        connect(floor, &QDoubleSpinBox::valueChanged, this, [this](double g) {
            manual_.floor_g = g;
            apply_manual_entry();
        });
        v->addWidget(floor);
        refresh_station_catalog();

        // ---- Station timing: the line a bowl travels, and times where none is measured.
        v->addWidget(section_label("Station timing"));
        const StationLayout def;
        v->addWidget(make_label(
            QString("Bowl time adds up the conveyor from the first station to the last and each "
                    "stop the bowl makes, with the line to itself. Station times are production "
                    "medians from %1, then %2 (data/dispense_times.csv); the conveyor is %3's "
                    "(data/station_transit.csv). The values below stand in where nothing is "
                    "measured.")
                .arg(qs(def.robots[0]), qs(def.robots[1]), qs(def.line_robot)),
            "note"));
        auto timing = [&](const char *key, double fallback, double lo, double hi, int dp,
                          const char *suffix, const QString &tip) {
            QDoubleSpinBox *sp = make_spin(lo, hi, dp ? 0.1 : 1, dp);
            sp->setSuffix(suffix);
            sp->setFixedWidth(130);
            sp->setToolTip(tip);
            sp->setValue(prefs.value(QString("timing/") + key, fallback).toDouble());
            connect(sp, &QDoubleSpinBox::valueChanged, this, [this, key](double val) {
                QSettings().setValue(QString("timing/") + key, val);
                recompute();
            });
            track_spin(page, sp, [fallback] { return fallback; });
            return sp;
        };
        timing_extra_pct_ = timing("extra_cup_pct", def.extra_cup_share * 100, 0, 300, 0, " %",
                                   "Each portioner cup past the first adds this share of the "
                                   "ingredient's median dispense time.");
        timing_min_visits_ = timing("min_visits", def.min_visits, 1, 1000, 0, "",
                                    "Fewer visits than this on a robot, and the next robot's time is "
                                    "used. Below it on every robot, the most-visited is used and "
                                    "marked.");
        timing_first_ = timing("first_station", def.first_station, 1, 40, 0, "",
                               "The bowl dispenser's station number");
        timing_last_ = timing("last_station", def.last_station, 2, 40, 0, "",
                              "The bowl mover's station number. K119: 21; K115: 23.");
        timing_hop_ = timing("hop_s", def.hop_s, 0, 60, 1, " s",
                             "One position to the next, for positions the line robot never measured");
        timing_bowl_ = timing("bowl_s", def.bowl_s, 0, 120, 1, " s", "Dropping the bowl");
        timing_align_ = timing("alignment_s", def.alignment_s, 0, 120, 1, " s", "The puck alignment check");
        timing_lid_ = timing("lid_s", def.lid_s, 0, 120, 1, " s", "Attaching the lid");
        timing_mover_ = timing("mover_s", def.mover_s, 0, 120, 1, " s", "Moving the bowl off the line");
        timing_ingredient_ = timing("ingredient_s", def.ingredient_s, 0, 120, 1, " s",
                                    "An ingredient with no measured dispense time");
        timing_sauce_ = timing("sauce_s", def.sauce_cup_s, 0, 120, 1, " s",
                               "A sauce with no measured dispense time");
        timing_alignment_ = new QCheckBox("The line checks puck alignment (K115 does at station 2; "
                                          "K119 does not)");
        timing_alignment_->setChecked(prefs.value("timing/alignment_check", def.alignment_check).toBool());
        connect(timing_alignment_, &QCheckBox::toggled, this, [this](bool on) {
            QSettings().setValue("timing/alignment_check", on);
            recompute();
        });
        track_check(page, timing_alignment_, def.alignment_check);

        auto *tgrid = new QGridLayout;
        tgrid->setHorizontalSpacing(space::lg);
        tgrid->setVerticalSpacing(space::sm);
        const std::vector<std::pair<QString, QDoubleSpinBox *>> fields = {
            {"Extra portioner cup", timing_extra_pct_}, {"Fewest visits to trust", timing_min_visits_},
            {"First station", timing_first_},           {"Last station", timing_last_},
            {"Conveyor hop", timing_hop_},               {"Bowl drop", timing_bowl_},
            {"Alignment check", timing_align_},          {"Lid", timing_lid_},
            {"Bowl mover", timing_mover_},               {"Ingredient (no data)", timing_ingredient_},
            {"Sauce (no data)", timing_sauce_}};
        for (int i = 0; i < static_cast<int>(fields.size()); ++i)
            tgrid->addWidget(field(fields[i].first, fields[i].second), i / 3, i % 3);
        tgrid->setColumnStretch(3, 1);
        v->addLayout(tgrid);
        v->addWidget(timing_alignment_);
        v->addStretch(1);
    }

    // ---- Volume per gram --------------------------------------------------------
    // Last in the list, so the saved page index and the estimate links keep pointing at
    // the pages they always have.
    {
        auto [v, page] = add_page(
            "Volume per gram",
            "How much room a gram of each of this brand's ingredients takes, and what its "
            "ramp step adds. A gram of romaine takes several times the room of a gram of "
            "rice, so equal gram steps grow a bowl unevenly; the last column is the step "
            "that would make every ingredient add the same volume. Everything is read at "
            "the ingredient's menu portion, where its ramp starts, with nothing pressing "
            "on it: the curves bend, so a gram is worth a little less further up the ramp.");
        // A wide table: let this page use more of the window than the reading measure.
        v->parentWidget()->setMaximumWidth(1180);
        step_target_ml_ = make_spin(1, 200, 1, 1);
        step_target_ml_->setSuffix(" ml");
        step_target_ml_->setFixedWidth(130);
        step_target_ml_->setValue(prefs.value("steps/target_ml", 10.0).toDouble());
        step_target_ml_->setToolTip("The volume every ingredient's step should add. The last "
                                    "column is the step, in grams, that adds it.");
        connect(step_target_ml_, &QDoubleSpinBox::valueChanged, this, [this](double ml) {
            QSettings().setValue("steps/target_ml", ml);
            update_step_table();
        });
        track_spin(page, step_target_ml_, [] { return 10.0; });

        auto csv = [this] {
            const Menu *m = menu();
            if (!m) return std::string();
            const double target = step_target_ml_->value();
            return step_table_csv(m->brand, step_table(*m, curves_, target), target);
        };
        auto *copy = new QPushButton("Copy CSV");
        copy->setToolTip("Copy this brand's table to the clipboard, for a spreadsheet");
        connect(copy, &QPushButton::clicked, this,
                [csv] { QApplication::clipboard()->setText(qs(csv())); });
        auto *save = new QPushButton("Save CSV…");
        connect(save, &QPushButton::clicked, this, [this, csv] {
            const Menu *m = menu();
            if (!m) return;
            const QString suggested = QString("%1-volume-per-gram.csv")
                                          .arg(qs(m->brand).replace(' ', '-').toLower());
            const QString path = QFileDialog::getSaveFileName(this, "Save volume per gram",
                                                              suggested, "CSV (*.csv)");
            if (path.isEmpty()) return;
            if (!write_text(ss(path), csv()))
                QMessageBox::warning(this, "Could not save", "Could not write " + path);
        });
        auto *catalog = new QPushButton("Copy Catalog curves");
        catalog->setToolTip("Copy each production spelling's curve as the Catalog's volume_curve "
                            "takes it (tab-separated: ingredient_name, kind, ml_at_1_g, "
                            "volume_exponent). The same values --export-volume-fill writes.");
        connect(catalog, &QPushButton::clicked, this, [this] {
            const Menu *m = menu();
            if (!m) return;
            QApplication::clipboard()->setText(
                qs(catalog_curves_tsv(step_table(*m, curves_, step_target_ml_->value()))));
        });
        auto *row = new QHBoxLayout;
        row->setSpacing(space::sm);
        row->addWidget(field("Volume per step", step_target_ml_));
        row->addStretch(1);
        row->addWidget(catalog, 0, Qt::AlignBottom);
        row->addWidget(copy, 0, Qt::AlignBottom);
        row->addWidget(save, 0, Qt::AlignBottom);
        v->addLayout(row);

        step_table_ = new QTableWidget(0, 12);
        step_table_->setObjectName("breakdown");
        step_table_->setShowGrid(false);
        step_table_->verticalHeader()->setVisible(false);
        step_table_->verticalHeader()->setDefaultSectionSize(32);
        step_table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
        step_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        step_table_->setSelectionMode(QAbstractItemView::NoSelection);
        step_table_->setFocusPolicy(Qt::NoFocus);
        // The page scrolls, not the table: it is sized to its rows in update_step_table.
        step_table_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        step_table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        step_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        v->addWidget(step_table_);
        step_note_ = make_label("", "note");
        v->addWidget(step_note_);
        v->addStretch(1);
    }

    // ---- Portioner cups -------------------------------------------------------
    // After Volume per gram, so the saved page index keeps pointing where it did.
    {
        auto [v, page] = add_page(
            "Portioner cups",
            "Each station dispenses into a portioner cup under its auger before the bowl "
            "arrives, then tips it into the bowl. A portion that fits in one cup is ready and "
            "waiting; one that needs a second cup cannot be filled ahead, and the bowl waits "
            "while the cup is refilled. A cup is full at the volume threshold or the weight "
            "limit, whichever comes first. Portions are read from each ingredient's curve "
            "unloaded, as the food sits loose in the cup.");
        v->parentWidget()->setMaximumWidth(1180);
        const PortionerSettings def;
        portioner_ml_ = make_spin(50, 5000, 1, 0);
        portioner_ml_->setSuffix(" ml");
        portioner_ml_->setFixedWidth(130);
        portioner_ml_->setValue(prefs.value("portioner/capacity_ml", def.capacity_ml).toDouble());
        portioner_ml_->setToolTip("The portioner cup's volume, to the brim");
        portioner_pct_ = make_spin(10, 100, 1, 0);
        portioner_pct_->setSuffix(" %");
        portioner_pct_->setFixedWidth(130);
        portioner_pct_->setValue(prefs.value("portioner/fill_pct", def.fill_share * 100).toDouble());
        portioner_pct_->setToolTip("How full a cup may be before the portion is counted as needing "
                                   "another. Portions past it are flagged in the bowl, the report and "
                                   "the table below.");
        portioner_g_ = make_spin(0, 5000, 5, 0);
        portioner_g_->setSuffix(" g");
        portioner_g_->setSpecialValueText("No limit");
        portioner_g_->setFixedWidth(130);
        portioner_g_->setValue(prefs.value("portioner/max_g", def.max_g).toDouble());
        portioner_g_->setToolTip("The most food one cup may carry: past it the portioner hardware "
                                 "has trouble, so the portion is counted as needing another cup "
                                 "however much room is left. 0 for no limit.");
        portioner_usable_ = make_label("", "note");
        auto changed = [this](const char *key) {
            return [this, key](double val) {
                QSettings().setValue(QString("portioner/") + key, val);
                recompute();
            };
        };
        connect(portioner_ml_, &QDoubleSpinBox::valueChanged, this, changed("capacity_ml"));
        connect(portioner_pct_, &QDoubleSpinBox::valueChanged, this, changed("fill_pct"));
        connect(portioner_g_, &QDoubleSpinBox::valueChanged, this, changed("max_g"));
        track_spin(page, portioner_ml_, [] { return PortionerSettings{}.capacity_ml; });
        track_spin(page, portioner_pct_, [] { return PortionerSettings{}.fill_share * 100; });
        track_spin(page, portioner_g_, [] { return PortionerSettings{}.max_g; });

        auto csv = [this] {
            const Menu *m = menu();
            if (!m) return std::string();
            const PortionerSettings ps = portioner_settings();
            return portioner_table_csv(m->brand, portioner_table(*m, curves_, ps), ps);
        };
        auto *copy = new QPushButton("Copy CSV");
        copy->setToolTip("Copy this brand's table to the clipboard, for a spreadsheet");
        connect(copy, &QPushButton::clicked, this,
                [csv] { QApplication::clipboard()->setText(qs(csv())); });
        auto *save = new QPushButton("Save CSV…");
        connect(save, &QPushButton::clicked, this, [this, csv] {
            const Menu *m = menu();
            if (!m) return;
            const QString suggested = QString("%1-portioner-cups.csv")
                                          .arg(qs(m->brand).replace(' ', '-').toLower());
            const QString path = QFileDialog::getSaveFileName(this, "Save portioner cups",
                                                              suggested, "CSV (*.csv)");
            if (path.isEmpty()) return;
            if (!write_text(ss(path), csv()))
                QMessageBox::warning(this, "Could not save", "Could not write " + path);
        });
        auto *row = new QHBoxLayout;
        row->setSpacing(space::sm);
        row->addWidget(field("Cup capacity", portioner_ml_));
        row->addWidget(field("Flag portions over", portioner_pct_));
        row->addWidget(field("or heavier than", portioner_g_));
        row->addWidget(portioner_usable_, 0, Qt::AlignBottom);
        row->addStretch(1);
        row->addWidget(copy, 0, Qt::AlignBottom);
        row->addWidget(save, 0, Qt::AlignBottom);
        v->addLayout(row);

        portioner_table_ = new QTableWidget(0, 9);
        portioner_table_->setObjectName("breakdown");
        portioner_table_->setShowGrid(false);
        portioner_table_->verticalHeader()->setVisible(false);
        portioner_table_->verticalHeader()->setDefaultSectionSize(32);
        portioner_table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
        portioner_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        portioner_table_->setSelectionMode(QAbstractItemView::NoSelection);
        portioner_table_->setFocusPolicy(Qt::NoFocus);
        portioner_table_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        portioner_table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        portioner_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        v->addWidget(portioner_table_);
        portioner_note_ = make_label("", "note");
        v->addWidget(portioner_note_);
        v->addStretch(1);
    }

    // The stretch added before the pages existed sits above their buttons; move it
    // below them.
    if (QLayoutItem *first = nav->takeAt(0)) delete first;
    nav->addStretch(1);
    for (QPushButton *b : settings_nav_) b->setFixedWidth(190);

    const int page = std::clamp(prefs.value("ui/settings_page", 0).toInt(), 0,
                                pages->count() - 1);
    pages->setCurrentIndex(page);
    settings_nav_[page]->setChecked(true);
    return pane;
}

void MainWindow::open_settings(bool open)
{
    if (open && view_ != View::Settings) before_settings_ = view_;
    show_view(open ? View::Settings : before_settings_);
}

void MainWindow::show_view(View view)
{
    view_ = view;
    body_->setCurrentIndex(static_cast<int>(view));
    settings_->setChecked(view == View::Settings);
    portioning_->setVisible(view == View::Builder);
    // The estimates are Dynamic Portioning's bowl's, and the builder says its own.
    estimates_->setVisible(view != View::Builder && !estimates_list_.empty());
}

void MainWindow::show_builder()
{
    show_view(View::Builder);
}

void MainWindow::show_dynamic_portioning()
{
    const ComposedBowl bowl = builder_->composed();
    if (bowl.revision != synced_revision_) load_composed(bowl);
    show_view(View::Portioning);
}

void MainWindow::load_composed(const ComposedBowl &bowl)
{
    composed_ = bowl;
    synced_revision_ = bowl.revision;
    // A new bowl from the builder starts clean: its portions, the menu's floor.
    {
        const QSignalBlocker block(brand_);
        if (const int i = brand_->findData(bowl.brand); i >= 0) brand_->setCurrentIndex(i);
    }
    on_brand_changed();
    if (const int i = recipe_->findData(kBuilderRecipe); i >= 0) recipe_->setCurrentIndex(i);
}

void MainWindow::mark_settings()
{
    std::vector<bool> changed(settings_nav_.size(), false);
    for (const TrackedSetting &t : settings_tracked_)
        if (t.changed()) changed[t.page] = true;
    for (size_t i = 0; i < settings_nav_.size(); ++i) {
        QPushButton *b = settings_nav_[i];
        if (b->property("modified").toBool() == changed[i]) continue;
        b->setProperty("modified", static_cast<bool>(changed[i]));
        b->setToolTip(changed[i] ? "Changed from the defaults" : QString());
        b->style()->unpolish(b);
        b->style()->polish(b);
    }
    for (size_t i = 0; i < settings_resets_.size(); ++i)
        settings_resets_[i]->setEnabled(changed[i]);
}

void MainWindow::reset_settings(int page)
{
    for (const TrackedSetting &t : settings_tracked_)
        if (t.page == page && t.changed()) t.restore();
    mark_settings();
}

QWidget *MainWindow::build_results()
{
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *host = new QWidget;
    host->setObjectName("clear");
    auto *v = new QVBoxLayout(host);
    v->setContentsMargins(space::xs, kEdgeInset, space::md, kEdgeInset);
    v->setSpacing(space::md);

    // ---- verdict ----------------------------------------------------------
    verdict_panel_ = make_panel();
    auto *vv = new QVBoxLayout(verdict_panel_);
    vv->setContentsMargins(space::lg, space::md, space::lg, space::md);
    vv->setSpacing(space::xs);
    verdict_head_ = new QLabel;
    verdict_head_->setObjectName("heading");
    verdict_head_->setWordWrap(true);
    verdict_sub_ = make_label("", "lead");
    vv->addWidget(verdict_head_);
    vv->addWidget(verdict_sub_);
    verdict_portioner_ = make_label("", "lead");
    verdict_portioner_->setVisible(false);
    vv->addWidget(verdict_portioner_);
    v->addWidget(verdict_panel_);

    // ---- key numbers, a row along the foot of the verdict --------------------
    auto *stats = new QFrame;
    stats->setObjectName("statRow");
    auto *sh = new QHBoxLayout(stats);
    sh->setContentsMargins(0, space::sm, 0, 0);
    sh->setSpacing(0);
    for (int i = 0; i < kStatTiles; ++i) {
        auto *tile = new QFrame;
        tile->setObjectName(i == 0 ? "statFirst" : "stat");
        auto *tv = new QVBoxLayout(tile);
        tv->setContentsMargins(i == 0 ? 0 : space::lg, 0, space::lg, 0);
        tv->setSpacing(space::xs);
        stat_key_[i] = make_label("", "statKey");
        stat_key_[i]->setWordWrap(false);
        stat_value_[i] = new QLabel("—");
        stat_value_[i]->setObjectName("statValue");
        tv->addWidget(stat_key_[i]);
        tv->addWidget(stat_value_[i]);
        stat_tile_[i] = tile;
        sh->addWidget(tile, 1);
    }
    stat_key_[kStatTiles - 1]->setText("Bowl COGS");
    vv->addSpacing(space::xs);
    vv->addWidget(stats);

    // ---- the finished bowl and where its volume goes -----------------------
    // One card: the bowl and its reference photos on the left, and on the right the
    // breakdown table, which is also the bowl's legend.
    QVBoxLayout *bv = nullptr;
    v->addWidget(titled_panel("", bv));
    auto *bowl_head = new QHBoxLayout;
    bowl_head->addWidget(make_label("The finished bowl", "heading"), 1);
    // A view of the same bowl, not a setting of the model: it sits on the card.
    mound_ = new QCheckBox("Show mounding");
    mound_->setChecked(QSettings().value("mound/enabled", false).toBool());
    mound_->setToolTip("Food dropped at the centre piles up instead of levelling out, so a "
                       "bowl can stand over the rim with room to spare by volume. Changes "
                       "the diagram and reports the peak; fit is still judged on volume, "
                       "since the lidder presses the mound down. Slopes are in Settings.");
    connect(mound_, &QCheckBox::toggled, this, [this](bool on) {
        QSettings().setValue("mound/enabled", on);
        recompute();
    });
    bowl_head->addWidget(mound_);
    bv->addLayout(bowl_head);
    // The bowl as a distribution: what the median bowl does, the range 80% of real
    // bowls land in, and the odds of going over.
    fill_note_ = make_label("", "lead");
    bv->addWidget(fill_note_);

    constexpr int kBowlColumn = 380;   // the bowl, plus its level labels either side
    diagram_ = new BowlDiagram;
    diagram_->setFixedWidth(kBowlColumn);
    diagram_->setFixedHeight(diagram_->heightForWidth(kBowlColumn));

    auto *photos = new QWidget;
    photos->setObjectName("clear");
    auto *ph = new QHBoxLayout(photos);
    ph->setContentsMargins(0, 0, 0, 0);
    ph->setSpacing(space::md);
    for (int i = 0; i < 2; ++i) {
        auto *pc = new QVBoxLayout;
        pc->setSpacing(space::xs);
        photo_[i] = new PhotoLabel;
        photo_caption_[i] = make_label("", "note");
        photo_caption_[i]->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
        pc->addWidget(photo_[i], 0, Qt::AlignHCenter);
        pc->addWidget(photo_caption_[i]);
        pc->addStretch(1);
        ph->addLayout(pc);
    }

    auto *right = new QWidget;
    right->setObjectName("clear");
    auto *rv = new QVBoxLayout(right);
    rv->setContentsMargins(0, 0, 0, 0);
    rv->setSpacing(space::md);
    breakdown_ = new QTableWidget(0, 8);
    breakdown_->setObjectName("breakdown");
    breakdown_->setShowGrid(false);
    breakdown_->verticalHeader()->setVisible(false);
    breakdown_->verticalHeader()->setDefaultSectionSize(36);
    breakdown_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    // Portions are edited here: click a tinted cell, type, Enter or Tab.
    breakdown_->setEditTriggers(QAbstractItemView::CurrentChanged
                                | QAbstractItemView::SelectedClicked
                                | QAbstractItemView::DoubleClicked
                                | QAbstractItemView::EditKeyPressed
                                | QAbstractItemView::AnyKeyPressed);
    breakdown_->setSelectionMode(QAbstractItemView::SingleSelection);
    breakdown_->setFocusPolicy(Qt::StrongFocus);
    breakdown_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    breakdown_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    breakdown_->installEventFilter(this);
    breakdown_->setItemDelegate(new PortionDelegate(
        [this](int row, int column, double value) { on_portion_edited(row, column, value); },
        breakdown_));
    connect(breakdown_, &QTableWidget::cellClicked, this, [this](int row, int column) {
        if (column != breakdown_->columnCount() - 1) return;
        const QTableWidgetItem *reset = breakdown_->item(row, column);
        const QTableWidgetItem *name = breakdown_->item(row, 0);
        if (!reset || reset->text().isEmpty() || !name) return;
        overrides_.erase(name->data(kNameRole).toString());
        QTimer::singleShot(0, this, [this] { recompute(); });
    });
    rv->addWidget(breakdown_);
    auto *table_foot = new QHBoxLayout;
    table_foot->setSpacing(space::md);
    foot_note_ = make_label("", "note");
    table_foot->addWidget(foot_note_, 1);
    reset_edits_ = new QPushButton("Reset all edits");
    reset_edits_->setObjectName("quiet");
    reset_edits_->setToolTip("Your portion edits are kept as you change the bowl, until you "
                             "change brand. This drops them all now.");
    connect(reset_edits_, &QPushButton::clicked, this, [this] {
        overrides_.clear();
        recompute();
    });
    table_foot->addWidget(reset_edits_, 0, Qt::AlignTop);
    rv->addLayout(table_foot);

    bowl_row_ = new BowlCard(
        diagram_, kBowlColumn, photos, right,
        [this] { return breakdown_natural_width(breakdown_); },
        [this](int h) {
            int w = 0;
            for (PhotoLabel *p : photo_)
                if (p->has_photo()) w += (w ? space::md : 0) + p->width_at(h);
            return w;
        },
        [this](int h) {
            for (int i = 0; i < 2; ++i) {
                photo_[i]->set_photo_height(h);
                photo_caption_[i]->setFixedWidth(
                    photo_[i]->has_photo() ? std::max(photo_[i]->width(), 140) : 220);
            }
        });
    bv->addWidget(bowl_row_);

    // ---- bowl time -----------------------------------------------------------
    {
        QVBoxLayout *tv = nullptr;
        QFrame *time_panel = titled_panel("Bowl time, one bowl with the line to itself", tv);
        time_head_ = make_label("", "lead");
        tv->addWidget(time_head_);
        time_table_ = new QTableWidget(0, 6);
        time_table_->setObjectName("breakdown");
        time_table_->setShowGrid(false);
        time_table_->verticalHeader()->setVisible(false);
        time_table_->verticalHeader()->setDefaultSectionSize(30);
        time_table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
        time_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        time_table_->setSelectionMode(QAbstractItemView::NoSelection);
        time_table_->setFocusPolicy(Qt::NoFocus);
        time_table_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        time_table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        time_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        tv->addWidget(time_table_);
        time_note_ = make_label("", "note");
        tv->addWidget(time_note_);
        v->addWidget(time_panel);
    }

    // ---- the ramp, pass by pass -------------------------------------------
    QVBoxLayout *cv = nullptr;
    ramp_panel_ = titled_panel("Volume against mass, one point per ramp pass", cv);
    ramp_chart_ = new RampChart;
    cv->addWidget(ramp_chart_);
    v->addWidget(ramp_panel_);

    v->addStretch(1);
    scroll->setWidget(host);
    return scroll;
}

void MainWindow::reload_theme()
{
    qApp->setStyleSheet(theme::stylesheet());
    theme_->setText(theme::is_dark() ? "Light" : "Dark");
    update();
}

void MainWindow::toggle_theme()
{
    theme::set_dark(!theme::is_dark());
    QSettings().setValue("theme/dark", theme::is_dark());
    reload_theme();
    recompute();
}

namespace {
const char *const kLegacyKeys[5] = {"Ramp stops at", "Final volume", "Fill",
                                    "Squeezed out", "Highest safe floor"};
}  // namespace

void MainWindow::set_model(Model model)
{
    model_ = model;
    const bool volume = model == Model::VolumeFill;
    mode_legacy_->setChecked(!volume);
    mode_volume_->setChecked(volume);
    // Legacy portioning ramps to the weight floor; Volume Fill ignores it and has its
    // fit target and step-down limit instead.
    floor_panel_title_->setText(volume ? "Volume fill" : "Legacy portioning");
    floor_fields_->setVisible(!volume);
    volume_fields_->setVisible(volume);
    recompute();
}

VolumeFillSettings MainWindow::volume_fill_settings() const
{
    VolumeFillSettings vf;
    vf.fit_share = fit_pct_->value() / 100.0;
    vf.min_share = min_pct_->value() / 100.0;
    return vf;
}

QWidget *MainWindow::build_portioning()
{
    auto *page = new QWidget;
    page->setObjectName("clear");
    auto *v = new QVBoxLayout(page);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(space::md);

    auto *bar = new QHBoxLayout;
    bar->setSpacing(space::md);
    auto *back = new QPushButton("←  Bowl Builder");
    back->setToolTip("Back to building the bowl. What you change here stays until the bowl "
                     "there changes.");
    connect(back, &QPushButton::clicked, this, &MainWindow::show_builder);
    bar->addWidget(back);
    bar->addSpacing(space::sm);
    auto *titles = new QVBoxLayout;
    titles->setSpacing(0);
    titles->addWidget(make_label("Dynamic Portioning", "heading"));
    titles->addWidget(make_label("How the robot portions a bowl: it starts from the portions "
                                 "below and adjusts them in steps.", "note"));
    bar->addLayout(titles, 1);

    // The dispense model changes the whole results column, so it heads the page rather
    // than sitting among the settings it switches between.
    mode_legacy_ = make_toggle("Legacy portioning");
    mode_legacy_->setToolTip("What runs today (dynamic_portion_algorithm.cc): every "
                             "ingredient is topped up in small steps until the bowl "
                             "clears its weight floor.");
    connect(mode_legacy_, &QPushButton::clicked, this, [this] { set_model(Model::Legacy); });
    mode_volume_ = make_toggle("Volume fill");
    mode_volume_->setToolTip("The ramp steered by volume alone, whatever the weight floor: "
                             "tops up while the next step still fits, and steps bases and "
                             "toppings down (never proteins) when the bowl is over.");
    connect(mode_volume_, &QPushButton::clicked, this, [this] { set_model(Model::VolumeFill); });
    auto *modes = segment({mode_legacy_, mode_volume_});
    modes->setMinimumWidth(300);
    bar->addWidget(modes);
    auto *report = new QPushButton("Brand report…");
    report->setToolTip("Every recipe this brand defines, checked against the current bowl "
                       "and curves under both dispense models, with a full sweep of every "
                       "combination.");
    connect(report, &QPushButton::clicked, this, &MainWindow::show_report);
    bar->addWidget(report);
    v->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Horizontal);
    splitter->setChildrenCollapsible(false);
    splitter->addWidget(build_controls());
    splitter->addWidget(build_results());
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({380, 1060});
    v->addWidget(splitter, 1);
    // Volume fill is the default: it is what is replacing the legacy ramp. Shows its
    // panel and checks its toggle; nothing is computed until a brand is loaded.
    set_model(model_);
    return page;
}

void MainWindow::set_units(bool metric)
{
    const auto want = metric ? units::Volume::Millilitres : units::Volume::FluidOunces;
    if (want == units::current()) return;

    // The capacity box and the per-ingredient rates hold values in the displayed
    // unit, so convert what is already in them rather than reinterpreting the number.
    std::vector<double> cap_oz;
    for (const BowlSizeControls &b : bowl_sizes_) cap_oz.push_back(units::to_oz(b.capacity->value()));
    units::set(want);
    unit_oz_->setChecked(!metric);
    unit_ml_->setChecked(metric);
    QSettings().setValue("units/metric", metric);

    for (std::size_t i = 0; i < bowl_sizes_.size(); ++i) {
        QDoubleSpinBox *cap = bowl_sizes_[i].capacity;
        const QSignalBlocker block(cap);
        cap->setDecimals(metric ? 0 : 1);
        cap->setSingleStep(metric ? 25 : 1);
        cap->setValue(units::from_oz(cap_oz[i]));
        if (bowl_sizes_[i].capacity_label)
            bowl_sizes_[i].capacity_label->setText(QString("Functional fill (%1)")
                                                       .arg(metric ? "ml" : "fl oz"));
    }
    about_->setToolTip(QString(kIntroText).arg(units::suffix()));
    mark_settings();   // the capacity's default is in the new unit too
    recompute();
}


//
// ############################################################################
// Model wiring
//

const Menu *MainWindow::menu() const
{
    const int i = brand_->currentIndex();
    return (i >= 0 && i < static_cast<int>(menus_.size())) ? &menus_[i] : nullptr;
}

double MainWindow::value_for(const QString &name, const QString &fieldName) const
{
    // Your edits win, then the recipe's pinned weight, then the menu.
    auto it = overrides_.find(name);
    if (it != overrides_.end()) {
        const Override &o = it->second;
        if (fieldName == "start" && o.start_g) return *o.start_g;
        if (fieldName == "step" && o.step_g) return *o.step_g;
        if (fieldName == "max" && o.max_g) return *o.max_g;
        if (fieldName == "rate" && o.rate) return *o.rate;
    }
    if (fieldName == "start")
        if (auto pin = pins_.find(name); pin != pins_.end()) return pin->second;
    const Menu *m = menu();
    const Ingredient *ing = m ? m->find(ss(name)) : nullptr;
    if (!ing) return 0.0;
    // An unpinned base starts at its portion, halved by the split when two are in.
    if (fieldName == "start" && ing->kind == Kind::Base)
        return split_base_start(*ing, split_->isChecked(),
                                !base2_->currentData().toString().isEmpty());
    if (fieldName == "start") return ing->full_portion();
    if (fieldName == "step") return ing->step_increment_g;
    if (fieldName == "max") return ing->max_dispense_weight_g;
    return ing->kind == Kind::Protein ? kFlatProteinRate : kFlatToppingRate;
}

QStringList MainWindow::bowl_names() const
{
    QStringList out;
    if (!base1_->currentData().toString().isEmpty()) out << base1_->currentData().toString();
    if (!base2_->currentData().toString().isEmpty()) out << base2_->currentData().toString();
    out << picked_proteins_ << picked_toppings_;
    return out;
}

BowlItem MainWindow::menu_item(const Ingredient &ingredient) const
{
    BowlItem it = make_item(ingredient, curves_, kFlatProteinRate, kFlatToppingRate);
    it.mound_slope_deg = mound_slope_for(qs(it.name));
    if (const auto roll = roll_off_.find(it.name); roll != roll_off_.end())
        it.roll_off_deg = roll->second;
    return it;
}

double MainWindow::max_fill(const Menu &m) const
{
    return m.volume_fill_fit_share.value_or(fit_pct_->value() / 100.0);
}

QString MainWindow::max_fill_source(const Menu &m) const
{
    return m.volume_fill_fit_share ? QString("set by the %1 menu").arg(qs(m.brand))
                                   : QString("from Volume fill in Dynamic Portioning");
}

std::vector<BowlItem> MainWindow::assemble_bowl() const
{
    std::vector<BowlItem> items;
    const Menu *m = menu();
    if (!m) return items;

    // Dispense order is stacking order: bases, then proteins, then toppings.
    for (const QString &name : bowl_names()) {
        const Ingredient *ing = m->find(ss(name));
        if (!ing) continue;
        BowlItem it = menu_item(*ing);
        it.start_g = value_for(name, "start");
        it.step_g = value_for(name, "step");
        it.max_g = value_for(name, "max");
        if (!it.has_curve) {
            it.flat_oz_per_100g = value_for(name, "rate");
        } else if (auto ov = overrides_.find(name);
                   ov != overrides_.end() && ov->second.curve_scale) {
            it.K *= *ov->second.curve_scale;   // same shape, more or less volume
        }
        items.push_back(it);
    }
    return items;
}

//
// ############################################################################
// Population
//

QString MainWindow::mappings_path() const
{
    return asset_dir_ + "/data/ingredient_aliases.csv";
}

QString MainWindow::pieces_path() const
{
    return asset_dir_ + "/data/ingredient_pieces.csv";
}

QString MainWindow::mounds_path() const
{
    return asset_dir_ + "/data/ingredient_mounds.csv";
}

QString MainWindow::groups_path() const
{
    return asset_dir_ + "/data/ingredient_groups.csv";
}

QString MainWindow::colours_path() const
{
    return asset_dir_ + "/data/ingredient_colours.csv";
}

QString MainWindow::rolloff_path() const
{
    return asset_dir_ + "/data/ingredient_rolloff.csv";
}

double MainWindow::mound_slope_for(const QString &name) const
{
    const auto it = mound_slopes_.find(ss(name));
    return it != mound_slopes_.end() ? it->second : -1.0;
}

void MainWindow::update_mapping_note()
{
    if (!mapping_note_) return;
    QSet<QString> brands;
    for (const auto &[key, m] : name_maps_) brands << qs(key.first);
    mapping_note_->setText(
        name_maps_.empty()
            ? QString("Nothing mapped yet. Saved to <code>data/ingredient_aliases.csv</code>.")
            : QString("<b>%1</b> spelling%2 mapped across %3 brand%4, saved in "
                      "<code>data/ingredient_aliases.csv</code>.")
                  .arg(name_maps_.size()).arg(name_maps_.size() == 1 ? "" : "s")
                  .arg(brands.size()).arg(brands.size() == 1 ? "" : "s"));
}

bool MainWindow::reload_ingredient_files(QStringList *problems)
{
    NameMappings maps;
    PieceHeights pieces;
    MoundSlopes slopes;
    RollOffAngles rolls;
    IngredientGroups groups;
    std::string err;
    auto read = [&](bool ok) {
        if (!ok && problems) *problems << qs(err);
        return ok;
    };
    // Every file is read, so each problem is reported, before anything is replaced.
    bool ok = read(load_name_mappings(ss(mappings_path()), maps, &err));
    ok = read(load_piece_heights(ss(pieces_path()), pieces, &err)) && ok;
    ok = read(load_mound_slopes(ss(mounds_path()), slopes, &err)) && ok;
    ok = read(load_roll_off(ss(rolloff_path()), rolls, &err)) && ok;
    ok = read(load_ingredient_groups(ss(groups_path()), groups, &err)) && ok;
    IngredientColours colours;
    if (QString colour_err; !load_ingredient_colours(colours_path(), colours, &colour_err)) {
        if (problems) *problems << colour_err;
        ok = false;
    }
    if (!ok) return false;

    const bool regroup = groups != groups_;
    const bool changed = regroup || maps != name_maps_ || pieces != pieces_ || slopes != mound_slopes_
                         || rolls != roll_off_;
    name_maps_ = std::move(maps);
    pieces_ = std::move(pieces);
    mound_slopes_ = std::move(slopes);
    roll_off_ = std::move(rolls);
    groups_ = std::move(groups);
    if (colours != colours_) {
        colours_ = std::move(colours);
        theme::set_food_colours(colours_);
        recompute();
    }
    if (regroup) reload_measurements();   // new groups make the fitted curves out of date
    if (changed) reload_menus();
    return true;
}

void MainWindow::show_mappings()
{
    // Open on the files as they are now, not as they were when the app started: anything that
    // changed them since (an edit by hand, a script, another copy of the app) would otherwise be
    // silently reverted by the next save.
    QStringList problems;
    if (!reload_ingredient_files(&problems)) {
        QMessageBox::warning(this, "Could not read ingredient files", problems.join("\n"));
        return;
    }
    auto bytes = [](const QString &path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    const QStringList paths = {mappings_path(), pieces_path(), mounds_path(), rolloff_path(), groups_path(),
                               colours_path()};
    QList<QByteArray> at_open;
    for (const QString &p : paths) at_open << bytes(p);

    const std::vector<Menu> loaded = loaded_menus();
    MappingDialog dialog(loaded, name_maps_, pieces_, mound_slopes_, roll_off_, groups_, colours_,
                         brand_->currentData().toString(), this);
    if (dialog.exec() != QDialog::Accepted) return;
    const NameMappings next = dialog.mappings();
    const PieceHeights next_pieces = dialog.pieces();
    const MoundSlopes next_slopes = dialog.slopes();
    const RollOffAngles next_rolls = dialog.rolls();
    const IngredientGroups next_groups = dialog.groups();
    const IngredientColours next_colours = dialog.colours();

    // A file changed while the dialog was open would be overwritten by what the dialog shows.
    QStringList moved;
    for (int i = 0; i < paths.size(); ++i)
        if (bytes(paths[i]) != at_open[i]) moved << QFileInfo(paths[i]).fileName();
    if (!moved.isEmpty()) {
        QMessageBox box(this);
        box.setWindowTitle("Ingredient files changed");
        box.setIcon(QMessageBox::Warning);
        box.setText(QString("%1 changed on disk while the Ingredients dialog was open.")
                        .arg(moved.join(", ")));
        box.setInformativeText("Saving replaces those changes with what the dialog shows. Cancel "
                               "keeps the files as they are; reopen the dialog to see the changes.");
        QPushButton *save = box.addButton("Save anyway", QMessageBox::DestructiveRole);
        box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(QMessageBox::Cancel);
        box.exec();
        if (box.clickedButton() != save) return;
    }

    // Only files whose contents changed are written.
    std::string err;
    if ((next != name_maps_ && !save_name_mappings(ss(mappings_path()), next, &err))
        || (next_pieces != pieces_ && !save_piece_heights(ss(pieces_path()), next_pieces, &err))
        || (next_slopes != mound_slopes_ && !save_mound_slopes(ss(mounds_path()), next_slopes, &err))
        || (next_rolls != roll_off_ && !save_roll_off(ss(rolloff_path()), next_rolls, &err))
        || (next_groups != groups_ && !save_ingredient_groups(ss(groups_path()), next_groups, &err))) {
        QMessageBox::warning(this, "Could not save ingredients", qs(err));
        return;
    }
    if (QString colour_err;
        next_colours != colours_ && !save_ingredient_colours(colours_path(), next_colours, &colour_err)) {
        QMessageBox::warning(this, "Could not save ingredients", colour_err);
        return;
    }
    colours_ = next_colours;
    theme::set_food_colours(colours_);
    name_maps_ = next;
    pieces_ = next_pieces;
    mound_slopes_ = next_slopes;
    roll_off_ = next_rolls;
    const bool regroup = next_groups != groups_;
    groups_ = next_groups;
    if (regroup) reload_measurements();   // new groups make the fitted curves out of date
    reload_menus();
}

void MainWindow::reload_menus()
{
    // Names may have changed under the current selection, so hold on to the brand and
    // recipe (recipe names come from the menu's template ids, not its ingredients).
    const QString brand = brand_->currentData().toString();
    const QString recipe = recipe_->currentData().toString();

    LoadResult loaded = load_menus(ss(asset_dir_ + "/menus"), &name_maps_, &pieces_);
    menus_ = std::move(loaded.menus);
    menu_issues_ = qsl(loaded.issues);
    rebuild_manual_menu();
    refresh_station_catalog();
    issues_->setVisible(!menu_issues_.isEmpty());
    issues_->setText(QString("%1 menu issue%2")
                         .arg(menu_issues_.size())
                         .arg(menu_issues_.size() == 1 ? "" : "s"));
    issues_->setToolTip(menu_issues_.join("\n"));
    update_mapping_note();

    builder_->reload_menus();
    populate_brand();
    select_portioning(brand, recipe);
}

std::vector<Menu> MainWindow::loaded_menus() const
{
    std::vector<Menu> out;
    for (const Menu &m : menus_)
        if (m.brand != kManualEntryBrand) out.push_back(m);
    return out;
}

void MainWindow::rebuild_manual_menu()
{
    std::erase_if(menus_, [](const Menu &m) { return m.brand == kManualEntryBrand; });
    menus_.push_back(manual_entry_menu(menus_, manual_, &pieces_));
}

void MainWindow::apply_manual_entry()
{
    save_manual_entry(manual_);
    const bool showing = brand_ && brand_->currentData().toString() == qs(kManualEntryBrand);
    rebuild_manual_menu();
    builder_->reload_menus();
    // Its ingredients changed under the bowl, so the bowl starts again.
    if (showing) {
        populate_brand();
        select_portioning(qs(kManualEntryBrand));
    }
}

void MainWindow::refresh_station_catalog()
{
    if (station_rows_.empty()) return;
    const QStringList catalog = qsl(ingredient_catalog(menus_));
    for (int i = 0; i < static_cast<int>(station_rows_.size()); ++i) {
        const StationRow &row = station_rows_[i];
        const ManualStation &st = manual_.stations[i];
        const QSignalBlocker block_name(row.name), block_kind(row.kind);
        row.name->clear();
        row.name->addItem(QString());
        row.name->addItems(catalog);
        row.name->setCurrentIndex(0);
        row.name->setEditText(qs(st.name));
        row.name->setToolTip(!st.name.empty() && !catalog.contains(qs(st.name))
                                 ? "Written in: no brand carries this name, so it takes "
                                   "typical ramp settings for its kind"
                                 : QString());
        // An empty station shows no kind until it holds something.
        row.kind->setCurrentIndex(st.name.empty() ? -1
                                                  : std::max(0, row.kind->findData(qs(st.kind))));
        row.kind->setEnabled(!st.name.empty());
    }
    if (manual_sauces_) {
        QStringList options = qsl(sauce_catalog(menus_));
        for (const QString &n : qsl(manual_.sauces))
            if (!options.contains(n)) options << n;
        const QSignalBlocker block(manual_sauces_);
        manual_sauces_->set_options(options);
        manual_sauces_->set_picked(qsl(manual_.sauces));
    }
}

void MainWindow::populate_brand()
{
    loading_ = true;
    brand_->clear();
    for (const Menu &m : menus_) brand_->addItem(qs(m.brand), qs(m.brand));
    loading_ = false;
    if (!menus_.empty()) on_brand_changed();
}

void MainWindow::on_brand_changed()
{
    if (loading_) return;
    const Menu *m = menu();
    if (!m) return;

    loading_ = true;
    // A new brand is the one thing that drops your edits: its ingredients and ramp
    // settings are different.
    overrides_.clear();
    pins_.clear();
    floor_override_.reset();
    picked_proteins_.clear();
    picked_toppings_.clear();
    picked_sauces_.clear();

    for (int i = 0; i < 2; ++i) {
        QComboBox *box = (i == 0 ? base1_ : base2_);
        box->clear();
        if (i == 1) box->addItem("— none —", QString());
        for (const QString &n : qsl(m->names_of(Kind::Base))) box->addItem(n, n);
    }
    const QStringList bases = qsl(m->names_of(Kind::Base));
    if (!bases.isEmpty()) base1_->setCurrentIndex(0);
    base2_->setCurrentIndex(0);

    recipe_->clear();
    recipe_->addItem("— build your own —", QString());
    if (composed_.brand == qs(m->brand)) recipe_->addItem("Your bowl, from the Bowl Builder", kBuilderRecipe);
    // Manual Entry's one recipe is the build-your-own shell the report sweeps.
    const bool manual = m->brand == kManualEntryBrand;
    for (const Recipe &r : m->recipes)
        if (!manual || !r.customer_built) recipe_->addItem(qs(r.name), qs(r.name));
    recipe_->setCurrentIndex(0);

    const QStringList proteins = qsl(m->names_of(Kind::Protein));
    if (!proteins.isEmpty()) picked_proteins_ << proteins.front();

    brand_note_->setText(
        manual
            ? QString("Built from the robot's stations under <b>Robot-dispensed "
                      "ingredients</b>: <b>%1</b> dispensed ingredient%2 and <b>%3</b> "
                      "sauce%4. %5")
                  .arg(m->ingredients.size()).arg(m->ingredients.size() == 1 ? "" : "s")
                  .arg(m->sauces.size()).arg(m->sauces.size() == 1 ? "" : "s")
                  .arg(m->floors.empty()
                           ? QString("No weight floor, so nothing ramps.")
                           : QString("Every bowl ramps to a <b>%1 g</b> floor.")
                                 .arg(m->floors.front().minimum_product_weight_g, 0, 'f', 0))
        : m->floors.empty()
            ? QString("<span style='color:%1'>Menu <code>%2</code> has no "
                      "<code>dynamic_portion_increases</code> and no product rules at "
                      "all.</span> Nothing ramps and no base is ever split on this "
                      "brand.")
                  .arg(theme::palette().over.name(), qs(m->version))
            : QString("Menu <code>%1</code> — <b>%2</b> ingredients carry ramp "
                      "settings, <b>%3</b> weight floors. Base-split rule %4.")
                  .arg(qs(m->version))
                  .arg(m->ingredients.size())
                  .arg(m->floors.size())
                  .arg(m->has_split_rule
                           ? QString("covers <b>%1</b> menu items").arg(m->split_rule_items)
                           : QString("is absent")));

    loading_ = false;
    rebuild_ingredient_pickers();
    on_recipe_changed();
    alert_portioner(qs(m->brand));
}

void MainWindow::on_recipe_changed()
{
    if (loading_) return;
    const Menu *m = menu();
    if (!m) return;

    loading_ = true;
    // The recipe's own weights are replaced; your edits (overrides_) are kept.
    pins_.clear();
    picked_proteins_.clear();
    picked_toppings_.clear();
    picked_sauces_.clear();

    const QString want = recipe_->currentData().toString();
    const Recipe *rec = nullptr;
    for (const Recipe &r : m->recipes)
        if (qs(r.name) == want) rec = &r;

    if (want == kBuilderRecipe) {
        // The builder's bowl: its picks, its portions pinned as the start weights.
        for (const auto &[name, grams] : composed_.grams) pins_[name] = grams;
        auto select = [](QComboBox *box, const QString &name) {
            const int i = box->findData(name);
            box->setCurrentIndex(i >= 0 ? i : 0);
        };
        select(base1_, composed_.bases.value(0));
        select(base2_, composed_.bases.value(1));
        picked_proteins_ = composed_.proteins;
        picked_toppings_ = composed_.toppings;
        picked_sauces_ = composed_.sauces;
        recipe_note_->setText("The bowl from the Bowl Builder, at the portions set there. They "
                              "are where the ramp starts; edit them in the table.");
    } else if (!rec) {
        const QStringList bases = qsl(m->names_of(Kind::Base));
        base1_->setCurrentIndex(bases.isEmpty() ? -1 : 0);
        base2_->setCurrentIndex(0);
        const QStringList proteins = qsl(m->names_of(Kind::Protein));
        if (!proteins.isEmpty()) picked_proteins_ << proteins.front();
        // Every bowl comes with one sauce; the second is an upcharge.
        if (!m->sauces.empty()) picked_sauces_ << qs(m->sauces.front());
        recipe_note_->setText(
            m->brand == kManualEntryBrand
                ? (m->ingredients.empty() && m->sauces.empty()
                       ? QString("<span style='color:%1'>No robot stations are set yet.</span> "
                                 "Fill them in under Settings → Robot-dispensed "
                                 "ingredients.").arg(theme::palette().over.name())
                       : QString("Build a bowl from anything loaded on the robot."))
            : m->recipes.empty()
                ? QString("<span style='color:%1'>This menu defines no preconfigured "
                          "bowls.</span>").arg(theme::palette().over.name())
                : "Build your own: pick the ingredients as a customer would.");
    } else {
        QStringList rec_bases;
        for (const RecipeItem &ri : rec->items) {
            const Ingredient *ing = m->find(ri.name);
            if (!ing) continue;
            pins_[qs(ri.name)] = ri.grams;
            if (ing->kind == Kind::Base) rec_bases << qs(ri.name);
            else if (ing->kind == Kind::Protein) picked_proteins_ << qs(ri.name);
            else picked_toppings_ << qs(ri.name);
        }
        auto select = [](QComboBox *box, const QString &name) {
            const int i = box->findData(name);
            box->setCurrentIndex(i >= 0 ? i : 0);
        };
        select(base1_, rec_bases.value(0));
        select(base2_, rec_bases.value(1));
        picked_sauces_ = qsl(m->sauces_in(*rec)).mid(0, SauceCups::kMax);

        const int n = static_cast<int>(rec->items.size())
                      - static_cast<int>(m->sauces_in(*rec).size());
        QString note = QString("Pins <b>%1</b> ingredient%2")
                           .arg(n)
                           .arg(n == 1 ? "" : "s");
        if (!picked_sauces_.isEmpty())
            note += QString(" and <b>%1</b> sauce cup%2 (%3)")
                        .arg(picked_sauces_.size())
                        .arg(picked_sauces_.size() == 1 ? "" : "s")
                        .arg(picked_sauces_.join(", "));
        note += n <= 2 ? ". A template: only the protein is fixed." : ".";
        if (rec->unweighted() > 0)
            note += QString(" <span style='color:%1'>%2 had no weight in the menu, so take "
                            "their normal portion.</span>")
                        .arg(theme::palette().over.name())
                        .arg(rec->unweighted());
        recipe_note_->setText(note);
    }

    loading_ = false;
    on_selection_changed();
}

void MainWindow::rebuild_ingredient_pickers()
{
    const Menu *m = menu();
    if (!m) return;
    protein_chips_->set_options(qsl(m->names_of(Kind::Protein)));
    topping_chips_->set_options(qsl(m->names_of(Kind::Topping)));
    sauce_chips_->set_options(qsl(m->sauces));
}

int MainWindow::sauce_cup_count() const
{
    return std::min(static_cast<int>(picked_sauces_.size()), SauceCups::kMax);
}

MainWindow::RateInfo MainWindow::rate_info(const QString &name) const
{
    RateInfo info;
    const Menu *m = menu();
    const Ingredient *ing = m ? m->find(ss(name)) : nullptr;
    if (!ing) return info;
    const BowlItem item = make_item(*ing, curves_);
    const auto ov = overrides_.find(name);
    const Override edit = ov != overrides_.end() ? ov->second : Override{};
    auto shown = [](double oz) {
        return QString("%1 %2/100 g").arg(units::from_oz(oz), 0, 'f', 1).arg(units::suffix());
    };
    if (item.has_curve) {
        // The average over the portion, which is what the portion costs the bowl.
        const double g = value_for(name, "start") > 0 ? value_for(name, "start") : 100.0;
        const double curve = item.volume_oz(g) / g * 100.0;
        const double scale = edit.curve_scale.value_or(1.0);
        info.oz_per_100g = curve * scale;
        info.edited = edit.curve_scale.has_value();
        info.tip = QString("Volume per 100 g at %1 g, from the %2. ").arg(g, 0, 'f', 0)
                       .arg(qs(describe(choose_curve(ss(name), ing->kind, curves_))));
        info.tip += info.edited
                        ? QString("Your edit scales the curve by \u00D7%1 (it gives %2 alone).")
                              .arg(scale, 0, 'f', 2).arg(shown(curve))
                        : QString("Edit it to scale the whole curve; its shape (how it "
                                  "packs as the portion grows) is kept.");
    } else {
        info.oz_per_100g = value_for(name, "rate");
        info.edited = edit.rate.has_value();
        info.tip = "Nothing measured to lean on, so a flat rate is used.";
    }
    return info;
}

void MainWindow::set_rate(const QString &name, double oz_per_100g)
{
    const Menu *m = menu();
    const Ingredient *ing = m ? m->find(ss(name)) : nullptr;
    if (!ing) return;
    Override &o = overrides_[name];
    const BowlItem item = make_item(*ing, curves_);
    if (item.has_curve) {
        const double g = value_for(name, "start") > 0 ? value_for(name, "start") : 100.0;
        const double curve = item.volume_oz(g) / g * 100.0;
        if (curve > 0) o.curve_scale = oz_per_100g / curve;
    } else {
        o.rate = oz_per_100g;
    }
}

void MainWindow::on_portion_edited(int row, int column, double value)
{
    const QTableWidgetItem *name = breakdown_->item(row, 0);
    const QTableWidgetItem *cell = breakdown_->item(row, column);
    if (!name || !cell) return;
    const QString ingredient = name->data(kNameRole).toString();
    Override &o = overrides_[ingredient];
    switch (static_cast<Field>(cell->data(kFieldRole).toInt())) {
    case Field::Start: o.start_g = value; break;
    case Field::Step: o.step_g = value; break;
    case Field::Max: o.max_g = value; break;
    case Field::Rate: set_rate(ingredient, units::to_oz(value)); break;
    case Field::None: return;
    }
    // Rebuilding the table from inside its own commit would pull the editor out from
    // under it; let the commit finish first.
    QTimer::singleShot(0, this, [this] { recompute(); });
}

/// The editable portion cells shared by both models' tables.
TableCell MainWindow::portion_cell(const QString &name, Field field, double grams) const
{
    const auto ov = overrides_.find(name);
    const Override edit = ov != overrides_.end() ? ov->second : Override{};
    TableCell c;
    c.field = field;
    c.value = grams;
    c.text = field == Field::Step ? QString::number(grams, 'f', 2) : QString::number(std::round(grams));
    c.edited = (field == Field::Start && edit.start_g) || (field == Field::Step && edit.step_g)
               || (field == Field::Max && edit.max_g);
    return c;
}

TableCell MainWindow::rate_cell(const QString &name) const
{
    const RateInfo info = rate_info(name);
    TableCell c;
    c.field = Field::Rate;
    c.value = units::from_oz(info.oz_per_100g);
    c.text = QString::number(c.value, 'f', 1);
    c.edited = info.edited;
    return c;
}

bool MainWindow::row_edited(const QString &name) const
{
    const auto ov = overrides_.find(name);
    if (ov == overrides_.end()) return false;
    const Override &o = ov->second;
    return o.start_g || o.step_g || o.max_g || o.rate || o.curve_scale;
}

/// The name cell's tooltip: what kind of ingredient, where its curve comes from, and
/// how the portion compares with what was measured.
QString MainWindow::ingredient_tip(const BowlItem &it) const
{
    const CurveChoice choice = choose_curve(it.name, it.kind, curves_);
    QString tip = QString("%1 \u00B7 curve: %2")
                      .arg(capitalised(qs(to_string(it.kind))), qs(describe(choice)));
    // The curve the simulation actually uses: its own, its pool group's typical curve, or
    // the relative it borrows. A composite or flat rate has no single fit to show.
    const Fit *f = nullptr;
    if (choice.source == CurveSource::Own)
        f = curves_.fit(it.name);
    else if (choice.source == CurveSource::Group && !choice.from.empty())
        f = curves_.group_fit(choice.from.front());
    else if (choice.source == CurveSource::Family && !choice.from.empty())
        f = curves_.fit(choice.from.front());
    if (f) {
        if (choice.source == CurveSource::Group)
            tip += QString("\nGroup curve: %1 = %2\u00B7g^%3, from %4 measured ingredient%5, %6\u2013%7 g")
                       .arg(units::suffix()).arg(fmt(units::scale_k(f->K), 3)).arg(fmt(f->p, 3))
                       .arg(f->n).arg(f->n == 1 ? "" : "s")
                       .arg(std::round(f->lo_g)).arg(std::round(f->hi_g));
        else
            tip += QString("\nFit: %1 = %2\u00B7g^%3, R\u00B2 %4, n=%5, measured %6\u2013%7 g")
                       .arg(units::suffix()).arg(fmt(units::scale_k(f->K), 3)).arg(fmt(f->p, 3))
                       .arg(fmt(f->r2, 2)).arg(f->n).arg(std::round(f->lo_g)).arg(std::round(f->hi_g));
        if (it.start_g < f->lo_g * 0.8 || it.max_g > f->hi_g * 1.25)
            tip += "\nThe portion runs outside the measured range.";
    }
    tip += QString("\n%1/100 g: %2").arg(units::suffix()).arg(rate_info(qs(it.name)).tip);
    if (const Menu *m = menu())
        if (const Ingredient *ing = m->find(it.name))
            tip += QString("\nPortion source: %1").arg(qs(to_string(ing->source)));
    return tip;
}

void MainWindow::apply_floor()
{
    const Menu *m = menu();
    if (!m) return;
    const FloorRule *f = m->floor_for(ssl(bowl_names()));
    const double menu_floor = f ? f->minimum_product_weight_g : 0.0;

    const QSignalBlocker block(floor_);
    floor_->setValue(floor_override_.value_or(menu_floor));
    floor_reset_->setVisible(floor_override_.has_value());
    // One line here; the rule that matched is in the tooltip.
    floor_note_->setToolTip({});
    if (floor_override_) {
        floor_note_->setText(QString("Your value. The menu gives %1.")
                                 .arg(f ? QString("%1 g").arg(menu_floor, 0, 'f', 0)
                                        : QString("no floor")));
        return;
    }
    if (m->floors.empty()) {
        floor_note_->setText("This menu sets no floors, so nothing is topped up.");
    } else if (!f) {
        floor_note_->setText(QString("<span style='color:%1'>No floor rule matches this "
                                     "bowl</span>, so nothing is topped up.")
                                 .arg(theme::palette().over.name()));
    } else {
        floor_note_->setText("From the menu's rule for this bowl.");
        QString tip = QString("Matched %1 on %2")
                          .arg(f->op == FilterOp::ExactlyOne ? "ExactlyOne" : "Any",
                               f->must_have.empty() ? QString("anything")
                                                    : qs(join(f->must_have, ", ")));
        if (!f->must_not_have.empty())
            tip += QString(", excluding %1").arg(qs(join(f->must_not_have, ", ")));
        tip += QString(" \u2192 %1 g. The first matching rule wins; type a value to "
                       "override it.").arg(f->minimum_product_weight_g);
        floor_note_->setToolTip(tip);
    }
}

void MainWindow::on_selection_changed()
{
    if (loading_) return;
    const Menu *m = menu();
    if (!m) return;

    loading_ = true;
    // A preconfigured bowl can carry three proteins (Siren counts Broccoli as one),
    // so the cap floats up to whatever is already selected rather than locking the
    // recipe out.
    protein_chips_->set_limit(std::max(2, static_cast<int>(picked_proteins_.size())));
    protein_chips_->set_picked(picked_proteins_);
    topping_chips_->set_picked(picked_toppings_);
    sauce_chips_->set_picked(picked_sauces_);

    // The split only means something with two bases in the bowl.
    split_->setVisible(!base2_->currentData().toString().isEmpty());

    compress_note_->setText(
        compress_->isChecked()
            ? QString("Each base is squeezed by whatever is dispensed after it, by the "
                      "same exponent its curve was fitted with. <span style='color:%1'>No "
                      "loaded bowls were measured, so this is an extrapolation.</span>")
                  .arg(theme::palette().over.name())
            : "Off: volumes are as measured, one ingredient with nothing on top.");
    load_transfer_->setVisible(compress_->isChecked());

    loading_ = false;
    apply_floor();
    recompute();
}


//
// ############################################################################
// Rendering
//

SimSettings MainWindow::legacy_settings() const
{
    SimSettings s;
    s.floor_g = floor_->value();
    s.bowl_capacity_oz = bowl_size().capacity_oz;
    s.sauce.cups = sauce_cup_count();
    s.sauce.cup_ml = cup_charge_->value();
    s.geometry = geometry();
    s.compress = compress_->isChecked();
    s.load_transfer = load_transfer_->value();
    s.dispense = dispense();
    return s;
}

PortionerSettings MainWindow::portioner_settings() const
{
    PortionerSettings p;
    if (portioner_ml_) p.capacity_ml = portioner_ml_->value();
    if (portioner_pct_) p.fill_share = portioner_pct_->value() / 100.0;
    if (portioner_g_) p.max_g = portioner_g_->value();
    return p;
}

StationLayout MainWindow::station_layout() const
{
    StationLayout l;
    if (!timing_extra_pct_) return l;
    l.extra_cup_share = timing_extra_pct_->value() / 100.0;
    l.min_visits = static_cast<int>(timing_min_visits_->value());
    l.first_station = static_cast<int>(timing_first_->value());
    l.last_station = std::max(l.first_station + 1, static_cast<int>(timing_last_->value()));
    l.hop_s = timing_hop_->value();
    l.bowl_s = timing_bowl_->value();
    l.alignment_s = timing_align_->value();
    l.lid_s = timing_lid_->value();
    l.mover_s = timing_mover_->value();
    l.ingredient_s = timing_ingredient_->value();
    l.sauce_cup_s = timing_sauce_->value();
    l.alignment_check = timing_alignment_->isChecked();
    return l;
}

BowlTime MainWindow::bowl_time_for(const Menu &m, const std::vector<BowlItem> &items,
                                   const QStringList &sauces) const
{
    std::vector<std::vector<std::string>> spellings, sauce_spellings;
    for (const BowlItem &it : items) spellings.push_back(production_names(m, it.name));
    std::vector<std::string> sauce_names = ssl(sauces.mid(0, SauceCups::kMax));
    for (const std::string &s : sauce_names) sauce_spellings.push_back(production_names(m, s));
    return ideal_bowl_time(items, sauce_names, spellings, sauce_spellings, takt_, station_layout(),
                           portioner_settings());
}

void MainWindow::show_bowl_time(const BowlTime &t)
{
    if (!time_table_) return;
    const theme::Palette &pal = theme::palette();
    const StationLayout layout = station_layout();
    auto secs = [](double s) { return QString("%1 s").arg(s, 0, 'f', 1); };
    time_head_->setText(QString("<b>%1</b> start to finish: %2 at the stations and %3 on the "
                                "conveyor.")
                            .arg(secs(t.total_s), secs(t.station_s), secs(t.transit_s)));
    time_table_->setHorizontalHeaderLabels(
        {"Stop", "Median", "Portioner cups", "Extra", "Time", "From"});
    if (QTableWidgetItem *h = time_table_->horizontalHeaderItem(1))
        h->setToolTip("The station's median time for one puck: dispense, drips, settling, the "
                      "trolley and any retries");
    if (QTableWidgetItem *h = time_table_->horizontalHeaderItem(3))
        h->setToolTip(QString("%1% of the median for each portioner cup past the first")
                          .arg(std::round(layout.extra_cup_share * 100)));
    auto cell = [](const QString &text, bool number) {
        auto *item = new QTableWidgetItem(text);
        item->setTextAlignment((number ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
        return item;
    };
    auto short_robot = [](const std::string &robot) {
        const QString r = qs(robot);
        const int comma = r.lastIndexOf(',');
        return comma >= 0 ? r.mid(comma + 1).remove(')').trimmed() : r;
    };
    const int rows = static_cast<int>(t.stops.size()) + 1;
    time_table_->setRowCount(rows);
    int defaults = 0;
    for (int i = 0; i < static_cast<int>(t.stops.size()); ++i) {
        const BowlTimeLine &l = t.stops[i];
        time_table_->setItem(i, 0, cell(qs(l.label), false));
        time_table_->setItem(i, 1, cell(secs(l.median_s), true));
        auto *cups = cell(l.cups > 1 ? QString::number(l.cups) : QString("1"), true);
        if (l.cups > 1) cups->setForeground(pal.over);
        time_table_->setItem(i, 2, cups);
        auto *extra = cell(l.extra_s > 0 ? "+" + secs(l.extra_s) : QString("—"), true);
        if (l.extra_s > 0) extra->setForeground(pal.over);
        time_table_->setItem(i, 3, extra);
        auto *total = cell(secs(l.total_s), true);
        QFont bold = total->font();
        bold.setBold(true);
        total->setFont(bold);
        time_table_->setItem(i, 4, total);
        QString from;
        switch (l.source) {
        case TimeSource::Measured:
            from = QString("%1, %2 visits").arg(short_robot(l.robot)).arg(l.visits);
            break;
        case TimeSource::FewVisits:
            from = QString("%1, only %2 visit%3").arg(short_robot(l.robot)).arg(l.visits)
                       .arg(l.visits == 1 ? "" : "s");
            break;
        case TimeSource::Default:
            from = "default (no data)";
            ++defaults;
            break;
        }
        auto *src = cell(from, false);
        if (l.source != TimeSource::Measured) src->setForeground(pal.ink_soft);
        if (!l.spelling.empty())
            src->setToolTip(QString("Logged as \u201c%1\u201d").arg(qs(l.spelling)));
        time_table_->setItem(i, 5, src);
    }
    // The conveyor as the last row.
    const int c = rows - 1;
    time_table_->setItem(c, 0, cell(QString("Conveyor, station %1 to %2")
                                        .arg(layout.first_station).arg(layout.last_station),
                                    false));
    for (int k = 1; k < 4; ++k) time_table_->setItem(c, k, cell("", true));
    auto *conv = cell(secs(t.transit_s), true);
    QFont bold = conv->font();
    bold.setBold(true);
    conv->setFont(bold);
    time_table_->setItem(c, 4, conv);
    QStringList legs;
    for (const BowlTime::Leg &g : t.legs)
        legs << QString("%1\u2192%2 %3%4").arg(g.from).arg(g.to).arg(secs(g.s))
                    .arg(g.measured ? "" : " (default)");
    auto *conv_src = cell(t.positions_default == 0
                              ? QString("%1, measured").arg(short_robot(layout.line_robot))
                              : QString("%1; %2 position%3 default")
                                    .arg(short_robot(layout.line_robot))
                                    .arg(t.positions_default).arg(t.positions_default == 1 ? "" : "s"),
                          false);
    conv_src->setToolTip(legs.join("\n"));
    time_table_->setItem(c, 5, conv_src);

    const int header = time_table_->horizontalHeader()->sizeHint().height();
    time_table_->setFixedHeight(header + time_table_->verticalHeader()->defaultSectionSize() * rows
                                + 2 * time_table_->frameWidth());
    time_note_->setText(
        QString("Ideal: nothing waits on another bowl, so a busy line takes longer. Each extra "
                "portioner cup adds %1% of the ingredient's median.%2 Defaults and the line are "
                "under Settings \u2192 Robot stations.")
            .arg(std::round(layout.extra_cup_share * 100))
            .arg(defaults > 0 ? QString(" <span style='color:%1'>%2 stop%3 use a default time: "
                                        "no dispense data under %4 production name.</span>")
                                    .arg(pal.over.name()).arg(defaults)
                                    .arg(defaults == 1 ? "" : "s")
                                    .arg(defaults == 1 ? "its" : "their")
                              : QString()));
}

void MainWindow::update_portioner_table()
{
    const Menu *m = menu();
    if (!portioner_table_ || !m) return;
    const PortionerSettings ps = portioner_settings();
    const std::vector<PortionerRow> rows = portioner_table(*m, curves_, ps);
    const QString pct = QString("%1%").arg(std::round(ps.fill_share * 100));
    portioner_usable_->setText(
        ps.weight_limited()
            ? QString("One cup holds <b>%1 ml</b> or <b>%2 g</b>, whichever comes first, before a "
                      "portion is flagged.").arg(ps.usable_ml(), 0, 'f', 0).arg(ps.max_g, 0, 'f', 0)
            : QString("One cup holds <b>%1 ml</b> before a portion is flagged.")
                  .arg(ps.usable_ml(), 0, 'f', 0));

    portioner_table_->setHorizontalHeaderLabels(
        {"Ingredient", "Kind", "Curve", "ml per 100 g", "One cup holds",
         "Fits to brim", "Portion", "Max dispense", "Cups at max"});
    const QStringList tips = {
        "",
        "",
        "Where the mass-to-volume curve comes from (see Volume per gram)",
        "Volume of 100 g, unloaded, at the menu portion",
        QString("The most a portion may take before it is counted as needing a second cup: the "
                "grams that fill %1 ml (%2 of the cup)%3. ⚖ marks where weight is the limit.")
            .arg(ps.usable_ml(), 0, 'f', 0).arg(pct)
            .arg(ps.weight_limited() ? QString(", at most %1 g").arg(ps.max_g, 0, 'f', 0) : QString()),
        QString("Grams that fill the whole %1 ml cup").arg(ps.capacity_ml, 0, 'f', 0),
        "The largest menu portion, its volume and the share of one cup it fills",
        "max_dispense_weight_g, and the share of one cup it fills. Volume Fill can top a "
        "portion up toward it.",
        "Portioner cups the max dispense weight would take"};
    for (int c = 0; c < portioner_table_->columnCount(); ++c)
        if (QTableWidgetItem *h = portioner_table_->horizontalHeaderItem(c)) h->setToolTip(tips[c]);

    const theme::Palette &pal = theme::palette();
    auto cell = [](const QString &text, bool number) {
        auto *item = new QTableWidgetItem(text);
        item->setTextAlignment((number ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
        return item;
    };
    auto check = [&](const PortionerCheck &c) {
        if (c.grams <= 0) return cell("—", true);
        auto *item = cell(QString("%1 g · %2%").arg(std::round(c.grams)).arg(std::round(c.share * 100)),
                          true);
        item->setToolTip(QString("%1 ml, %2 cup%3%4").arg(std::round(c.ml)).arg(c.cups)
                             .arg(c.cups == 1 ? "" : "s")
                             .arg(c.over_weight ? QString(", by weight (over %1 g a cup)")
                                                      .arg(ps.max_g, 0, 'f', 0)
                                                : QString()));
        if (c.flagged()) {
            item->setForeground(pal.over);
            QFont bold = item->font();
            bold.setBold(true);
            item->setFont(bold);
        }
        return item;
    };
    int over_portion = 0, over_max = 0;
    portioner_table_->setRowCount(static_cast<int>(rows.size()));
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const PortionerRow &r = rows[i];
        over_portion += r.portion_flagged();
        over_max += r.max_flagged();
        auto *name = cell(qs(r.ingredient), false);
        if (r.portion_flagged() || r.max_flagged()) name->setForeground(pal.over);
        portioner_table_->setItem(i, 0, name);
        portioner_table_->setItem(i, 1, cell(qs(to_string(r.kind)), false));
        auto *curve = cell(qs(curve_label(r.source)), false);
        curve->setToolTip(qs(describe(choose_curve(r.ingredient, r.kind, curves_))));
        if (r.source != CurveSource::Own) curve->setForeground(pal.ink_soft);
        portioner_table_->setItem(i, 2, curve);
        const double ml_per_100 = r.portion.grams > 0 ? r.portion.ml / r.portion.grams * 100
                                  : r.g_to_brim > 0 ? ps.capacity_ml / r.g_to_brim * 100 : 0.0;
        portioner_table_->setItem(i, 3, cell(QString("%1 ml").arg(ml_per_100, 0, 'f', 0), true));
        auto *fits = cell(QString("%1%2 g").arg(r.weight_bound() ? "\u2696 " : "")
                              .arg(std::round(r.g_per_cup)), true);
        fits->setToolTip(r.weight_bound()
                             ? QString("Capped by the %1 g weight limit; %2 g would fill %3 ml.")
                                   .arg(ps.max_g, 0, 'f', 0).arg(std::round(r.g_at_threshold))
                                   .arg(ps.usable_ml(), 0, 'f', 0)
                             : QString("Fills %1 ml (%2 of the cup).").arg(ps.usable_ml(), 0, 'f', 0).arg(pct));
        QFont bold = fits->font();
        bold.setBold(true);
        fits->setFont(bold);
        portioner_table_->setItem(i, 4, fits);
        portioner_table_->setItem(i, 5, cell(QString("%1 g").arg(std::round(r.g_to_brim)), true));
        portioner_table_->setItem(i, 6, check(r.portion));
        portioner_table_->setItem(i, 7, check(r.max));
        auto *cups = cell(r.max.grams > 0 ? QString::number(r.max.cups) : QString("—"), true);
        if (r.max_flagged()) cups->setForeground(pal.over);
        portioner_table_->setItem(i, 8, cups);
    }
    const int header = portioner_table_->horizontalHeader()->sizeHint().height();
    portioner_table_->setFixedHeight(header + portioner_table_->verticalHeader()->defaultSectionSize()
                                                  * static_cast<int>(rows.size())
                                     + 2 * portioner_table_->frameWidth());

    QString note = rows.empty()
                       ? QString("%1 dispenses nothing from a station.").arg(qs(m->brand))
                       : QString("<b>%1</b>: what one portioner cup holds of each ingredient on its "
                                 "current curve. Estimated curves move as measurements come in. "
                                 "Sauces go in sauce cups, not a station's portioner cup.")
                             .arg(qs(m->brand));
    if (over_portion > 0 || over_max > 0)
        note += QString(" <span style='color:%1'>%2 ingredient%3 past one cup at the menu "
                        "portion, %4 at the max dispense weight.</span>")
                    .arg(pal.over.name()).arg(over_portion).arg(over_portion == 1 ? "" : "s")
                    .arg(over_max);
    portioner_note_->setText(note);
}

void MainWindow::alert_portioner(const QString &brand)
{
    if (brand.isEmpty() || portioner_alerted_.contains(brand)) return;
    portioner_alerted_.insert(brand);
    // After the event loop has the window up, and out of whatever brand change called it.
    QTimer::singleShot(0, this, [this, brand] {
        const Menu *m = nullptr;
        for (const Menu &x : menus_)
            if (qs(x.brand) == brand) m = &x;
        if (!m || m->recipes.empty()) return;
        const PortionerSettings ps = portioner_settings();
        const BrandAudit audit = audit_brand(*m, curves_, legacy_settings(), volume_fill_settings(), ps);
        QStringList lines;
        for (const RecipeAudit &r : audit.rows) {
            if (r.portioner.empty()) continue;
            QStringList parts;
            for (const PortionerCheck &c : r.portioner)
                parts << QString("%1 %2 g ≈ %3 ml (%4 cups%5)")
                             .arg(qs(c.ingredient)).arg(std::round(c.grams))
                             .arg(std::round(c.ml)).arg(c.cups)
                             .arg(c.over_weight ? ", by weight" : "");
            lines << QString("• %1: %2").arg(qs(r.recipe), parts.join(", "));
        }
        if (lines.isEmpty()) return;
        QMessageBox box(this);
        box.setIcon(QMessageBox::Warning);
        box.setWindowTitle("Portioner cups");
        box.setText(QString("%1 recipe%2 in %3 dispense more than one portioner cup (%4) of an "
                            "ingredient, so those stations cannot fill ahead of the bowl.")
                        .arg(lines.size()).arg(lines.size() == 1 ? "" : "s").arg(brand)
                        .arg(qs(portioner_limit_text(ps))));
        box.setInformativeText(lines.join("\n"));
        QPushButton *settings = box.addButton("Portioner settings…", QMessageBox::ActionRole);
        box.addButton(QMessageBox::Ok);
        box.exec();
        if (box.clickedButton() == settings)
            show_settings_page(static_cast<int>(settings_nav_.size()) - 1);
    });
}

void MainWindow::update_fill_note(const SimResult &r)
{
    const FillUncertainty &u = r.fill;
    if (!u.valid) {
        fill_note_->setText("");
        return;
    }
    const theme::Palette &pal = theme::palette();
    // Volumes relative to the food room: positive is over.
    auto rel = [&](double oz) {
        const double d = oz - u.room_oz;
        return QString("%1%2").arg(d >= 0 ? "+" : "−").arg(units::volume(std::fabs(d), true));
    };
    const double over = u.median_oz - u.room_oz;
    const QString median = over >= 0
        ? QString("<b>Median bowl: %1 over the food room</b>").arg(units::volume(over, true))
        : QString("<b>Median bowl: %1 under the food room</b>").arg(units::volume(-over, true));
    auto pct = [](double p) {
        const double v = p * 100;
        return v < 1 && v > 0 ? QString("&lt;1%") : v > 99 && v < 100 ? QString("&gt;99%")
                                                                    : QString("%1%").arg(std::round(v));
    };
    const double limit = risk_pct_ ? risk_pct_->value() / 100 : 0.10;
    const bool over_limit = u.p_over_room > limit;
    const QColor tone = over_limit ? pal.over : u.p_over_room > limit / 2 ? pal.mass : pal.accent;
    fill_note_->setText(
        QString("%1 (80% of bowls: %2 to %3)<br>"
                "<span style='color:%4'><b>%5</b> chance of overfilling the food room (%6 the "
                "%7 limit)</span> · <b>%8</b> of going over the rim")
            .arg(median, rel(u.p10_oz), rel(u.p90_oz), tone.name(), pct(u.p_over_room),
                 over_limit ? "over" : "within", pct(limit), pct(u.p_over_rim))
        + mound_line(r));
    fill_note_->setToolTip(
        QString("Food room %1 (the bowl less cups and chunk clearance); rim %2.\n"
                "Spread: for each ingredient, how far a bowl from a batch never measured lands "
                "from its curve (batch-to-batch variation, the curve's own uncertainty and bowl "
                "scatter, from the fitted curves), plus the dispense variation in Settings, "
                "added as independent. The limit is set under Settings \u2192 Dispense and is "
                "for reporting only.")
            .arg(units::volume(u.room_oz, true), units::volume(u.rim_oz, true)));
}

QString MainWindow::mound_line(const SimResult &r) const
{
    const BowlGeometry &g = r.settings.geometry;
    const FillUncertainty &u = r.fill;
    if (!g.mound || r.frames.empty() || u.median_oz <= 0) return {};
    const std::vector<double> &oz = r.last().per_item_oz;
    // The 80% range moves every layer together, so each is scaled by the same share.
    auto above_lid = [&](double total_oz) {
        const double scale = std::max(0.0, total_oz) / u.median_oz;
        return mound_peak_mm(g, mound_layers(r.items, oz, g, scale)) - g.lid_mm();
    };
    auto signed_mm = [](double d) {
        return QString("%1%2 mm").arg(d >= 0 ? "+" : "\u2212").arg(std::fabs(d), 0, 'f', 0);
    };
    bool own = false, defaulted = false;
    for (size_t i = 0; i < r.items.size() && i < oz.size(); ++i) {
        if (oz[i] <= 0.005) continue;
        (r.items[i].mound_slope_deg >= 0 ? own : defaulted) = true;
    }
    const QString how = own ? QString("Mounded at each ingredient's slope")
                            : QString("Mounded at %1\u00B0").arg(g.mound_slope_deg, 0, 'f', 0);
    const double mid = above_lid(u.median_oz);
    QString text = QString("<br>%1, the median bowl peaks <b>%2 mm %3 the lid</b>")
                       .arg(how).arg(std::fabs(mid), 0, 'f', 0)
                       .arg(mid > 0 ? "above" : "under");
    text += QString(" (80%: %1 to %2)").arg(signed_mm(above_lid(u.p10_oz)),
                                             signed_mm(above_lid(u.p90_oz)));
    text += mid > 0 ? QString(", which the lidder must press down.") : QString(".");
    return text;
}

DispenseVariation MainWindow::dispense() const
{
    DispenseVariation d;
    d.base = disp_base_->value() / 100.0;
    d.protein = disp_protein_->value() / 100.0;
    d.topping = disp_topping_->value() / 100.0;
    d.base_bias = bias_base_->value() / 100.0;
    d.protein_bias = bias_protein_->value() / 100.0;
    d.topping_bias = bias_topping_->value() / 100.0;
    return d;
}

void MainWindow::set_bowl_size(int index)
{
    const auto &sizes = compiled_bowl_sizes();
    if (index < 0 || index >= static_cast<int>(sizes.size())) return;
    bowl_index_ = index;
    for (int i = 0; i < static_cast<int>(bowl_buttons_.size()); ++i)
        bowl_buttons_[i]->setChecked(i == index);
    QSettings().setValue(bowl_prefs::kSelectedKey, qs(sizes[index].name));
    recompute();
}

BowlSize MainWindow::bowl_size() const
{
    const int i = bowl_index_;
    if (i < 0 || i >= static_cast<int>(bowl_sizes_.size()))
        return bowl_prefs::saved(compiled_bowl_sizes().front());
    const BowlSizeControls &c = bowl_sizes_[i];
    BowlSize s = c.compiled;
    s.capacity_oz = units::to_oz(c.capacity->value());
    s.depth_mm = c.depth->value();
    s.rim_diameter_mm = c.rim_d->value();
    s.floor_diameter_mm = c.floor_d->value();
    s.lid_rise_mm = c.lid_rise->value();
    s.lid_plateau_diameter_mm = c.lid_plateau_d->value();
    return s;
}

BowlGeometry MainWindow::geometry() const
{
    BowlGeometry g;
    g.enabled = heights_->isChecked();
    bowl_size().apply_to(g);
    g.cup_height_mm = cup_h_->value();
    g.cup_diameter_mm = cup_d_->value();
    g.cup_base_diameter_mm = cup_base_d_->value();
    g.piece_above_food_share = piece_share_->value() / 100.0;
    g.mound = mound_->isChecked();
    g.mound_slope_deg = mound_slope_->value();
    return g;
}

void MainWindow::update_geometry_note(double capacity_oz, const SauceCups &sauce,
                                      const BowlGeometry &g, double chunk_mm)
{
    if (!g.enabled) {
        geometry_note_->setText(QString("Fit is judged by volume alone; each sauce cup "
                                        "takes its %1 ml charge.")
                                    .arg(sauce.cup_ml, 0, 'f', 0));
        return;
    }
    SauceCups none = sauce;
    none.cups = 0;
    const double room = food_capacity_oz(capacity_oz, none, g, 0);
    const double after_chunks = food_capacity_oz(capacity_oz, none, g, chunk_mm);
    const double after_cups = food_capacity_oz(capacity_oz, sauce, g, chunk_mm);

    constexpr double kMlPerOz = 29.5735295625;
    const double fill_mm = g.height_of_mm3(capacity_oz * kMlPerOz * 1000.0);
    QString text = QString("Fill line %1 mm up a %2 mm bowl (%3 to the rim); lid at %4 mm. ")
                       .arg(fill_mm, 0, 'f', 1).arg(g.depth_mm, 0, 'f', 1)
                       .arg(units::volume(g.rim_ml() / kMlPerOz, true))
                       .arg(g.lid_mm(), 0, 'f', 1);
    if (sauce.cups > 0)
        text += QString("%1 %2 take%3 <b>%4</b>. ")
                    .arg(sauce.cups).arg(sauce.cups == 1 ? "cup" : "cups")
                    .arg(sauce.cups == 1 ? "s" : "")
                    .arg(units::volume(after_chunks - after_cups, true));
    if (chunk_mm > 0 && room - after_chunks < 0.01)
        text += QString("The tallest chunk (%1 mm) clears the lid from the fill line. ")
                    .arg(chunk_mm, 0, 'f', 0);
    else if (chunk_mm > 0)
        text += QString("The tallest chunk (%1 mm) needs <b>%2</b> of clearance. ")
                    .arg(chunk_mm, 0, 'f', 0)
                    .arg(units::volume(room - after_chunks, true));
    text += QString("That leaves <b>%1</b> for food.").arg(units::volume(after_cups, true));

    // Guesses behind these numbers are listed under the header's estimates button.
    geometry_note_->setText(text);
}

void MainWindow::update_step_table()
{
    const Menu *m = menu();
    if (!step_table_ || !m) return;
    const double target = step_target_ml_->value();
    const std::vector<StepRow> rows = step_table(*m, curves_, target);

    step_table_->setHorizontalHeaderLabels(
        {"Ingredient", "Kind", "Curve", "ml at 1 g", "Exponent", "Portion", "ml per g", "g per ml",
         "Next g adds",
         "Step now", "Step adds", QString("Step for %1 ml").arg(target, 0, 'g', 4)});
    const QStringList tips = {
        "",
        "",
        "Where the mass-to-volume curve comes from. Measured is this ingredient's own "
        "readings (fitted with the rest when the fitted curves are loaded); group is its pool "
        "group's typical curve; borrowed is a relative's; composite averages every measured "
        "curve of its kind; flat is a fixed rate with nothing measured behind it.",
        "The Catalog volume_curve ml_at_1_g: the volume of 1 g, in ml, exactly what "
        "--export-volume-fill writes. A flat rate is written as its ml per 100 g / 100 with "
        "exponent 1. Hover a value for full precision and the production spellings it applies to.",
        "The Catalog volume_curve volume_exponent: how volume grows with mass (1 is "
        "proportional; below 1 the ingredient compacts), exactly what --export-volume-fill writes",
        "The menu portion, where the ramp starts",
        "Volume of the portion over its mass",
        "Mass per ml of the portion: the inverse of ml per g",
        "What one more gram adds at the portion. Below ml per g when the ingredient "
        "compacts, so each gram buys less room than the average one before it.",
        "step_g as the menu sets it",
        "What one step adds from the portion",
        "The step, in grams, that adds the target volume from the portion"};
    for (int c = 0; c < step_table_->columnCount(); ++c)
        if (QTableWidgetItem *h = step_table_->horizontalHeaderItem(c)) h->setToolTip(tips[c]);

    const theme::Palette &pal = theme::palette();
    auto cell = [](const QString &text, bool number) {
        auto *item = new QTableWidgetItem(text);
        item->setTextAlignment((number ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
        return item;
    };
    auto grams = [](double g) { return QString("%1 g").arg(g, 0, 'f', 1); };
    auto ml = [](double v) { return QString("%1 ml").arg(v, 0, 'f', v < 10 ? 2 : 1); };
    int measured = 0;
    step_table_->setRowCount(static_cast<int>(rows.size()));
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const StepRow &r = rows[i];
        const bool portion = r.portion_g > 0;
        measured += r.source == CurveSource::Own;
        auto *name = cell(qs(r.ingredient), false);
        step_table_->setItem(i, 0, name);
        step_table_->setItem(i, 1, cell(qs(to_string(r.kind)), false));
        auto *curve = cell(qs(curve_label(r.source)), false);
        curve->setToolTip(qs(describe(choose_curve(r.ingredient, r.kind, curves_))));
        // An estimate is shown as one, like the estimates on the bowl.
        if (r.source != CurveSource::Own) curve->setForeground(pal.ink_soft);
        step_table_->setItem(i, 2, curve);
        const QString catalog_tip = QString("ml_at_1_g = %1, volume_exponent = %2\nCatalog name%3: %4")
                                        .arg(qs(std::format("{}", r.catalog_ml_at_1_g)),
                                             qs(std::format("{}", r.catalog_volume_exponent)))
                                        .arg(r.catalog_names.size() == 1 ? "" : "s")
                                        .arg(qs(join(r.catalog_names, ", ")));
        auto *k = cell(QString::number(r.catalog_ml_at_1_g, 'g', 6), true);
        auto *p = cell(QString::number(r.catalog_volume_exponent, 'f', 4), true);
        k->setToolTip(catalog_tip);
        p->setToolTip(catalog_tip);
        step_table_->setItem(i, 3, k);
        step_table_->setItem(i, 4, p);
        step_table_->setItem(i, 5, cell(portion ? grams(r.portion_g) : "—", true));
        step_table_->setItem(i, 6, cell(portion ? QString::number(r.ml_per_g, 'f', 2) : "—", true));
        step_table_->setItem(i, 7, cell(portion ? QString::number(r.g_per_ml, 'f', 2) : "—", true));
        step_table_->setItem(i, 8, cell(ml(r.marginal_ml_per_g), true));
        step_table_->setItem(i, 9, cell(r.step_g > 0 ? grams(r.step_g) : "—", true));
        step_table_->setItem(i, 10, cell(r.step_g > 0 ? ml(r.step_ml) : "—", true));
        auto *suggested = cell(QString("%1 g").arg(r.step_g_for_target, 0, 'f', 2), true);
        QFont bold = suggested->font();
        bold.setBold(true);
        suggested->setFont(bold);
        step_table_->setItem(i, 11, suggested);
    }
    const int header = step_table_->horizontalHeader()->sizeHint().height();
    step_table_->setFixedHeight(header + step_table_->verticalHeader()->defaultSectionSize()
                                             * static_cast<int>(rows.size())
                                + 2 * step_table_->frameWidth());

    const QString method_name = "robot-dispensed";
    step_note_->setText(
        rows.empty()
            ? QString("%1 dispenses nothing from a station.").arg(qs(m->brand))
            : QString("<b>%1</b>, on the %2 curves. <b>%3</b> of %4 ingredients have curves "
                      "of their own; the rest are estimates, and their numbers move as "
                      "measurements come in. Sauces go in cups and have no step.")
                  .arg(qs(m->brand), method_name)
                  .arg(measured)
                  .arg(rows.size()));
}

void MainWindow::recompute()
{
    if (loading_) return;
    // Every setting that moves this bowl moves the builder's too.
    if (builder_) builder_->refresh();
    const Menu *m = menu();
    if (!m) return;
    update_step_table();
    update_portioner_table();

    const bool volume = model_ == Model::VolumeFill;
    VolumeFillResult vfr;
    if (volume) {
        vfr = volume_fill(assemble_bowl(), legacy_settings(), volume_fill_settings());
        last_ = vfr.sim;
    } else {
        last_ = simulate(assemble_bowl(), legacy_settings());
    }
    const SimResult &r = last_;
    update_fill_note(r);
    const SimSettings &settings = r.settings;   // carries the bowl's tallest chunk
    update_geometry_note(settings.bowl_capacity_oz, settings.sauce, settings.geometry,
                         settings.chunk_height_mm);
    const theme::Palette &pal = theme::palette();
    const double cap = settings.food_capacity_oz();
    const Frame &last = r.last();

    // ---- verdict ----------------------------------------------------------
    QString head, sub;
    QColor accent_border = pal.rule_strong, accent_fill = pal.panel_sunk,
           head_colour = pal.ink;
    const double shortfall = settings.floor_g - last.grams;

    if (volume) {
        // Volume Fill's own outcomes, against its fit target.
        const QString limit = units::volume(vfr.limit_oz, true);
        const QString pct = QString("%1%").arg(std::round(fit_pct_->value()));
        switch (vfr.status) {
        case VolumeFillStatus::FilledToLimit:
            head = vfr.passes_up > 0 ? "Topped up to the limit, and it fits"
                                     : "Fits as written — one more pass would not";
            sub = (vfr.passes_up > 0
                       ? QString("%1 pass%2 up bring it to %3 at %4 g; the next would pass "
                                 "%5 (%6 of the food room). The weight floor plays no part.")
                             .arg(vfr.passes_up).arg(vfr.passes_up == 1 ? "" : "es")
                             .arg(units::volume(last.ounces, true)).arg(std::round(last.grams))
                       : QString("%1 at %2 g; a pass up would take it past %3 (%4 of the "
                                 "food room).")
                             .arg(units::volume(last.ounces, true)).arg(std::round(last.grams)))
                      .arg(limit, pct);
            accent_border = pal.accent; accent_fill = pal.accent_soft; head_colour = pal.accent;
            break;
        case VolumeFillStatus::AtMax:
            head = "Everything at its max, under the limit";
            sub = QString("Every ingredient that steps is at its max after %1 pass%2: %3 at "
                          "%4 g, %5 short of %6.")
                      .arg(vfr.passes_up).arg(vfr.passes_up == 1 ? "" : "es")
                      .arg(units::volume(last.ounces, true)).arg(std::round(last.grams))
                      .arg(units::volume(vfr.limit_oz - last.ounces, true), limit);
            break;
        case VolumeFillStatus::SteppedDown:
            head = "Over as written — stepped down to fit";
            sub = QString("As written it is %1. %2 pass%3 down bring the bases and toppings "
                          "to %4 at %5 g, within %6; proteins keep their portion.")
                      .arg(units::volume(r.first().ounces, true))
                      .arg(vfr.passes_down).arg(vfr.passes_down == 1 ? "" : "es")
                      .arg(units::volume(last.ounces, true)).arg(std::round(last.grams))
                      .arg(limit);
            accent_border = pal.accent; accent_fill = pal.accent_soft; head_colour = pal.accent;
            break;
        case VolumeFillStatus::StillOver:
            head = "Still over, even stepped down as far as allowed";
            sub = QString("With every base and topping at %1% of its portion the bowl is "
                          "%2, past %3. The proteins alone, or the recipe, have to change.")
                      .arg(std::round(min_pct_->value()))
                      .arg(units::volume(last.ounces, true), limit);
            accent_border = pal.over; accent_fill = pal.over_soft; head_colour = pal.over;
            break;
        }
    } else switch (r.verdict) {
    case Verdict::NoFloor:
        head = r.crossed_at_g ? "No floor is set, and the bowl is already over"
                              : "No weight floor applies — the ramp never fires";
        sub = (m->floors.empty()
                   ? "This menu carries no dynamic_portion_increases at all, so nothing "
                     "ever ramps. "
                   : "No filter in this menu matches this combination of ingredients, so "
                     "the algorithm returns without touching the bowl. ")
              + QString("As ordered it is %1 at %2 g, %3% of the bowl.")
                    .arg(units::volume(last.ounces, true)).arg(std::round(last.grams))
                    .arg(std::round(last.ounces / cap * 100));
        if (r.crossed_at_g) { accent_border = pal.over; accent_fill = pal.over_soft;
                              head_colour = pal.over; }
        break;
    case Verdict::FitsMassBound:
        head = "Mass limit binds first. The bowl fits.";
        sub = QString("Clears %1 g at %2 g and %3 — %4 under the %5 limit.")
                  .arg(std::round(settings.floor_g)).arg(std::round(last.grams))
                  .arg(units::volume(last.ounces, true),
                       units::volume(cap - last.ounces, true),
                       units::volume(cap, true));
        accent_border = pal.accent; accent_fill = pal.accent_soft; head_colour = pal.accent;
        break;
    case Verdict::Saturated:
        head = "Neither limit reached — the ingredients saturate first";
        sub = QString("Everything is at its max%1 the %2 g floor, at %3 with %4 spare.")
                  .arg(shortfall >= 1 ? QString(" %1 g short of").arg(std::round(shortfall))
                                      : QString(", landing on"))
                  .arg(std::round(settings.floor_g))
                  .arg(units::volume(last.ounces, true),
                       units::volume(cap - last.ounces, true));
        break;
    case Verdict::OverAtStart:
        head = "Over the bowl before the ramp starts";
        sub = QString("The ordered portions alone come to %1 at %2 g — past %3 with no "
                      "ramping at all. No weight floor can fix this; the portions "
                      "themselves have to come down.")
                  .arg(units::volume(r.first().ounces, true))
                  .arg(std::round(r.first().grams))
                  .arg(units::volume(cap, true));
        accent_border = pal.over; accent_fill = pal.over_soft; head_colour = pal.over;
        break;
    case Verdict::OverWhileRamping:
        head = "Volume limit binds first";
        sub = QString("The bowl passes %1 at %2 g, %3 g before the ramp stops at "
                      "%4 g. A floor near %5 would keep it inside the bowl.")
                  .arg(units::volume(cap, true))
                  .arg(std::round(*r.crossed_at_g))
                  .arg(std::round(last.grams - *r.crossed_at_g))
                  .arg(std::round(last.grams))
                  .arg(r.highest_safe_floor_g
                           ? QString("%1 g").arg(std::round(*r.highest_safe_floor_g))
                           : QString("below the starting weight"));
        accent_border = pal.over; accent_fill = pal.over_soft; head_colour = pal.over;
        break;
    }
    verdict_head_->setText(head);
    verdict_head_->setStyleSheet(QString("color:%1;").arg(head_colour.name()));
    verdict_sub_->setText(sub);
    {
        // Each station's portioner cup, at what this bowl dispenses.
        const PortionerSettings ps = portioner_settings();
        const std::vector<PortionerCheck> flags = portioner_flags(r.items, ps);
        QStringList parts;
        for (const PortionerCheck &c : flags)
            parts << QString("<b>%1</b> %2 g ≈ %3 ml: <b>%4 cups</b> (%5)")
                         .arg(qs(c.ingredient).toHtmlEscaped()).arg(std::round(c.grams))
                         .arg(std::round(c.ml)).arg(c.cups)
                         .arg(c.over_weight ? QString("over %1 g").arg(ps.max_g, 0, 'f', 0)
                                            : QString("%1% of one").arg(std::round(c.share * 100)));
        verdict_portioner_->setText(
            QString("<span style='color:%1'>\u26a0 Over one portioner cup — %2. %3 "
                    "cannot be filled ahead of the bowl.</span>")
                .arg(pal.over.name()).arg(parts.join("; "))
                .arg(flags.size() == 1 ? "Its station" : "Their stations"));
        verdict_portioner_->setToolTip(
            QString("A portioner cup holds %1 ml; a portion over %2 is counted as needing "
                    "another. Settings → Portioner cups lists what one cup holds of each "
                    "ingredient.")
                .arg(ps.capacity_ml, 0, 'f', 0).arg(qs(portioner_limit_text(ps))));
        verdict_portioner_->setVisible(!flags.empty());
        if (!flags.empty() && accent_border != pal.over) accent_border = pal.over;
    }
    verdict_panel_->setStyleSheet(
        QString("QFrame#panel{background:%1;border:1px solid %2;border-radius:10px;}")
            .arg(accent_fill.name(), accent_border.name()));

    // ---- stat tiles -------------------------------------------------------
    stat_value_[0]->setText(QString("%1 g").arg(std::round(last.grams)));
    stat_value_[1]->setText(units::volume(last.ounces, true));
    stat_value_[2]->setText(QString("%1 %").arg(std::round(last.ounces / cap * 100)));
    stat_value_[3]->setText(units::volume(r.squeezed_oz(), true));
    stat_tile_[3]->setVisible(settings.compress);
    stat_value_[4]->setText(
        r.crossed_at_g ? (r.highest_safe_floor_g
                              ? QString("%1 g").arg(std::round(*r.highest_safe_floor_g))
                              : QString("none"))
                       : QString("no limit"));
    stat_value_[4]->setStyleSheet(QString("color:%1;").arg(pal.mass.name()));
    for (int i = 0; i < 5; ++i) stat_key_[i]->setText(kLegacyKeys[i]);
    if (volume) {
        static const char *const kVolumeKeys[5] = {"Bowl at", "Final volume", "Fill",
                                                   "Passes", "Fit target"};
        for (int i = 0; i < 5; ++i) stat_key_[i]->setText(kVolumeKeys[i]);
        stat_tile_[3]->setVisible(true);
        stat_value_[3]->setText(vfr.passes_down > 0 ? QString("%1 down").arg(vfr.passes_down)
                                                    : QString("%1 up").arg(vfr.passes_up));
        stat_value_[4]->setText(units::volume(vfr.limit_oz, true));
    }
    show_bowl_cost(r.items);

    // ---- breakdown --------------------------------------------------------
    double total_oz = 0;
    for (double oz : last.per_item_oz) total_oz += oz;
    if (total_oz <= 0) total_oz = 1;

    // The diagram goes first: the table is its legend, keyed by the colours it drew.
    diagram_->set_result(r);
    const std::vector<QColor> band = diagram_->item_colours();

    // Start, Step, Max and the rate are edited in place; the rest read the result.
    std::vector<BreakdownRow> rows;
    for (size_t i = 0; i < r.items.size(); ++i) {
        const BowlItem &it = r.items[i];
        const double added_g = it.final_g - it.start_g;
        const double added_oz = last.per_item_oz[i] - r.first().per_item_oz[i];
        const double squeeze =
            last.per_item_oz_uncompressed[i] - last.per_item_oz[i];

        BreakdownRow row;
        row.key = qs(it.name);
        row.name = qs(it.name);
        row.kind = ingredient_tip(it);
        if (settings.compress && squeeze > 0.05)
            row.kind += QString("\nSqueezed %1 by the load above it.")
                            .arg(units::volume(squeeze, true));
        row.swatch = band[i];
        row.edited = row_edited(qs(it.name));
        auto plain = [](const QString &text) { TableCell c; c.text = text; return c; };
        row.cells = {
            portion_cell(qs(it.name), Field::Start, it.start_g),
            portion_cell(qs(it.name), Field::Step, it.step_g),
            portion_cell(qs(it.name), Field::Max, it.max_g),
            plain(QString("%1 g").arg(std::round(it.final_g))),
            plain(std::fabs(added_g) > 0.05
                      ? QString("%1%2").arg(added_g > 0 ? "+" : "\u2212")
                            // Under the display's last digit, say so rather than "0".
                            .arg(units::from_oz(std::fabs(added_oz)) < (units::metric() ? 0.5 : 0.05)
                                     ? QString("<%1 %2").arg(units::metric() ? "1" : "0.1",
                                                             units::suffix())
                                     : units::volume(std::fabs(added_oz), true))
                      : QString("\u2014")),
            plain(units::volume(last.per_item_oz[i], true)),
            plain(QString("%1%").arg(std::round(last.per_item_oz[i] / total_oz * 100))),
            rate_cell(qs(it.name)),
        };
        rows.push_back(row);
    }
    fill_portion_table(rows, {"Ingredient", "Start g", "Step g", "Max g", "Final",
                              "Added", "Volume", "Share",
                              QString("%1/100 g").arg(units::suffix())},
                       {{1, "The portion before any ramp. Click to edit."},
                        {2, "Grams added to this ingredient on each ramp pass. Click to edit."},
                        {3, "The most the dispenser will give. Click to edit."},
                        {5, "Volume the ramp added"},
                        {8, QString("Volume per 100 g at the start portion. Edit it to make "
                                    "the ingredient fluffier or denser; its curve keeps its "
                                    "shape.")}});
    static_cast<BowlCard *>(bowl_row_)->relayout();

    // ---- footnote ---------------------------------------------------------
    std::vector<const BowlItem *> ramped;
    for (size_t i = 0; i < r.items.size(); ++i)
        if (r.items[i].final_g - r.items[i].start_g > 0.05) ramped.push_back(&r.items[i]);

    const QString scaling =
        QString("<b>%1</b> ingredient%2 ramp together at <b>%3 g</b> per pass, of which "
                "the base%4 <b>%5%</b>. %6")
            .arg(r.items.size())
            .arg(r.items.size() == 1 ? "" : "s")
            .arg(fmt(r.grams_per_pass()))
            .arg(std::count_if(r.items.begin(), r.items.end(),
                               [](const BowlItem &i) { return i.kind == Kind::Base; }) == 1
                     ? " supplies" : "s supply")
            .arg(std::round(r.base_share_of_step() * 100))
            .arg(volume ? QString("Every pass is checked against the fit target before it "
                                  "is taken.")
                        : QString("Add another topping and the floor arrives in fewer "
                                  "passes, so the greens are asked for less of it."));

    if (ramped.size() > 1) {
        auto cost = [&](const BowlItem *i) { return i->marginal_oz_per_100g(i->final_g); };
        const BowlItem *worst = *std::max_element(ramped.begin(), ramped.end(),
                                   [&](auto a, auto b) { return cost(a) < cost(b); });
        const BowlItem *best = *std::min_element(ramped.begin(), ramped.end(),
                                   [&](auto a, auto b) { return cost(a) < cost(b); });
        double oz_per_pass = 0;
        for (size_t i = 0; i < r.items.size(); ++i)
            oz_per_pass += last.per_item_oz[i] - r.first().per_item_oz[i];
        oz_per_pass /= std::max(1, r.passes);

        const double ratio = cost(best) > 0 ? cost(worst) / cost(best) : 1.0;
        foot_note_->setText(
            (ratio > 1.15
                 ? QString("At the mass the ramp ends on, <b>%1</b> costs <b>%2×</b> the "
                           "volume per added gram that %3 does (%4 vs %5 %6 per +100 g). ")
                       .arg(qs(worst->name)).arg(fmt(ratio, 2)).arg(qs(best->name))
                       .arg(units::rate(cost(worst)), units::rate(cost(best)),
                            units::suffix())
                 : QString("At the mass the ramp ends on, everything that ramps costs "
                           "about the same per added gram (%1 vs %2 %3 per +100 g). ")
                       .arg(units::rate(cost(best)), units::rate(cost(worst)),
                            units::suffix()))
            + scaling
            + QString(" Each pass costs %1 of bowl.")
                  .arg(units::volume(oz_per_pass, true)));
    } else if (ramped.size() == 1) {
        foot_note_->setText(QString("Only <b>%1</b> ramps: %2 of bowl spent to gain "
                                    "%3 g, over %4 passes.")
                                .arg(qs(ramped[0]->name))
                                .arg(units::volume(
                                    last.per_item_oz[0] - r.first().per_item_oz[0], true))
                                .arg(std::round(ramped[0]->final_g - ramped[0]->start_g))
                                .arg(r.passes));
    } else {
        foot_note_->setText("Nothing ramps — the bowl already clears its floor, this "
                            "menu sets no floor, or everything starts at its max.");
    }
    if (volume && vfr.passes_up == 0 && vfr.passes_down == 0)
        foot_note_->setText(vfr.status == VolumeFillStatus::AtMax
                                ? QString("Nothing steps: every ingredient is at its max or "
                                          "has no step_g.")
                                : QString("Dispensed as written: one more pass up would not "
                                          "fit."));
    if (volume && vfr.passes_down > 0) {
        // What stepping down took, ingredient by ingredient.
        QStringList taken;
        for (const BowlItem &it : r.items)
            if (it.start_g - it.final_g > 0.05)
                taken << QString("%1 \u2212%2 g").arg(qs(it.name))
                             .arg(QString::number(it.start_g - it.final_g, 'g', 3));
        foot_note_->setText(QString("Stepped down %1 pass%2 by each ingredient's step_g, then "
                                    "to the 5 g the robot dispenses: %3. Proteins are never "
                                    "stepped down; nothing goes below %4% of its portion.")
                                .arg(vfr.passes_down).arg(vfr.passes_down == 1 ? "" : "es")
                                .arg(taken.isEmpty() ? QString("nothing") : taken.join(", "))
                                .arg(std::round(min_pct_->value())));
    }

    render_photos(r.items);

    ramp_chart_->set_show_uncompressed(settings.compress);
    ramp_chart_->set_result(r);
    curve_filter_->set_options(qsl(curves_.ingredients()));
    curve_chart_->set_curves(&curves_);

    update_curve_note();
    update_settings_summary(r.fill);
    update_estimates(r.items);
    show_bowl_time(bowl_time_for(*m, r.items, picked_sauces_));
}

void MainWindow::show_settings_page(int page)
{
    open_settings(true);
    if (page >= 0 && page < static_cast<int>(settings_nav_.size())) settings_nav_[page]->click();
}

void MainWindow::update_estimates(const std::vector<BowlItem> &items)
{
    enum Page { kBowl, kDispense, kMounding, kCompression, kMeasurements, kIngredients,
                kStations };
    std::vector<Estimate> list;
    auto go_page = [this](int page) { return [this, page] { show_settings_page(page); }; };
    const Menu *m = menu();
    const BowlGeometry g = geometry();

    // Curves standing in for measurements the ingredient does not have yet.
    for (const BowlItem &it : items) {
        const CurveChoice c = choose_curve(it.name, it.kind, curves_);
        if (c.source != CurveSource::Own)
            list.push_back({QString("%1: not measured, %2").arg(qs(it.name), qs(describe(c))),
                            go_page(kMeasurements)});
    }
    // Manual Entry names no brand carries: their ramp settings are typical, not real.
    if (m && m->brand == kManualEntryBrand)
        for (const BowlItem &it : items)
            if (const Ingredient *ing = m->find(it.name);
                ing && ing->source == WeightSource::Class)
                list.push_back({QString("%1: written in, so its portion and ramp are typical "
                                        "for a %2").arg(qs(it.name), qs(to_string(ing->kind)).toLower()),
                                go_page(kStations)});
    // Heights and slopes no one has measured.
    if (g.enabled) {
        double tallest = 0;
        for (const BowlItem &it : items) {
            tallest = std::max(tallest, it.piece_height_mm);
            const Ingredient *ing = m ? m->find(it.name) : nullptr;
            if (ing && ing->piece_height_placeholder && it.piece_height_mm > 0)
                list.push_back({QString("%1: piece height is a placeholder (%2 mm)")
                                    .arg(qs(it.name)).arg(it.piece_height_mm, 0, 'f', 0),
                                [this] { show_mappings(); }});
        }
        if (tallest > 0 && g.piece_above_food_share == BowlGeometry::kPlaceholderPieceAboveFoodShare)
            list.push_back({"How far pieces stand above the food is a placeholder",
                            go_page(kMounding)});
    }
    if (g.mound && g.mound_slope_deg == BowlGeometry::kPlaceholderMoundSlope) {
        QStringList defaulted;
        for (const BowlItem &it : items)
            if (it.mound_slope_deg < 0) defaulted << qs(it.name);
        if (!defaulted.isEmpty())
            list.push_back({QString("Mound slope is a placeholder (%1)").arg(defaulted.join(", ")),
                            go_page(kMounding)});
    }
    if (compress_->isChecked())
        list.push_back({"Compression is extrapolated: no loaded bowls were measured",
                        go_page(kCompression)});
    {
        QStringList unsourced;
        for (const BowlItem &it : items)
            if (costs_.per_kg(it.name) && costs_.source_of(it.name) != CostSource::KitchenOs)
                unsourced << QString("%1 (%2)").arg(qs(it.name), qs(to_string(costs_.source_of(it.name))));
        if (!unsourced.isEmpty())
            list.push_back({QString("Price not from KitchenOS: %1").arg(unsourced.join(", ")), {}});
    }
    if (m && recipe_->currentIndex() > 0)
        for (const Recipe &r : m->recipes)
            if (r.name == recipe_->currentData().toString() && r.unweighted() > 0)
                list.push_back({QString("%1 recipe item%2 had no weight in the menu")
                                    .arg(r.unweighted()).arg(r.unweighted() == 1 ? "" : "s"),
                                {}});

    estimates_list_ = std::move(list);
    const int n = static_cast<int>(estimates_list_.size());
    estimates_->setVisible(n > 0 && view_ != View::Builder);
    estimates_->setText(QString("ⓘ  %1 estimate%2").arg(n).arg(n == 1 ? "" : "s"));
    QStringList tip;
    for (const Estimate &e : estimates_list_) tip << QString("• ") + e.text;
    estimates_->setToolTip("What this bowl's numbers rest on that is not measured yet:\n"
                           + tip.join("\n"));
}

void MainWindow::show_bowl_cost(const std::vector<BowlItem> &items)
{
    const BowlCost c = cost_bowl(items, costs_);
    QLabel *value = stat_value_[kStatTiles - 1];
    // An asterisk when any price is an estimate, a placeholder or a kind default: the
    // tooltip says which.
    value->setText(c.lines.empty() ? QString("—")
                                   : QString("$%1%2").arg(c.total, 0, 'f', 2)
                                         .arg(c.all_kitchenos() ? "" : " *"));
    QStringList tip;
    tip << "Food cost of the finished bowl: each ingredient's final mass at its price in "
           "data/ingredient_costs.csv. Sauce cups are not included.";
    for (const BowlCostLine &l : c.lines) {
        const std::optional<double> kg = costs_.per_kg(l.name);
        tip << QString("• %1: %2 g → $%3 (%4)")
                   .arg(qs(l.name))
                   .arg(std::round(l.grams))
                   .arg(l.cost, 0, 'f', 2)
                   .arg(l.known ? QString("$%1/kg, %2").arg(*kg, 0, 'f', 2).arg(qs(to_string(l.source)))
                                : QString("no price, its kind's default"));
    }
    if (!c.lines.empty() && !c.all_kitchenos())
        tip << QString("%1% of this cost is priced from KitchenOS.")
                   .arg(std::round(c.kitchenos_share() * 100));
    value->setToolTip(tip.join("\n"));
    stat_tile_[kStatTiles - 1]->setToolTip(value->toolTip());
}

void MainWindow::update_settings_summary(const FillUncertainty &u)
{
    QString text = QString("<b>%1</b> \u00B7 %2")
                       .arg(recipe_->currentIndex() > 0 ? recipe_->currentText()
                                                        : QString("Build your own"),
                            verdict_head_->text());
    if (u.valid) {
        const double over = u.median_oz - u.room_oz;
        text += QString(" \u00B7 median bowl %1 %2 the food room \u00B7 %3% chance of "
                        "overfilling")
                    .arg(units::volume(std::fabs(over), true), over >= 0 ? "over" : "under")
                    .arg(std::round(u.p_over_room * 100));
    }
    settings_summary_->setText(text);
}

void MainWindow::update_curve_note()
{
    QStringList bits;
    for (const std::string &n : curves_.ingredients())
        bits << QString("%1 (%2)").arg(qs(n)).arg(curves_.count(n));
    const int files = static_cast<int>(measurements_.files.size());
    QString text = QString("<b>%1</b> measurements from %2 file%3 in "
                           "<code>data/measurements</code>")
                       .arg(curves_.observations().size()).arg(files)
                       .arg(files == 1 ? "" : "s");
    text += bits.isEmpty() ? QString(".") : QString(": %1.").arg(bits.join(", "));
    const Backfill &bf = measurements_.backfill;
    if (bf.valid)
        text += QString(" Backfilled from %1 (%2 readings): ×%3 at 10 ml, ×%4 at 50 ml, "
                        "×%5 at 200 ml.")
                    .arg(qs(bf.reference)).arg(bf.points)
                    .arg(bf.factor_at_ml(10), 0, 'f', 2).arg(bf.factor_at_ml(50), 0, 'f', 2)
                    .arg(bf.factor_at_ml(200), 0, 'f', 2);
    else if (measurements_.backfill_requested)
        text += QString(" <span style='color:%1'>Backfill is on but there is no usable "
                        "\"test ...\" ladder (%2 readings; %3 needed).</span>")
                    .arg(theme::palette().over.name()).arg(bf.points).arg(kMinReferencePoints);
    if (const int n = measurements_.dropped_total()) {
        QStringList parts;
        for (const auto &[name, count] : measurements_.dropped)
            parts << QString("%1 %2").arg(qs(name)).arg(count);
        text += QString(" Ignored %1 impossible reading%2 (%3).")
                    .arg(n).arg(n == 1 ? "" : "s").arg(parts.join(", "));
    }
    // Can the 80% ranges be trusted? Predict each scanned mixed bowl from the single-
    // ingredient curves and see how often the scan lands inside its range.
    const RangeCheck rc = check_ranges(measurements_.bowls, curves_,
                                       compress_->isChecked() ? load_transfer_->value() : 0.0);
    if (rc.bowls) {
        const double share = rc.inside_share();
        const bool off = share < 0.65 || share > 0.95 || rc.above > 2 * rc.below + 3
                         || rc.below > 2 * rc.above + 3;
        text += QString(" <span style='color:%1'>Range check: %2 of %3 mixed bowls (%4%) "
                        "landed inside their predicted 80% range (%5 above, %6 below)%7.</span>")
                    .arg((off ? theme::palette().over : theme::palette().ink_soft).name())
                    .arg(rc.inside).arg(rc.bowls).arg(std::round(share * 100))
                    .arg(rc.above).arg(rc.below)
                    .arg(off ? "; the overfill odds are not yet trustworthy" : "");
    }
    if (squash_.valid)
        text += QString(" Squash fit from %1 mixed bowl%2 (not applied): load transfer %3%4.")
                    .arg(squash_.bowls).arg(squash_.bowls == 1 ? "" : "s")
                    .arg(squash_.load_transfer, 0, 'f', 2)
                    .arg(squash_.at_bound ? ", at its limit" : "");
    QStringList bad;
    for (const MeasurementFile &f : measurements_.files)
        if (f.failed) bad << qs(f.name);
    if (measurements_.folder_missing || bad.size())
        text += QString(" <span style='color:%1'>%2</span>")
                    .arg(theme::palette().over.name(),
                         measurements_.folder_missing
                             ? QString("The folder does not exist yet; upload a file to create it.")
                             : QString("Not loaded: %1.").arg(bad.join(", ")));
    const FittedCurves &fc = curves_.fitted();
    if (fc.loaded)
        text += QString(" Curves fitted together (hierarchical Bayesian, %1): a new batch typically "
                        "shifts volume by \u00B1%2%; ingredients with no measurements take their pool "
                        "group's typical curve.")
                    .arg(qs(fc.fitted_at.substr(0, 10)))
                    .arg(std::round(fc.batch_rel_sd * 100));
    if (!fit_message_.isEmpty())
        text += QString(" <span style='color:%1'>%2</span>").arg(theme::palette().over.name(), fit_message_.toHtmlEscaped());
    QStringList tuned;
    for (const auto &[name, t] : curves_.tuned())
        if (const Fit *f = curves_.fit(name); f && f->tuned) tuned << qs(name).toHtmlEscaped();
    if (!tuned.isEmpty())
        text += QString(" <span style='color:%1'>Tuned by hand, in place of the fitted curve: %2.</span>")
                    .arg(theme::palette().over.name(), tuned.join(", "));
    curve_note_->setText(text);
}

//
// ############################################################################
// CSV ingest
//

void MainWindow::show_report()
{
    const Menu *m = menu();
    if (!m) return;

    // Each recipe resolves its own floor, so the panel's floor field is deliberately
    // not carried in: the report answers what the menu does, not what is dialled up.
    const PortionerSettings ps = portioner_settings();
    const BrandAudit audit = audit_brand(*m, curves_, legacy_settings(), volume_fill_settings(), ps);

    QString assumptions =
        QString("%1 bowl · %2 curves · %3 sauce cup%4 charged against capacity in both "
                "models · volume fill within %5% of the food room, stepping down to %6% · "
                "each recipe uses the floor its own ingredients match. Overfill odds above "
                "the %7% limit are flagged; %8 of %9 recipes exceed it under Volume Fill.")
            .arg(units::volume(bowl_size().capacity_oz, true))
            .arg("robot")
            .arg(sauce_cup_count())
            .arg(sauce_cup_count() == 1 ? "" : "s")
            .arg(std::round(fit_pct_->value()))
            .arg(std::round(min_pct_->value()))
            .arg(std::round(risk_pct_->value()))
            .arg(std::count_if(audit.rows.begin(), audit.rows.end(),
                               [&](const RecipeAudit &r) {
                                   return !r.customer_built && r.volume.sim.fill.valid
                                          && r.volume.sim.fill.p_over_room > risk_pct_->value() / 100;
                               }))
            .arg(audit.rows.size());
    assumptions += QString(" Portions over one portioner cup (%1) at Volume Fill's dispensed "
                           "grams are flagged.")
                       .arg(qs(portioner_limit_text(ps)));

    ReportDialog dialog(audit, assumptions, risk_pct_->value() / 100, this);
    connect(&dialog, &ReportDialog::recipe_chosen, this,
            [this, m](const QString &recipe) { select_portioning(qs(m->brand), recipe); });
    connect(&dialog, &ReportDialog::full_report_requested, this, [this, m] {
        SweepContext ctx;
        ctx.menus = &menus_;
        ctx.brand = qs(m->brand);
        ctx.curves = &curves_;
        ctx.legacy = legacy_settings();
        ctx.volume = volume_fill_settings();
        ctx.costs = &costs_;
        SweepDialog(std::move(ctx), this).exec();
    });
    dialog.exec();
}

void MainWindow::show_csv_help()
{
    QMessageBox box(this);
    box.setWindowTitle("Mass-to-volume CSV format");
    box.setTextFormat(Qt::RichText);
    box.setText(qs(CurveSet::format_help()));
    box.setIcon(QMessageBox::Information);
    box.exec();
}

QString MainWindow::measurements_dir() const
{
    return asset_dir_ + kMeasurementsDir;
}

QStringList MainWindow::reload_measurements()
{
    MeasurementOptions options;
    options.empty_bowl_ml = empty_bowl_ml_->value();
    options.backfill = backfill_->isChecked();
    options.drop_impossible = drop_impossible_->isChecked();
    curves_.set_groups(groups_);
    measurements_ = load_measurements(ss(measurements_dir()), curves_, options);
    load_fitted();
    // Fitted for information only, never applied: the model can only squash bases
    // whose own curve compacts (p < 1), so with camera-fitted curves the fit often
    // rests on one or two bowls. Compression and load transfer stay as set.
    squash_ = fit_squash(measurements_.bowls, curves_);
    QStringList problems;
    if (measurements_.folder_missing)
        problems << QString("data/measurements does not exist, so no curves are loaded. "
                            "Upload a file to create it.");
    for (const MeasurementFile &f : measurements_.files)
        if (f.failed) problems << QString("data/measurements/%1: %2").arg(qs(f.name), qs(f.problem));
    if (curve_note_) update_curve_note();
    if (tuned_rows_) fill_tuned_rows();
    return problems;
}

/// Copies an accepted upload into the store and reloads it, reporting where it went.
QString MainWindow::store_and_reload(const QString &path, QStringList *problems)
{
    std::string err;
    const QString stored = qs(store_measurement_file(ss(path), ss(measurements_dir()), &err));
    if (stored.isEmpty()) {
        QMessageBox::warning(this, "Could not save the file", qs(err));
        return {};
    }
    *problems = reload_measurements();
    return QFileInfo(stored).fileName();
}

void MainWindow::on_upload_csv()
{
    const QString path = QFileDialog::getOpenFileName(
        this, "Add mass-to-volume measurements", asset_dir_ + "/data",
        "CSV files (*.csv);;All files (*)");
    if (path.isEmpty()) return;

    // Read it on its own first, so a bad file is refused before it is stored.
    CurveSet check;
    std::string note_text;
    int added = 0;
    const bool read = check.load_csv(ss(path), &note_text, &added);
    const QString note = qs(note_text);
    if (!read) {
        QMessageBox box(this);
        box.setWindowTitle("Could not read that CSV");
        box.setIcon(QMessageBox::Warning);
        box.setText(note);
        box.setInformativeText(is_curve_csv(ss(path))
                                   ? "Click Show Details for the expected format."
                                   : "This looks like a bowl sheet (a column per "
                                     "ingredient); use Upload bowl data instead.");
        box.setDetailedText(qs(CurveSet::format_help())
                                .replace(QRegularExpression("<[^>]+>"), ""));
        box.exec();
        return;
    }

    const QStringList before = qsl(curves_.ingredients());
    QStringList problems;
    const QString stored = store_and_reload(path, &problems);
    if (stored.isEmpty()) return;
    QStringList fresh;
    for (const QString &n : qsl(curves_.ingredients()))
        if (!before.contains(n)) fresh << n;

    QString msg = QString("Saved as data/measurements/%1 and loaded: %2 row%3. ")
                      .arg(stored).arg(added).arg(added == 1 ? "" : "s");
    if (!fresh.isEmpty())
        msg += QString("New curve%1 for %2. ")
                   .arg(fresh.size() == 1 ? "" : "s", fresh.join(", "));
    if (!note.isEmpty()) msg += note;
    if (!problems.isEmpty()) msg += "\n\nOther files not loaded:\n" + problems.join("\n");
    QMessageBox::information(this, "Measurements added", msg);

    recompute();
}

void MainWindow::show_bowl_help()
{
    QMessageBox box(this);
    box.setWindowTitle("Bowl data CSV format");
    box.setTextFormat(Qt::RichText);
    box.setText(qs(bowl_data_format_help()));
    box.setIcon(QMessageBox::Information);
    box.exec();
}

void MainWindow::on_upload_bowl_data()
{
    const QString path = QFileDialog::getOpenFileName(
        this, "Add scanned bowls", asset_dir_ + "/data", "CSV files (*.csv);;All files (*)");
    if (path.isEmpty()) return;

    BowlSheet sheet;
    std::string err;
    if (!load_bowl_csv(ss(path), sheet, &err, empty_bowl_ml_->value())) {
        QMessageBox box(this);
        box.setWindowTitle("Could not read that CSV");
        box.setIcon(QMessageBox::Warning);
        box.setText(qs(err));
        box.setInformativeText("Click Show Details for the expected format.");
        box.setDetailedText(qs(bowl_data_format_help()).replace(QRegularExpression("<[^>]+>"), ""));
        box.exec();
        return;
    }

    // Store it, then reload everything: the curves refit with this sheet's single-
    // ingredient bowls, and the squash is fitted over every mixed bowl on file.
    const QStringList before = qsl(curves_.ingredients());
    const std::vector<Observation> points = single_ingredient_points(sheet);
    QStringList problems;
    const QString stored = store_and_reload(path, &problems);
    if (stored.isEmpty()) return;
    QStringList fresh;
    for (const QString &n : qsl(curves_.ingredients()))
        if (!before.contains(n)) fresh << n;

    QString msg = QString("Saved as <code>data/measurements/%1</code> and loaded.<br><br>"
                          "Read %2 bowl%3: %4 single-ingredient, %5 mixed.")
                      .arg(stored).arg(sheet.rows.size()).arg(sheet.rows.size() == 1 ? "" : "s")
                      .arg(sheet.single_rows()).arg(sheet.mixed_rows());
    if (sheet.skipped)
        msg += QString(" %1 row%2 skipped (no volume or no weights).")
                   .arg(sheet.skipped).arg(sheet.skipped == 1 ? "" : "s");
    msg += QString("<br><br>%1 curve point%2 added")
               .arg(points.size()).arg(points.size() == 1 ? "" : "s");
    msg += fresh.isEmpty() ? "." : QString("; new curve%1 for %2.")
                                       .arg(fresh.size() == 1 ? "" : "s", fresh.join(", "));

    const SquashFit &fit = squash_;   // over every mixed bowl on file; reported, not applied
    if (fit.valid) {
        const double ml = CurveSet::kMlPerFlOz;
        msg += QString("<br><br><b>Squash fit from all %1 mixed bowl%2 on file (not applied): "
                       "load transfer %3.</b><br>Typical error: %4 ml with no squash, %5 ml at 1.0, "
                       "<b>%6 ml</b> fitted (bias %7 ml).")
                   .arg(fit.bowls).arg(fit.bowls == 1 ? "" : "s")
                   .arg(fit.load_transfer, 0, 'f', 2)
                   .arg(std::round(fit.rmse_uncompressed_oz * ml))
                   .arg(std::round(fit.rmse_default_oz * ml))
                   .arg(std::round(fit.rmse_fitted_oz * ml))
                   .arg(std::round(fit.mean_bias_oz * ml));
        if (fit.at_bound)
            msg += QString("<br><span style='color:%1'>The fit hit its limit of %2, so its "
                           "value means nothing: the model can only squash bases whose own "
                           "curve compacts, and most of these bowls have none.</span>")
                       .arg(theme::palette().over.name()).arg(kMaxLoadTransfer);
        if (!fit.flat_rate.empty())
            msg += QString("<br>No curve yet, carried at a flat rate: %1.")
                       .arg(qs(join(fit.flat_rate, ", ")));
        msg += "<br><br>Compression and load transfer are unchanged; set them in Settings \u2192 Compression.";
    }
    if (!problems.isEmpty())
        msg += "<br><br>Other files not loaded:<br>" + problems.join("<br>");

    QMessageBox box(this);
    box.setWindowTitle("Bowl data added");
    box.setTextFormat(Qt::RichText);
    box.setText(msg);
    box.setIcon(QMessageBox::Information);
    box.exec();
    recompute();
}

void MainWindow::on_reset_curves()
{
    const QStringList problems = reload_measurements();
    if (!problems.isEmpty())
        QMessageBox::warning(this, "Some measurement files could not be loaded",
                             problems.join("\n"));
    recompute();
}


//
// ############################################################################
// Rendering shared by the table and the photos
//

void MainWindow::fill_portion_table(const std::vector<BreakdownRow> &rows,
                                    const QStringList &headers,
                                    const std::map<int, QString> &tips)
{
    // A rebuild replaces every cell, so an editor open in one would vanish; reopen it
    // where it was, which is what lets Tab walk from cell to cell.
    QWidget *focus = QApplication::focusWidget();
    const bool editing = focus && focus != breakdown_ && breakdown_->isAncestorOf(focus);
    const int row = breakdown_->currentRow(), column = breakdown_->currentColumn();
    fill_breakdown(breakdown_, headers, tips, rows);
    if (editing && row >= 0 && row < breakdown_->rowCount() && column >= 0
        && column < breakdown_->columnCount()) {
        if (QTableWidgetItem *it = breakdown_->item(row, column);
            it && it->flags().testFlag(Qt::ItemIsEditable)) {
            breakdown_->setCurrentCell(row, column);
            breakdown_->editItem(it);
        }
    }
    bool any = false;
    for (const auto &[name, o] : overrides_) any |= row_edited(name);
    reset_edits_->setVisible(any);
    static_cast<BowlCard *>(bowl_row_)->relayout();
}

///
/// Shared by both models: the reference photo nearest each base's dispensed weight.
///
void MainWindow::render_photos(const std::vector<BowlItem> &items)
{
    const theme::Palette &pal = theme::palette();
    // Photo series by family word, so renamed bases still find theirs: every rice
    // (White Jasmine Rice, White Rice, Brown Rice and Lentils, ...) shows the Mexican
    // rice series, the only rice photographed.
    static const std::pair<QRegularExpression, QString> kPhotoSeries[] = {
        {QRegularExpression(R"(\bromaine\b)", QRegularExpression::CaseInsensitiveOption), "Romaine"},
        {QRegularExpression(R"(\bkale\b)", QRegularExpression::CaseInsensitiveOption), "Kale"},
        {QRegularExpression(R"(\brice\b)", QRegularExpression::CaseInsensitiveOption), "MexicanRice"}};
    QDir photo_dir(asset_dir_ + "/photos");
    int slot = 0;
    for (const BowlItem &it : items) {
        if (it.kind != Kind::Base || slot > 1) continue;
        const auto pit = std::find_if(std::begin(kPhotoSeries), std::end(kPhotoSeries),
                                      [&](const auto &s) { return qs(it.name).contains(s.first); });
        if (pit == std::end(kPhotoSeries)) continue;
        // Photos exist at fixed masses; show the nearest one to the simulated weight.
        double best = -1, best_d = 1e18;
        for (const QString &f : photo_dir.entryList({pit->second + "_*g.jpg"}, QDir::Files)) {
            const double g = QStringView(f).mid(pit->second.size() + 1,
                                                f.size() - pit->second.size() - 6).toDouble();
            if (std::fabs(g - it.final_g) < best_d) { best_d = std::fabs(g - it.final_g); best = g; }
        }
        if (best < 0) continue;
        QPixmap pm(photo_dir.filePath(QString("%1_%2g.jpg").arg(pit->second)
                                          .arg(best, 0, 'f', 0)));
        if (pm.isNull()) continue;
        photo_[slot]->set_source(pm);
        photo_[slot]->setVisible(true);
        photo_caption_[slot]->setVisible(true);
        photo_caption_[slot]->setText(
            QString("<b>%1</b><br>%2 g simulated · %3 g photo%4")
                .arg(qs(it.name)).arg(std::round(it.final_g)).arg(best, 0, 'f', 0)
                .arg(pit->second == "MexicanRice"
                             && !iequals(it.name, "Mexican Rice")
                         ? "<br><span style='color:" + pal.over.name()
                               + "'>proxy series</span>"
                         : ""));
        ++slot;
    }
    for (int i = slot; i < 2; ++i) {
        // An empty slot collapses, so a single photo centres under the bowl.
        photo_[i]->set_source(QPixmap());
        photo_[i]->setVisible(false);
        photo_caption_[i]->setText(i == 0 ? "No measured photo series for this base." : "");
        photo_caption_[i]->setVisible(i == 0);
    }
    static_cast<BowlCard *>(bowl_row_)->relayout();   // a photo more or less changes the fit
}

}  // namespace bowlfill
