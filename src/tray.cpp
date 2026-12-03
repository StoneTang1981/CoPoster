#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>

#include <filesystem>
#include <string>

namespace {
constexpr UINT tray_event = WM_APP + 1;
constexpr int settings = 1;
constexpr int restart = 2;
constexpr int exit_tray = 3;
constexpr UINT_PTR health_timer = 1;
UINT taskbar_created;
std::filesystem::path launcher;
const wchar_t* health_text = L"CoPoster · 等待状态";

const wchar_t* check_health() {
    const auto session = WinHttpOpen(L"CoPoster", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
    if (!session) return L"CoPoster · 状态不可用";
    WinHttpSetTimeouts(session, 500, 500, 700, 700);
    const auto connection = WinHttpConnect(session, L"127.0.0.1", 18763, 0);
    const auto request = connection ? WinHttpOpenRequest(connection, L"GET", L"/health", nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0) : nullptr;
    std::string body;
    if (request && WinHttpSendRequest(request, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr)) {
        char buffer[256];
        DWORD count = 0;
        while (body.size() < 1024 && WinHttpReadData(request, buffer, sizeof(buffer), &count) && count) {
            body.append(buffer, count);
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    if (body.find("\"listener_ready\":true") != std::string::npos) return L"CoPoster · 飞书监听在线";
    if (body.find("\"running\":true") != std::string::npos) return L"CoPoster · 飞书监听未确认";
    if (body.find("\"running\":false") != std::string::npos) return L"CoPoster · 服务未运行";
    return L"CoPoster · 状态不可用";
}

bool open_launcher(bool restart_service) {
    wchar_t system_directory[MAX_PATH];
    const auto length = GetSystemDirectoryW(system_directory, ARRAYSIZE(system_directory));
    if (!length || length >= ARRAYSIZE(system_directory)) return false;
    const auto powershell = std::filesystem::path(system_directory) / L"WindowsPowerShell/v1.0/powershell.exe";
    auto arguments = L"\"" + powershell.wstring() + L"\" -NoProfile -NonInteractive -File \"" + launcher.wstring() +
        (restart_service ? L"\" -RestartService" : L"\"");
    STARTUPINFOW startup{sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(powershell.c_str(), arguments.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

void refresh_icon(HWND window, DWORD command) {
    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = window;
    icon.uID = 1;
    icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    icon.uCallbackMessage = tray_event;
    icon.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    lstrcpynW(icon.szTip, health_text, ARRAYSIZE(icon.szTip));
    Shell_NotifyIconW(command, &icon);
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == taskbar_created) {
        refresh_icon(window, NIM_ADD);
        return 0;
    }
    if (message == WM_TIMER && wparam == health_timer) {
        health_text = check_health();
        refresh_icon(window, NIM_MODIFY);
        return 0;
    }
    if (message == tray_event) {
        if (lparam == WM_LBUTTONDBLCLK) SendMessageW(window, WM_COMMAND, settings, 0);
        if (lparam == WM_RBUTTONUP || lparam == WM_CONTEXTMENU) {
            const auto menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, health_text);
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, settings, L"打开设置和状态");
            AppendMenuW(menu, MF_STRING, restart, L"重启常驻服务");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, exit_tray, L"退出托盘");
            POINT position{};
            GetCursorPos(&position);
            SetForegroundWindow(window);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON, position.x, position.y, 0, window, nullptr);
            DestroyMenu(menu);
            PostMessageW(window, WM_NULL, 0, 0);
        }
        return 0;
    }
    if (message == WM_COMMAND) {
        const auto action = LOWORD(wparam);
        if (action == exit_tray) DestroyWindow(window);
        if ((action == settings || action == restart) && !open_launcher(action == restart)) {
            MessageBoxW(window, L"无法启动 CoPoster 设置脚本。", L"CoPoster", MB_OK | MB_ICONERROR);
        }
        return 0;
    }
    if (message == WM_DESTROY) {
        KillTimer(window, health_timer);
        NOTIFYICONDATAW icon{};
        icon.cbSize = sizeof(icon);
        icon.hWnd = window;
        icon.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &icon);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    int count = 0;
    LPWSTR* args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (args && count == 2) launcher = args[1];
    if (args) LocalFree(args);
    if (launcher.empty() || !std::filesystem::is_regular_file(launcher)) return 1;
    const auto lock = CreateMutexW(nullptr, FALSE, L"Local\\CoPoster.Tray");
    if (!lock || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (lock) CloseHandle(lock);
        return 0;
    }
    taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW type{};
    type.lpfnWndProc = window_proc;
    type.hInstance = instance;
    type.lpszClassName = L"CoPosterTray";
    if (!RegisterClassW(&type)) { CloseHandle(lock); return 1; }
    const auto window = CreateWindowW(type.lpszClassName, L"CoPoster", WS_OVERLAPPED,
        0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    if (!window) { CloseHandle(lock); return 1; }
    refresh_icon(window, NIM_ADD);
    SetTimer(window, health_timer, 15000, nullptr);
    PostMessageW(window, WM_TIMER, health_timer, 0);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    CloseHandle(lock);
    return 0;
}
