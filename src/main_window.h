#pragma once

#include <QWidget>

class History;
class QDate;
class IdleMonitor;
class QLabel;
class QMenu;
class QPushButton;
class QToolButton;
class Scheduler;
struct Settings;

namespace detail {
class StatusRing;
class DayChart;
} // namespace detail

// Current status, today's numbers, and sitting per day over 7 or 30 days,
// paged back a window at a time.
class MainWindow : public QWidget
{
    Q_OBJECT

public:
    MainWindow(Scheduler *scheduler, const History *history, const Settings *settings,
               const IdleMonitor *idle, bool closeQuits, QWidget *parent = nullptr);

    void refresh();
    // Shows `days` days (7 or 30) in the chart, `back` windows before the latest.
    void showDays(int days, int back = 0);
    int shownDays() const { return m_rangeDays; }
    int shownBack() const { return m_rangeBack; }
    bool canShowEarlier() const;
    // Without a tray icon, closing the window is the only way to quit.
    void setCloseQuits(bool on) { m_closeQuits = on; }

Q_SIGNALS:
    void settingsRequested();
    void quitRequested();

protected:
    void showEvent(QShowEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private:
    void refreshChart(const QDate &today);

    Scheduler *m_scheduler;
    const History *m_history;
    const Settings *m_settings;
    const IdleMonitor *m_idle;
    bool m_closeQuits;

    detail::StatusRing *m_ring = nullptr;
    QLabel *m_state = nullptr;
    QLabel *m_detail = nullptr;
    QPushButton *m_breakButton = nullptr;
    QPushButton *m_resetButton = nullptr;
    QPushButton *m_pauseButton = nullptr;
    QMenu *m_pauseMenu = nullptr;
    QLabel *m_sittingToday = nullptr;
    QLabel *m_breaksToday = nullptr;
    QLabel *m_longestToday = nullptr;
    QLabel *m_skippedToday = nullptr;
    int m_rangeDays = 7;
    int m_rangeBack = 0;
    QLabel *m_chartHeading = nullptr;
    QLabel *m_chartSummary = nullptr;
    QToolButton *m_weekButton = nullptr;
    QToolButton *m_monthButton = nullptr;
    QToolButton *m_earlierButton = nullptr;
    QToolButton *m_laterButton = nullptr;
    QToolButton *m_latestButton = nullptr;
    detail::DayChart *m_chart = nullptr;
    QLabel *m_footer = nullptr;
};
