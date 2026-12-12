#include "event_log.h"

#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

class TestEventLog : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void defaultPathIsUnderStateDirectory()
    {
        QVERIFY(EventLog::defaultPath().endsWith(QStringLiteral("/sedentary-reminder/sedentary-reminder.log")));
    }

    void writesOneTimestampedLinePerEvent()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("sub/app.log"));
        QVERIFY(EventLog::open(path));
        EventLog::write("state", QStringLiteral("Working, sitting 60 s"));
        EventLog::write("sound", QStringLiteral("break-over"));
        EventLog::close();

        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QCOMPARE(lines.size(), 2);
        // An ISO time with milliseconds comes first, then the category in brackets.
        QVERIFY(lines.at(0).left(23).contains(QLatin1Char('T')));
        QVERIFY(lines.at(0).endsWith(QStringLiteral(" [state] Working, sitting 60 s")));
        QVERIFY(lines.at(1).endsWith(QStringLiteral(" [sound] break-over")));
    }

    void rotatesWhenFull()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("app.log"));
        EventLog::setMaxBytes(300);
        QVERIFY(EventLog::open(path));
        for (int i = 0; i < 20; ++i)
            EventLog::write("test", QStringLiteral("a line long enough to fill the file quickly, number %1").arg(i));
        EventLog::close();
        EventLog::setMaxBytes(4 * 1024 * 1024);

        QVERIFY(QFile::exists(path + QStringLiteral(".1")));
        QVERIFY(QFileInfo(path).size() < 2 * 300);
    }

    void writesAreDroppedWhenClosed()
    {
        EventLog::close();
        EventLog::write("test", QStringLiteral("nowhere")); // must neither crash nor write
    }
};

QTEST_GUILESS_MAIN(TestEventLog)
#include "test_event_log.moc"
