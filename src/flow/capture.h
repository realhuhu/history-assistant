#ifndef HISTORY_FLOW_CAPTURE_H
#define HISTORY_FLOW_CAPTURE_H

#include <windows.h>

#include <QString>
#include <opencv2/core.hpp>

namespace flow {

struct CaptureResult {
    bool ok = false;
    cv::Mat image;
    QString error;
};

CaptureResult captureWindow(HWND hwnd);
bool writePng(const QString &path, const cv::Mat &image, QString *error = nullptr);

} // namespace flow

#endif // HISTORY_FLOW_CAPTURE_H
