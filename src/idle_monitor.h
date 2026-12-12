#pragma once

#include "input_activity.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QVector>

#include <array>
#include <memory>

class QSocketNotifier;

// Reports how long the session has had no keyboard/mouse input, whether the
// screen is locked, and whether some application inhibits the screensaver.
//
// Backends, in order of preference:
//   X11:     the input devices' own events (XInput2 raw events, libXi loaded at
//            runtime), judged by InputActivity, so that pointer jitter and
//            programs restarting the idle counter (XResetScreenSaver) are not
//            taken for a person; plain XScreenSaver idle time (libXss) when
//            XInput2 is missing
//   GNOME:   org.gnome.Mutter.IdleMonitor
//   Others:  org.freedesktop.ScreenSaver.GetSessionIdleTime (KDE answers in
//            milliseconds although the spec says seconds)
class IdleMonitor : public QObject
{
    Q_OBJECT

public:
    explicit IdleMonitor(QObject *parent = nullptr);
    ~IdleMonitor() override;

    // Seconds since someone last used the keyboard or mouse; 0 when no backend works.
    int idleSeconds();
    // The X idle counter as of the last idleSeconds() (every device event and
    // every XResetScreenSaver restarts it); -1 without X11.
    int counterIdleSeconds() const { return m_counterIdleMs >= 0 ? int(m_counterIdleMs / 1000) : -1; }
    // Input is judged per device (XInput2), not by the idle counter alone.
    bool judgesDevices() const { return bool(m_xinput); }
    bool isLocked() const { return m_locked; }
    // Cached for a few seconds: the query is a D-Bus round trip.
    bool isIdleInhibited();
    bool hasIdleSource() const { return m_backend != Backend::None; }
    QString backendName() const;
    // Idle reads that failed since start (idleSeconds() then answers 0).
    int readFailures() const { return m_readFailures; }
    // XScreenSaver state as of the last read: "off", "on (blanked)", "disabled"; "n/a" without X11.
    QString screenSaverState() const;

    // What the input devices did since the previous call, for the log. Empty
    // unless input is judged per device.
    struct InputReport {
        QVector<InputActivity::DeviceSummary> devices;
        int counterResets = 0; // restarts of the idle counter that no device event explains
    };
    InputReport takeInputReport();

Q_SIGNALS:
    void lockedChanged(bool locked);
    // An input device came or went: "added \"Logitech USB Receiver Mouse\" (id 16)".
    void inputDeviceChanged(const QString &what);
    // The idle source changed while running; says why.
    void sourceChanged(const QString &why);

private Q_SLOTS:
    void onScreenSaverActiveChanged(bool active);
    void readDeviceEvents();

private:
    enum class Backend { None, X11, Mutter, FreedesktopMs, FreedesktopSeconds };
    struct X11;
    struct XInput;

    bool probeX11();
    bool probeXInput();
    void stopXInput(const QString &why);
    void watchCounter(qint64 now, qint64 counterMs);
    bool queryMutter(qint64 *ms) const;
    bool queryFreedesktop(qint64 *value) const;
    void watchLockState();

    Backend m_backend = Backend::None;
    std::unique_ptr<X11> m_x11;
    bool m_locked = false;
    bool m_inhibited = false;
    int m_readFailures = 0;
    QElapsedTimer m_inhibitCheck;

    // XInput2: device events, and the X idle counter beside them.
    std::unique_ptr<XInput> m_xinput;
    QSocketNotifier *m_xinputNotifier = nullptr;
    InputActivity m_activity;
    QElapsedTimer m_clock;           // the time base of m_activity
    qint64 m_counterIdleMs = -1;
    qint64 m_counterResetMs = 0;     // when the idle counter last restarted (m_clock)
    qint64 m_pendingResetMs = -1;    // a restart to match against device events at the next read
    int m_counterResets = 0;         // restarts with no device event, since the last report
    // Once a second: did the idle counter show input? A minute of that without
    // a single device event means XInput2 is not delivering them.
    static constexpr int kSamples = 60;
    std::array<bool, kSamples> m_counterInput{};
    int m_sampleIndex = 0;
    int m_samplesTaken = 0;
    qint64 m_lastSampleMs = -1;
};
