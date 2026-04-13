// ============================================================
// hid_manager.cpp  --  Windows HID 设备管理实现
// ============================================================

#include "hid_manager.h"
#include <sstream>
#include <iomanip>

// ---- 辅助：wstring -> string (UTF-8 compatible display) ----
static std::string WStrToStr(const std::wstring& ws) {
    if (ws.empty()) return {};
    int sz = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(sz - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, &s[0], sz, nullptr, nullptr);
    return s;
}

// ---- 辅助：格式化 VID/PID 显示字符串 ----
static std::string MakeDisplay(const std::wstring& product, USHORT vid, USHORT pid) {
    char buf[256];
    std::string prod = WStrToStr(product);
    snprintf(buf, sizeof(buf), "%s (VID=%04X, PID=%04X)", prod.c_str(), vid, pid);
    return buf;
}

// ============================================================
// ListDevices  --  枚举 GOODIX FiDo Dongle HID 设备
// ============================================================
std::vector<HIDDeviceInfo> HIDManager::ListDevices() {
    std::vector<HIDDeviceInfo> result;

    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);

    HDEVINFO devInfo = SetupDiGetClassDevs(&hidGuid, nullptr, nullptr,
                                            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devInfo == INVALID_HANDLE_VALUE)
        return result;

    SP_DEVICE_INTERFACE_DATA ifData;
    ifData.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);

    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devInfo, nullptr, &hidGuid, idx, &ifData); ++idx) {
        DWORD required = 0;
        SetupDiGetDeviceInterfaceDetail(devInfo, &ifData, nullptr, 0, &required, nullptr);
        if (required == 0) continue;

        std::vector<BYTE> detailBuf(required);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_A*>(detailBuf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);

        if (!SetupDiGetDeviceInterfaceDetailA(devInfo, &ifData, detail, required, nullptr, nullptr))
            continue;

        std::string path = detail->DevicePath;

        // 尝试打开设备获取属性
        HANDLE hDev = CreateFileA(path.c_str(),
                                   GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, 0, nullptr);
        if (hDev == INVALID_HANDLE_VALUE) {
            // 尝试只读
            hDev = CreateFileA(path.c_str(),
                                0, // no access needed for attribute query
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
        }
        if (hDev == INVALID_HANDLE_VALUE) continue;

        HIDD_ATTRIBUTES attr;
        attr.Size = sizeof(HIDD_ATTRIBUTES);
        if (!HidD_GetAttributes(hDev, &attr)) {
            CloseHandle(hDev);
            continue;
        }

        wchar_t productBuf[256] = {};
        wchar_t mfgBuf[256] = {};
        HidD_GetProductString(hDev, productBuf, sizeof(productBuf));
        HidD_GetManufacturerString(hDev, mfgBuf, sizeof(mfgBuf));

        CloseHandle(hDev);

        std::wstring productStr = productBuf;

        // 过滤：只保留 GOODIX FiDo Dongle
        if (productStr.find(DEVICE_FILTER_PREFIX) == std::wstring::npos)
            continue;

        HIDDeviceInfo info;
        info.vendor_id    = attr.VendorID;
        info.product_id   = attr.ProductID;
        info.path         = path;
        info.product      = productStr;
        info.manufacturer = mfgBuf;
        info.display      = MakeDisplay(productStr, attr.VendorID, attr.ProductID);
        result.push_back(std::move(info));
    }

    SetupDiDestroyDeviceInfoList(devInfo);
    return result;
}

// ============================================================
// OpenDevice  --  通过路径打开 HID 设备
// ============================================================
bool HIDManager::OpenDevice(const std::string& path, std::string& errMsg) {
    Close();

    m_hDevice = CreateFileA(path.c_str(),
                             GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_EXISTING,
                             FILE_FLAG_OVERLAPPED, nullptr);

    if (m_hDevice == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        char buf[128];
        snprintf(buf, sizeof(buf), "CreateFile 失败，错误码: %lu", err);
        errMsg = buf;
        return false;
    }
    return true;
}

// ============================================================
// Close  --  关闭设备
// ============================================================
void HIDManager::Close() {
    if (m_hDevice != INVALID_HANDLE_VALUE) {
        // 取消所有挂起的 IO，让读取线程中的 WaitForSingleObject 立即返回
        CancelIoEx(m_hDevice, nullptr);
        CloseHandle(m_hDevice);
        m_hDevice = INVALID_HANDLE_VALUE;
    }
}

// ============================================================
// Write  --  发送 HID report (64 字节，前加 report-id=0)
// ============================================================
bool HIDManager::Write(const uint8_t* data, size_t len, std::string& errMsg) {
    if (m_hDevice == INVALID_HANDLE_VALUE) {
        errMsg = "设备未连接";
        return false;
    }

    // 构造 65 字节 report: [report_id=0][64 bytes payload]
    uint8_t report[65] = {};
    report[0] = 0x00; // Report ID
    size_t copyLen = (len > 64) ? 64 : len;
    memcpy(report + 1, data, copyLen);
    // 不足 64 字节的已被 ZeroMemory 补 0

    OVERLAPPED ov = {};
    ov.hEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);

    DWORD written = 0;
    BOOL ok = WriteFile(m_hDevice, report, 65, &written, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        DWORD wait = WaitForSingleObject(ov.hEvent, 3000);
        if (wait == WAIT_OBJECT_0) {
            ok = GetOverlappedResult(m_hDevice, &ov, &written, FALSE);
        }
    }
    CloseHandle(ov.hEvent);

    if (!ok) {
        DWORD err = GetLastError();
        char buf[128];
        snprintf(buf, sizeof(buf), "WriteFile 失败，错误码: %lu", err);
        errMsg = buf;
        return false;
    }
    return true;
}

// ============================================================
// Read  --  非阻塞读取 HID report
//   返回读取字节数；0 = 暂无数据；-1 = 错误/设备断开
// ============================================================
int HIDManager::Read(uint8_t* buf, size_t bufSize) {
    if (m_hDevice == INVALID_HANDLE_VALUE) return -1;

    OVERLAPPED ov = {};
    ov.hEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return -1;

    DWORD bytesRead = 0;
    static uint8_t readBuf[65] = {};
    BOOL ok = ReadFile(m_hDevice, readBuf, 65, &bytesRead, &ov);
    int ret = 0;

    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            // 等待最多 50ms（非阻塞轮询）
            DWORD wait = WaitForSingleObject(ov.hEvent, 50);
            if (wait == WAIT_OBJECT_0) {
                ok = GetOverlappedResult(m_hDevice, &ov, &bytesRead, FALSE);
                if (ok && bytesRead > 0) {
                    // 跳过 report id (第一字节)
                    size_t dataLen = (bytesRead > 1) ? bytesRead - 1 : 0;
                    if (dataLen > bufSize) dataLen = bufSize;
                    memcpy(buf, readBuf + 1, dataLen);
                    ret = (int)dataLen;
                } else if (!ok) {
                    DWORD err2 = GetLastError();
                    // 设备拔出时可能的错误码
                    if (err2 == ERROR_DEVICE_NOT_CONNECTED ||
                        err2 == ERROR_BROKEN_PIPE         ||
                        err2 == ERROR_NO_SUCH_DEVICE      ||
                        err2 == ERROR_GEN_FAILURE         ||
                        err2 == ERROR_OPERATION_ABORTED   ||
                        err2 == ERROR_INVALID_HANDLE) {
                        CloseHandle(ov.hEvent);
                        return -1;
                    }
                    // 其他错误当作无数据（超时等）
                    CancelIo(m_hDevice);
                    // 等待取消完成，避免事件对象被提前释放
                    WaitForSingleObject(ov.hEvent, INFINITE);
                    ret = 0;
                } else {
                    ret = 0; // bytesRead == 0
                }
            } else {
                // 超时，取消并等待完成
                CancelIo(m_hDevice);
                WaitForSingleObject(ov.hEvent, INFINITE);
                ret = 0;
            }
        } else {
            // 非 PENDING 的同步错误 → 设备断开
            CloseHandle(ov.hEvent);
            return -1;
        }
    } else if (bytesRead > 0) {
        size_t dataLen = (bytesRead > 1) ? bytesRead - 1 : 0;
        if (dataLen > bufSize) dataLen = bufSize;
        memcpy(buf, readBuf + 1, dataLen);
        ret = (int)dataLen;
    }

    CloseHandle(ov.hEvent);
    return ret;
}
