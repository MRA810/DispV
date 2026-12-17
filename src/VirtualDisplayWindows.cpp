#include "VirtualDisplayWindows.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QStringList>
#include <vector>
// clang-format off
#include <windows.h>
#include <setupapi.h>
#include <newdev.h>
#include <cfgmgr32.h>
#include <shellapi.h>
// clang-format on

namespace {
const wchar_t kHardwareId[] = L"Root\\MttVDD";
const GUID kDisplayClass = {0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};

enum ExitCode { Ok = 0, BadArgs = 10, InstallFailed = 11, EnableFailed = 12, ConfigFailed = 13, NoDriverFiles = 14 };

QString exitText(DWORD code) {
    switch (code) {
    case InstallFailed: return QObject::tr("Windows did not install the virtual display driver.");
    case EnableFailed: return QObject::tr("Windows could not switch on the virtual display.");
    case ConfigFailed: return QObject::tr("The virtual display settings could not be saved.");
    case NoDriverFiles: return QObject::tr("The driver folder is missing. Extract the whole DispV zip and try again.");
    default: return QObject::tr("The virtual display helper stopped (code %1).").arg(code);
    }
}

QString eventName(DWORD pid) { return QString("Local\\DispV-stop-%1").arg(pid); }

// Calls fn(set, device) for each installed copy of the driver; stops when fn returns true.
template <class F> bool forEachDevice(F fn) {
    HDEVINFO set = SetupDiGetClassDevsW(&kDisplayClass, nullptr, nullptr, 0);
    if (set == INVALID_HANDLE_VALUE) return false;
    SP_DEVINFO_DATA dev{};
    dev.cbSize = sizeof dev;
    bool hit = false;
    for (DWORD i = 0; !hit && SetupDiEnumDeviceInfo(set, i, &dev); ++i) {
        wchar_t ids[512] = {}; // double-NUL-terminated list
        if (!SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, nullptr,
                                               reinterpret_cast<BYTE *>(ids), sizeof ids - 2 * sizeof(wchar_t), nullptr))
            continue;
        for (const wchar_t *p = ids; *p; p += wcslen(p) + 1)
            if (_wcsicmp(p, kHardwareId) == 0) {
                hit = fn(set, dev);
                break;
            }
    }
    SetupDiDestroyDeviceInfoList(set);
    return hit;
}

bool setEnabled(bool on) {
    return forEachDevice([on](HDEVINFO set, SP_DEVINFO_DATA &dev) {
        SP_PROPCHANGE_PARAMS p{};
        p.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
        p.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
        p.StateChange = on ? DICS_ENABLE : DICS_DISABLE;
        p.Scope = DICS_FLAG_GLOBAL;
        return SetupDiSetClassInstallParamsW(set, &dev, &p.ClassInstallHeader, sizeof p) &&
               SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, &dev);
    });
}

bool installDriver(const QString &inf) {
    HDEVINFO set = SetupDiCreateDeviceInfoList(&kDisplayClass, nullptr);
    if (set == INVALID_HANDLE_VALUE) return false;
    SP_DEVINFO_DATA dev{};
    dev.cbSize = sizeof dev;
    wchar_t ids[64] = {};
    wcscpy(ids, kHardwareId); // the rest stays zero: double-NUL terminated
    const bool registered =
        SetupDiCreateDeviceInfoW(set, L"Display", &kDisplayClass, nullptr, nullptr, DICD_GENERATE_ID, &dev) &&
        SetupDiSetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, reinterpret_cast<const BYTE *>(ids),
                                          DWORD((wcslen(ids) + 2) * sizeof(wchar_t))) &&
        SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, &dev);
    bool ok = false;
    if (registered) {
        BOOL reboot = FALSE;
        // Windows itself asks whether to trust the driver's publisher.
        ok = UpdateDriverForPlugAndPlayDevicesW(nullptr, kHardwareId,
                                                reinterpret_cast<const wchar_t *>(inf.utf16()),
                                                INSTALLFLAG_FORCE, &reboot);
        if (!ok) SetupDiCallClassInstaller(DIF_REMOVE, set, &dev);
    }
    SetupDiDestroyDeviceInfoList(set);
    return ok;
}

// The driver reads its settings from the folder named in the registry.
bool writeConfig(int w, int h, int fps) {
    const wchar_t *key = L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver";
    wchar_t path[MAX_PATH] = {};
    DWORD size = sizeof path - sizeof(wchar_t);
    QString dir;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"VDDPATH", RRF_RT_REG_SZ, nullptr, path, &size) == ERROR_SUCCESS) {
        dir = QString::fromWCharArray(path);
    } else {
        dir = "C:\\VirtualDisplayDriver";
        const std::wstring v = dir.toStdWString();
        RegSetKeyValueW(HKEY_LOCAL_MACHINE, key, L"VDDPATH", REG_SZ, v.c_str(), DWORD((v.size() + 1) * sizeof(wchar_t)));
    }
    QDir().mkpath(dir);
    const QString file = dir + "/vdd_settings.xml";
    if (QFile::exists(file) && !QFile::exists(file + ".before-dispv")) QFile::copy(file, file + ".before-dispv");
    QFile f(file);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QString xml = QString(R"(<?xml version='1.0' encoding='utf-8'?>
<vdd_settings>
    <monitors>
        <count>1</count>
    </monitors>
    <gpu>
        <friendlyname>default</friendlyname>
    </gpu>
    <global>
        <g_refresh_rate>60</g_refresh_rate>
    </global>
    <resolutions>
        <resolution>
            <width>%1</width>
            <height>%2</height>
            <refresh_rate>%3</refresh_rate>
        </resolution>
    </resolutions>
    <options>
        <CustomEdid>false</CustomEdid>
        <PreventSpoof>false</PreventSpoof>
        <EdidCeaOverride>false</EdidCeaOverride>
        <HardwareCursor>true</HardwareCursor>
        <SDR10bit>false</SDR10bit>
        <HDRPlus>false</HDRPlus>
        <logging>false</logging>
        <debuglogging>false</debuglogging>
    </options>
</vdd_settings>
)").arg(w).arg(h).arg(fps);
    return f.write(xml.toUtf8()) > 0;
}

HANDLE runElevated(const QString &args) {
    const std::wstring exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString();
    const std::wstring a = args.toStdWString();
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof info;
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    info.lpVerb = L"runas";
    info.lpFile = exe.c_str();
    info.lpParameters = a.c_str();
    info.nShow = SW_HIDE;
    return ShellExecuteExW(&info) ? info.hProcess : nullptr;
}

QString findDisplay(bool activeOnly) {
    DISPLAY_DEVICEW d{};
    d.cb = sizeof d;
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &d, 0); ++i) {
        const QString id = QString::fromWCharArray(d.DeviceID).toLower();
        const QString name = QString::fromWCharArray(d.DeviceString);
        const bool ours = id.contains("mttvdd") || name.contains("Virtual Display Driver");
        if (ours && (!activeOnly || (d.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)))
            return QString::fromWCharArray(d.DeviceName);
    }
    return {};
}
} // namespace

bool VirtualDisplayWindows::driverInstalled() {
    return forEachDevice([](HDEVINFO, SP_DEVINFO_DATA &) { return true; });
}

bool VirtualDisplayWindows::removeDriver() {
    HANDLE p = runElevated("--display-helper remove");
    if (!p) return false;
    WaitForSingleObject(p, 60000);
    CloseHandle(p);
    return !driverInstalled();
}

int VirtualDisplayWindows::helperMain(const QStringList &args) {
    if (args.value(0) == "remove") {
        while (forEachDevice([](HDEVINFO set, SP_DEVINFO_DATA &dev) {
            return bool(SetupDiCallClassInstaller(DIF_REMOVE, set, &dev));
        })) {
        }
        return Ok;
    }
    if (args.size() != 4) return BadArgs;
    const DWORD pid = args[0].toUInt();
    const int w = args[1].toInt(), h = args[2].toInt(), fps = args[3].toInt();
    if (!pid || w < 320 || w > 7680 || h < 200 || h > 7680 || fps < 10 || fps > 500) return BadArgs;

    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, pid);
    HANDLE stop = OpenEventW(SYNCHRONIZE, FALSE, reinterpret_cast<const wchar_t *>(eventName(pid).utf16()));
    if (!parent || !stop) return BadArgs;

    if (!writeConfig(w, h, fps)) return ConfigFailed;
    if (driverInstalled()) {
        setEnabled(false); // so that the new size is read when it comes back
        Sleep(500);
        if (!setEnabled(true)) return EnableFailed;
    } else {
        const QString inf = QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + "/driver/MttVDD.inf");
        if (!QFile::exists(inf)) return NoDriverFiles;
        if (!installDriver(inf)) return InstallFailed;
    }
    HANDLE waits[] = {stop, parent};
    WaitForMultipleObjects(2, waits, FALSE, INFINITE);
    setEnabled(false);
    return Ok;
}

void VirtualDisplayWindows::start(QSize size, int fps) {
    stop();
    m_size = size;
    m_fps = fps;
    m_ticks = 0;
    const DWORD pid = GetCurrentProcessId();
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, reinterpret_cast<const wchar_t *>(eventName(pid).utf16()));
    m_process = runElevated(QString("--display-helper %1 %2 %3 %4").arg(pid).arg(size.width()).arg(size.height()).arg(fps));
    if (!m_process) {
        stop();
        emit failed(tr("Adding a second display needs administrator permission. Choose Yes when Windows asks."));
        return;
    }
    m_poll.disconnect();
    connect(&m_poll, &QTimer::timeout, this, &VirtualDisplayWindows::poll);
    m_poll.start(500);
}

void VirtualDisplayWindows::poll() {
    DWORD code = 0;
    if (GetExitCodeProcess(m_process, &code) && code != STILL_ACTIVE) {
        stop();
        emit failed(exitText(code));
        return;
    }
    if (++m_ticks > 240) { // two minutes: the first run includes the driver prompt
        stop();
        emit failed(tr("The virtual display did not appear."));
        return;
    }
    // Skip the first second, when a display left on from earlier may still be listed.
    if (m_ticks < 3) return;
    const QString any = findDisplay(false);
    if (any.isEmpty()) return;
    const QString active = findDisplay(true);
    if (active.isEmpty()) {
        if (m_ticks % 4 == 0) SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_TOPOLOGY_EXTEND);
        return;
    }
    const auto *dev = reinterpret_cast<const wchar_t *>(active.utf16());
    DEVMODEW mode{};
    mode.dmSize = sizeof mode;
    if (!EnumDisplaySettingsW(dev, ENUM_CURRENT_SETTINGS, &mode)) return;
    if (int(mode.dmPelsWidth) != m_size.width() || int(mode.dmPelsHeight) != m_size.height() ||
        int(mode.dmDisplayFrequency) != m_fps) {
        mode.dmPelsWidth = DWORD(m_size.width());
        mode.dmPelsHeight = DWORD(m_size.height());
        mode.dmDisplayFrequency = DWORD(m_fps);
        mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
        ChangeDisplaySettingsExW(dev, &mode, nullptr, CDS_UPDATEREGISTRY, nullptr);
    }
    m_poll.stop();
    emit ready(active);
}

void VirtualDisplayWindows::stop() {
    m_poll.stop();
    if (m_stopEvent) {
        SetEvent(m_stopEvent);
        if (m_process) WaitForSingleObject(m_process, 5000);
        CloseHandle(m_stopEvent);
    }
    if (m_process) CloseHandle(m_process);
    m_stopEvent = nullptr;
    m_process = nullptr;
}
