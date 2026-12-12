#include "return_detector.h"

#include <QTest>

class TestReturnDetector : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // The idle counter reset once with nobody at the computer: not a return.
    void singleResetIsNotReturn()
    {
        ReturnDetector d;
        d.restart();
        QVERIFY(!d.update(true));
        for (int i = 0; i < 120; ++i)
            QVERIFY(!d.update(false));
    }

    void secondRunOfInputIsReturn()
    {
        ReturnDetector d;
        d.restart();
        QVERIFY(!d.update(true));
        QVERIFY(!d.update(false));
        QVERIFY(!d.update(false));
        QVERIFY(d.update(true));
    }

    void secondRunWithinPauseLimitIsReturn()
    {
        ReturnDetector d;
        d.restart();
        QVERIFY(!d.update(true));
        for (int i = 0; i < ReturnDetector::kMaxPauseTicks; ++i)
            QVERIFY(!d.update(false));
        QVERIFY(d.update(true));
    }

    // A touch, a minute of nothing, then another touch: not someone back at the
    // computer, and the first touch no longer counts.
    void secondRunAfterLongPauseIsNotReturn()
    {
        ReturnDetector d;
        d.restart();
        QVERIFY(!d.update(true));
        QVERIFY(!d.update(true));
        for (int i = 0; i < 60; ++i)
            QVERIFY(!d.update(false));
        QVERIFY(!d.update(true));
        QCOMPARE(d.bursts(), 1);
        QVERIFY(!d.update(false));
        QVERIFY(!d.update(false));
    }

    void steadyInputIsReturn()
    {
        ReturnDetector d;
        d.restart();
        for (int i = 0; i < ReturnDetector::kSteadyTicks - 1; ++i)
            QVERIFY(!d.update(true));
        QVERIFY(d.update(true));
    }

    void briefInputThenQuietIsNotReturn()
    {
        ReturnDetector d;
        d.restart();
        QVERIFY(!d.update(true));
        QVERIFY(!d.update(true));
        QVERIFY(!d.update(false));
        QVERIFY(!d.update(false));
    }

    void restartForgetsEarlierInput()
    {
        ReturnDetector d;
        d.restart();
        QVERIFY(!d.update(true));
        d.restart();
        QVERIFY(!d.update(false));
        QVERIFY(!d.update(true)); // a first run again: not yet
    }
};

QTEST_GUILESS_MAIN(TestReturnDetector)
#include "test_return_detector.moc"
