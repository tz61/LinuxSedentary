#include "main_window.h"

#include "event_log.h"
#include "format.h"
#include "history.h"
#include "icons.h"
#include "idle_monitor.h"
#include "scheduler.h"
#include "settings.h"

#include <QButtonGroup>
#include <QCloseEvent>
#include <QHelpEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace detail {

QFont scaled(const QFont &base, qreal factor, bool bold)
{
    QFont f = base;
    if (f.pointSizeF() > 0)
        f.setPointSizeF(f.pointSizeF() * factor);
    else
        f.setPixelSize(int(f.pixelSize() * factor));
    f.setBold(bold);
    return f;
}

class StatusRing : public QWidget
{
public:
    explicit StatusRing(QWidget *parent)
        : QWidget(parent)
    {
        setFixedSize(176, 176);
    }

    void set(double progress, const QColor &color, const QString &big, const QString &small)
    {
        m_progress = progress;
        m_color = color;
        m_big = big;
        m_small = small;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const qreal pen = 14;
        const QRectF r = QRectF(rect()).adjusted(pen / 2 + 2, pen / 2 + 2, -pen / 2 - 2, -pen / 2 - 2);
        QColor track = palette().color(QPalette::Mid);
        track.setAlphaF(0.35);
        p.setPen(QPen(track, pen, Qt::SolidLine, Qt::FlatCap));
        p.drawEllipse(r);
        if (m_progress > 0) {
            p.setPen(QPen(m_color, pen, Qt::SolidLine, Qt::RoundCap));
            p.drawArc(r, 90 * 16, -int(std::clamp(m_progress, 0.0, 1.0) * 360 * 16));
        }

        p.setPen(palette().color(QPalette::WindowText));
        QFont big = scaled(font(), 2.6, true);
        p.setFont(big);
        const QRectF bigBox(r.left(), r.center().y() - r.height() * 0.30, r.width(), r.height() * 0.40);
        p.drawText(bigBox, Qt::AlignHCenter | Qt::AlignBottom, m_big);
        p.setFont(scaled(font(), 0.95, false));
        p.setPen(Icons::mutedText(palette()));
        const QRectF smallBox(r.left(), bigBox.bottom() + 2, r.width(), r.height() * 0.2);
        p.drawText(smallBox, Qt::AlignHCenter | Qt::AlignTop, m_small);
    }

private:
    double m_progress = 0;
    QColor m_color;
    QString m_big;
    QString m_small;
};

// Sitting per day as bars, coloured by the day's longest stretch (see
// stretchLevel). Up to two weeks each bar carries its numbers; more days than
// that get an hour scale and dates instead, and every bar tells its numbers in
// a tooltip.
class DayChart : public QWidget
{
public:
    struct Day {
        QDate date;
        int sittingSeconds = 0;
        int breaks = 0;
        int longestStretch = 0; // seconds
    };

    explicit DayChart(QWidget *parent)
        : QWidget(parent)
    {
        setMinimumHeight(190);
    }

    void setDays(const QVector<Day> &days, const QDate &today)
    {
        m_days = days;
        m_today = today;
        update();
    }

protected:
    bool event(QEvent *e) override
    {
        if (e->type() == QEvent::ToolTip) {
            auto *help = static_cast<QHelpEvent *>(e);
            const int i = dayAt(help->pos().x());
            if (i < 0) {
                QToolTip::hideText();
                e->ignore();
            } else {
                QToolTip::showText(help->globalPos(), tooltip(m_days.at(i)), this, slotRect(i).toRect());
            }
            return true;
        }
        return QWidget::event(e);
    }

    void paintEvent(QPaintEvent *) override
    {
        if (m_days.isEmpty())
            return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRect area = plot();
        const int top = topSeconds();
        const qreal slot = slotWidth();
        const QColor text = palette().color(QPalette::WindowText);
        const QColor muted = Icons::mutedText(palette());
        // Lines are tinted from the text colour: the theme's mid tone can be the
        // window's own colour in dark themes (Breeze Dark), and lines drawn with it vanish.
        const QColor axisColor = tinted(text, 0.45);

        if (dense())
            drawScale(p, area, top, muted);
        p.setPen(QPen(axisColor, 1));
        p.drawLine(area.bottomLeft(), area.bottomRight());

        const QFont small = scaled(font(), 0.85, false);
        const qreal barW = dense() ? std::max<qreal>(2, slot * 0.62) : std::min<qreal>(slot * 0.56, 44);
        const qreal radius = dense() ? std::min<qreal>(3, barW / 2) : 5;
        const QFontMetrics fm(font());
        const int valueH = fm.height() + 4;
        const int dayLabelEvery = dense() ? std::max(1, int(std::ceil((QFontMetrics(small).horizontalAdvance(QStringLiteral("30")) + 3) / slot))) : 1;
        qreal monthLabelEnd = -1;

        for (int i = 0; i < m_days.size(); ++i) {
            const Day &d = m_days.at(i);
            const bool today = d.date == m_today;
            const qreal cx = area.left() + slot * (i + 0.5);
            const qreal h = area.height() * qreal(std::min(d.sittingSeconds, top)) / top;
            const QRectF bar(cx - barW / 2, area.bottom() - h, barW, h);

            // Other days are paler than today; a flagged colour less so, to stay readable.
            const int level = stretchLevel(d.longestStretch);
            QColor fill = Icons::stretchColor(level);
            if (!today)
                fill.setAlphaF(level == 0 ? 0.55 : 0.8);
            p.setPen(Qt::NoPen);
            p.setBrush(fill);
            if (h > 0.5)
                p.drawRoundedRect(bar, radius, radius);

            QFont bold = font();
            bold.setBold(true);
            if (dense()) {
                // Day of the month under the bars (every few days when they are narrow),
                // and the month's name where one starts.
                if (today || (m_days.size() - 1 - i) % dayLabelEvery == 0) {
                    p.setPen(QPen(axisColor, 1));
                    p.drawLine(QPointF(cx, area.bottom()), QPointF(cx, area.bottom() + 3));
                    QFont f = small;
                    f.setBold(today);
                    p.setFont(f);
                    p.setPen(today ? text : muted);
                    p.drawText(QRectF(cx - slot, area.bottom() + 5, slot * 2, fm.height()), Qt::AlignCenter,
                               QString::number(d.date.day()));
                }
                const bool monthStart = d.date.day() == 1;
                const bool firstLabel = i == 0 && !startsMonthSoon(0);
                if (monthStart || firstLabel) {
                    const QString month = QLocale().monthName(d.date.month(), QLocale::ShortFormat);
                    const qreal x = cx - slot / 2;
                    if (x > monthLabelEnd) {
                        p.setFont(small);
                        p.setPen(muted);
                        const QRectF box(x, area.bottom() + 4 + fm.height(), QFontMetrics(small).horizontalAdvance(month) + 2,
                                         fm.height());
                        p.drawText(box, Qt::AlignLeft | Qt::AlignVCenter, month);
                        monthLabelEnd = box.right() + 4;
                    }
                }
                continue;
            }

            p.setPen(today ? text : muted);
            p.setFont(font());
            if (d.sittingSeconds >= 60)
                p.drawText(QRectF(cx - slot / 2, bar.top() - valueH, slot, valueH), Qt::AlignCenter,
                           shortDuration(d.sittingSeconds));

            p.setFont(today ? bold : font());
            p.setPen(today ? text : muted);
            const QString name = today ? QStringLiteral("Today")
                                       : QStringLiteral("%1 %2")
                                             .arg(QLocale().dayName(d.date.dayOfWeek(), QLocale::ShortFormat))
                                             .arg(d.date.day());
            p.drawText(QRectF(cx - slot / 2, area.bottom() + 4, slot, fm.height()), Qt::AlignCenter, name);
            p.setFont(font());
            p.setPen(muted);
            const QString breaks = d.breaks == 1 ? QStringLiteral("1 break") : QStringLiteral("%1 breaks").arg(d.breaks);
            p.drawText(QRectF(cx - slot / 2, area.bottom() + 4 + fm.height(), slot, fm.height()), Qt::AlignCenter,
                       breaks);
        }
    }

private:
    bool dense() const { return m_days.size() > 14; }

    // Room for the hour labels on the left (dense), the values on top (not
    // dense) and two rows of labels at the bottom.
    QRect plot() const
    {
        const QFontMetrics fm(font());
        const int labelH = fm.height() * 2 + 6;
        if (dense()) {
            const int axis = QFontMetrics(scaled(font(), 0.85, false)).horizontalAdvance(QStringLiteral("24h")) + 12;
            return rect().adjusted(axis, fm.height() / 2 + 2, -4, -labelH);
        }
        return rect().adjusted(4, fm.height() + 4, -4, -labelH);
    }

    qreal slotWidth() const { return qreal(plot().width()) / std::max(1, int(m_days.size())); }

    QRectF slotRect(int i) const
    {
        const QRect area = plot();
        return QRectF(area.left() + slotWidth() * i, 0, slotWidth(), height());
    }

    int dayAt(int x) const
    {
        const QRect area = plot();
        if (m_days.isEmpty() || x < area.left() || x >= area.right())
            return -1;
        return std::clamp(int((x - area.left()) / slotWidth()), 0, int(m_days.size()) - 1);
    }

    // Hours in whole steps of the scale, at least 4.
    int scaleStepHours() const
    {
        const int hours = (maxSeconds() + 3599) / 3600;
        return hours <= 6 ? 1 : hours <= 12 ? 2 : 4;
    }

    int maxSeconds() const
    {
        int most = 4 * 3600;
        for (const Day &d : m_days)
            most = std::max(most, d.sittingSeconds);
        return most;
    }

    // The value the top of the plot stands for.
    int topSeconds() const
    {
        if (!dense())
            return maxSeconds();
        const int step = scaleStepHours();
        const int hours = (maxSeconds() + 3599) / 3600;
        return ((hours + step - 1) / step) * step * 3600;
    }

    static QColor tinted(QColor color, qreal alpha)
    {
        color.setAlphaF(alpha);
        return color;
    }

    // Hour lines across the plot with a tick and a label at the left; fainter
    // lines halfway between them when they are more than an hour apart.
    void drawScale(QPainter &p, const QRect &area, int top, const QColor &muted) const
    {
        const QColor text = palette().color(QPalette::WindowText);
        const QColor major = tinted(text, 0.2);
        const QColor minor = tinted(text, 0.09);
        const QColor tick = tinted(text, 0.45);
        const int step = scaleStepHours();
        const auto yOf = [&](int seconds) { return area.bottom() - area.height() * qreal(seconds) / top; };
        p.setFont(scaled(font(), 0.85, false));
        if (step > 1) {
            p.setPen(QPen(minor, 1));
            for (int s = step * 1800; s < top; s += step * 3600)
                p.drawLine(QPointF(area.left(), yOf(s)), QPointF(area.right(), yOf(s)));
        }
        for (int h = step; h * 3600 <= top; h += step) {
            const qreal y = yOf(h * 3600);
            p.setPen(QPen(major, 1));
            p.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
            p.setPen(QPen(tick, 1));
            p.drawLine(QPointF(area.left() - 4, y), QPointF(area.left(), y));
            p.setPen(muted);
            p.drawText(QRectF(0, y - 10, area.left() - 8, 20), Qt::AlignRight | Qt::AlignVCenter,
                       QStringLiteral("%1h").arg(h));
        }
    }

    // A month starts within the first few days: its own label goes there instead.
    bool startsMonthSoon(int from) const
    {
        for (int i = from + 1; i < std::min(int(m_days.size()), from + 4); ++i) {
            if (m_days.at(i).date.day() == 1)
                return true;
        }
        return false;
    }

    static QString shortDuration(int seconds)
    {
        const int minutes = seconds / 60;
        return minutes >= 60 ? QStringLiteral("%1h%2").arg(minutes / 60).arg(minutes % 60, 2, 10, QLatin1Char('0'))
                             : QStringLiteral("%1m").arg(minutes);
    }

    static QString tooltip(const Day &d)
    {
        const QString date = QLocale().toString(d.date, QLocale::LongFormat);
        const QString sitting = d.sittingSeconds >= 60
            ? QStringLiteral("Sitting %1").arg(Format::duration(d.sittingSeconds))
            : QStringLiteral("No sitting recorded");
        const QString breaks = d.breaks == 1 ? QStringLiteral("1 break") : QStringLiteral("%1 breaks").arg(d.breaks);
        QString text = QStringLiteral("<b>%1</b><br>%2 · %3").arg(date.toHtmlEscaped(), sitting, breaks);
        if (d.longestStretch >= 60)
            text += QStringLiteral("<br>Longest stretch %1").arg(Format::duration(d.longestStretch));
        return text;
    }

    QVector<Day> m_days;
    QDate m_today;
};

} // namespace detail

namespace {

QLabel *addTile(QGridLayout *grid, int column, const QString &caption, QWidget *parent)
{
    auto *frame = new QFrame(parent);
    frame->setObjectName(QStringLiteral("tile"));
    frame->setStyleSheet(QStringLiteral("QFrame#tile { background: palette(base); border-radius: 10px; }"));
    auto *layout = new QVBoxLayout(frame);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(2);
    auto *value = new QLabel(QStringLiteral("–"), frame);
    value->setFont(detail::scaled(parent->font(), 1.45, true));
    auto *label = new QLabel(caption, frame);
    Icons::setMuted(label);
    layout->addWidget(value);
    layout->addWidget(label);
    grid->addWidget(frame, 0, column);
    return value;
}

// "Longest stretch: [] under 1 h [] 1 h ... [] 4 h+", with swatches in the bars' colours.
QWidget *stretchLegend(QWidget *parent)
{
    static const char *const names[kStretchLevels] = {"under 1 h", "1 h", "1.5 h", "2 h", "3 h", "4 h+"};
    auto *legend = new QWidget(parent);
    legend->setToolTip(QStringLiteral("A bar's colour is the longest time that day spent sitting without a break."));
    auto *row = new QHBoxLayout(legend);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(4);
    auto *caption = new QLabel(QStringLiteral("Longest stretch:"), legend);
    Icons::setMuted(caption);
    row->addWidget(caption);
    const int side = parent->fontMetrics().height() * 2 / 3;
    for (int level = 0; level < kStretchLevels; ++level) {
        row->addSpacing(8);
        auto *swatch = new QFrame(legend);
        swatch->setFixedSize(side, side);
        swatch->setStyleSheet(QStringLiteral("background: %1; border-radius: 2px;")
                                  .arg(Icons::stretchColor(level).name()));
        row->addWidget(swatch);
        auto *name = new QLabel(QLatin1String(names[level]), legend);
        Icons::setMuted(name);
        row->addWidget(name);
    }
    row->addStretch();
    return legend;
}

QLabel *heading(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setFont(detail::scaled(parent->font(), 1.1, true));
    return label;
}

} // namespace

MainWindow::MainWindow(Scheduler *scheduler, const History *history, const Settings *settings,
                       const IdleMonitor *idle, bool closeQuits, QWidget *parent)
    : QWidget(parent)
    , m_scheduler(scheduler)
    , m_history(history)
    , m_settings(settings)
    , m_idle(idle)
    , m_closeQuits(closeQuits)
{
    setWindowTitle(QStringLiteral("Sedentary Reminder"));
    setWindowIcon(Icons::appIcon());

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 14);
    layout->setSpacing(12);

    // Status: ring + text + actions.
    auto *top = new QHBoxLayout;
    top->setSpacing(22);
    m_ring = new detail::StatusRing(this);
    top->addWidget(m_ring);
    auto *status = new QVBoxLayout;
    status->setSpacing(6);
    status->addStretch();
    m_state = new QLabel(this);
    m_state->setFont(detail::scaled(font(), 1.5, true));
    m_detail = new QLabel(this);
    m_detail->setWordWrap(true);
    Icons::setMuted(m_detail);
    status->addWidget(m_state);
    status->addWidget(m_detail);
    status->addSpacing(10);

    auto *actions = new QGridLayout;
    actions->setHorizontalSpacing(8);
    actions->setVerticalSpacing(8);
    m_breakButton = new QPushButton(this);
    m_resetButton = new QPushButton(QStringLiteral("I just took a break"), this);
    m_pauseButton = new QPushButton(this);
    auto *settingsButton = new QPushButton(QStringLiteral("Settings…"), this);
    actions->addWidget(m_breakButton, 0, 0);
    actions->addWidget(m_resetButton, 0, 1);
    actions->addWidget(m_pauseButton, 1, 0);
    actions->addWidget(settingsButton, 1, 1);
    status->addLayout(actions);
    status->addStretch();
    top->addLayout(status, 1);
    layout->addLayout(top);

    m_pauseMenu = new QMenu(this);
    const int unit = m_settings->minuteSeconds();
    m_pauseMenu->addAction(QStringLiteral("For 30 minutes"), this, [this, unit] { m_scheduler->pause(30 * unit); });
    m_pauseMenu->addAction(QStringLiteral("For 1 hour"), this, [this, unit] { m_scheduler->pause(60 * unit); });
    m_pauseMenu->addAction(QStringLiteral("For 2 hours"), this, [this, unit] { m_scheduler->pause(120 * unit); });
    m_pauseMenu->addAction(QStringLiteral("Until I resume"), this, [this] { m_scheduler->pause(0); });

    connect(m_breakButton, &QPushButton::clicked, this, [this] {
        if (m_scheduler->state() == Scheduler::State::OnBreak) {
            EventLog::write("break", QStringLiteral("ended from the status window"));
            m_scheduler->endBreak();
        } else {
            EventLog::write("break", QStringLiteral("started from the status window"));
            m_scheduler->startBreak();
        }
    });
    connect(m_resetButton, &QPushButton::clicked, m_scheduler, &Scheduler::reset);
    connect(m_pauseButton, &QPushButton::clicked, this, [this] {
        if (m_scheduler->isPaused())
            m_scheduler->resume();
    });
    connect(settingsButton, &QPushButton::clicked, this, &MainWindow::settingsRequested);

    // Today.
    layout->addSpacing(4);
    layout->addWidget(heading(QStringLiteral("Today"), this));
    auto *tiles = new QGridLayout;
    tiles->setHorizontalSpacing(10);
    m_sittingToday = addTile(tiles, 0, QStringLiteral("sitting"), this);
    m_breaksToday = addTile(tiles, 1, QStringLiteral("breaks"), this);
    m_longestToday = addTile(tiles, 2, QStringLiteral("longest stretch"), this);
    m_skippedToday = addTile(tiles, 3, QStringLiteral("skipped / snoozed"), this);
    layout->addLayout(tiles);

    // Sitting per day: 7 or 30 days, paged back a window at a time.
    layout->addSpacing(4);
    auto *chartBar = new QHBoxLayout;
    chartBar->setSpacing(4);
    m_chartHeading = heading(QString(), this);
    chartBar->addWidget(m_chartHeading);
    chartBar->addStretch();
    const auto toolButton = [this](const QString &text, const QString &tip) {
        auto *b = new QToolButton(this);
        b->setText(text);
        b->setToolTip(tip);
        b->setAutoRaise(false);
        return b;
    };
    m_weekButton = toolButton(QStringLiteral("7 days"), QStringLiteral("A week at a time"));
    m_monthButton = toolButton(QStringLiteral("30 days"), QStringLiteral("30 days at a time"));
    auto *range = new QButtonGroup(this);
    for (QToolButton *b : {m_weekButton, m_monthButton}) {
        b->setCheckable(true);
        range->addButton(b);
        chartBar->addWidget(b);
    }
    chartBar->addSpacing(10);
    m_earlierButton = toolButton(QString(), QString());
    m_earlierButton->setArrowType(Qt::LeftArrow);
    m_laterButton = toolButton(QString(), QString());
    m_laterButton->setArrowType(Qt::RightArrow);
    m_latestButton = toolButton(QStringLiteral("Latest"), QString());
    const int buttonHeight = m_weekButton->sizeHint().height();
    for (QToolButton *b : {m_earlierButton, m_laterButton})
        b->setFixedSize(buttonHeight, buttonHeight);
    chartBar->addWidget(m_earlierButton);
    chartBar->addWidget(m_laterButton);
    chartBar->addWidget(m_latestButton);
    layout->addLayout(chartBar);
    m_chartSummary = new QLabel(this);
    m_chartSummary->setWordWrap(true);
    Icons::setMuted(m_chartSummary);
    layout->addWidget(m_chartSummary);
    m_chart = new detail::DayChart(this);
    layout->addWidget(m_chart, 1);
    layout->addWidget(stretchLegend(this));

    connect(m_weekButton, &QToolButton::clicked, this, [this] { showDays(7); });
    connect(m_monthButton, &QToolButton::clicked, this, [this] { showDays(30); });
    connect(m_earlierButton, &QToolButton::clicked, this, [this] { showDays(m_rangeDays, m_rangeBack + 1); });
    connect(m_laterButton, &QToolButton::clicked, this, [this] { showDays(m_rangeDays, m_rangeBack - 1); });
    connect(m_latestButton, &QToolButton::clicked, this, [this] { showDays(m_rangeDays, 0); });

    m_footer = new QLabel(this);
    Icons::setMuted(m_footer);
    m_footer->setFont(detail::scaled(font(), 0.85, false));
    m_footer->setWordWrap(true);
    layout->addWidget(m_footer);

    resize(620, 600);
    refresh();
}

void MainWindow::refresh()
{
    const Scheduler::State state = m_scheduler->state();
    const Settings &s = *m_settings;
    const int sitting = s.displaySeconds(m_scheduler->sittingSeconds());
    const int left = s.displaySeconds(m_scheduler->secondsUntilBreak());

    switch (state) {
    case Scheduler::State::Working: {
        const double progress = m_scheduler->cycleProgress();
        m_ring->set(progress, progress < 0.75 ? Icons::okColor() : Icons::warnColor(),
                    QString::number((left + 59) / 60), QStringLiteral("min to break"));
        m_state->setText(sitting < 60 ? QStringLiteral("Fresh start")
                                      : QStringLiteral("Sitting for %1").arg(Format::duration(sitting)));
        m_detail->setText(QStringLiteral("Next break in %1.").arg(Format::minutesCeil(left)));
        break;
    }
    case Scheduler::State::Due:
        m_ring->set(1.0, Icons::dueColor(), QStringLiteral("Now"), QStringLiteral("break due"));
        m_state->setText(QStringLiteral("Time for a break"));
        m_detail->setText(left < -59 ? QStringLiteral("Sitting for %1, %2 overdue.")
                                           .arg(Format::duration(sitting), Format::duration(-left))
                                     : QStringLiteral("Sitting for %1.").arg(Format::duration(sitting)));
        break;
    case Scheduler::State::OnBreak: {
        const int total = std::max(1, m_scheduler->config().breakSeconds);
        const int remaining = m_scheduler->breakRemainingSeconds();
        m_ring->set(1.0 - double(remaining) / total, Icons::breakColor(),
                    Format::clock(s.displaySeconds(remaining)), QStringLiteral("break left"));
        m_state->setText(QStringLiteral("On a break"));
        m_detail->setText(QStringLiteral("Stand up, stretch and step away from the screen."));
        break;
    }
    case Scheduler::State::Away:
        m_ring->set(0.0, Icons::idleColor(), QStringLiteral("–"), QStringLiteral("away"));
        m_state->setText(QStringLiteral("Away"));
        m_detail->setText(QStringLiteral("No activity for a while, so this counts as a break."));
        break;
    case Scheduler::State::Paused: {
        const int pauseLeft = m_scheduler->pauseRemainingSeconds();
        m_ring->set(m_scheduler->cycleProgress(), Icons::idleColor(), QStringLiteral("II"), QStringLiteral("paused"));
        m_state->setText(QStringLiteral("Reminders paused"));
        const QString until = pauseLeft < 0 ? QStringLiteral("Until you resume")
                                            : QStringLiteral("Resuming in %1")
                                                  .arg(Format::minutesCeil(s.displaySeconds(pauseLeft)));
        m_detail->setText(QStringLiteral("%1. Sitting time still counts (%2 so far).")
                              .arg(until, Format::duration(sitting)));
        break;
    }
    }

    m_breakButton->setText(state == Scheduler::State::OnBreak ? QStringLiteral("End break")
                                                              : QStringLiteral("Take a break now"));
    m_resetButton->setEnabled(state != Scheduler::State::OnBreak && state != Scheduler::State::Away);
    if (m_scheduler->isPaused()) {
        m_pauseButton->setText(QStringLiteral("Resume reminders"));
        m_pauseButton->setMenu(nullptr);
    } else {
        m_pauseButton->setText(QStringLiteral("Pause"));
        m_pauseButton->setMenu(m_pauseMenu);
    }

    // Statistics.
    const QDate today = QDate::currentDate();
    const DayStats d = m_history->day(today);
    m_sittingToday->setText(Format::duration(d.sittingSeconds()));
    m_breaksToday->setText(QString::number(d.totalBreaks()));
    m_breaksToday->setToolTip(QStringLiteral("%1 from reminders, %2 on your own").arg(d.breaks).arg(d.naturalBreaks));
    const bool sittingNow = state == Scheduler::State::Working || state == Scheduler::State::Due
        || state == Scheduler::State::Paused;
    const int longest = std::max(d.longestStretch, sittingNow ? m_scheduler->sittingSeconds() : 0);
    m_longestToday->setText(Format::duration(s.displaySeconds(longest)));
    m_skippedToday->setText(QStringLiteral("%1 / %2").arg(d.skipped).arg(d.snoozed));

    refreshChart(today);

    m_footer->setText(QStringLiteral("Idle detection: %1%2")
                          .arg(m_idle->backendName(),
                               s.fastMode ? QStringLiteral(" · fast mode (minutes last one second)") : QString()));
}

void MainWindow::showDays(int days, int back)
{
    m_rangeDays = days == 30 ? 30 : 7;
    m_rangeBack = std::max(0, back);
    refreshChart(QDate::currentDate());
}

// There are older records than the window shows.
bool MainWindow::canShowEarlier() const
{
    const QDate first = m_history->firstDay();
    return first.isValid()
        && first < DayWindow::ending(QDate::currentDate(), m_rangeDays, m_rangeBack).first;
}

void MainWindow::refreshChart(const QDate &today)
{
    const DayWindow window = DayWindow::ending(today, m_rangeDays, m_rangeBack);
    // Today's longest stretch may be the one still going on.
    const Scheduler::State state = m_scheduler->state();
    const bool sittingNow = state == Scheduler::State::Working || state == Scheduler::State::Due
        || state == Scheduler::State::Paused;
    QVector<detail::DayChart::Day> days;
    for (QDate date = window.first; date <= window.last; date = date.addDays(1)) {
        const DayStats ds = m_history->day(date);
        int longest = ds.longestStretch;
        if (date == today && sittingNow)
            longest = std::max(longest, m_scheduler->sittingSeconds());
        days.append({date, ds.sittingSeconds(), ds.totalBreaks(), m_settings->displaySeconds(longest)});
    }
    m_chart->setDays(days, today);

    if (m_rangeBack == 0) {
        m_chartHeading->setText(QStringLiteral("Last %1 days").arg(m_rangeDays));
    } else {
        // "Nov 28 – Dec 4"; with the year when it is not this year's.
        const bool withYear = window.first.year() != today.year() || window.last.year() != today.year();
        const QString format = withYear ? QStringLiteral("MMM d, yyyy") : QStringLiteral("MMM d");
        m_chartHeading->setText(QStringLiteral("%1 – %2")
                                    .arg(QLocale().toString(window.first, format),
                                         QLocale().toString(window.last, format)));
    }

    const WindowTotals totals = m_history->totals(window);
    if (totals.daysWithSitting == 0) {
        m_chartSummary->setText(QStringLiteral("Nothing recorded for these days."));
    } else {
        const QString breaks = totals.breaks == 1 ? QStringLiteral("1 break")
                                                  : QStringLiteral("%1 breaks").arg(totals.breaks);
        // A duration stays on one line when the summary wraps.
        const auto unbroken = [](int seconds) { return Format::duration(seconds).replace(QLatin1Char(' '), QChar(0x00A0)); };
        m_chartSummary->setText(
            QStringLiteral("Average %1 a day (%2 of %3 days) · %4 · longest %5")
                .arg(unbroken(totals.averageSeconds()))
                .arg(totals.daysWithSitting)
                .arg(m_rangeDays)
                .arg(breaks, unbroken(m_settings->displaySeconds(totals.longestStretch))));
    }

    m_weekButton->setChecked(m_rangeDays == 7);
    m_monthButton->setChecked(m_rangeDays == 30);
    const QString span = m_rangeDays == 7 ? QStringLiteral("7 days") : QStringLiteral("30 days");
    m_earlierButton->setToolTip(QStringLiteral("The %1 before").arg(span));
    m_laterButton->setToolTip(QStringLiteral("The %1 after").arg(span));
    m_latestButton->setToolTip(QStringLiteral("The last %1").arg(span));
    m_earlierButton->setEnabled(canShowEarlier());
    m_laterButton->setEnabled(m_rangeBack > 0);
    m_latestButton->setEnabled(m_rangeBack > 0);
}

void MainWindow::showEvent(QShowEvent *event)
{
    refresh();
    QWidget::showEvent(event);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_closeQuits)
        Q_EMIT quitRequested();
    QWidget::closeEvent(event);
}
