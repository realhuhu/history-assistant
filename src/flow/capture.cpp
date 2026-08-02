#include "capture.h"

#include "window.h"

#include <QFile>

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

namespace flow {

CaptureResult captureWindow(HWND hwnd) {
    CaptureResult result;
    if (!isValidWindow(hwnd)) {
        result.error = "HWND无效";
        return result;
    }

    const WindowInfo info = inspectWindow(hwnd);
    if (info.minimized) {
        result.error = "窗口已最小化";
        return result;
    }

    const int width = info.windowRect.right - info.windowRect.left;
    const int height = info.windowRect.bottom - info.windowRect.top;
    if (width <= 0 || height <= 0) {
        result.error = "窗口尺寸无效";
        return result;
    }

    HDC windowDc = GetWindowDC(hwnd);
    if (!windowDc) {
        result.error = "GetWindowDC失败";
        return result;
    }

    HDC memoryDc = CreateCompatibleDC(windowDc);
    HBITMAP bitmap = memoryDc ? CreateCompatibleBitmap(windowDc, width, height) : nullptr;
    HGDIOBJ oldObject = bitmap ? SelectObject(memoryDc, bitmap) : nullptr;
    if (!memoryDc || !bitmap || !oldObject) {
        if (oldObject) SelectObject(memoryDc, oldObject);
        if (bitmap) DeleteObject(bitmap);
        if (memoryDc) DeleteDC(memoryDc);
        ReleaseDC(hwnd, windowDc);
        result.error = "创建截图位图失败";
        return result;
    }

    const BOOL printed = PrintWindow(hwnd, memoryDc, 3);
    cv::Mat bgra(height, width, CV_8UC4);
    BITMAPINFO bitmapInfo{};
    bitmapInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmapInfo.bmiHeader.biWidth = width;
    bitmapInfo.bmiHeader.biHeight = -height;
    bitmapInfo.bmiHeader.biPlanes = 1;
    bitmapInfo.bmiHeader.biBitCount = 32;
    bitmapInfo.bmiHeader.biCompression = BI_RGB;
    const int copiedLines = printed
                            ? GetDIBits(memoryDc, bitmap, 0, static_cast<UINT>(height), bgra.data, &bitmapInfo, DIB_RGB_COLORS)
                            : 0;

    SelectObject(memoryDc, oldObject);
    DeleteObject(bitmap);
    DeleteDC(memoryDc);
    ReleaseDC(hwnd, windowDc);

    if (!printed || copiedLines != height) {
        result.error = "PrintWindow或GetDIBits失败";
        return result;
    }

    cv::cvtColor(bgra, result.image, cv::COLOR_BGRA2BGR);
    if (result.image.empty() || cv::countNonZero(result.image.reshape(1)) == 0) {
        result.image.release();
        result.error = "截图为空或全黑";
        return result;
    }

    result.ok = true;
    return result;
}

bool writePng(const QString &path, const cv::Mat &image, QString *error) {
    if (image.empty()) {
        if (error) *error = "图片为空";
        return false;
    }

    std::vector<uchar> bytes;
    if (!cv::imencode(".png", image, bytes)) {
        if (error) *error = "PNG编码失败";
        return false;
    }

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = "无法写入文件：" + path;
        return false;
    }
    const qint64 expected = static_cast<qint64>(bytes.size());
    const qint64 written = file.write(reinterpret_cast<const char *>(bytes.data()), expected);
    if (written != expected) {
        if (error) *error = "PNG写入不完整";
        return false;
    }
    return true;
}

} // namespace flow
