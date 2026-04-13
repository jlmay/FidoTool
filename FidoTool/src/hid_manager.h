#pragma once
// ============================================================
// hid_manager.h  --  Windows HID 设备管理层
//   使用 Windows setupapi + hid.dll 原生 API
//   对应 HIDTool.py 中的 HIDManager 类
// ============================================================

#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <string>
#include <vector>
#include <stdexcept>

#pragma comment(lib, "hid.lib")
#pragma comment(lib, "setupapi.lib")

// 设备过滤关键字
static const wchar_t* DEVICE_FILTER_PREFIX = L"GOODIX FiDo Dongle";

struct HIDDeviceInfo {
    USHORT  vendor_id;
    USHORT  product_id;
    std::string path;          // 设备路径 (ASCII)
    std::wstring manufacturer; // 制造商字符串
    std::wstring product;      // 产品字符串
    // 显示字符串，用于 ComboBox
    std::string display;
};

class HIDManager {
public:
    HIDManager() : m_hDevice(INVALID_HANDLE_VALUE) {}
    ~HIDManager() { Close(); }

    // 枚举满足过滤条件的 HID 设备
    std::vector<HIDDeviceInfo> ListDevices();

    // 打开设备（通过路径）
    bool OpenDevice(const std::string& path, std::string& errMsg);

    // 断开设备
    void Close();

    bool IsConnected() const { return m_hDevice != INVALID_HANDLE_VALUE; }

    // 发送 HID report（自动补全到 64 字节，前加 report-id=0）
    bool Write(const uint8_t* data, size_t len, std::string& errMsg);

    // 读取 HID report，返回读取的字节数，<0 表示错误
    int Read(uint8_t* buf, size_t bufSize);

private:
    HANDLE m_hDevice;
};
