#include "event_log.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace {

constexpr qint64 kDefaultMaxBytes = 4 * 1024 * 1024;

QFile s_file;
QString s_path;
qint64 s_maxBytes = kDefaultMaxBytes;

// The previous file is kept as <name>.1, so two files cover the recent history.
void rotateIfFull()
{
    if (s_file.size() < s_maxBytes)
        return;
    s_file.close();
    const QString previous = s_path + QStringLiteral(".1");
    QFile::remove(previous);
    QFile::rename(s_path, previous);
    s_file.setFileName(s_path);
    // If this fails the file stays closed, and write() drops lines.
    (void)s_file.open(QIODevice::Append);
}

} // namespace

QString EventLog::defaultPath()
{
    QString stateHome = qEnvironmentVariable("XDG_STATE_HOME");
    if (stateHome.isEmpty())
        stateHome = QDir::homePath() + QStringLiteral("/.local/state");
    return stateHome + QStringLiteral("/" APP_ID "/" APP_ID ".log");
}

bool EventLog::open(const QString &path)
{
    close();
    s_path = path;
    QDir().mkpath(QFileInfo(path).absolutePath());
    s_file.setFileName(path);
    return s_file.open(QIODevice::Append);
}

void EventLog::close()
{
    if (s_file.isOpen())
        s_file.close();
}

void EventLog::write(const char *category, const QString &message)
{
    if (!s_file.isOpen())
        return;
    rotateIfFull();
    if (!s_file.isOpen())
        return;
    const QString line = QDateTime::currentDateTime().toString(Qt::ISODateWithMs) + QStringLiteral(" [")
        + QLatin1String(category) + QStringLiteral("] ") + message + QLatin1Char('\n');
    s_file.write(line.toUtf8());
    // Flushed at once: the file must show the last event even if the app dies.
    s_file.flush();
}

void EventLog::setMaxBytes(qint64 bytes)
{
    s_maxBytes = bytes;
}
