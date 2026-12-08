#include "refresh.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <setupapi.h>
#include <cwchar>

namespace smt {
namespace {
// GUID_DEVINTERFACE_MONITOR
constexpr GUID monitorInterface = {0xE6F07B5F, 0xEE97, 0x4A90, {0xB0, 0x76, 0x33, 0xF5, 0x7B, 0xF4, 0xEA, 0xA7}};

// The device path of the monitor shown by GDI display `gdiName` (\\.\DISPLAY1), by the display config paths.
std::wstring findMonitorPath(const wchar_t *gdiName) {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS)
        return {};
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) !=
        ERROR_SUCCESS)
        return {};
    for (UINT32 i = 0; i < pathCount; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName{};
        sourceName.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof sourceName, paths[i].sourceInfo.adapterId,
            paths[i].sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS ||
            std::wcscmp(sourceName.viewGdiDeviceName, gdiName) != 0)
            continue;
        DISPLAYCONFIG_TARGET_DEVICE_NAME targetName{};
        targetName.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof targetName, paths[i].targetInfo.adapterId,
            paths[i].targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&targetName.header) == ERROR_SUCCESS)
            return targetName.monitorDevicePath;
    }
    return {};
}

// The EDID the monitor driver keeps in the device's registry key.
std::vector<u8> readDeviceEdid(const std::wstring &devicePath) {
    std::vector<u8> edid;
    const HDEVINFO devices = SetupDiGetClassDevsW(&monitorInterface, nullptr, nullptr, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE)
        return edid;
    SP_DEVICE_INTERFACE_DATA deviceInterface{};
    deviceInterface.cbSize = sizeof deviceInterface;
    SP_DEVINFO_DATA device{};
    device.cbSize = sizeof device;
    DWORD needed = 0;
    // The detail call fails for want of a buffer but still fills `device`.
    if (SetupDiOpenDeviceInterfaceW(devices, devicePath.c_str(), 0, &deviceInterface) &&
        (SetupDiGetDeviceInterfaceDetailW(devices, &deviceInterface, nullptr, 0, &needed, &device) ||
            GetLastError() == ERROR_INSUFFICIENT_BUFFER)) {
        const HKEY key = SetupDiOpenDevRegKey(devices, &device, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (key != INVALID_HANDLE_VALUE) {
            DWORD size = 0;
            if (RegQueryValueExW(key, L"EDID", nullptr, nullptr, nullptr, &size) == ERROR_SUCCESS && size) {
                edid.resize(size);
                if (RegQueryValueExW(key, L"EDID", nullptr, nullptr, edid.data(), &size) != ERROR_SUCCESS)
                    edid.clear();
            }
            RegCloseKey(key);
        }
    }
    SetupDiDestroyDeviceInfoList(devices);
    return edid;
}
}

std::vector<u8> readMonitorEdid(void *nativeWindow, const std::string &, std::string &source) {
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof monitor;
    if (!nativeWindow ||
        !GetMonitorInfoW(MonitorFromWindow(static_cast<HWND>(nativeWindow), MONITOR_DEFAULTTONEAREST), &monitor)) {
        source = "no monitor for the window";
        return {};
    }
    const std::wstring path = findMonitorPath(monitor.szDevice);
    if (path.empty()) {
        source = "no display config path for the monitor";
        return {};
    }
    std::vector<u8> edid = readDeviceEdid(path);
    source = edid.empty() ? "no EDID in the monitor's registry key" : "the monitor's registry key";
    return edid;
}
}
