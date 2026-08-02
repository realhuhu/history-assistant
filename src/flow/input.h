#ifndef HISTORY_FLOW_INPUT_H
#define HISTORY_FLOW_INPUT_H

#include <windows.h>

#include <QPoint>
#include <QString>

namespace flow {

bool click(HWND hwnd, QPoint clientPoint, QString *error = nullptr);
bool wheel(HWND hwnd, QPoint clientPoint, int delta, QString *error = nullptr);
bool drag(HWND hwnd, QPoint from, QPoint to, int steps, QString *error = nullptr);
bool closeWindow(HWND hwnd, const QString &expectedTitle, int timeoutMs, QString *error = nullptr);

} // namespace flow

#endif // HISTORY_FLOW_INPUT_H
