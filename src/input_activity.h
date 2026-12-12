#pragma once

#include <QString>
#include <QVector>

#include <deque>
#include <map>
#include <utility>

// Decides which keyboard and mouse events show that someone is at the
// computer, from the events of each input device (on X11, XInput2 raw events).
//
// Presses of keys, buttons and the scroll wheel, and touches, count at once.
// Pointer motion counts once a device has moved at least kMotionThreshold
// units within kMotionWindowMs: an optical sensor or a trackpoint can drift by
// a unit or two with nobody touching it, and that must not end a break.
// Units are raw device units (libinput scales mice and touchpads to about
// 1000 dpi, so 10 units are a quarter of a millimetre); absolute devices such
// as tablets report per mille of their range.
//
// A device can be marked as not counting at all (ignoreDevice): the firmware's
// power button and video bus send key events without anyone touching a key.
class InputActivity
{
public:
    enum class Press { Key, Button, Scroll, Touch };

    static constexpr double kMotionThreshold = 10.0;
    static constexpr qint64 kMotionWindowMs = 1000;

    // What one device did since the last takeSummary(), for the log.
    struct DeviceSummary {
        int device = 0;
        QString name;            // filled in by whoever knows the device names
        bool synthetic = false;  // made by a program (XTEST), not by a person
        int keys = 0;
        int buttons = 0;
        int scrolls = 0;
        int touches = 0;
        int moves = 0;           // motion events
        double motion = 0;       // units, summed
        bool counted = false;    // at least one event showed someone there

        // "Logitech USB Receiver Mouse: 12 moves, 340 units, 1 click"
        QString describe() const;
        // Adds the counts of other (the same device) to this one.
        void merge(const DeviceSummary &other);
    };

    // Both return true when the event shows that someone is there. ms is any
    // monotonic clock in milliseconds; device is an id the caller chooses.
    bool addPress(qint64 ms, int device, Press press);
    bool addMotion(qint64 ms, int device, double units);

    // Events of this device never count (but still show up in the summary).
    void ignoreDevice(int device, bool ignore = true);
    // A device went away: drop its motion history.
    void forgetDevice(int device);

    // When someone was last seen; 0 = never. setLastPresenceMs() seeds it from
    // another source at start.
    qint64 lastPresenceMs() const { return m_lastPresenceMs; }
    void setLastPresenceMs(qint64 ms) { m_lastPresenceMs = ms; }
    // The last device event of any kind, counted or not; 0 = none yet.
    qint64 lastEventMs() const { return m_lastEventMs; }

    // Per device, what happened since the previous call.
    QVector<DeviceSummary> takeSummary();

private:
    struct MotionWindow {
        std::deque<std::pair<qint64, double>> events; // (ms, units) within the window
        double sum = 0;
    };

    DeviceSummary &summaryFor(int device);
    bool count(qint64 ms, int device, DeviceSummary &summary);

    std::map<int, MotionWindow> m_motion;
    std::map<int, bool> m_ignored;
    QVector<DeviceSummary> m_summary;
    qint64 m_lastPresenceMs = 0;
    qint64 m_lastEventMs = 0;
};
