#include "idle_monitor.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QGuiApplication>
#include <QLibrary>
#include <QSocketNotifier>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace {

constexpr int kDBusTimeoutMs = 500;
constexpr int kInhibitCacheMs = 10'000;
// A restart of the X idle counter within this long of a device event is that
// event's doing.
constexpr qint64 kResetMatchMs = 1500;
// Counter readings closer than this to the previous restart are the same restart.
constexpr qint64 kSameResetMs = 500;
// Input this recent on the idle counter, for the XInput2 sanity check.
constexpr qint64 kCounterInputMs = 2000;
// An unknown device id is looked up again at most this often.
constexpr qint64 kDeviceReloadMs = 5000;
// Programs that keep the screen on restart the idle counter every 10 to 60 s.
constexpr qint64 kKeptAwakeMs = 90'000;

const QString kFdoService = QStringLiteral("org.freedesktop.ScreenSaver");
const QString kFdoPath = QStringLiteral("/org/freedesktop/ScreenSaver");
const QString kFdoKdePath = QStringLiteral("/ScreenSaver");
const QString kGnomeService = QStringLiteral("org.gnome.ScreenSaver");
const QString kGnomePath = QStringLiteral("/org/gnome/ScreenSaver");

// Synchronous call returning the first reply argument, or an invalid QVariant.
QVariant callFirst(const QString &service, const QString &path, const QString &interface,
                   const QString &method, const QVariantList &args = {})
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return {};
    QDBusMessage msg = QDBusMessage::createMethodCall(service, path, interface, method);
    msg.setArguments(args);
    const QDBusMessage reply = bus.call(msg, QDBus::Block, kDBusTimeoutMs);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty())
        return {};
    return reply.arguments().constFirst();
}

bool isWaylandSession()
{
    return qEnvironmentVariable("XDG_SESSION_TYPE") == QLatin1String("wayland")
        || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY");
}

bool isKde()
{
    return qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains(QLatin1String("KDE"), Qt::CaseInsensitive);
}

// ACPI devices whose key events the firmware sends by itself (the video bus,
// for one, on display changes): they never show that a person is there.
bool isFirmwareDevice(const QString &name)
{
    static const char *const names[] = {"Power Button", "Sleep Button", "Video Bus", "Lid Switch"};
    for (const char *n : names) {
        if (name.compare(QLatin1String(n), Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

// Xlib and XInput2 types and constants (X11/Xlib.h, X11/extensions/XI2.h and
// XInput2.h), written out so that neither library is needed to build.
namespace xi {

using Atom = unsigned long;
using Time = unsigned long;
using Bool = int;

constexpr int kGenericEvent = 35;
constexpr int kAllDevices = 0;
constexpr int kAllMasterDevices = 1;
constexpr int kDeviceChanged = 1;
constexpr int kHierarchyChanged = 11;
constexpr int kRawKeyPress = 13;
constexpr int kRawButtonPress = 15;
constexpr int kRawMotion = 17;
constexpr int kRawTouchBegin = 22;
constexpr int kMaskLen = (kRawTouchBegin >> 3) + 1; // XIMaskLen of the highest event selected
constexpr int kSlaveAdded = 1 << 2;
constexpr int kSlaveRemoved = 1 << 3;
constexpr int kDeviceEnabled = 1 << 6;
constexpr int kDeviceDisabled = 1 << 7;
constexpr int kReasonDeviceChange = 2;
constexpr int kValuatorClass = 2;
constexpr int kScrollClass = 3;
constexpr int kModeAbsolute = 1;
constexpr int kPointerEmulated = 1 << 16;

struct EventMask {
    int deviceid;
    int mask_len;
    unsigned char *mask;
};
struct AnyClassInfo {
    int type;
    int sourceid;
};
struct ValuatorClassInfo {
    int type;
    int sourceid;
    int number;
    Atom label;
    double min;
    double max;
    double value;
    int resolution;
    int mode;
};
struct ScrollClassInfo {
    int type;
    int sourceid;
    int number;
    int scroll_type;
    double increment;
    int flags;
};
struct DeviceInfo {
    int deviceid;
    char *name;
    int use;
    int attachment;
    Bool enabled;
    int num_classes;
    AnyClassInfo **classes;
};
struct ValuatorState {
    int mask_len;
    unsigned char *mask;
    double *values;
};
struct GenericEventCookie {
    int type;
    unsigned long serial;
    Bool send_event;
    void *display;
    int extension;
    int evtype;
    unsigned int cookie;
    void *data;
};
union Event {
    int type;
    GenericEventCookie xcookie;
    long pad[24];
};
struct RawEvent {
    int type;
    unsigned long serial;
    Bool send_event;
    void *display;
    int extension;
    int evtype;
    Time time;
    int deviceid;
    int sourceid; // the physical device when delivered through a master
    int detail;
    int flags;
    ValuatorState valuators;
    double *raw_values;
};
struct HierarchyInfo {
    int deviceid;
    int attachment;
    int use;
    Bool enabled;
    int flags;
};
struct HierarchyEvent {
    int type;
    unsigned long serial;
    Bool send_event;
    void *display;
    int extension;
    int evtype;
    Time time;
    int flags;
    int num_info;
    HierarchyInfo *info;
};
struct DeviceChangedEvent {
    int type;
    unsigned long serial;
    Bool send_event;
    void *display;
    int extension;
    int evtype;
    Time time;
    int deviceid;
    int sourceid;
    int reason;
    int num_classes;
    AnyClassInfo **classes;
};

} // namespace xi

} // namespace

// libX11 + libXss resolved at runtime, so neither is a build dependency.
struct IdleMonitor::X11 {
    struct Info { // XScreenSaverInfo
        unsigned long window;
        int state;
        int kind;
        unsigned long tilOrSince;
        unsigned long idle; // milliseconds
        unsigned long eventMask;
    };

    QLibrary libX11;
    QLibrary libXss;
    void *(*openDisplay)(const char *) = nullptr;
    int (*closeDisplay)(void *) = nullptr;
    unsigned long (*defaultRootWindow)(void *) = nullptr;
    int (*xFree)(void *) = nullptr;
    int (*queryExtension)(void *, int *, int *) = nullptr;
    Info *(*allocInfo)() = nullptr;
    int (*queryInfo)(void *, unsigned long, Info *) = nullptr;

    void *display = nullptr;
    unsigned long root = 0;
    Info *info = nullptr;

    template<typename F>
    static bool resolve(QLibrary &lib, const char *name, F *fn)
    {
        *fn = reinterpret_cast<F>(lib.resolve(name));
        return *fn != nullptr;
    }

    bool init()
    {
        libX11.setFileNameAndVersion(QStringLiteral("X11"), 6);
        libXss.setFileNameAndVersion(QStringLiteral("Xss"), 1);
        if (!libX11.load() || !libXss.load())
            return false;
        if (!resolve(libX11, "XOpenDisplay", &openDisplay) || !resolve(libX11, "XCloseDisplay", &closeDisplay)
            || !resolve(libX11, "XDefaultRootWindow", &defaultRootWindow) || !resolve(libX11, "XFree", &xFree)
            || !resolve(libXss, "XScreenSaverQueryExtension", &queryExtension)
            || !resolve(libXss, "XScreenSaverAllocInfo", &allocInfo)
            || !resolve(libXss, "XScreenSaverQueryInfo", &queryInfo))
            return false;

        display = openDisplay(nullptr);
        if (!display)
            return false;
        int eventBase = 0;
        int errorBase = 0;
        if (!queryExtension(display, &eventBase, &errorBase))
            return false;
        root = defaultRootWindow(display);
        info = allocInfo();
        return info != nullptr;
    }

    bool idleMs(qint64 *ms) const
    {
        if (!queryInfo(display, root, info))
            return false;
        *ms = qint64(info->idle);
        return true;
    }

    ~X11()
    {
        if (info)
            xFree(info);
        if (display)
            closeDisplay(display);
    }
};

// XInput2 raw events on a connection of their own: every key press, click,
// scroll and pointer movement, and which device it came from. Raw events go to
// the root window whatever has grabbed the input (XI 2.1 and later).
// Key codes are never looked at.
struct IdleMonitor::XInput {
    struct Axis {
        int number = 0;
        bool absolute = false;
        bool scroll = false;
        double min = 0;
        double max = 0;
        double last = 0; // absolute axes: the previous value
        bool hasLast = false;
    };
    struct Device {
        QString name;
        bool synthetic = false; // an XTEST device: input made by a program
        QVector<Axis> axes;

        Axis *axis(int number)
        {
            for (Axis &a : axes) {
                if (a.number == number)
                    return &a;
            }
            return nullptr;
        }
    };

    QLibrary libX11;
    QLibrary libXi;
    void *(*openDisplay)(const char *) = nullptr;
    int (*closeDisplay)(void *) = nullptr;
    unsigned long (*defaultRootWindow)(void *) = nullptr;
    int (*queryExtension)(void *, const char *, int *, int *, int *) = nullptr;
    int (*connectionNumber)(void *) = nullptr;
    int (*pending)(void *) = nullptr;
    int (*nextEvent)(void *, xi::Event *) = nullptr;
    int (*getEventData)(void *, xi::GenericEventCookie *) = nullptr;
    void (*freeEventData)(void *, xi::GenericEventCookie *) = nullptr;
    int (*flush)(void *) = nullptr;
    int (*queryVersion)(void *, int *, int *) = nullptr;
    int (*selectEvents)(void *, unsigned long, xi::EventMask *, int) = nullptr;
    xi::DeviceInfo *(*queryDevice)(void *, int, int *) = nullptr;
    void (*freeDeviceInfo)(xi::DeviceInfo *) = nullptr;

    void *display = nullptr;
    int opcode = 0;
    std::map<int, Device> devices;
    bool devicesStale = true;
    qint64 devicesLoadedMs = -kDeviceReloadMs;

    bool init()
    {
        libX11.setFileNameAndVersion(QStringLiteral("X11"), 6);
        libXi.setFileNameAndVersion(QStringLiteral("Xi"), 6);
        if (!libX11.load() || !libXi.load())
            return false;
        using X11 = IdleMonitor::X11;
        if (!X11::resolve(libX11, "XOpenDisplay", &openDisplay) || !X11::resolve(libX11, "XCloseDisplay", &closeDisplay)
            || !X11::resolve(libX11, "XDefaultRootWindow", &defaultRootWindow)
            || !X11::resolve(libX11, "XQueryExtension", &queryExtension)
            || !X11::resolve(libX11, "XConnectionNumber", &connectionNumber)
            || !X11::resolve(libX11, "XPending", &pending) || !X11::resolve(libX11, "XNextEvent", &nextEvent)
            || !X11::resolve(libX11, "XGetEventData", &getEventData)
            || !X11::resolve(libX11, "XFreeEventData", &freeEventData) || !X11::resolve(libX11, "XFlush", &flush)
            || !X11::resolve(libXi, "XIQueryVersion", &queryVersion)
            || !X11::resolve(libXi, "XISelectEvents", &selectEvents)
            || !X11::resolve(libXi, "XIQueryDevice", &queryDevice)
            || !X11::resolve(libXi, "XIFreeDeviceInfo", &freeDeviceInfo))
            return false;

        display = openDisplay(nullptr);
        if (!display)
            return false;
        int event = 0;
        int error = 0;
        if (!queryExtension(display, "XInputExtension", &opcode, &event, &error))
            return false;
        // 2.1 delivers raw events regardless of grabs and names their source device.
        int major = 2;
        int minor = 2;
        if (queryVersion(display, &major, &minor) != 0 || major < 2 || (major == 2 && minor < 1))
            return false;

        unsigned char deviceMask[xi::kMaskLen] = {};
        unsigned char rawMask[xi::kMaskLen] = {};
        setBit(deviceMask, xi::kHierarchyChanged);
        setBit(deviceMask, xi::kDeviceChanged);
        setBit(rawMask, xi::kRawKeyPress);
        setBit(rawMask, xi::kRawButtonPress);
        setBit(rawMask, xi::kRawMotion);
        setBit(rawMask, xi::kRawTouchBegin);
        // Raw events through the master devices, so each arrives once; their
        // sourceid names the physical device.
        xi::EventMask masks[2] = {{xi::kAllDevices, xi::kMaskLen, deviceMask},
                                  {xi::kAllMasterDevices, xi::kMaskLen, rawMask}};
        selectEvents(display, defaultRootWindow(display), masks, 2);
        flush(display);
        return true;
    }

    static void setBit(unsigned char *mask, int bit) { mask[bit >> 3] |= (1 << (bit & 7)); }
    static bool bitSet(const unsigned char *mask, int bit) { return mask[bit >> 3] & (1 << (bit & 7)); }

    void loadDevices(qint64 now, InputActivity &activity)
    {
        int count = 0;
        xi::DeviceInfo *info = queryDevice(display, xi::kAllDevices, &count);
        std::map<int, Device> loaded;
        for (int i = 0; info && i < count; ++i) {
            const xi::DeviceInfo &d = info[i];
            Device device;
            device.name = QString::fromUtf8(d.name);
            device.synthetic = device.name.contains(QLatin1String("XTEST"));
            QVector<int> scrollAxes;
            for (int c = 0; c < d.num_classes; ++c) {
                const xi::AnyClassInfo *cls = d.classes[c];
                if (cls->type == xi::kValuatorClass) {
                    const auto *v = reinterpret_cast<const xi::ValuatorClassInfo *>(cls);
                    Axis axis;
                    axis.number = v->number;
                    axis.absolute = v->mode == xi::kModeAbsolute;
                    axis.min = v->min;
                    axis.max = v->max;
                    device.axes.append(axis);
                } else if (cls->type == xi::kScrollClass) {
                    scrollAxes.append(reinterpret_cast<const xi::ScrollClassInfo *>(cls)->number);
                }
            }
            const auto old = devices.find(d.deviceid);
            for (Axis &axis : device.axes) {
                axis.scroll = scrollAxes.contains(axis.number);
                if (old != devices.end()) {
                    if (const Axis *before = old->second.axis(axis.number)) {
                        axis.last = before->last;
                        axis.hasLast = before->hasLast;
                    }
                }
            }
            activity.ignoreDevice(d.deviceid, isFirmwareDevice(device.name));
            loaded[d.deviceid] = device;
        }
        if (info)
            freeDeviceInfo(info);
        devices.swap(loaded);
        devicesStale = false;
        devicesLoadedMs = now;
    }

    Device *device(int id, qint64 now, InputActivity &activity)
    {
        auto it = devices.find(id);
        if ((it == devices.end() && now - devicesLoadedMs >= kDeviceReloadMs) || devicesStale) {
            loadDevices(now, activity);
            it = devices.find(id);
        }
        return it == devices.end() ? nullptr : &it->second;
    }

    QString deviceName(int id) const
    {
        const auto it = devices.find(id);
        return it == devices.end() ? QString() : it->second.name;
    }

    QString describe(int id) const
    {
        const QString name = deviceName(id);
        return QStringLiteral("\"%1\" (id %2)").arg(name.isEmpty() ? QStringLiteral("?") : name).arg(id);
    }

    // Drains the connection. Device changes are added to changes.
    void read(qint64 now, InputActivity &activity, QStringList *changes)
    {
        while (pending(display) > 0) {
            xi::Event event;
            nextEvent(display, &event);
            xi::GenericEventCookie *cookie = &event.xcookie;
            if (cookie->type != xi::kGenericEvent || cookie->extension != opcode || !getEventData(display, cookie))
                continue;
            handle(cookie->evtype, cookie->data, now, activity, changes);
            freeEventData(display, cookie);
        }
    }

    void handle(int type, const void *data, qint64 now, InputActivity &activity, QStringList *changes)
    {
        using Press = InputActivity::Press;
        switch (type) {
        case xi::kRawKeyPress:
        case xi::kRawButtonPress:
        case xi::kRawTouchBegin:
        case xi::kRawMotion: {
            const auto *raw = static_cast<const xi::RawEvent *>(data);
            const int source = raw->sourceid > 0 ? raw->sourceid : raw->deviceid;
            device(source, now, activity); // learns names and axes of new devices
            if (type == xi::kRawKeyPress) {
                activity.addPress(now, source, Press::Key);
            } else if (type == xi::kRawButtonPress) {
                // Wheel clicks made up from smooth scrolling: the motion event counted already.
                if (!(raw->flags & xi::kPointerEmulated))
                    activity.addPress(now, source, raw->detail >= 4 && raw->detail <= 7 ? Press::Scroll : Press::Button);
            } else if (type == xi::kRawTouchBegin) {
                activity.addPress(now, source, Press::Touch);
            } else {
                motion(raw, source, now, activity);
            }
            break;
        }
        case xi::kHierarchyChanged: {
            const auto *h = static_cast<const xi::HierarchyEvent *>(data);
            QVector<QPair<int, const char *>> came;
            for (int i = 0; i < h->num_info; ++i) {
                const xi::HierarchyInfo &info = h->info[i];
                if (info.flags & (xi::kSlaveRemoved | xi::kDeviceDisabled)) {
                    changes->append(QStringLiteral("%1 %2")
                                        .arg(QLatin1String(info.flags & xi::kSlaveRemoved ? "removed" : "disabled"),
                                             describe(info.deviceid)));
                    if (info.flags & xi::kSlaveRemoved)
                        activity.forgetDevice(info.deviceid);
                } else if (info.flags & (xi::kSlaveAdded | xi::kDeviceEnabled)) {
                    came.append({info.deviceid, info.flags & xi::kSlaveAdded ? "added" : "enabled"});
                }
            }
            loadDevices(now, activity);
            for (const auto &c : came)
                changes->append(QStringLiteral("%1 %2").arg(QLatin1String(c.second), describe(c.first)));
            break;
        }
        case xi::kDeviceChanged:
            // A master taking on another slave's look happens all the time; only a
            // device whose own axes changed needs a fresh look.
            if (static_cast<const xi::DeviceChangedEvent *>(data)->reason == xi::kReasonDeviceChange)
                devicesStale = true;
            break;
        }
    }

    // Pointer motion: relative axes 0 and 1 add their raw (unaccelerated) units,
    // absolute ones the change in per mille of their range; scroll axes are a scroll.
    void motion(const xi::RawEvent *raw, int source, qint64 now, InputActivity &activity)
    {
        Device *dev = device(source, now, activity);
        const double *value = raw->raw_values;
        double units = 0;
        bool scrolled = false;
        for (int i = 0; i < raw->valuators.mask_len * 8; ++i) {
            if (!bitSet(raw->valuators.mask, i))
                continue;
            const double v = *value++;
            Axis *axis = dev ? dev->axis(i) : nullptr;
            if (axis && axis->scroll) {
                scrolled = scrolled || v != 0;
                continue;
            }
            if (i > 1)
                continue; // pressure, tilt and the like come with x and y
            if (axis && axis->absolute) {
                const double range = axis->max - axis->min;
                if (axis->hasLast && v != axis->last)
                    units += range > 0 ? std::abs(v - axis->last) * 1000.0 / range : InputActivity::kMotionThreshold;
                axis->last = v;
                axis->hasLast = true;
            } else {
                units += std::abs(v);
            }
        }
        if (scrolled)
            activity.addPress(now, source, InputActivity::Press::Scroll);
        if (units > 0 || !scrolled)
            activity.addMotion(now, source, units);
    }

    ~XInput()
    {
        if (display)
            closeDisplay(display);
    }
};

IdleMonitor::IdleMonitor(QObject *parent)
    : QObject(parent)
{
    m_clock.start();
    qint64 value = 0;
    if (!isWaylandSession() && QGuiApplication::platformName() == QLatin1String("xcb") && probeX11()) {
        m_backend = Backend::X11;
        probeXInput();
    } else if (queryMutter(&value))
        m_backend = Backend::Mutter;
    else if (queryFreedesktop(&value))
        m_backend = isKde() ? Backend::FreedesktopMs : Backend::FreedesktopSeconds;

    watchLockState();
}

IdleMonitor::~IdleMonitor()
{
    delete m_xinputNotifier; // before its connection closes
}

bool IdleMonitor::probeX11()
{
    auto x11 = std::make_unique<X11>();
    qint64 ms = 0;
    if (!x11->init() || !x11->idleMs(&ms))
        return false;
    m_x11 = std::move(x11);
    return true;
}

bool IdleMonitor::probeXInput()
{
    // An escape hatch, should the device events ever misbehave somewhere.
    if (qEnvironmentVariableIsSet("SEDENTARY_NO_XINPUT"))
        return false;
    auto xinput = std::make_unique<XInput>();
    qint64 counterMs = 0;
    if (!xinput->init() || !m_x11->idleMs(&counterMs))
        return false;
    // Until the first device event, the idle counter is all there is to go by.
    const qint64 now = m_clock.elapsed();
    m_activity.setLastPresenceMs(now - counterMs);
    m_counterResetMs = now - counterMs;
    m_counterIdleMs = counterMs;
    xinput->loadDevices(now, m_activity);
    m_xinput = std::move(xinput);

    m_xinputNotifier = new QSocketNotifier(m_xinput->connectionNumber(m_xinput->display), QSocketNotifier::Read, this);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    connect(m_xinputNotifier, &QSocketNotifier::activated, this, &IdleMonitor::readDeviceEvents);
#else
    connect(m_xinputNotifier, SIGNAL(activated(int)), this, SLOT(readDeviceEvents()));
#endif
    return true;
}

void IdleMonitor::stopXInput(const QString &why)
{
    delete m_xinputNotifier;
    m_xinputNotifier = nullptr;
    m_xinput.reset();
    Q_EMIT sourceChanged(why);
}

void IdleMonitor::readDeviceEvents()
{
    if (!m_xinput)
        return;
    QStringList changes;
    m_xinput->read(m_clock.elapsed(), m_activity, &changes);
    for (const QString &change : std::as_const(changes))
        Q_EMIT inputDeviceChanged(change);
}

// Follows the X idle counter beside the device events: a restart of the counter
// that no device event explains came from a program (XResetScreenSaver, as video
// players and desktop services use to keep the screen on). Those are counted for
// the log. And if the counter keeps showing input while not a single device
// event arrives, XInput2 is not working here: back to the counter alone.
void IdleMonitor::watchCounter(qint64 now, qint64 counterMs)
{
    if (m_pendingResetMs >= 0) {
        if (m_activity.lastEventMs() < m_pendingResetMs - kResetMatchMs)
            ++m_counterResets;
        m_pendingResetMs = -1;
    }
    const qint64 reset = now - counterMs;
    if (reset > m_counterResetMs + kSameResetMs)
        m_pendingResetMs = reset; // judged at the next read, when the device events are in
    m_counterResetMs = std::max(m_counterResetMs, reset);

    if (m_lastSampleMs >= 0 && now - m_lastSampleMs < 900)
        return;
    m_lastSampleMs = now;
    m_counterInput[m_sampleIndex] = counterMs < kCounterInputMs;
    m_sampleIndex = (m_sampleIndex + 1) % kSamples;
    m_samplesTaken = std::min(m_samplesTaken + 1, kSamples);
    const int withInput = int(std::count(m_counterInput.begin(), m_counterInput.end(), true));
    if (m_samplesTaken == kSamples && withInput >= kSamples / 2
        && now - m_activity.lastEventMs() > qint64(kSamples) * 1000)
        stopXInput(QStringLiteral("no input device events for a minute while the X idle counter kept "
                                  "showing input: using the X idle counter alone from now on"));
}

IdleMonitor::InputReport IdleMonitor::takeInputReport()
{
    InputReport report;
    if (!m_xinput)
        return report;
    report.devices = m_activity.takeSummary();
    for (InputActivity::DeviceSummary &d : report.devices) {
        d.name = m_xinput->deviceName(d.device);
        d.synthetic = d.name.contains(QLatin1String("XTEST"));
    }
    report.counterResets = m_counterResets;
    m_counterResets = 0;
    return report;
}

bool IdleMonitor::queryMutter(qint64 *ms) const
{
    const QVariant v = callFirst(QStringLiteral("org.gnome.Mutter.IdleMonitor"),
                                 QStringLiteral("/org/gnome/Mutter/IdleMonitor/Core"),
                                 QStringLiteral("org.gnome.Mutter.IdleMonitor"),
                                 QStringLiteral("GetIdletime"));
    if (!v.isValid())
        return false;
    *ms = v.toLongLong();
    return true;
}

bool IdleMonitor::queryFreedesktop(qint64 *value) const
{
    const QVariant v = callFirst(kFdoService, kFdoPath, kFdoService, QStringLiteral("GetSessionIdleTime"));
    if (!v.isValid())
        return false;
    *value = v.toLongLong();
    return true;
}

int IdleMonitor::idleSeconds()
{
    qint64 value = 0;
    switch (m_backend) {
    case Backend::X11:
        if (!m_x11->idleMs(&value)) {
            ++m_readFailures;
            break;
        }
        m_counterIdleMs = value;
        if (m_xinput) {
            readDeviceEvents(); // events the socket notifier has not delivered yet
            const qint64 now = m_clock.elapsed();
            watchCounter(now, value);
            if (m_xinput) // watchCounter() may have given up on it
                return int(std::max<qint64>(0, now - m_activity.lastPresenceMs()) / 1000);
        }
        return int(value / 1000);
    case Backend::Mutter:
        if (queryMutter(&value))
            return int(value / 1000);
        ++m_readFailures;
        break;
    case Backend::FreedesktopMs:
        if (queryFreedesktop(&value))
            return int(value / 1000);
        ++m_readFailures;
        break;
    case Backend::FreedesktopSeconds:
        if (queryFreedesktop(&value))
            return int(value);
        ++m_readFailures;
        break;
    case Backend::None:
        break;
    }
    return 0;
}

bool IdleMonitor::isIdleInhibited()
{
    // A program restarting the X idle counter since the last real input, and
    // lately, keeps the screen on that way (as some video players and games do).
    if (m_xinput && m_counterIdleMs >= 0 && m_counterIdleMs < kKeptAwakeMs
        && m_counterIdleMs + kResetMatchMs < m_clock.elapsed() - m_activity.lastPresenceMs())
        return true;
    if (m_inhibitCheck.isValid() && m_inhibitCheck.elapsed() < kInhibitCacheMs)
        return m_inhibited;
    m_inhibitCheck.start();

    // KDE (PowerDevil) and Xfce implement the freedesktop interface.
    QVariant v = callFirst(QStringLiteral("org.freedesktop.PowerManagement.Inhibit"),
                           QStringLiteral("/org/freedesktop/PowerManagement/Inhibit"),
                           QStringLiteral("org.freedesktop.PowerManagement.Inhibit"),
                           QStringLiteral("HasInhibit"));
    if (!v.isValid()) {
        // GNOME: flag 8 = "inhibit the session being marked as idle".
        v = callFirst(QStringLiteral("org.gnome.SessionManager"), QStringLiteral("/org/gnome/SessionManager"),
                      QStringLiteral("org.gnome.SessionManager"), QStringLiteral("IsInhibited"),
                      {QVariant::fromValue(uint(8))});
    }
    m_inhibited = v.isValid() && v.toBool();
    return m_inhibited;
}

QString IdleMonitor::backendName() const
{
    switch (m_backend) {
    case Backend::X11:
        return m_xinput ? QStringLiteral("X11 input devices (XInput2)") : QStringLiteral("X11 screensaver extension");
    case Backend::Mutter:
        return QStringLiteral("GNOME Mutter idle monitor");
    case Backend::FreedesktopMs:
    case Backend::FreedesktopSeconds:
        return QStringLiteral("org.freedesktop.ScreenSaver");
    case Backend::None:
        break;
    }
    return QStringLiteral("none (idle time unavailable)");
}

QString IdleMonitor::screenSaverState() const
{
    if (m_backend != Backend::X11 || !m_x11 || !m_x11->info)
        return QStringLiteral("n/a");
    switch (m_x11->info->state) {
    case 0: // ScreenSaverOff
        return QStringLiteral("off");
    case 1: { // ScreenSaverOn: the kind says what is shown
        static const char *const kinds[] = {"blanked", "internal", "external"};
        const int kind = m_x11->info->kind;
        const QString name = kind >= 0 && kind < 3 ? QString::fromLatin1(kinds[kind]) : QStringLiteral("?");
        return QStringLiteral("on (%1)").arg(name);
    }
    case 2: // ScreenSaverCycle
        return QStringLiteral("cycle");
    case 3: // ScreenSaverDisabled
        return QStringLiteral("disabled");
    }
    return QStringLiteral("?");
}

void IdleMonitor::watchLockState()
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return;

    const char *slot = SLOT(onScreenSaverActiveChanged(bool));
    const QString signal = QStringLiteral("ActiveChanged");
    bus.connect(kFdoService, kFdoPath, kFdoService, signal, this, slot);
    if (isKde())
        bus.connect(kFdoService, kFdoKdePath, kFdoService, signal, this, slot);
    bus.connect(kGnomeService, kGnomePath, kGnomeService, signal, this, slot);

    QVariant active = callFirst(kFdoService, kFdoPath, kFdoService, QStringLiteral("GetActive"));
    if (!active.isValid())
        active = callFirst(kGnomeService, kGnomePath, kGnomeService, QStringLiteral("GetActive"));
    m_locked = active.isValid() && active.toBool();
}

void IdleMonitor::onScreenSaverActiveChanged(bool active)
{
    if (m_locked == active)
        return;
    m_locked = active;
    Q_EMIT lockedChanged(active);
}
