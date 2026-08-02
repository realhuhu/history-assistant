#include "input.h"

#include "capture.h"
#include "window.h"

#include <algorithm>
#include <chrono>
#include <thread>

namespace flow {
namespace {

bool validatePoint(HWND hwnd, const QPoint &point, QString *error) {
    if (!isValidWindow(hwnd)) {
        if (error) *error = "HWND无效";
        return false;
    }
    RECT rect{};
    if (!GetClientRect(hwnd, &rect)) {
        if (error) *error = "GetClientRect失败";
        return false;
    }
    if (point.x() < rect.left || point.y() < rect.top || point.x() >= rect.right || point.y() >= rect.bottom) {
        if (error) *error = QString("坐标超出客户区：(%1,%2)，客户区%3x%4")
                .arg(point.x()).arg(point.y()).arg(rect.right - rect.left).arg(rect.bottom - rect.top);
        return false;
    }
    return true;
}

LPARAM clientLParam(const QPoint &point) {
    return MAKELPARAM(static_cast<SHORT>(point.x()), static_cast<SHORT>(point.y()));
}

bool post(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, QString *error) {
    if (PostMessageW(hwnd, message, wParam, lParam)) return true;
    if (error) *error = QString("PostMessage失败，Win32错误=%1").arg(GetLastError());
    return false;
}

bool send(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, QString *error) {
    DWORD_PTR ignored = 0;
    if (SendMessageTimeoutW(hwnd, message, wParam, lParam,
                            SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &ignored)) {
        return true;
    }
    if (error) *error = QString("SendMessageTimeout失败，Win32错误=%1").arg(GetLastError());
    return false;
}

void restoreForegroundWindow(HWND original) {
    if (!original || !IsWindow(original)) return;
    const HWND currentForeground = GetForegroundWindow();
    if (currentForeground == original) return;
    const DWORD currentThread = GetCurrentThreadId();
    const DWORD foregroundThread = currentForeground
                                   ? GetWindowThreadProcessId(currentForeground, nullptr) : 0;
    const DWORD originalThread = GetWindowThreadProcessId(original, nullptr);
    const bool attachedForeground = foregroundThread && foregroundThread != currentThread &&
                                    AttachThreadInput(currentThread, foregroundThread, TRUE);
    const bool attachedOriginal = originalThread && originalThread != currentThread &&
                                  originalThread != foregroundThread &&
                                  AttachThreadInput(currentThread, originalThread, TRUE);
    SetForegroundWindow(original);
    if (attachedOriginal) AttachThreadInput(currentThread, originalThread, FALSE);
    if (attachedForeground) AttachThreadInput(currentThread, foregroundThread, FALSE);
}

void restoreForegroundIfTargetActivated(HWND original, HWND hwnd, int settleMs = 40) {
    const HWND targetRoot = GetAncestor(hwnd, GA_ROOT);
    if (!original || !IsWindow(original) || original == targetRoot || original == hwnd) return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, settleMs));
    do {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const HWND current = GetForegroundWindow();
        if (current == targetRoot || current == hwnd) {
            restoreForegroundWindow(original);
        } else if (current != original) {
            // A third window became foreground: this is user activity, not the
            // target's activation, so never override it.
            return;
        }
    } while (std::chrono::steady_clock::now() < deadline);
    if (GetForegroundWindow() == targetRoot || GetForegroundWindow() == hwnd) {
        restoreForegroundWindow(original);
    }
}

} // namespace

bool click(HWND hwnd, QPoint clientPoint, QString *error) {
    if (!validatePoint(hwnd, clientPoint, error)) return false;
    const HWND foreground = GetForegroundWindow();
    const LPARAM position = clientLParam(clientPoint);
    if (!post(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, position, error)) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    // Match the message sequence already proven against WeChat's Chromium child.
    // In particular, avoid a synthetic hover before the click: Chromium may use
    // that transition to activate its root window even though the button messages
    // themselves are posted directly to the render widget.
    const bool released = post(hwnd, WM_LBUTTONUP, MK_LBUTTON, position, error);
    // The installed WeChat Chromium build activates its root from inside the
    // render-widget mouse handler even for posted messages. Restore the exact
    // foreground window captured before the operation; no cursor or physical
    // input APIs are used.
    restoreForegroundIfTargetActivated(foreground, hwnd, 320);
    return released;
}

bool wheel(HWND hwnd, QPoint clientPoint, int delta, QString *error) {
    if (!validatePoint(hwnd, clientPoint, error)) return false;
    if (delta < SHRT_MIN || delta > SHRT_MAX) {
        if (error) *error = "滚轮delta超出16位有符号范围";
        return false;
    }

    POINT screenPoint{clientPoint.x(), clientPoint.y()};
    if (!ClientToScreen(hwnd, &screenPoint)) {
        if (error) *error = "ClientToScreen失败";
        return false;
    }

    const HWND foreground = GetForegroundWindow();
    if (!post(hwnd, WM_MOUSEMOVE, 0, clientLParam(clientPoint), error)) return false;
    const WPARAM wheelParam = MAKEWPARAM(0, static_cast<SHORT>(delta));
    const LPARAM screenParam = MAKELPARAM(static_cast<SHORT>(screenPoint.x), static_cast<SHORT>(screenPoint.y));
    const bool sent = post(hwnd, WM_MOUSEWHEEL, wheelParam, screenParam, error);
    restoreForegroundIfTargetActivated(foreground, hwnd);
    return sent;
}

bool drag(HWND hwnd, QPoint from, QPoint to, int steps, QString *error) {
    if (!validatePoint(hwnd, from, error) || !validatePoint(hwnd, to, error)) return false;
    steps = std::clamp(steps, 1, 200);
    const HWND foreground = GetForegroundWindow();

    const CaptureResult before = captureWindow(hwnd);

    // Deliver every drag segment synchronously. Chromium may coalesce queued
    // WM_MOUSEMOVE messages, which makes a posted segmented drag look like a
    // click and leaves a mini-program scroll-view stationary.
    if (!send(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, clientLParam(from), error)) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    for (int index = 1; index <= steps; ++index) {
        const double ratio = static_cast<double>(index) / steps;
        const QPoint current(
                qRound(from.x() + (to.x() - from.x()) * ratio),
                qRound(from.y() + (to.y() - from.y()) * ratio)
        );
        if (!send(hwnd, WM_MOUSEMOVE, MK_LBUTTON, clientLParam(current), error)) {
            send(hwnd, WM_LBUTTONUP, 0, clientLParam(current), nullptr);
            restoreForegroundIfTargetActivated(foreground, hwnd);
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    if (!send(hwnd, WM_LBUTTONUP, 0, clientLParam(to), error)) {
        restoreForegroundIfTargetActivated(foreground, hwnd);
        return false;
    }

    // Desktop WeChat versions differ: some Chromium builds translate a mouse
    // drag into a touch-style scroll-view gesture and some discard it. Detect
    // the latter without retaining state, then use an equivalent background
    // WM_MOUSEWHEEL gesture so the command remains a reliable scrolling
    // fallback on the installed runtime.
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    const CaptureResult after = captureWindow(hwnd);
    bool changed = true;
    if (before.ok && after.ok && before.image.size() == after.image.size() &&
        before.image.type() == after.image.type()) {
        cv::Mat difference;
        cv::absdiff(before.image, after.image, difference);
        changed = cv::countNonZero(difference.reshape(1)) > 32;
    }
    if (!changed && from.y() != to.y()) {
        const int delta = to.y() < from.y() ? -WHEEL_DELTA : WHEEL_DELTA;
        const bool scrolled = wheel(hwnd, QPoint((from.x() + to.x()) / 2, (from.y() + to.y()) / 2), delta, error);
        restoreForegroundIfTargetActivated(foreground, hwnd);
        return scrolled;
    }
    restoreForegroundIfTargetActivated(foreground, hwnd);
    return true;
}

bool closeWindow(HWND hwnd, const QString &expectedTitle, int timeoutMs, QString *error) {
    if (!isValidWindow(hwnd)) {
        if (error) *error = "HWND无效";
        return false;
    }
    const WindowInfo info = inspectWindow(hwnd);
    if (!expectedTitle.isEmpty() && info.title != expectedTitle) {
        if (error) *error = QString("标题校验失败：实际为“%1”").arg(info.title);
        return false;
    }
    if (!post(hwnd, WM_CLOSE, 0, 0, error)) return false;

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
    while (isValidWindow(hwnd) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    if (isValidWindow(hwnd)) {
        if (error) *error = "窗口在超时时间内未关闭";
        return false;
    }
    return true;
}

} // namespace flow
