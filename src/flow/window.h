#ifndef HISTORY_FLOW_WINDOW_H
#define HISTORY_FLOW_WINDOW_H

#include <windows.h>

#include <QString>
#include <QVector>

namespace flow {

struct WindowInfo {
    HWND hwnd = nullptr;
    HWND parent = nullptr;
    HWND root = nullptr;
    DWORD pid = 0;
    QString processName;
    QString title;
    QString className;
    RECT windowRect{};
    RECT clientRect{};
    UINT dpi = 96;
    bool visible = false;
    bool minimized = false;
};

struct WindowFilter {
    QString processName;
    QString title;
    bool exactTitle = false;
    bool includeInvisible = false;
};

QString hwndToString(HWND hwnd);
bool parseHwnd(const QString &text, HWND *hwnd);
bool isValidWindow(HWND hwnd);
WindowInfo inspectWindow(HWND hwnd);
QVector<WindowInfo> enumerateTopLevelWindows(const WindowFilter &filter = {});
QVector<WindowInfo> enumerateDescendantWindows(HWND root);
QVector<WindowInfo> findDescendantsByClass(HWND root, const QString &className);
HWND pickWindowByMouseClick(POINT *screenPoint = nullptr);

} // namespace flow

#endif // HISTORY_FLOW_WINDOW_H
