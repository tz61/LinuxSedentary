#pragma once

#include <QString>

// A plain-text record of what the app did and why: one line per event, with the
// time. Reminders, breaks, sounds, notifications, idle-time changes and screen
// locks go in. It lives at ~/.local/state/sedentary-reminder/sedentary-reminder.log
// (or under $XDG_STATE_HOME). Keystrokes and screen contents are never recorded.
class EventLog
{
public:
    // The default file: <state directory>/sedentary-reminder/sedentary-reminder.log.
    static QString defaultPath();
    // Appends to path from now on. False if the file cannot be opened; then writes do nothing.
    static bool open(const QString &path = defaultPath());
    static void close();
    // One line: "<time> [category] message".
    static void write(const char *category, const QString &message);
    // When the file reaches this size it is moved to <name>.1 and a new file is started.
    static void setMaxBytes(qint64 bytes);
};
