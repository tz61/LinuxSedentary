#include "history.h"
#include "settings.h"

#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

class TestHistory : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void roundTrip()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("sub/history.json"));
        const QDate day(2026, 10, 18);

        History h(path);
        QVERIFY(h.load()); // a missing file is not an error
        h.addSitting(day, 1500);
        h.addSitting(day, 1500);
        h.addBreak(day);
        h.addNaturalBreak(day);
        h.addSkip(day);
        h.addSnooze(day);
        h.addSnooze(day);
        h.recordStretch(day, 1200);
        h.recordStretch(day, 600);
        h.addBreak(day.addDays(-1));
        QVERIFY(h.isDirty());
        QVERIFY(h.save());
        QVERIFY(!h.isDirty());

        History loaded(path);
        QVERIFY(loaded.load());
        const DayStats d = loaded.day(day);
        QCOMPARE(d.sittingMs, qint64(3000));
        QCOMPARE(d.breaks, 1);
        QCOMPARE(d.naturalBreaks, 1);
        QCOMPARE(d.totalBreaks(), 2);
        QCOMPARE(d.skipped, 1);
        QCOMPARE(d.snoozed, 2);
        QCOMPARE(d.longestStretch, 1200);
        QCOMPARE(loaded.day(day.addDays(-1)).breaks, 1);
        QCOMPARE(loaded.days().size(), 2);
    }

    void frequentSavesKeepMilliseconds()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("history.json"));
        const QDate day(2026, 10, 18);
        for (int i = 0; i < 10; ++i) {
            History h(path);
            QVERIFY(h.load());
            h.addSitting(day, 1700);
            QVERIFY(h.save());
        }
        History h(path);
        QVERIFY(h.load());
        QCOMPARE(h.day(day).sittingMs, qint64(17000));
    }

    void sittingNeverGoesNegative()
    {
        History h(QStringLiteral("/nonexistent/history.json"));
        const QDate day(2026, 1, 1);
        h.addSitting(day, 1000);
        h.addSitting(day, -5000);
        QCOMPARE(h.day(day).sittingMs, qint64(0));
    }

    void pruneDropsOldDays()
    {
        History h(QStringLiteral("/nonexistent/history.json"));
        const QDate today(2026, 10, 18);
        h.addBreak(today);
        h.addBreak(today.addDays(-30));
        h.addBreak(today.addDays(-31));
        h.prune(today, 30);
        QCOMPARE(h.days().size(), 2);
        QVERIFY(!h.days().contains(today.addDays(-31)));
    }

    void dayWindows()
    {
        const QDate today(2026, 12, 11);
        const DayWindow week = DayWindow::ending(today, 7, 0);
        QCOMPARE(week.first, QDate(2026, 12, 5));
        QCOMPARE(week.last, today);
        QCOMPARE(week.length(), 7);
        QVERIFY(week.contains(today));

        // The week before: 13 to 7 days ago, right up against the last 7 days.
        const DayWindow weekBefore = DayWindow::ending(today, 7, 1);
        QCOMPARE(weekBefore.last, QDate(2026, 12, 4));
        QCOMPARE(weekBefore.first, QDate(2026, 11, 28));
        QVERIFY(!weekBefore.contains(today));

        const DayWindow month = DayWindow::ending(today, 30, 0);
        QCOMPARE(month.first, QDate(2026, 11, 12));
        QCOMPARE(month.length(), 30);
        const DayWindow monthBefore = DayWindow::ending(today, 30, 1);
        QCOMPARE(monthBefore.last, QDate(2026, 11, 11));
        QCOMPARE(monthBefore.first, QDate(2026, 10, 13));

        // Across a year boundary.
        const DayWindow newYear = DayWindow::ending(QDate(2027, 1, 3), 7, 0);
        QCOMPARE(newYear.first, QDate(2026, 12, 28));
    }

    void stretchLevels()
    {
        QCOMPARE(stretchLevel(0), 0);
        QCOMPARE(stretchLevel(59 * 60), 0);
        QCOMPARE(stretchLevel(60 * 60), 1);  // 1 h: yellow
        QCOMPARE(stretchLevel(89 * 60), 1);
        QCOMPARE(stretchLevel(90 * 60), 2);  // 1.5 h: orange
        QCOMPARE(stretchLevel(120 * 60), 3); // 2 h: red
        QCOMPARE(stretchLevel(179 * 60), 3);
        QCOMPARE(stretchLevel(180 * 60), 4); // 3 h: purple
        QCOMPARE(stretchLevel(239 * 60), 4);
        QCOMPARE(stretchLevel(240 * 60), 5); // 4 h: gray
        QCOMPARE(stretchLevel(10 * 3600), 5);
    }

    void windowTotals()
    {
        History h(QStringLiteral("/nonexistent/history.json"));
        const QDate today(2026, 12, 11);
        h.addSitting(today, 2 * 3600 * 1000);
        h.addBreak(today);
        h.addNaturalBreak(today);
        h.recordStretch(today, 1800);
        h.addSitting(today.addDays(-3), 4 * 3600 * 1000);
        h.recordStretch(today.addDays(-3), 3000);
        h.addSitting(today.addDays(-4), 30 * 1000); // under a minute: not a day of sitting
        h.addSitting(today.addDays(-7), 9 * 3600 * 1000); // the week before
        h.addBreak(today.addDays(-7));

        const WindowTotals week = h.totals(DayWindow::ending(today, 7, 0));
        QCOMPARE(week.sittingMs, qint64(6 * 3600 * 1000 + 30 * 1000));
        QCOMPARE(week.daysWithSitting, 2);
        QCOMPARE(week.averageSeconds(), (6 * 3600 + 30) / 2);
        QCOMPARE(week.breaks, 2);
        QCOMPARE(week.longestStretch, 3000);

        const WindowTotals before = h.totals(DayWindow::ending(today, 7, 1));
        QCOMPARE(before.sittingMs, qint64(9 * 3600 * 1000));
        QCOMPARE(before.breaks, 1);

        const WindowTotals empty = h.totals(DayWindow::ending(today, 7, 5));
        QCOMPARE(empty.sittingMs, qint64(0));
        QCOMPARE(empty.averageSeconds(), 0);

        QCOMPARE(h.firstDay(), today.addDays(-7));
        QVERIFY(!History(QStringLiteral("/nonexistent/x.json")).firstDay().isValid());
    }

    void corruptFileLoadsEmpty()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("history.json"));
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{not json");
        f.close();
        History h(path);
        QVERIFY(h.load());
        QVERIFY(h.days().isEmpty());
    }

    void settingsRoundTripAndClamp()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("settings.ini"));
        Settings s;
        s.workMinutes = 50;
        s.breakMinutes = 7;
        s.style = Settings::Style::Fullscreen;
        s.strict = true;
        s.sound = false;
        QVERIFY(s.save(path));

        const Settings loaded = Settings::load(path);
        QCOMPARE(loaded.workMinutes, 50);
        QCOMPARE(loaded.breakMinutes, 7);
        QCOMPARE(loaded.style, Settings::Style::Fullscreen);
        QCOMPARE(loaded.strict, true);
        QCOMPARE(loaded.sound, false);

        const SchedulerConfig c = loaded.schedulerConfig();
        QCOMPARE(c.workSeconds, 50 * 60);
        QCOMPARE(c.preWarnSeconds, 60);

        QSettings raw(path, QSettings::IniFormat);
        raw.setValue(QStringLiteral("timer/work_minutes"), 0);
        raw.sync();
        QCOMPARE(Settings::load(path).workMinutes, 1);
    }
};

QTEST_GUILESS_MAIN(TestHistory)
#include "test_history.moc"
