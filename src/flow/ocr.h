#ifndef HISTORY_FLOW_OCR_H
#define HISTORY_FLOW_OCR_H

#include <QPoint>
#include <QRect>
#include <QString>
#include <QVector>

#include <opencv2/core.hpp>

#include <memory>

class OcrLite;

namespace flow {

struct OcrToken {
    QString text;
    QRect box;
    QPoint center;
    float confidence = 0;
    float boxConfidence = 0;
};

struct OcrRunResult {
    bool ok = false;
    QVector<OcrToken> tokens;
    cv::Mat boxedImage;
    double elapsedMs = 0;
    QString error;
};

class OcrEngine {
public:
    explicit OcrEngine(QString modelsDirectory);
    ~OcrEngine();

    bool initialize(QString *error = nullptr);
    OcrRunResult recognize(const cv::Mat &image);

private:
    QString modelsDirectory_;
    std::unique_ptr<OcrLite> engine_;
    bool initialized_ = false;
};

} // namespace flow

#endif // HISTORY_FLOW_OCR_H
