#include "app.h"

#include "autostart.h"
#include "break_window.h"
#include "event_log.h"
#include "format.h"
#include "icons.h"
#include "idle_monitor.h"
#include "main_window.h"
#include "notifier.h"
#include "settings_dialog.h"

#include <QApplication>
#include <QCursor>
#include <QDateTime>
#include <QMenu>
#include <QMessageBox>

#include <algorithm>
#include <utility>

namespace {

constexpr int kTickMs = 1000;
constexpr int kSaveMs = 60'000;
constexpr int kTrayRetryMs = 2000;
constexpr int kTrayRetries = 30;
// A break hint about typing appears only after the break has run this long.
constexpr int kActivityHintAfterSeconds = 10;
// The break-over chime lasts about 1.6 s; the countdown chime waits for it.
constexpr int kCountdownChimeDelayMs = 1800;
// Input this recent means someone is at the keyboard or mouse.
constexpr int kRecentInputSeconds = 2;
// Pointer movement (Manhattan distance, in pixels, from where the pointer
// rested when the grace period ended) that voids a break. Less than this is
// hand tremor or touchpad noise.
constexpr int kBreakMouseThreshold = 10;
// Mouse movement in the first seconds of a break is ignored: the pointer is
// still settling after the click that started the break.
constexpr int kBreakMouseGraceSeconds = 3;
// The activity log: input after this long without any is recorded, and a line
// with the whole state goes out every kHeartbeatTicks ticks (a minute).
constexpr int kLogLongIdleSeconds = 30;
constexpr int kHeartbeatTicks = 60;
// A gap between two ticks this long means the machine was suspended or stalled.
constexpr qint64 kTickGapLogMs = 10'000;
// Failed idle reads are logged at most this often.
constexpr qint64 kReadFailureLogMs = 60'000;
// Input that did not count is logged at once, then at most this often.
constexpr qint64 kIgnoredLogMs = 60'000;

QDate today()
{
    return QDate::currentDate();
}

QString stateName(Scheduler::State state)
{
    switch (state) {
    case Scheduler::State::Working:
        return QStringLiteral("Working");
    case Scheduler::State::Due:
        return QStringLiteral("Due");
    case Scheduler::State::OnBreak:
        return QStringLiteral("On break");
    case Scheduler::State::Away:
        return QStringLiteral("Away");
    case Scheduler::State::Paused:
        return QStringLiteral("Paused");
    }
    return QStringLiteral("?");
}

QString onOff(bool on)
{
    return on ? QStringLiteral("on") : QStringLiteral("off");
}

// " (Logitech USB Receiver Mouse: 3 moves, 25 units)": the devices whose input
// counted this tick. Empty when the idle source does not tell devices apart.
QString countedInput(const IdleMonitor::InputReport &report)
{
    QStringList parts;
    for (const InputActivity::DeviceSummary &d : report.devices) {
        if (d.counted)
            parts << d.describe();
    }
    return parts.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(parts.join(QStringLiteral("; ")));
}

void logSettings(const Settings &s)
{
    EventLog::write("app", QStringLiteral("settings: work %1 min, break %2 min, away %3 min, nag %4 min, "
                                          "snooze %5 min, pre-warning %6, sound %7, strict %8, "
                                          "respect inhibit %9, fast mode %10")
                               .arg(s.workMinutes)
                               .arg(s.breakMinutes)
                               .arg(s.awayMinutes)
                               .arg(s.nagMinutes)
                               .arg(s.snoozeMinutes)
                               .arg(onOff(s.preWarn))
                               .arg(onOff(s.sound))
                               .arg(onOff(s.strict))
                               .arg(onOff(s.respectInhibit))
                               .arg(onOff(s.fastMode)));
}

} // namespace

App::App(bool fastMode, QObject *parent)
    : QObject(parent)
{
    m_settings = Settings::load();
    m_settings.fastMode = fastMode;
    m_scheduler.setConfig(m_settings.schedulerConfig());
    m_history.load();
    m_history.prune(today());

    m_idle = new IdleMonitor(this);
    m_notifier = new Notifier(this);

    connect(&m_scheduler, &Scheduler::stateChanged, this, &App::onStateChanged);
    connect(&m_scheduler, &Scheduler::preWarning, this, &App::onPreWarning);
    connect(&m_scheduler, &Scheduler::breakDue, this, &App::onBreakDue);
    connect(&m_scheduler, &Scheduler::breakStarted, this, &App::onBreakStarted);
    connect(&m_scheduler, &Scheduler::breakFinished, this, &App::onBreakFinished);
    connect(&m_scheduler, &Scheduler::breakVoided, this, &App::onBreakVoided);
    connect(&m_scheduler, &Scheduler::breakSkipped, this, &App::onBreakSkipped);
    connect(&m_scheduler, &Scheduler::snoozed, this, &App::onSnoozed);
    connect(&m_scheduler, &Scheduler::manualBreak, this, &App::onManualBreak);
    connect(&m_scheduler, &Scheduler::naturalBreak, this, &App::onNaturalBreak);
    connect(&m_scheduler, &Scheduler::stretchEnded, this,
            [this](int seconds) { m_history.recordStretch(today(), seconds); });
    connect(&m_scheduler, &Scheduler::sittingCounted, this,
            [this](qint64 ms) { m_history.addSitting(today(), ms); });
    connect(m_notifier, &Notifier::actionInvoked, this, &App::onNotificationAction);
    connect(m_idle, &IdleMonitor::lockedChanged, this, [](bool locked) {
        EventLog::write("lock", locked ? QStringLiteral("screen locked") : QStringLiteral("screen unlocked"));
    });
    connect(m_idle, &IdleMonitor::inputDeviceChanged, this,
            [](const QString &what) { EventLog::write("device", what); });
    connect(m_idle, &IdleMonitor::sourceChanged, this, [](const QString &why) { EventLog::write("idle", why); });

    m_tickTimer.setInterval(kTickMs);
    connect(&m_tickTimer, &QTimer::timeout, this, &App::tick);
    m_saveTimer.setInterval(kSaveMs);
    connect(&m_saveTimer, &QTimer::timeout, this, &App::saveHistory);
    m_trayRetry.setInterval(kTrayRetryMs);
    connect(&m_trayRetry, &QTimer::timeout, this, &App::waitForTray);
    connect(qApp, &QCoreApplication::aboutToQuit, this, &App::saveHistory);
    connect(qApp, &QCoreApplication::aboutToQuit, this, [] { EventLog::write("app", QStringLiteral("quit")); });
}

App::~App()
{
    saveHistory();
    delete m_breakWindow.data();
    delete m_mainWindow.data();
    delete m_menu;
}

void App::start(bool showWindow)
{
    EventLog::open();
    EventLog::write("app", QStringLiteral("start %1, pid %2, idle source: %3, session %4, desktop %5")
                               .arg(QStringLiteral(APP_VERSION))
                               .arg(QCoreApplication::applicationPid())
                               .arg(m_idle->backendName())
                               .arg(qEnvironmentVariable("XDG_SESSION_TYPE"))
                               .arg(qEnvironmentVariable("XDG_CURRENT_DESKTOP")));
    logSettings(m_settings);
    tick();
    m_tickTimer.start();
    m_saveTimer.start();

    if (QSystemTrayIcon::isSystemTrayAvailable())
        createTray();
    else
        m_trayRetry.start(); // at login the panel may come up after us

    if (showWindow)
        showMainWindow();
}

void App::waitForTray()
{
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        m_trayRetry.stop();
        createTray();
    } else if (++m_trayRetries >= kTrayRetries) {
        m_trayRetry.stop();
        showMainWindow();
    }
}

// --- Ticking -----------------------------------------------------------------

void App::tick()
{
    const int idle = m_idle->idleSeconds();
    const IdleMonitor::InputReport report = m_idle->takeInputReport();
    m_idleNow = idle;
    // Moving the mouse during a break voids it, once the grace period is over.
    // Until then the resting spot is taken again on every tick.
    if (m_scheduler.state() == Scheduler::State::OnBreak) {
        const int elapsed = m_scheduler.config().breakSeconds - m_scheduler.breakRemainingSeconds();
        if (elapsed < kBreakMouseGraceSeconds)
            m_breakCursor = QCursor::pos();
        else {
            const int moved = (QCursor::pos() - m_breakCursor).manhattanLength();
            if (moved > kBreakMouseThreshold) {
                EventLog::write("break", QStringLiteral("pointer moved %1 px during the break: not counted").arg(moved));
                m_scheduler.voidBreak();
            }
        }
    }
    const int inhibitCheckFrom = std::min(30, m_scheduler.config().awaySeconds / 2);
    const bool inhibited = m_settings.respectInhibit && idle >= inhibitCheckFrom && m_idle->isIdleInhibited();

    // Being away ends only when the user is really back (see ReturnDetector): one
    // stray input must not restart the sitting count. Feedback for a break's end
    // (m_onReturn) waits for the same confirmation.
    const bool input = idle < kRecentInputSeconds;
    const bool away = m_scheduler.state() == Scheduler::State::Away;
    if (away && !m_wasAway)
        m_returnDetector.restart();
    m_wasAway = away;
    bool back = true;
    if (away || m_onReturn)
        back = m_returnDetector.update(input);
    if (away && input && !back)
        EventLog::write("return", QStringLiteral("input while away, still away: bursts %1, steady ticks %2%3")
                                     .arg(m_returnDetector.bursts())
                                     .arg(m_returnDetector.steadyTicks())
                                     .arg(countedInput(report)));

    m_scheduler.tick(QDateTime::currentMSecsSinceEpoch(), idle, m_idle->isLocked(), inhibited, !away || back);
    logActivity(idle, inhibited, report);

    if (away && back)
        EventLog::write("return", QStringLiteral("user back at the computer: bursts %1, steady ticks %2")
                                     .arg(m_returnDetector.bursts())
                                     .arg(m_returnDetector.steadyTicks()));
    if (m_onReturn && back) {
        EventLog::write("return", QStringLiteral("user back at the computer: bursts %1, steady ticks %2")
                                     .arg(m_returnDetector.bursts())
                                     .arg(m_returnDetector.steadyTicks()));
        auto onReturn = std::move(m_onReturn);
        m_onReturn = nullptr;
        onReturn();
    }

    if (m_scheduler.state() == Scheduler::State::OnBreak && m_breakWindow && m_breakWindow->isVisible()) {
        const int remaining = m_scheduler.breakRemainingSeconds();
        const int elapsed = m_scheduler.config().breakSeconds - remaining;
        m_breakWindow->updateBreak(m_settings.displaySeconds(remaining),
                                   idle < kRecentInputSeconds && elapsed >= kActivityHintAfterSeconds);
    }
    updateTray();
    if (m_mainWindow && m_mainWindow->isVisible())
        m_mainWindow->refresh();
}

// What the activity signals looked like, for the log: input after a long idle
// (the device it came from and how long it lasted), input that did not count,
// gaps between ticks, failed idle reads, and a line with the whole state once
// a minute.
void App::logActivity(int idle, bool inhibited, const IdleMonitor::InputReport &report)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_lastTickMs > 0 && now - m_lastTickMs > kTickGapLogMs)
        EventLog::write("tick", QStringLiteral("%1 s between two ticks: suspended or stalled")
                                    .arg((now - m_lastTickMs) / 1000));
    m_lastTickMs = now;

    const bool input = idle < kRecentInputSeconds;
    if (input && !m_inputSeen) {
        // Input after a long idle is the user coming back, or a stray: the device says which.
        m_inputTicks = 0;
        m_inputAfterIdle = m_lastIdle >= kLogLongIdleSeconds ? m_lastIdle : -1;
        if (m_inputAfterIdle >= 0)
            EventLog::write("input", QStringLiteral("input after %1 s idle%2")
                                         .arg(m_inputAfterIdle)
                                         .arg(countedInput(report)));
    } else if (!input && m_inputSeen && m_inputAfterIdle >= 0) {
        EventLog::write("input", QStringLiteral("input stopped after %1 s").arg(m_inputTicks));
        m_inputAfterIdle = -1;
    }
    if (input)
        ++m_inputTicks;
    m_inputSeen = input;
    m_lastIdle = idle;
    logIgnoredInput(idle, report, now);

    const int failures = m_idle->readFailures();
    if (failures != m_loggedReadFailures && now - m_readFailureLogMs >= kReadFailureLogMs) {
        EventLog::write("idle", QStringLiteral("idle reading failed (%1 failures so far)").arg(failures));
        m_loggedReadFailures = failures;
        m_readFailureLogMs = now;
    }

    if (++m_heartbeatTicks >= kHeartbeatTicks) {
        m_heartbeatTicks = 0;
        // The X idle counter beside the idle time judged from the devices: when they
        // differ, something restarted the counter that did not count.
        const QString counter = m_idle->judgesDevices()
            ? QStringLiteral(" (X idle counter %1 s)").arg(m_idle->counterIdleSeconds())
            : QString();
        EventLog::write("state", QStringLiteral("%1, sitting %2 s, idle %3 s%4, locked %5, inhibited %6, "
                                                "screensaver %7, idle failures %8, feedback held %9, "
                                                "return detector %10 bursts, %11 steady ticks")
                                    .arg(stateName(m_scheduler.state()))
                                    .arg(m_scheduler.sittingSeconds())
                                    .arg(idle)
                                    .arg(counter)
                                    .arg(onOff(m_idle->isLocked()))
                                    .arg(onOff(inhibited))
                                    .arg(m_idle->screenSaverState())
                                    .arg(m_idle->readFailures())
                                    .arg(onOff(bool(m_onReturn)))
                                    .arg(m_returnDetector.bursts())
                                    .arg(m_returnDetector.steadyTicks()));
    }
}

// Input that did not count while nobody was at the computer: pointer jitter,
// keys the firmware sent, programs restarting the idle counter. Logged at once,
// then gathered for up to a minute, so that a video player restarting the
// counter every few seconds does not flood the log.
void App::logIgnoredInput(int idle, const IdleMonitor::InputReport &report, qint64 now)
{
    if (idle >= kLogLongIdleSeconds) {
        const bool wasEmpty = m_ignoredInput.isEmpty() && m_ignoredResets == 0;
        for (const InputActivity::DeviceSummary &d : report.devices) {
            if (d.counted)
                continue;
            auto it = std::find_if(m_ignoredInput.begin(), m_ignoredInput.end(),
                                   [&d](const InputActivity::DeviceSummary &s) { return s.device == d.device; });
            if (it == m_ignoredInput.end())
                m_ignoredInput.append(d);
            else
                it->merge(d);
        }
        m_ignoredResets += report.counterResets;
        if (wasEmpty)
            m_ignoredSinceMs = now;
    }
    if ((m_ignoredInput.isEmpty() && m_ignoredResets == 0) || now - m_ignoredLogMs < kIgnoredLogMs)
        return;

    QStringList parts;
    for (const InputActivity::DeviceSummary &d : std::as_const(m_ignoredInput))
        parts << d.describe();
    if (m_ignoredResets == 1)
        parts << QStringLiteral("the X idle counter restarted with no device input (a program did it)");
    else if (m_ignoredResets > 1)
        parts << QStringLiteral("the X idle counter restarted %1 times with no device input (a program did it)")
                     .arg(m_ignoredResets);
    const qint64 span = now - m_ignoredSinceMs;
    EventLog::write("input", QStringLiteral("not counted, %1 s idle%2: %3")
                                 .arg(idle)
                                 .arg(span >= 2000 ? QStringLiteral(", over the last %1 s").arg(span / 1000) : QString())
                                 .arg(parts.join(QStringLiteral("; "))));
    m_ignoredInput.clear();
    m_ignoredResets = 0;
    m_ignoredLogMs = now;
}

QString App::statusText() const
{
    const Settings &s = m_settings;
    const QString sitting = Format::duration(s.displaySeconds(m_scheduler.sittingSeconds()));
    switch (m_scheduler.state()) {
    case Scheduler::State::Working: {
        const QString next = Format::minutesCeil(s.displaySeconds(m_scheduler.secondsUntilBreak()));
        if (s.displaySeconds(m_scheduler.sittingSeconds()) < 60)
            return QStringLiteral("Next break in %1").arg(next);
        return QStringLiteral("Sitting for %1 · break in %2").arg(sitting, next);
    }
    case Scheduler::State::Due:
        return QStringLiteral("Break due · sitting for %1").arg(sitting);
    case Scheduler::State::OnBreak:
        return QStringLiteral("On a break · %1 left")
            .arg(Format::minutesCeil(s.displaySeconds(m_scheduler.breakRemainingSeconds())));
    case Scheduler::State::Away:
        return QStringLiteral("Away · counts as a break");
    case Scheduler::State::Paused: {
        const int left = m_scheduler.pauseRemainingSeconds();
        if (left < 0)
            return QStringLiteral("Paused · sitting for %1").arg(sitting);
        return QStringLiteral("Paused for %1 more · sitting for %2")
            .arg(Format::minutesCeil(s.displaySeconds(left)), sitting);
    }
    }
    return {};
}

// --- Scheduler events ------------------------------------------------------------

void App::onStateChanged()
{
    const Scheduler::State state = m_scheduler.state();
    EventLog::write("state", QStringLiteral("%1 -> %2, sitting %3 s, idle %4 s")
                                 .arg(stateName(m_prevState))
                                 .arg(stateName(state))
                                 .arg(m_scheduler.sittingSeconds())
                                 .arg(m_idleNow));
    // Leaving "due" other than by taking a break (snooze, skip, pause, a
    // longer work interval): the reminder is no longer current.
    if (m_prevState == Scheduler::State::Due
        && (state == Scheduler::State::Working || state == Scheduler::State::Paused))
        closeReminders();
    m_prevState = state;

    updateTray(true);
    updateMenu();
    if (m_mainWindow && m_mainWindow->isVisible())
        m_mainWindow->refresh();
}

void App::onPreWarning(int secondsLeft)
{
    EventLog::write("event", QStringLiteral("pre-warning: %1 s to the break").arg(secondsLeft));
    playSound(Notifier::Sound::PreWarning);
    QVector<Notifier::Action> actions;
    if (m_notifier->supportsActions()) {
        actions.append({QStringLiteral("start"), QStringLiteral("Take it now")});
        if (snoozeAllowed())
            actions.append({QStringLiteral("snooze"), snoozeLabel()});
    }
    m_notifier->show(QStringLiteral("Break in %1").arg(Format::minutesCeil(m_settings.displaySeconds(secondsLeft))),
                     QStringLiteral("Time to wrap up what you are doing."), actions, Notifier::Urgency::Normal,
                     15'000);
}

void App::onBreakDue(int sittingSeconds, bool repeated)
{
    Q_UNUSED(repeated)
    EventLog::write("event", QStringLiteral("break due: sitting %1 s%2")
                                 .arg(sittingSeconds)
                                 .arg(repeated ? QStringLiteral(", reminder repeated") : QString()));
    playSound(Notifier::Sound::Reminder);

    const int sitting = m_settings.displaySeconds(sittingSeconds);
    if (useWindow()) {
        m_notifier->close();
        breakWindow()->showReminder(sitting, m_settings.style == Settings::Style::Fullscreen, snoozeAllowed(),
                                    snoozeLabel(), !m_settings.strict);
        return;
    }

    QVector<Notifier::Action> actions;
    if (m_notifier->supportsActions()) {
        actions.append({QStringLiteral("start"), QStringLiteral("Start break")});
        if (snoozeAllowed())
            actions.append({QStringLiteral("snooze"), snoozeLabel()});
        if (!m_settings.strict)
            actions.append({QStringLiteral("skip"), QStringLiteral("Skip")});
    }
    m_notifier->show(QStringLiteral("Time to stand up"),
                     QStringLiteral("You have been sitting for %1. Get up and move for a few minutes.")
                         .arg(Format::duration(sitting)),
                     actions, Notifier::Urgency::Critical, 0);
}

void App::onBreakStarted(int seconds)
{
    EventLog::write("break", QStringLiteral("started, %1 s").arg(seconds));
    playSound(Notifier::Sound::BreakStart);
    const int length = m_settings.displaySeconds(seconds);
    if (useWindow()) {
        m_notifier->close();
        breakWindow()->showBreak(length, m_settings.style == Settings::Style::Fullscreen);
        return;
    }
    QVector<Notifier::Action> actions;
    if (m_notifier->supportsActions())
        actions.append({QStringLiteral("end"), QStringLiteral("End break")});
    m_notifier->show(QStringLiteral("Break started"),
                     QStringLiteral("Stand up and move. Back in %1.").arg(Format::minutesCeil(length)), actions,
                     Notifier::Urgency::Normal, 10'000);
}

void App::onBreakFinished(bool completed)
{
    EventLog::write("break", completed ? QStringLiteral("finished") : QStringLiteral("ended early"));
    m_history.addBreak(today());
    saveHistory();

    const QString next = Format::minutesCeil(m_settings.displaySeconds(m_scheduler.config().workSeconds));
    const bool breakWindowShown = m_breakWindow && m_breakWindow->isVisible();
    auto feedback = [this, completed, breakWindowShown, next] {
        playBreakEndChimes(completed);
        if (completed && !breakWindowShown)
            m_notifier->show(QStringLiteral("Break over"), QStringLiteral("Welcome back! Next break in %1.").arg(next),
                             {}, Notifier::Urgency::Normal, 8000);
    };
    // A break can run out while the user is still away: the feedback waits for them.
    if (completed && m_idle->idleSeconds() >= kRecentInputSeconds)
        waitForUser(feedback);
    else
        feedback();

    if (breakWindowShown) {
        if (completed)
            m_breakWindow->showDone(next);
        else
            m_breakWindow->dismiss();
    } else if (!completed) {
        m_notifier->close();
    }
}

void App::onBreakSkipped()
{
    EventLog::write("event", QStringLiteral("break skipped"));
    m_history.addSkip(today());
    closeReminders();
}

void App::onSnoozed()
{
    EventLog::write("event", QStringLiteral("snoozed"));
    m_history.addSnooze(today());
    closeReminders();
}

void App::onManualBreak()
{
    EventLog::write("break", QStringLiteral("reported as taken (I just took a break)"));
    m_history.addBreak(today());
    closeReminders();
    saveHistory();
}

void App::onNaturalBreak(int awaySeconds, bool wasDue)
{
    EventLog::write("event", QStringLiteral("away counted as a break: %1 s, reminder was due: %2")
                                 .arg(awaySeconds)
                                 .arg(wasDue ? QStringLiteral("yes") : QStringLiteral("no")));
    m_history.addNaturalBreak(today());
    saveHistory();
    // The scheduler ends the time away only once the user is really back (see
    // tick()), so the chimes and popup can play now.
    playBreakEndChimes(wasDue);
    if (wasDue)
        m_notifier->show(QStringLiteral("Welcome back"),
                         QStringLiteral("Your %1 away from the computer counted as a break.")
                             .arg(Format::duration(m_settings.displaySeconds(awaySeconds))),
                         {}, Notifier::Urgency::Low, 6000);
    if (wasDue)
        closeReminders();
}

void App::onNotificationAction(const QString &key)
{
    EventLog::write("ui", QStringLiteral("notification button \"%1\"").arg(key));
    if (key == QLatin1String("start"))
        m_scheduler.startBreak();
    else if (key == QLatin1String("snooze"))
        m_scheduler.snooze();
    else if (key == QLatin1String("skip"))
        m_scheduler.skip();
    else if (key == QLatin1String("end"))
        m_scheduler.endBreak();
    else if (key == QLatin1String("default"))
        showMainWindow();
}

void App::closeReminders()
{
    m_notifier->close();
    if (m_breakWindow && m_breakWindow->isVisible() && m_breakWindow->mode() == BreakWindow::Mode::Reminder)
        m_breakWindow->dismiss();
}

void App::playSound(Notifier::Sound sound)
{
    if (m_settings.sound)
        Notifier::play(sound);
}

// The work countdown starts again when a break ends. When the break-over
// chime plays too, this one waits for it.
void App::playCountdownChime(bool afterBreakOver)
{
    const int delayMs = afterBreakOver ? kCountdownChimeDelayMs : 0;
    QTimer::singleShot(delayMs, this, [this] { playSound(Notifier::Sound::Countdown); });
}

// The chimes that end a break: the break-over chime for a completed break,
// then the countdown chime.
void App::playBreakEndChimes(bool completed)
{
    if (completed)
        playSound(Notifier::Sound::BreakOver);
    playCountdownChime(completed);
}

// Runs the feedback for a break's end once the user is back at the computer.
// A break can end, or the away time count as one, while the user is still lying
// down; the chimes and popup wait for them instead of playing into the rest.
void App::waitForUser(std::function<void()> feedback)
{
    EventLog::write("return", QStringLiteral("holding the end-of-break feedback until the user is back"));
    if (m_onReturn) {
        auto earlier = std::move(m_onReturn);
        m_onReturn = [earlier, feedback] {
            earlier();
            feedback();
        };
    } else {
        m_onReturn = std::move(feedback);
    }
    m_returnDetector.restart();
}

// The user moved the mouse during the break: it does not count, and the
// work countdown goes on as if the break had not been taken.
void App::onBreakVoided()
{
    m_notifier->close();
    if (m_breakWindow)
        m_breakWindow->dismiss();
    m_notifier->show(QStringLiteral("Break not counted"),
                     QStringLiteral("You moved the mouse during the break."), {}, Notifier::Urgency::Normal, 6000);
}

bool App::useWindow() const
{
    return m_settings.style != Settings::Style::Notification || !m_notifier->serverAvailable();
}

bool App::snoozeAllowed() const
{
    return !m_settings.strict || m_scheduler.snoozeCount() == 0;
}

QString App::snoozeLabel() const
{
    return QStringLiteral("Snooze %1")
        .arg(Format::minutesCeil(m_settings.displaySeconds(m_scheduler.config().snoozeSeconds)));
}

BreakWindow *App::breakWindow()
{
    if (!m_breakWindow) {
        m_breakWindow = new BreakWindow;
        connect(m_breakWindow.data(), &BreakWindow::startBreakClicked, this, [this] {
            EventLog::write("break", QStringLiteral("started from the break window"));
            m_scheduler.startBreak();
        });
        connect(m_breakWindow.data(), &BreakWindow::snoozeClicked, &m_scheduler, &Scheduler::snooze);
        connect(m_breakWindow.data(), &BreakWindow::skipClicked, &m_scheduler, &Scheduler::skip);
        connect(m_breakWindow.data(), &BreakWindow::endBreakClicked, &m_scheduler, &Scheduler::endBreak);
    }
    return m_breakWindow;
}

// --- Tray ------------------------------------------------------------------------

void App::createTray()
{
    if (m_tray)
        return;

    m_menu = new QMenu;
    m_statusAction = m_menu->addAction(QString());
    m_statusAction->setEnabled(false);
    m_menu->addSeparator();
    m_breakAction = m_menu->addAction(QStringLiteral("Take a break now"), this, [this] {
        EventLog::write("break", QStringLiteral("started from the tray menu"));
        m_scheduler.startBreak();
    });
    m_endBreakAction = m_menu->addAction(QStringLiteral("End break"), &m_scheduler, &Scheduler::endBreak);
    m_snoozeAction = m_menu->addAction(QString(), &m_scheduler, &Scheduler::snooze);
    m_skipAction = m_menu->addAction(QStringLiteral("Skip this break"), &m_scheduler, &Scheduler::skip);
    m_resetAction = m_menu->addAction(QStringLiteral("I just took a break"), &m_scheduler, &Scheduler::reset);

    QMenu *pause = m_menu->addMenu(QStringLiteral("Pause reminders"));
    pause->addAction(QStringLiteral("For 30 minutes"), this, [this] { pauseMinutes(30); });
    pause->addAction(QStringLiteral("For 1 hour"), this, [this] { pauseMinutes(60); });
    pause->addAction(QStringLiteral("For 2 hours"), this, [this] { pauseMinutes(120); });
    pause->addAction(QStringLiteral("Until I resume"), this, [this] { pauseMinutes(0); });
    m_pauseMenuAction = pause->menuAction();
    m_resumeAction = m_menu->addAction(QStringLiteral("Resume reminders"), &m_scheduler, &Scheduler::resume);

    m_menu->addSeparator();
    m_menu->addAction(QStringLiteral("Status and statistics…"), this, &App::showMainWindow);
    m_menu->addAction(QStringLiteral("Settings…"), this, &App::showSettings);
    m_autostartAction = m_menu->addAction(QStringLiteral("Start at login"));
    m_autostartAction->setCheckable(true);
    connect(m_autostartAction, &QAction::triggered, this, &App::setAutostart);
    m_menu->addSeparator();
    m_menu->addAction(QStringLiteral("Quit"), this, &App::quit);
    connect(m_menu, &QMenu::aboutToShow, this, &App::updateMenu);

    m_tray = new QSystemTrayIcon(this);
    m_tray->setContextMenu(m_menu);
    connect(m_tray, &QSystemTrayIcon::activated, this, &App::onTrayActivated);
    connect(m_tray, &QSystemTrayIcon::messageClicked, this, &App::showMainWindow);
    m_notifier->setTray(m_tray);
    updateTray(true);
    updateMenu();
    m_tray->show();

    if (m_mainWindow)
        m_mainWindow->setCloseQuits(false);
}

void App::updateTray(bool force)
{
    if (!m_tray)
        return;

    using Kind = Icons::TrayLook::Kind;
    Icons::TrayLook look;
    const auto minutesLabel = [](int seconds) {
        const int minutes = (std::max(0, seconds) + 59) / 60;
        return minutes > 99 ? QStringLiteral("%1h").arg(minutes / 60) : QString::number(minutes);
    };
    switch (m_scheduler.state()) {
    case Scheduler::State::Working:
        look.kind = Kind::Progress;
        look.progress = m_scheduler.cycleProgress();
        look.color = look.progress < 0.75 ? Icons::okColor() : Icons::warnColor();
        look.label = minutesLabel(m_settings.displaySeconds(m_scheduler.secondsUntilBreak()));
        break;
    case Scheduler::State::Due:
        look.kind = Kind::Due;
        look.progress = 1.0;
        look.color = Icons::dueColor();
        break;
    case Scheduler::State::OnBreak: {
        const int total = std::max(1, m_scheduler.config().breakSeconds);
        const int remaining = m_scheduler.breakRemainingSeconds();
        look.kind = Kind::Break;
        look.progress = 1.0 - double(remaining) / total;
        look.color = Icons::breakColor();
        look.label = minutesLabel(m_settings.displaySeconds(remaining));
        break;
    }
    case Scheduler::State::Away:
        look.kind = Kind::Away;
        look.color = Icons::idleColor();
        break;
    case Scheduler::State::Paused:
        look.kind = Kind::Paused;
        look.progress = m_scheduler.cycleProgress();
        look.color = Icons::idleColor();
        break;
    }

    const QString key = look.key();
    if (force || key != m_trayKey) {
        m_trayKey = key;
        m_tray->setIcon(Icons::trayIcon(look));
    }
    const QString tooltip = QStringLiteral("Sedentary Reminder\n") + statusText();
    if (tooltip != m_tooltip) {
        m_tooltip = tooltip;
        m_tray->setToolTip(tooltip);
    }
}

void App::updateMenu()
{
    if (!m_menu)
        return;
    const Scheduler::State state = m_scheduler.state();
    m_statusAction->setText(statusText());
    m_breakAction->setVisible(state != Scheduler::State::OnBreak);
    m_endBreakAction->setVisible(state == Scheduler::State::OnBreak);
    m_snoozeAction->setText(snoozeLabel());
    m_snoozeAction->setVisible(state == Scheduler::State::Due && snoozeAllowed());
    m_skipAction->setVisible(state == Scheduler::State::Due && !m_settings.strict);
    m_resetAction->setVisible(state != Scheduler::State::OnBreak && state != Scheduler::State::Away);
    m_pauseMenuAction->setVisible(!m_scheduler.isPaused());
    m_resumeAction->setVisible(m_scheduler.isPaused());
    // The settings dialog or the command line may have changed it.
    m_autostartAction->setChecked(Autostart::isEnabled());
}

void App::onTrayActivated(QSystemTrayIcon::ActivationReason reason)
{
    if (reason != QSystemTrayIcon::Trigger)
        return;
    if (m_mainWindow && m_mainWindow->isVisible() && m_mainWindow->isActiveWindow())
        m_mainWindow->hide();
    else
        showMainWindow();
}

// --- Windows ---------------------------------------------------------------------

void App::showMainWindow()
{
    if (!m_mainWindow) {
        m_mainWindow = new MainWindow(&m_scheduler, &m_history, &m_settings, m_idle, m_tray == nullptr);
        connect(m_mainWindow.data(), &MainWindow::settingsRequested, this, &App::showSettings);
        connect(m_mainWindow.data(), &MainWindow::quitRequested, this, &App::quit);
    }
    m_mainWindow->refresh();
    m_mainWindow->show();
    m_mainWindow->raise();
    m_mainWindow->activateWindow();
}

void App::showSettings()
{
    if (m_settingsDialog) {
        m_settingsDialog->raise();
        m_settingsDialog->activateWindow();
        return;
    }
    QWidget *parent = m_mainWindow && m_mainWindow->isVisible() ? m_mainWindow.data() : nullptr;
    SettingsDialog dialog(m_settings, parent);
    m_settingsDialog = &dialog;
    if (dialog.exec() != QDialog::Accepted)
        return;

    applySettings(dialog.settings());
    setAutostart(dialog.autostart());
}

void App::setAutostart(bool enabled)
{
    if (enabled != Autostart::isEnabled()
        && !Autostart::setEnabled(enabled, QCoreApplication::applicationFilePath())) {
        QWidget *parent = m_mainWindow && m_mainWindow->isVisible() ? m_mainWindow.data() : nullptr;
        QMessageBox::warning(parent, QStringLiteral("Sedentary Reminder"),
                             QStringLiteral("Could not update %1.").arg(Autostart::entryPath()));
    }
    updateMenu();
}

void App::applySettings(const Settings &settings)
{
    m_settings = settings;
    logSettings(m_settings);
    if (!m_settings.save())
        qWarning("Could not save settings to %s", qPrintable(Settings::defaultPath()));
    m_scheduler.setConfig(m_settings.schedulerConfig());
    updateTray(true);
    updateMenu();
    if (m_mainWindow && m_mainWindow->isVisible())
        m_mainWindow->refresh();
}

void App::pauseMinutes(int minutes)
{
    EventLog::write("event", minutes > 0 ? QStringLiteral("paused for %1 min").arg(minutes)
                                         : QStringLiteral("paused until resumed"));
    m_scheduler.pause(minutes > 0 ? minutes * m_settings.minuteSeconds() : 0);
}

void App::quit()
{
    saveHistory();
    if (m_breakWindow)
        m_breakWindow->dismiss();
    if (m_tray)
        m_tray->hide();
    QCoreApplication::quit();
}

void App::saveHistory()
{
    if (m_history.isDirty() && !m_history.save())
        qWarning("Could not save statistics to %s", qPrintable(m_history.path()));
}
