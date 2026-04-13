// ============================================================
//  FidoTool -- FIDO2 HID 通信测试工具
//  技术栈: Win32 + DirectX11 + Dear ImGui
//  对应原始: HIDTool.py (Tkinter 版本)
// ============================================================

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "hid_manager.h"

#include <d3d11.h>
#include <tchar.h>
#include <windows.h>
#include <string>
#include <vector>
#include <sstream>
#include <iomanip>
#include <thread>
#include <atomic>
#include <mutex>
#include <chrono>
#include <ctime>

// ============================================================
// DirectX 11 全局状态
// ============================================================
static ID3D11Device*            g_pd3dDevice = nullptr;
static ID3D11DeviceContext*     g_pd3dDeviceContext = nullptr;
static IDXGISwapChain*          g_pSwapChain = nullptr;
static bool                     g_SwapChainOccluded = false;
static UINT                     g_ResizeWidth = 0, g_ResizeHeight = 0;
static ID3D11RenderTargetView*  g_mainRenderTargetView = nullptr;

bool CreateDeviceD3D(HWND hWnd);
void CleanupDeviceD3D();
void CreateRenderTarget();
void CleanupRenderTarget();
LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ============================================================
// 自定义命令配置 (对应 Python 中的 custom_cmds)
// ============================================================
struct CustomCmd {
    const char* name;
    const char* hexData;
};

static const CustomCmd CUSTOM_CMDS[] = {
    { "SELECT1",  "FF FF FF FF C0 00 05 00 A4 04 00 00 10 00 10 19 00 02" },
    { "SELECT",   "FF FF FF FF C0 00 15 00 A4 04 00 10 A0 00 00 48 44 47 53 4E 31 31 10 00 10 19 00 02" },
};
static const int CUSTOM_CMD_COUNT = (int)(sizeof(CUSTOM_CMDS) / sizeof(CUSTOM_CMDS[0]));

// ============================================================
// 日志条目
// ============================================================
struct LogEntry {
    std::string timestamp;
    std::string message;
    ImVec4      color;
};

// ============================================================
// 应用状态
// ============================================================
struct AppState {
    // HID 管理
    HIDManager                  hidMgr;
    std::vector<HIDDeviceInfo>  devices;
    int                         selectedDevice = 0;
    bool                        connected = false;

    // 日志
    std::mutex              logMutex;
    std::vector<LogEntry>   logs;
    bool                    scrollToBottom = false;

    // 读取线程
    std::atomic<bool>       stopRead{false};
    std::thread             readThread;

    // 输入框
    char                    inputBuf[1024] = {};
};

static AppState g_app;

// ============================================================
// 日志工具
// ============================================================
static std::string GetTimestamp() {
    time_t t = time(nullptr);
    struct tm tm_info;
    localtime_s(&tm_info, &t);
    char buf[16];
    strftime(buf, sizeof(buf), "%H:%M:%S", &tm_info);
    return buf;
}

static void AddLog(const std::string& msg,
                   ImVec4 color = ImVec4(0.9f, 0.9f, 0.9f, 1.0f)) {
    std::lock_guard<std::mutex> lock(g_app.logMutex);
    g_app.logs.push_back({ GetTimestamp(), msg, color });
    g_app.scrollToBottom = true;
}

// ============================================================
// 十六进制字符串 -> 字节数组
// ============================================================
static bool HexStrToBytes(const char* str, std::vector<uint8_t>& out, std::string& errMsg) {
    out.clear();
    std::string s = str;
    // 删除空格和逗号
    std::string clean;
    for (char c : s) {
        if (c != ' ' && c != ',') clean += c;
    }
    if (clean.size() % 2 != 0) {
        errMsg = "十六进制字符串长度必须为偶数";
        return false;
    }
    for (size_t i = 0; i < clean.size(); i += 2) {
        char hex[3] = { clean[i], clean[i+1], '\0' };
        char* end = nullptr;
        long val = strtol(hex, &end, 16);
        if (*end != '\0') {
            errMsg = std::string("无效的十六进制字符: ") + hex;
            return false;
        }
        out.push_back((uint8_t)val);
    }
    return true;
}

// ============================================================
// 字节数组 -> 十六进制字符串（带空格）
// ============================================================
static std::string BytesToHexStr(const uint8_t* data, size_t len) {
    std::ostringstream oss;
    for (size_t i = 0; i < len; ++i) {
        if (i > 0) oss << ' ';
        oss << std::uppercase << std::hex << std::setw(2) << std::setfill('0') << (int)data[i];
    }
    return oss.str();
}

// ============================================================
// 发送数据
// ============================================================
static void SendHexData(const char* hexStr) {
    if (!g_app.connected) {
        AddLog("未连接设备", ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
        return;
    }
    if (!hexStr || hexStr[0] == '\0') return;

    std::vector<uint8_t> data;
    std::string errMsg;
    if (!HexStrToBytes(hexStr, data, errMsg)) {
        AddLog("解析失败: " + errMsg, ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
        return;
    }

    // 补全到 64 字节
    if (data.size() < 64)
        data.resize(64, 0x00);
    else if (data.size() > 64)
        data.resize(64);

    if (!g_app.hidMgr.Write(data.data(), data.size(), errMsg)) {
        AddLog("发送失败: " + errMsg, ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
        return;
    }

    std::string hexOut = BytesToHexStr(data.data(), data.size());
    AddLog("发送 (64B): " + hexOut, ImVec4(0.4f, 0.9f, 0.4f, 1.0f));
}

// ============================================================
// 读取线程
// ============================================================
static void ReadLoop() {
    uint8_t buf[64] = {};
    while (!g_app.stopRead.load()) {
        int n = g_app.hidMgr.Read(buf, 64);
        if (n < 0) {
            // 设备断开（拔出或其他错误）
            // 只有在非主动停止时才打印日志，避免与 ToggleConnection 断开时重复
            if (!g_app.stopRead.load()) {
                AddLog("设备已断开（物理拔出）", ImVec4(1.0f, 0.6f, 0.2f, 1.0f));
                g_app.connected = false;
                g_app.stopRead = true;
            }
            break;
        } else if (n > 0) {
            std::string hexStr = BytesToHexStr(buf, (size_t)n);
            AddLog("接收 (" + std::to_string(n) + "B): " + hexStr,
                   ImVec4(0.4f, 0.8f, 1.0f, 1.0f));
        }
        // n == 0 表示此次没有数据，继续等待
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

// ============================================================
// 刷新设备列表
// ============================================================
static void RefreshDevices() {
    g_app.devices = g_app.hidMgr.ListDevices();
    if (g_app.selectedDevice >= (int)g_app.devices.size())
        g_app.selectedDevice = 0;
    AddLog("检测到 " + std::to_string(g_app.devices.size()) + " 个设备");
}

// ============================================================
// 连接 / 断开
// ============================================================
static void ToggleConnection() {
    if (g_app.connected) {
        // 主动断开
        g_app.stopRead = true;
        g_app.hidMgr.Close(); // 先关闭句柄，让 Read 中的 IO 操作立即失败/返回
        if (g_app.readThread.joinable())
            g_app.readThread.join();
        g_app.connected = false;
        AddLog("设备已断开", ImVec4(1.0f, 0.6f, 0.2f, 1.0f));
    } else {
        // 连接前：确保上次的线程已经完全退出（处理物理拔出后未 join 的情况）
        g_app.stopRead = true;
        if (g_app.readThread.joinable())
            g_app.readThread.join();

        if (g_app.devices.empty() || g_app.selectedDevice < 0 ||
            g_app.selectedDevice >= (int)g_app.devices.size()) {
            AddLog("未选择设备", ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
            return;
        }
        const HIDDeviceInfo& dev = g_app.devices[g_app.selectedDevice];
        std::string errMsg;
        if (!g_app.hidMgr.OpenDevice(dev.path, errMsg)) {
            AddLog("连接失败: " + errMsg, ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
            return;
        }
        g_app.connected = true;
        // 启动读取线程
        std::string productUtf8;
        {
            int sz = WideCharToMultiByte(CP_UTF8, 0, dev.product.c_str(), -1, nullptr, 0, nullptr, nullptr);
            productUtf8.resize(sz - 1);
            WideCharToMultiByte(CP_UTF8, 0, dev.product.c_str(), -1, &productUtf8[0], sz, nullptr, nullptr);
        }
        AddLog("已连接到: " + productUtf8, ImVec4(0.4f, 1.0f, 0.4f, 1.0f));
        g_app.stopRead = false;
        g_app.readThread = std::thread(ReadLoop);
    }
}

// ============================================================
// 渲染 ImGui UI
// ============================================================
static void RenderUI() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);

    ImGuiWindowFlags winFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoBringToFrontOnFocus;

    ImGui::Begin("##FidoTool", nullptr, winFlags);

    // ========= 标题栏 =========
    ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "HID 通信工具 (Fido 验证使用)");
    ImGui::Separator();

    // ========= 第一行：设备选择 + 刷新 =========
    {
        float btnW = 90.0f;
        float comboW = ImGui::GetContentRegionAvail().x - btnW - 10.0f;

        ImGui::SetNextItemWidth(comboW);

        // 构建 Combo 列表
        const char* previewStr = (g_app.devices.empty()) ? "< 未检测到设备 >"
                                                         : g_app.devices[g_app.selectedDevice].display.c_str();
        if (ImGui::BeginCombo("##devices", previewStr)) {
            for (int i = 0; i < (int)g_app.devices.size(); ++i) {
                bool sel = (i == g_app.selectedDevice);
                if (ImGui::Selectable(g_app.devices[i].display.c_str(), sel))
                    g_app.selectedDevice = i;
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }

        ImGui::SameLine();
        if (ImGui::Button("刷新设备", ImVec2(btnW, 0)))
            RefreshDevices();
    }

    // ========= 第二行：连接 + 自定义命令 + 清除日志 =========
    {
        float btnW = 80.0f;
        float spacing = ImGui::GetStyle().ItemSpacing.x;

        // 连接/断开按钮
        if (g_app.connected) {
            ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(0.7f, 0.2f, 0.2f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.9f, 0.3f, 0.3f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive,  ImVec4(0.8f, 0.1f, 0.1f, 1.0f));
            if (ImGui::Button("断开", ImVec2(btnW, 0))) ToggleConnection();
            ImGui::PopStyleColor(3);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(0.2f, 0.5f, 0.2f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.3f, 0.7f, 0.3f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive,  ImVec4(0.1f, 0.6f, 0.1f, 1.0f));
            if (ImGui::Button("连接", ImVec2(btnW, 0))) ToggleConnection();
            ImGui::PopStyleColor(3);
        }

        // 自定义命令按钮
        for (int i = 0; i < CUSTOM_CMD_COUNT; ++i) {
            ImGui::SameLine();
            bool dis = !g_app.connected;
            if (dis) ImGui::BeginDisabled();
            if (ImGui::Button(CUSTOM_CMDS[i].name, ImVec2(btnW, 0)))
                SendHexData(CUSTOM_CMDS[i].hexData);
            if (dis) ImGui::EndDisabled();
        }

        // 清除日志
        ImGui::SameLine();
        if (ImGui::Button("清除日志", ImVec2(btnW + 20.0f, 0))) {
            std::lock_guard<std::mutex> lock(g_app.logMutex);
            g_app.logs.clear();
        }
    }

    // ========= 第三行：输入框 + 发送 =========
    {
        float btnW = 90.0f;
        float inputW = ImGui::GetContentRegionAvail().x - btnW - 10.0f;

        ImGui::SetNextItemWidth(inputW);
        bool enterPressed = ImGui::InputText("##input", g_app.inputBuf, sizeof(g_app.inputBuf),
                                              ImGuiInputTextFlags_EnterReturnsTrue);

        ImGui::SameLine();
        bool dis = !g_app.connected;
        if (dis) ImGui::BeginDisabled();
        if (ImGui::Button("发送", ImVec2(btnW, 0)) || enterPressed)
            SendHexData(g_app.inputBuf);
        if (dis) ImGui::EndDisabled();
    }

    ImGui::Separator();

    // ========= 日志区域 =========
    {
        ImVec2 logSize = ImGui::GetContentRegionAvail();
        // 留一点底部 padding
        logSize.y -= 4.0f;

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.1f, 0.1f, 0.12f, 1.0f));
        if (ImGui::BeginChild("##log", logSize, false,
                               ImGuiWindowFlags_HorizontalScrollbar)) {
            ImGui::PushFont(nullptr); // 使用当前字体（等宽更好但不强制）

            std::lock_guard<std::mutex> lock(g_app.logMutex);
            for (const auto& entry : g_app.logs) {
                ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "[%s]", entry.timestamp.c_str());
                ImGui::SameLine();
                ImGui::TextColored(entry.color, "%s", entry.message.c_str());
            }

            if (g_app.scrollToBottom) {
                ImGui::SetScrollHereY(1.0f);
                g_app.scrollToBottom = false;
            }

            ImGui::PopFont();
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    ImGui::End();
}

// ============================================================
// 字体加载（支持中文）
// ============================================================
static void LoadFonts(ImGuiIO& io, float scale) {
    // 尝试加载 Windows 自带中文字体
    const char* fontPaths[] = {
        "C:\\Windows\\Fonts\\msyh.ttc",     // 微软雅黑
        "C:\\Windows\\Fonts\\simhei.ttf",   // 黑体
        "C:\\Windows\\Fonts\\simsun.ttc",   // 宋体
        nullptr
    };

    float fontSize = 16.0f * scale;
    ImFont* loadedFont = nullptr;

    static ImVector<ImWchar> ranges;
    ImFontGlyphRangesBuilder builder;
    builder.AddRanges(io.Fonts->GetGlyphRangesDefault());
    builder.AddRanges(io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    builder.BuildRanges(&ranges);

    for (int i = 0; fontPaths[i]; ++i) {
        if (GetFileAttributesA(fontPaths[i]) != INVALID_FILE_ATTRIBUTES) {
            ImFontConfig config;
            config.MergeMode = false;
            config.PixelSnapH = true;
            loadedFont = io.Fonts->AddFontFromFileTTF(
                fontPaths[i], fontSize, &config, ranges.Data);
            if (loadedFont) break;
        }
    }

    if (!loadedFont) {
        // 降级：使用内置字体
        io.Fonts->AddFontDefault();
    }
}

// ============================================================
// WinMain 入口
// ============================================================
int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int) {
    // DPI 感知
    ImGui_ImplWin32_EnableDpiAwareness();
    float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(
        ::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));

    // 创建窗口
    WNDCLASSEXW wc = {
        sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L,
        GetModuleHandle(nullptr), nullptr, nullptr, nullptr, nullptr,
        L"FidoTool", nullptr
    };
    ::RegisterClassExW(&wc);

    int winW = (int)(700 * scale);
    int winH = (int)(500 * scale);
    HWND hwnd = ::CreateWindowW(wc.lpszClassName,
                                 L"HID 通信工具 (Fido 验证使用)",
                                 WS_OVERLAPPEDWINDOW,
                                 CW_USEDEFAULT, CW_USEDEFAULT,
                                 winW, winH,
                                 nullptr, nullptr, wc.hInstance, nullptr);

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    ::ShowWindow(hwnd, SW_SHOWDEFAULT);
    ::UpdateWindow(hwnd);

    // ImGui 初始化
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO(); (void)io;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui::StyleColorsDark();

    // 样式微调
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
    style.WindowRounding  = 4.0f;
    style.ChildRounding   = 4.0f;
    style.FrameRounding   = 3.0f;
    style.GrabRounding    = 3.0f;
    style.ItemSpacing     = ImVec2(8, 6);
    style.FramePadding    = ImVec2(8, 4);

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    // 加载字体
    LoadFonts(io, scale);

    // 初始化：刷新设备列表
    RefreshDevices();

    ImVec4 clearColor = ImVec4(0.12f, 0.12f, 0.15f, 1.00f);

    // 主循环
    bool done = false;
    while (!done) {
        MSG msg;
        while (::PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            ::TranslateMessage(&msg);
            ::DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        if (g_SwapChainOccluded && g_pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
            ::Sleep(10);
            continue;
        }
        g_SwapChainOccluded = false;

        if (g_ResizeWidth != 0 && g_ResizeHeight != 0) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_ResizeWidth, g_ResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_ResizeWidth = g_ResizeHeight = 0;
            CreateRenderTarget();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        RenderUI();

        ImGui::Render();
        const float cc[4] = {
            clearColor.x * clearColor.w, clearColor.y * clearColor.w,
            clearColor.z * clearColor.w, clearColor.w
        };
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, cc);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        HRESULT hr = g_pSwapChain->Present(1, 0);
        g_SwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);
    }

    // 清理读取线程
    g_app.stopRead = true;
    if (g_app.readThread.joinable())
        g_app.readThread.join();
    g_app.hidMgr.Close();

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(wc.lpszClassName, wc.hInstance);

    return 0;
}

// ============================================================
// D3D11 辅助函数
// ============================================================
bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT flags = 0;
    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT res = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 2,
        D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res == DXGI_ERROR_UNSUPPORTED)
        res = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, 2,
            D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res != S_OK) return false;

    CreateRenderTarget();
    return true;
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain)        { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice)        { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

void CreateRenderTarget() {
    ID3D11Texture2D* pBackBuffer;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
    g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
    pBackBuffer->Release();
}

void CleanupRenderTarget() {
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
}

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;
    switch (msg) {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) return 0;
        g_ResizeWidth  = (UINT)LOWORD(lParam);
        g_ResizeHeight = (UINT)HIWORD(lParam);
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
        break;
    case WM_DESTROY:
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hWnd, msg, wParam, lParam);
}
