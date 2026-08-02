#include "ocr.h"

#include <OcrLite.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <fcntl.h>
#include <io.h>
#include <numeric>

namespace flow {
namespace {

class StdoutSilencer {
public:
    StdoutSilencer() {
        fflush(stdout);
        saved_ = _dup(_fileno(stdout));
        null_ = _open("NUL", _O_WRONLY);
        if (saved_ >= 0 && null_ >= 0) _dup2(null_, _fileno(stdout));
    }

    ~StdoutSilencer() {
        fflush(stdout);
        if (saved_ >= 0) {
            _dup2(saved_, _fileno(stdout));
            _close(saved_);
        }
        if (null_ >= 0) _close(null_);
    }

private:
    int saved_ = -1;
    int null_ = -1;
};

std::string nativePath(const QString &path) {
    return QDir::toNativeSeparators(path).toLocal8Bit().toStdString();
}

float textConfidence(const TextBlock &block) {
    if (block.charScores.empty()) return block.boxScore;
    const double total = std::accumulate(block.charScores.begin(), block.charScores.end(), 0.0);
    return static_cast<float>(total / block.charScores.size());
}

} // namespace

OcrEngine::OcrEngine(QString modelsDirectory) : modelsDirectory_(std::move(modelsDirectory)) {}

OcrEngine::~OcrEngine() = default;

bool OcrEngine::initialize(QString *error) {
    if (initialized_) return true;

    const QDir models(modelsDirectory_);
    const QString det = models.filePath("det.onnx");
    const QString cls = models.filePath("cls.onnx");
    const QString rec = models.filePath("rec.onnx");
    const QString keys = models.filePath("keys.txt");
    for (const QString &path: {det, cls, rec, keys}) {
        if (!QFileInfo::exists(path)) {
            if (error) *error = "OCR模型不存在：" + path;
            return false;
        }
    }

    engine_ = std::make_unique<OcrLite>();
    bool loaded = false;
    {
        StdoutSilencer silence;
        loaded = engine_->initModels(nativePath(det), nativePath(cls), nativePath(rec), nativePath(keys));
        if (loaded) engine_->setNumThread(1);
    }
    if (!loaded) {
        engine_.reset();
        if (error) *error = "OCR模型初始化失败";
        return false;
    }

    initialized_ = true;
    return true;
}

OcrRunResult OcrEngine::recognize(const cv::Mat &image) {
    OcrRunResult output;
    if (image.empty()) {
        output.error = "OCR输入图片为空";
        return output;
    }
    if (!initialize(&output.error)) return output;

    QElapsedTimer timer;
    timer.start();
    OcrResult raw;
    {
        StdoutSilencer silence;
        raw = engine_->detect(image, 50, 1024, 0.5f, 0.3f, 1.6f, true, true);
    }
    output.elapsedMs = timer.elapsed();
    output.boxedImage = image.clone();

    int index = 0;
    for (const TextBlock &block: raw.textBlocks) {
        if (block.boxPoint.empty()) continue;
        int minX = image.cols - 1;
        int minY = image.rows - 1;
        int maxX = 0;
        int maxY = 0;
        std::vector<cv::Point> polygon;
        polygon.reserve(block.boxPoint.size());
        for (const cv::Point &point: block.boxPoint) {
            const int x = std::clamp(point.x, 0, image.cols - 1);
            const int y = std::clamp(point.y, 0, image.rows - 1);
            minX = std::min(minX, x);
            minY = std::min(minY, y);
            maxX = std::max(maxX, x);
            maxY = std::max(maxY, y);
            polygon.emplace_back(x, y);
        }

        OcrToken token;
        token.text = QString::fromUtf8(block.text.data(), static_cast<int>(block.text.size()));
        token.box = QRect(QPoint(minX, minY), QPoint(maxX, maxY));
        token.center = token.box.center();
        token.confidence = textConfidence(block);
        token.boxConfidence = block.boxScore;
        output.tokens.append(token);

        if (polygon.size() >= 2) {
            const cv::Point *points = polygon.data();
            const int count = static_cast<int>(polygon.size());
            cv::polylines(output.boxedImage, &points, &count, 1, true, cv::Scalar(0, 0, 255), 1, cv::LINE_AA);
            cv::putText(output.boxedImage, std::to_string(index), cv::Point(minX, std::max(10, minY - 2)),
                        cv::FONT_HERSHEY_SIMPLEX, 0.35, cv::Scalar(255, 0, 0), 1, cv::LINE_AA);
        }
        ++index;
    }

    output.ok = true;
    return output;
}

} // namespace flow
