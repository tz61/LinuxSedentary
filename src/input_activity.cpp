#include "input_activity.h"

#include <QStringList>

#include <algorithm>
#include <cmath>

namespace {

QString countOf(int n, const char *one, const char *many)
{
    return QStringLiteral("%1 %2").arg(n).arg(QLatin1String(n == 1 ? one : many));
}

} // namespace

QString InputActivity::DeviceSummary::describe() const
{
    QStringList parts;
    if (moves > 0)
        parts << countOf(moves, "move", "moves") + QStringLiteral(", %1 units")
                     .arg(QString::number(motion, 'f', motion < 10 ? 1 : 0));
    if (keys > 0)
        parts << countOf(keys, "key press", "key presses");
    if (buttons > 0)
        parts << countOf(buttons, "click", "clicks");
    if (scrolls > 0)
        parts << countOf(scrolls, "scroll", "scrolls");
    if (touches > 0)
        parts << countOf(touches, "touch", "touches");
    QString who = name.isEmpty() ? QStringLiteral("device %1").arg(device) : name;
    if (synthetic)
        who += QStringLiteral(" (made by a program)");
    return who + QStringLiteral(": ") + parts.join(QStringLiteral(", "));
}

void InputActivity::DeviceSummary::merge(const DeviceSummary &other)
{
    keys += other.keys;
    buttons += other.buttons;
    scrolls += other.scrolls;
    touches += other.touches;
    moves += other.moves;
    motion += other.motion;
    counted = counted || other.counted;
}

bool InputActivity::addPress(qint64 ms, int device, Press press)
{
    m_lastEventMs = std::max(m_lastEventMs, ms);
    DeviceSummary &s = summaryFor(device);
    switch (press) {
    case Press::Key:
        ++s.keys;
        break;
    case Press::Button:
        ++s.buttons;
        break;
    case Press::Scroll:
        ++s.scrolls;
        break;
    case Press::Touch:
        ++s.touches;
        break;
    }
    return count(ms, device, s);
}

bool InputActivity::addMotion(qint64 ms, int device, double units)
{
    units = std::isfinite(units) ? std::abs(units) : 0.0;
    m_lastEventMs = std::max(m_lastEventMs, ms);
    DeviceSummary &s = summaryFor(device);
    ++s.moves;
    s.motion += units;
    if (m_ignored.count(device))
        return false;

    MotionWindow &w = m_motion[device];
    w.events.emplace_back(ms, units);
    w.sum += units;
    while (!w.events.empty() && w.events.front().first <= ms - kMotionWindowMs) {
        w.sum -= w.events.front().second;
        w.events.pop_front();
    }
    if (w.events.size() <= 1)
        w.sum = units; // no rounding drift left over from the events that dropped out
    if (w.sum < kMotionThreshold)
        return false;
    return count(ms, device, s);
}

void InputActivity::ignoreDevice(int device, bool ignore)
{
    if (ignore) {
        m_ignored[device] = true;
        m_motion.erase(device);
    } else {
        m_ignored.erase(device);
    }
}

void InputActivity::forgetDevice(int device)
{
    m_motion.erase(device);
    m_ignored.erase(device);
}

QVector<InputActivity::DeviceSummary> InputActivity::takeSummary()
{
    QVector<DeviceSummary> summary;
    summary.swap(m_summary);
    return summary;
}

InputActivity::DeviceSummary &InputActivity::summaryFor(int device)
{
    for (DeviceSummary &s : m_summary) {
        if (s.device == device)
            return s;
    }
    DeviceSummary s;
    s.device = device;
    m_summary.append(s);
    return m_summary.last();
}

bool InputActivity::count(qint64 ms, int device, DeviceSummary &summary)
{
    if (m_ignored.count(device))
        return false;
    summary.counted = true;
    m_lastPresenceMs = std::max(m_lastPresenceMs, ms);
    return true;
}
