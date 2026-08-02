#include "window.h"

#include <QFileInfo>

#include <algorithm>

namespace flow {
namespace {

QString readWindowText(HWND hwnd) {
    const int length = GetWindowTextLengthW(hwnd);
    std::wstring text(static_cast<size_t>(std::max(0, length)) + 1, L'\0');
    const int copied = GetWindowTextW(hwnd, text.data(), static_cast<int>(text.size()));
    text.resize(static_cast<size_t>(std::max(0, copied)));
    return QString::fromStdWString(text);
}

QString readClassName(HWND hwnd) {
    std::wstring value(512, L'\0');
    const int copied = GetClassNameW(hwnd, value.data(), static_cast<int>(value.size()));
    value.resize(static_cast<size_t>(std::max(0, copied)));
    return QString::fromStdWString(value);
}

QString readProcessName(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return {};

    std::wstring path(32768, L'\0');
    DWORD size = static_cast<DWORD>(path.size());
    QString result;
    if (QueryFullProcessImageNameW(process, 0, path.data(), &size)) {
        path.resize(size);
        result = QFileInfo(QString::fromStdWString(path)).completeBaseName();
    }
    CloseHandle(process);
    return result;
}

bool processMatches(const QString &actual, const QString &expected) {
    if (expected.isEmpty()) return true;
    QString normalized = expected;
    if (normalized.endsWith(".exe", Qt::CaseInsensitive)) normalized.chop(4);
    return actual.compare(normalized, Qt::CaseInsensitive) == 0;
}

bool titleMatches(const QString &actual, const QString &expected, bool exact) {
    if (expected.isEmpty()) return true;
    return exact
           ? actual.compare(expected, Qt::CaseInsensitive) == 0
           : actual.contains(expected, Qt::CaseInsensitive);
}

BOOL CALLBACK collectTopLevel(HWND hwnd, LPARAM value) {
    auto *windows = reinterpret_cast<QVector<HWND> *>(value);
    windows->append(hwnd);
    return TRUE;
}

BOOL CALLBACK collectDescendants(HWND hwnd, LPARAM value) {
    auto *windows = reinterpret_cast<QVector<HWND> *>(value);
    windows->append(hwnd);
    return TRUE;
}

HHOOK pickHook = nullptr;
HWND pickedWindow = nullptr;
POINT pickedPoint{};

LRESULT CALLBACK mouseHookProc(int code, WPARAM message, LPARAM value) {
    if (code >= 0 && message == WM_LBUTTONDOWN) {
        const auto *mouse = reinterpret_cast<MSLLHOOKSTRUCT *>(value);
        pickedPoint = mouse->pt;
        pickedWindow = WindowFromPoint(mouse->pt);
        PostQuitMessage(0);
        return 1;
    }
    return CallNextHookEx(pickHook, code, message, value);
}

} // namespace

QString hwndToString(HWND hwnd) {
    if (!hwnd) return "0x0";
    return "0x" + QString::number(reinterpret_cast<quintptr>(hwnd), 16).toUpper();
}

bool parseHwnd(const QString &text, HWND *hwnd) {
    if (!hwnd) return false;
    bool ok = false;
    const qulonglong value = text.trimmed().toULongLong(&ok, 0);
    if (!ok || value == 0) return false;
    *hwnd = reinterpret_cast<HWND>(static_cast<quintptr>(value));
    return true;
}

bool isValidWindow(HWND hwnd) {
    return hwnd && IsWindow(hwnd);
}

WindowInfo inspectWindow(HWND hwnd) {
    WindowInfo result;
    if (!isValidWindow(hwnd)) return result;

    result.hwnd = hwnd;
    result.parent = GetParent(hwnd);
    result.root = GetAncestor(hwnd, GA_ROOT);
    GetWindowThreadProcessId(hwnd, &result.pid);
    result.processName = readProcessName(result.pid);
    result.title = readWindowText(hwnd);
    result.className = readClassName(hwnd);
    GetWindowRect(hwnd, &result.windowRect);
    GetClientRect(hwnd, &result.clientRect);
    result.visible = IsWindowVisible(hwnd);
    result.minimized = IsIconic(result.root ? result.root : hwnd);

    using GetDpiForWindowFn = UINT(WINAPI *)(HWND);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    const auto getDpi = reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(user32, "GetDpiForWindow"));
    result.dpi = getDpi ? getDpi(hwnd) : 96;
    return result;
}

QVector<WindowInfo> enumerateTopLevelWindows(const WindowFilter &filter) {
    QVector<HWND> handles;
    EnumWindows(collectTopLevel, reinterpret_cast<LPARAM>(&handles));

    QVector<WindowInfo> result;
    result.reserve(handles.size());
    for (HWND hwnd: handles) {
        WindowInfo info = inspectWindow(hwnd);
        if (!info.hwnd) continue;
        if (!filter.includeInvisible && !info.visible) continue;
        if (!processMatches(info.processName, filter.processName)) continue;
        if (!titleMatches(info.title, filter.title, filter.exactTitle)) continue;
        result.append(info);
    }
    return result;
}

QVector<WindowInfo> enumerateDescendantWindows(HWND root) {
    QVector<WindowInfo> result;
    if (!isValidWindow(root)) return result;

    QVector<HWND> handles;
    EnumChildWindows(root, collectDescendants, reinterpret_cast<LPARAM>(&handles));
    result.reserve(handles.size());
    for (HWND hwnd: handles) result.append(inspectWindow(hwnd));
    return result;
}

QVector<WindowInfo> findDescendantsByClass(HWND root, const QString &className) {
    QVector<WindowInfo> result;
    for (const WindowInfo &info: enumerateDescendantWindows(root)) {
        if (info.className.compare(className, Qt::CaseInsensitive) == 0) result.append(info);
    }
    return result;
}

HWND pickWindowByMouseClick(POINT *screenPoint) {
    pickedWindow = nullptr;
    pickedPoint = {};
    pickHook = SetWindowsHookExW(WH_MOUSE_LL, mouseHookProc, GetModuleHandleW(nullptr), 0);
    if (!pickHook) return nullptr;

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
        if (pickedWindow) break;
    }

    UnhookWindowsHookEx(pickHook);
    pickHook = nullptr;
    if (screenPoint) *screenPoint = pickedPoint;
    return pickedWindow;
}

} // namespace flow
