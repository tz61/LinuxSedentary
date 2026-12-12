#include "input_activity.h"

#include <QTest>

#include <cmath>

using Press = InputActivity::Press;

class TestInputActivity : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void keyPressCounts()
    {
        InputActivity a;
        QVERIFY(a.addPress(5000, 13, Press::Key));
        QCOMPARE(a.lastPresenceMs(), qint64(5000));
        QCOMPARE(a.lastEventMs(), qint64(5000));
        const auto summary = a.takeSummary();
        QCOMPARE(summary.size(), 1);
        QCOMPARE(summary[0].device, 13);
        QCOMPARE(summary[0].keys, 1);
        QVERIFY(summary[0].counted);
    }

    void clicksScrollsAndTouchesCount()
    {
        InputActivity a;
        QVERIFY(a.addPress(1000, 16, Press::Button));
        QVERIFY(a.addPress(2000, 16, Press::Scroll));
        QVERIFY(a.addPress(3000, 30, Press::Touch));
        QCOMPARE(a.lastPresenceMs(), qint64(3000));
    }

    // A sensor that moves by a unit with nobody touching the mouse.
    void singleJitterIsIgnored()
    {
        InputActivity a;
        a.setLastPresenceMs(-300'000);
        QVERIFY(!a.addMotion(1000, 16, 1.3));
        QCOMPARE(a.lastPresenceMs(), qint64(-300'000));
        QCOMPARE(a.lastEventMs(), qint64(1000));
        const auto summary = a.takeSummary();
        QCOMPARE(summary.size(), 1);
        QCOMPARE(summary[0].moves, 1);
        QVERIFY(!summary[0].counted);
    }

    // A trackpoint or a sensor drifting slowly never adds up to a movement.
    void slowDriftIsIgnored()
    {
        InputActivity a;
        for (qint64 ms = 0; ms < 60'000; ms += 200)
            QVERIFY(!a.addMotion(ms, 16, 1.0)); // 5 units a second
        QCOMPARE(a.lastPresenceMs(), qint64(0));
    }

    // The first events of a hand taking the mouse (from a real log).
    void handOnTheMouseCounts()
    {
        InputActivity a;
        QVERIFY(!a.addMotion(638, 16, 1.29));
        QVERIFY(a.addMotion(644, 16, 18.75));
        QVERIFY(a.addMotion(652, 16, 88));
        QCOMPARE(a.lastPresenceMs(), qint64(652));
    }

    void smallMovesWithinASecondAddUp()
    {
        InputActivity a;
        QVERIFY(!a.addMotion(0, 16, 4));
        QVERIFY(!a.addMotion(100, 16, 4));
        QVERIFY(a.addMotion(200, 16, 4));
    }

    void windowForgetsOlderMotion()
    {
        InputActivity a;
        QVERIFY(!a.addMotion(0, 16, 9));
        QVERIFY(!a.addMotion(InputActivity::kMotionWindowMs, 16, 9)); // the first fell out
        QVERIFY(a.addMotion(InputActivity::kMotionWindowMs + 500, 16, 9));
    }

    void devicesAreJudgedApart()
    {
        InputActivity a;
        QVERIFY(!a.addMotion(0, 14, 6));
        QVERIFY(!a.addMotion(10, 16, 6));
        QCOMPARE(a.takeSummary().size(), 2);
    }

    void ignoredDeviceNeverCounts()
    {
        InputActivity a;
        a.ignoreDevice(7);
        QVERIFY(!a.addPress(1000, 7, Press::Key));
        QVERIFY(!a.addMotion(1100, 7, 500));
        QCOMPARE(a.lastPresenceMs(), qint64(0));
        QCOMPARE(a.lastEventMs(), qint64(1100));
        const auto summary = a.takeSummary();
        QCOMPARE(summary.size(), 1);
        QCOMPARE(summary[0].keys, 1);
        QVERIFY(!summary[0].counted);

        a.ignoreDevice(7, false);
        QVERIFY(a.addPress(2000, 7, Press::Key));
    }

    void forgottenDeviceStartsOver()
    {
        InputActivity a;
        QVERIFY(!a.addMotion(0, 16, 9));
        a.forgetDevice(16);
        QVERIFY(!a.addMotion(10, 16, 9));
    }

    void summaryStartsOverAfterTaking()
    {
        InputActivity a;
        a.addPress(0, 13, Press::Key);
        a.addMotion(0, 16, 50);
        QCOMPARE(a.takeSummary().size(), 2);
        QVERIFY(a.takeSummary().isEmpty());
    }

    void oddUnitsAreSafe()
    {
        InputActivity a;
        QVERIFY(a.addMotion(0, 16, -12)); // a size, whatever the direction
        QVERIFY(!a.addMotion(5000, 16, std::nan("")));
        QVERIFY(!a.addMotion(5001, 16, INFINITY));
    }

    void describe()
    {
        InputActivity::DeviceSummary s;
        s.device = 16;
        s.name = QStringLiteral("Logitech USB Receiver Mouse");
        s.moves = 12;
        s.motion = 340.4;
        s.buttons = 1;
        QCOMPARE(s.describe(), QStringLiteral("Logitech USB Receiver Mouse: 12 moves, 340 units, 1 click"));

        InputActivity::DeviceSummary jitter;
        jitter.device = 16;
        jitter.moves = 1;
        jitter.motion = 1.3;
        QCOMPARE(jitter.describe(), QStringLiteral("device 16: 1 move, 1.3 units"));

        InputActivity::DeviceSummary xtest;
        xtest.name = QStringLiteral("Virtual core XTEST keyboard");
        xtest.synthetic = true;
        xtest.keys = 2;
        QCOMPARE(xtest.describe(), QStringLiteral("Virtual core XTEST keyboard (made by a program): 2 key presses"));
    }

    void merge()
    {
        InputActivity::DeviceSummary a;
        a.moves = 1;
        a.motion = 1.5;
        InputActivity::DeviceSummary b;
        b.moves = 2;
        b.motion = 2.0;
        b.keys = 1;
        b.counted = true;
        a.merge(b);
        QCOMPARE(a.moves, 3);
        QCOMPARE(a.motion, 3.5);
        QCOMPARE(a.keys, 1);
        QVERIFY(a.counted);
    }
};

QTEST_GUILESS_MAIN(TestInputActivity)
#include "test_input_activity.moc"
