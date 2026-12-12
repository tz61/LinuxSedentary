#pragma once

#include <QDate>
#include <QMap>
#include <QString>

struct DayStats {
    qint64 sittingMs = 0;
    int breaks = 0;          // reminder breaks taken, plus "I just took a break"
    int naturalBreaks = 0;   // the user stood up without being asked
    int skipped = 0;
    int snoozed = 0;
    int longestStretch = 0;  // longest continuous sitting, seconds

    int sittingSeconds() const { return int(sittingMs / 1000); }
    int totalBreaks() const { return breaks + naturalBreaks; }
    bool operator==(const DayStats &other) const;
};

// How bad a day's longest continuous sitting was, in the steps the chart
// flags: 0 under 1 h, 1 from 1 h, 2 from 1.5 h, 3 from 2 h, 4 from 3 h, 5 from 4 h.
int stretchLevel(int seconds);
constexpr int kStretchLevels = 6;
constexpr int kStretchLevelSeconds[kStretchLevels - 1] = {3600, 5400, 7200, 10800, 14400};

// A run of whole days shown together in the statistics chart.
struct DayWindow {
    QDate first;
    QDate last;

    // The `length` days that end `back` windows before today: back 0 is the
    // last `length` days with today, back 1 the `length` days before those.
    static DayWindow ending(const QDate &today, int length, int back);
    int length() const { return int(first.daysTo(last)) + 1; }
    bool contains(const QDate &date) const { return date >= first && date <= last; }
};

// What a window of days adds up to.
struct WindowTotals {
    qint64 sittingMs = 0;
    int daysWithSitting = 0;  // days with at least a minute of sitting
    int breaks = 0;
    int longestStretch = 0;   // seconds

    // Sitting per day, over the days with sitting.
    int averageSeconds() const { return daysWithSitting > 0 ? int(sittingMs / 1000 / daysWithSitting) : 0; }
};

// Per-day statistics, persisted as JSON.
class History
{
public:
    explicit History(QString path = QString());

    // Default location: ~/.local/share/sedentary-reminder/history.json
    static QString defaultPath();

    bool load();
    bool save();
    bool isDirty() const { return m_dirty; }
    const QString &path() const { return m_path; }

    DayStats day(const QDate &date) const { return m_days.value(date); }
    const QMap<QDate, DayStats> &days() const { return m_days; }
    // The earliest day with a record; invalid when there is none.
    QDate firstDay() const { return m_days.isEmpty() ? QDate() : m_days.firstKey(); }
    WindowTotals totals(const DayWindow &window) const;

    void addSitting(const QDate &date, qint64 ms);
    void addBreak(const QDate &date);
    void addNaturalBreak(const QDate &date);
    void addSkip(const QDate &date);
    void addSnooze(const QDate &date);
    void recordStretch(const QDate &date, int seconds);

    // Drops days older than keepDays.
    void prune(const QDate &today, int keepDays = 400);

private:
    DayStats &at(const QDate &date);

    QString m_path;
    QMap<QDate, DayStats> m_days;
    bool m_dirty = false;
};
