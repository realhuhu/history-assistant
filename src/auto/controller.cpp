#include "controller.h"

#include "flow/capture.h"
#include "flow/input.h"
#include "flow/window.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>

#include <opencv2/core.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <thread>

namespace history {
namespace {

void pauseMs(int milliseconds) {
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

QJsonObject pointJson(const QPoint &point) {
    return {{"x", point.x()}, {"y", point.y()}};
}

QJsonArray slotsJson(const QStringList &lineup) {
    QJsonArray result;
    for (const QString &entry: lineup) result.append(entry.isEmpty() ? QJsonValue::Null : QJsonValue(entry));
    return result;
}

bool imagesDiffer(const cv::Mat &left, const cv::Mat &right) {
    if (left.empty() || right.empty() || left.size() != right.size() || left.type() != right.type()) return true;
    cv::Mat difference;
    cv::absdiff(left, right, difference);
    return cv::countNonZero(difference.reshape(1)) > 32;
}

bool candidateImagesDiffer(const cv::Mat &left, const cv::Mat &right) {
    if (left.empty() || right.empty() || left.size() != right.size() || left.type() != right.type()) return true;
    const int top = std::clamp(qRound(415 * left.rows / 780.0), 0, left.rows - 1);
    const int bottom = std::clamp(qRound(718 * left.rows / 780.0), top + 1, left.rows);
    return imagesDiffer(left.rowRange(top, bottom), right.rowRange(top, bottom));
}

int editDistance(const QString &left, const QString &right) {
    QVector<int> previous(right.size() + 1);
    QVector<int> current(right.size() + 1);
    for (int column = 0; column <= right.size(); ++column) previous[column] = column;
    for (int row = 1; row <= left.size(); ++row) {
        current[0] = row;
        for (int column = 1; column <= right.size(); ++column) {
            const int substitution = previous[column - 1] + (left[row - 1] == right[column - 1] ? 0 : 1);
            current[column] = std::min({previous[column] + 1, current[column - 1] + 1, substitution});
        }
        previous.swap(current);
    }
    return previous[right.size()];
}

int containedEditDistance(const QString &ocrText, const QString &name) {
    if (ocrText.isEmpty() || name.isEmpty()) return std::max(ocrText.size(), name.size());
    if (ocrText.size() <= name.size()) return editDistance(ocrText, name);
    int best = editDistance(ocrText, name);
    for (int start = 0; start + name.size() <= ocrText.size(); ++start) {
        best = std::min(best, editDistance(ocrText.mid(start, name.size()), name));
    }
    return best;
}

} // namespace

Controller::Controller(const Strategy &strategy, AutomationOptions options)
    : strategy_(strategy), options_(std::move(options)), ocr_(options_.modelsDirectory),
      slots_(QStringList() << QString() << QString() << QString() << QString() << QString() << QString()) {}

bool Controller::discoverWindow(QString *error) {
    flow::WindowFilter filter;
    filter.processName = "WeChatAppEx";
    filter.title = "历史大乱斗";
    filter.exactTitle = true;
    const QVector<flow::WindowInfo> roots = flow::enumerateTopLevelWindows(filter);
    if (roots.size() == 1) {
        rootHwnd_ = roots.first().hwnd;
        const QVector<flow::WindowInfo> children = flow::findDescendantsByClass(
                roots.first().hwnd, "Chrome_RenderWidgetHostHWND");
        if (children.size() == 1) {
            targetHwnd_ = children.first().hwnd;
        }
    }

    // A rewarded-video overlay can replace the renderer with a full-size
    // native D3D child. Close it and wait for the renderer before manual pick.
    if (!targetHwnd_ && rootHwnd_) {
        bool recovered = false;
        if (!ensureAdvertisementClosed(&recovered, error)) return false;
    }

    if (!targetHwnd_ && options_.manualWindowFallback) {
        emitEvent("window_pick_required", {{"message", "请点击“历史大乱斗”小程序窗口"}});
        POINT point{};
        const HWND picked = flow::pickWindowByMouseClick(&point);
        if (picked) {
            const flow::WindowInfo leaf = flow::inspectWindow(picked);
            const HWND root = leaf.root ? leaf.root : picked;
            const flow::WindowInfo rootInfo = flow::inspectWindow(root);
            if (rootInfo.processName.compare("WeChatAppEx", Qt::CaseInsensitive) == 0 &&
                rootInfo.title == "历史大乱斗") {
                const QVector<flow::WindowInfo> children = flow::findDescendantsByClass(
                        root, "Chrome_RenderWidgetHostHWND");
                if (children.size() == 1) {
                    rootHwnd_ = root;
                    targetHwnd_ = children.first().hwnd;
                } else if (leaf.className == "Chrome_RenderWidgetHostHWND") {
                    rootHwnd_ = root;
                    targetHwnd_ = picked;
                }
            }
        }
    }

    if (!targetHwnd_) {
        if (error) {
            *error = roots.isEmpty() ? "未找到“历史大乱斗”窗口" :
                     "无法唯一确定 Chrome_RenderWidgetHostHWND 子窗口";
        }
        return false;
    }
    const flow::WindowInfo target = flow::inspectWindow(targetHwnd_);
    clientWidth_ = target.clientRect.right - target.clientRect.left;
    clientHeight_ = target.clientRect.bottom - target.clientRect.top;
    if (clientWidth_ <= 0 || clientHeight_ <= 0) {
        if (error) *error = "目标客户区尺寸无效";
        return false;
    }
    emitEvent("window_found", {
            {"rootHwnd", flow::hwndToString(rootHwnd_)},
            {"targetHwnd", flow::hwndToString(targetHwnd_)},
            {"width", clientWidth_}, {"height", clientHeight_},
            {"dpi", static_cast<int>(target.dpi)}
    });
    return true;
}

Controller::Snapshot Controller::scan() {
    Snapshot snapshot;
    bool advertisementRecovered = false;
    if (!ensureAdvertisementClosed(&advertisementRecovered, &snapshot.error)) return snapshot;
    if (!flow::isValidWindow(targetHwnd_)) {
        if (!reconnectRenderer(300000, &snapshot.error)) return snapshot;
    }
    flow::CaptureResult capture = flow::captureWindow(targetHwnd_);
    if (!capture.ok) {
        if (!reconnectRenderer(300000, &snapshot.error)) return snapshot;
        capture = flow::captureWindow(targetHwnd_);
        if (!capture.ok) {
            snapshot.error = capture.error;
            return snapshot;
        }
    }
    flow::OcrRunResult result = ocr_.recognize(capture.image);
    if (!result.ok) {
        snapshot.error = result.error;
        return snapshot;
    }
    snapshot.ok = true;
    snapshot.width = capture.image.cols;
    snapshot.height = capture.image.rows;
    snapshot.image = capture.image;
    snapshot.tokens = result.tokens;
    clientWidth_ = snapshot.width;
    clientHeight_ = snapshot.height;

    // The overlay can finish loading between the native-window precheck and
    // this capture. Stop normal click-until actions from using a stale game
    // frame and hand control back to the advertisement recovery path.
    if (isAdvertisementPage(snapshot)) {
        bool recoveredAfterCapture = false;
        if (!ensureAdvertisementClosed(&recoveredAfterCapture, &snapshot.error)) {
            snapshot.ok = false;
            return snapshot;
        }
        if (recoveredAfterCapture) return scan();
        snapshot.ok = false;
        snapshot.error = "广告页面仍在加载，等待识别关闭控件";
        return snapshot;
    }

    remember(snapshot);
    const bool recoveredAdvertisementForSnapshot =
            advertisementRecovered || advertisementRecoveryPending_;
    const bool returnedHomeAfterAdvertisement = recoveredAdvertisementForSnapshot && gamesStarted_ > 0 &&
            classify(snapshot) == PageKind::Home;
    const bool resetAfterAdvertisement = recoveredAdvertisementForSnapshot &&
            isMidgameStateReset(snapshot);
    // Consume the recovery marker on the first successfully recognized page.
    // A normal strategy restart can also produce an empty first-draw page, but
    // must never be classified as advertisement-induced state loss.
    advertisementRecoveryPending_ = false;
    if (resetAfterAdvertisement || returnedHomeAfterAdvertisement) {
        gameRestartRequired_ = true;
        advertisementEvidence_ = returnedHomeAfterAdvertisement ?
                "广告关闭后当前自动对局返回了首页" :
                "已选1至5人时页面回退到空阵容第1/6抽";
        snapshot.ok = false;
        snapshot.error = "广告关闭后当前对局状态失效，需要放弃本局并重开";
        emitEvent("advertisement_state_reset", {
                {"hwnd", flow::hwndToString(advertisementHwnd_)},
                {"evidence", advertisementEvidence_},
                {"message", snapshot.error}
        });
    }
    return snapshot;
}

bool Controller::reconnectRenderer(int timeoutMs, QString *error) {
    emitEvent("renderer_wait", {
            {"rootHwnd", flow::hwndToString(rootHwnd_)},
            {"targetHwnd", flow::hwndToString(targetHwnd_)},
            {"timeoutMs", timeoutMs}
    });
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(1, timeoutMs));
    QString lastError = "未发现 Chrome_RenderWidgetHostHWND";
    while (!stopRequested_ && std::chrono::steady_clock::now() < deadline) {
        flow::WindowFilter filter;
        filter.processName = "WeChatAppEx";
        filter.title = "历史大乱斗";
        filter.exactTitle = true;
        const QVector<flow::WindowInfo> roots = flow::enumerateTopLevelWindows(filter);
        if (roots.size() == 1) {
            const QVector<flow::WindowInfo> renderers = flow::findDescendantsByClass(
                    roots.first().hwnd, "Chrome_RenderWidgetHostHWND");
            if (renderers.size() == 1 && renderers.first().visible) {
                const flow::CaptureResult probe = flow::captureWindow(renderers.first().hwnd);
                if (probe.ok) {
                    rootHwnd_ = roots.first().hwnd;
                    targetHwnd_ = renderers.first().hwnd;
                    clientWidth_ = probe.image.cols;
                    clientHeight_ = probe.image.rows;
                    emitEvent("renderer_reconnected", {
                            {"rootHwnd", flow::hwndToString(rootHwnd_)},
                            {"targetHwnd", flow::hwndToString(targetHwnd_)},
                            {"width", clientWidth_},
                            {"height", clientHeight_}
                    });
                    return true;
                }
                lastError = probe.error;
            } else if (renderers.size() > 1) {
                lastError = "发现多个 Chrome_RenderWidgetHostHWND，暂不自动选择";
            }
        } else if (roots.isEmpty()) {
            lastError = "未找到“历史大乱斗”窗口";
        } else {
            lastError = "找到多个“历史大乱斗”窗口";
        }
        pauseMs(600);
    }
    if (error) {
        *error = stopRequested_ ? "收到停止请求" :
                 QString("等待渲染窗口恢复超时：%1").arg(lastError);
    }
    return false;
}

bool Controller::waitFor(const std::function<bool(const Snapshot &)> &predicate,
                         int timeoutMs, Snapshot *snapshot, QString *error) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    QString lastError;
    while (!stopRequested_ && std::chrono::steady_clock::now() < deadline) {
        Snapshot current = scan();
        if (gameRestartRequired_) {
            if (error) *error = current.error;
            return false;
        }
        if (advertisementDetected_) {
            if (error) *error = current.error.isEmpty() ?
                    "检测到广告页面，任务已安全退出" : current.error;
            return false;
        }
        if (current.ok) {
            if (predicate(current)) {
                if (snapshot) *snapshot = std::move(current);
                return true;
            }
        } else {
            lastError = current.error;
        }
        pauseMs(220);
    }
    if (error) {
        *error = stopRequested_ ? "收到停止请求" :
                 lastError.isEmpty() ? "等待页面状态变化超时" : lastError;
    }
    return false;
}

int Controller::untilAny(const QVector<UntilAnyCondition> &conditions,
                         int timeoutMs, Snapshot *snapshot, QString *error) {
    if (conditions.isEmpty()) {
        if (error) *error = "untilAny 没有可等待的条件";
        return -1;
    }

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(1, timeoutMs));
    Snapshot lastValid;
    QString lastError;
    while (!stopRequested_ && std::chrono::steady_clock::now() < deadline) {
        Snapshot current = scan();
        if (gameRestartRequired_) {
            if (snapshot && lastValid.ok) *snapshot = std::move(lastValid);
            if (error) *error = current.error;
            return -1;
        }
        if (advertisementDetected_) {
            if (snapshot && lastValid.ok) *snapshot = std::move(lastValid);
            if (error) *error = current.error.isEmpty() ?
                    "检测到广告页面，任务已安全退出" : current.error;
            return -1;
        }
        if (current.ok) {
            lastValid = current;
        } else {
            lastError = current.error;
        }

        // Conditions may inspect native windows and therefore must also run
        // when the mini-program capture itself temporarily fails.
        for (int index = 0; index < conditions.size(); ++index) {
            if (conditions[index].predicate && conditions[index].predicate(current)) {
                emitEvent("until_any_satisfied", {
                        {"condition", conditions[index].name},
                        {"index", index}
                });
                if (snapshot) {
                    if (current.ok) *snapshot = std::move(current);
                    else if (lastValid.ok) *snapshot = std::move(lastValid);
                }
                return index;
            }
        }
        pauseMs(180);
    }

    if (snapshot && lastValid.ok) *snapshot = std::move(lastValid);
    if (error) {
        if (stopRequested_) {
            *error = "收到停止请求";
        } else {
            QStringList names;
            for (const UntilAnyCondition &condition: conditions) names.append(condition.name);
            *error = "untilAny 等待超时（" + names.join(" / ") + "）";
            if (!lastError.isEmpty()) *error += "；最后错误：" + lastError;
        }
    }
    return -1;
}

Controller::PageKind Controller::classify(const Snapshot &snapshot) const {
    if (!snapshot.ok) return PageKind::Unknown;
    if (contains(snapshot, "再战一局") || contains(snapshot, "千秋万代")) return PageKind::Result;
    if (contains(snapshot, "选择治国方略")) return PageKind::Policy;
    if (contains(snapshot, "组建朝堂")) return PageKind::Game;
    if (contains(snapshot, "普通模式") && contains(snapshot, "历史大乱斗")) return PageKind::Home;
    return PageKind::Unknown;
}

bool Controller::isAdvertisementPage(const Snapshot &snapshot) const {
    if (!snapshot.ok) return false;

    // Normal pages can contain both “观看广告” and explanatory text about ads.
    // An advertisement must first have replaced every known game shell.
    const bool normalPage = classify(snapshot) != PageKind::Unknown ||
                            contains(snapshot, "请选择1位人才点击入朝") ||
                            contains(snapshot, "抽下一签") ||
                            contains(snapshot, "选择国策");
    if (normalPage) return false;
    return contains(snapshot, "广告") ||
           contains(snapshot, "已获得奖励") ||
           contains(snapshot, "跳过") ||
           contains(snapshot, "查看详情") ||
           contains(snapshot, "了解详情") ||
           contains(snapshot, "进入小游戏") ||
           contains(snapshot, "秒后可关闭");
}

HWND Controller::findNativeAdvertisement(QString *evidence, QPoint *closePoint) {
    if (evidence) evidence->clear();
    if (closePoint) *closePoint = QPoint(-1, -1);
    if (!flow::isValidWindow(rootHwnd_)) return nullptr;

    const flow::WindowInfo root = flow::inspectWindow(rootHwnd_);
    const flow::WindowInfo target = flow::inspectWindow(targetHwnd_);
    const int rootWidth = root.clientRect.right - root.clientRect.left;
    const int rootHeight = root.clientRect.bottom - root.clientRect.top;
    const bool rendererDetached = !target.hwnd || !target.visible || target.root != rootHwnd_;

    for (const flow::WindowInfo &window: flow::enumerateDescendantWindows(rootHwnd_)) {
        if (!window.visible || window.hwnd == targetHwnd_) continue;
        const int width = window.clientRect.right - window.clientRect.left;
        const int height = window.clientRect.bottom - window.clientRect.top;
        const bool coversClient = rootWidth > 0 && rootHeight > 0 &&
                width * 10 >= rootWidth * 8 && height * 10 >= rootHeight * 8;
        const QString className = normalized(window.className);
        const QString identity = normalized(window.title + window.className);
        const bool intermediateD3d = className == "intermediated3dwindow";
        const bool crossProcess = window.pid != 0 && root.pid != 0 && window.pid != root.pid;
        const bool explicitAd = identity.contains(normalized("广告")) ||
                                identity.contains("rewardedvideo") ||
                                identity.contains("rewardvideo");
        bool confirmedByOcr = false;
        QPoint recognizedClose(-1, -1);
        int tokenCount = 0;
        if (intermediateD3d && coversClient && crossProcess) {
            const flow::CaptureResult capture = flow::captureWindow(window.hwnd);
            if (capture.ok) {
                const flow::OcrRunResult ocrResult = ocr_.recognize(capture.image);
                Snapshot overlay;
                overlay.ok = ocrResult.ok;
                overlay.width = capture.image.cols;
                overlay.height = capture.image.rows;
                overlay.tokens = ocrResult.tokens;
                tokenCount = overlay.tokens.size();
                confirmedByOcr = isAdvertisementPage(overlay);
                if (confirmedByOcr) {
                    // Closing before the reward timer ends opens a confirmation
                    // sheet. Prefer “放弃” there; repeatedly clicking the top
                    // close button only reopens/retains the sheet forever.
                    const flow::OcrToken *dismiss = findText(overlay, "放弃", 300, 560, true);
                    if (!dismiss) dismiss = findText(overlay, "关闭", 0, 120, true);
                    if (dismiss) recognizedClose = dismiss->center;
                }
            }
        }
        if ((intermediateD3d && coversClient && crossProcess && confirmedByOcr) ||
            (explicitAd && coversClient)) {
            if (closePoint) *closePoint = recognizedClose;
            if (evidence) {
                *evidence = QString("class=%1, pid=%2, rootPid=%3, size=%4x%5, rendererDetached=%6, "
                                    "ocrConfirmed=%7, tokenCount=%8, close=(%9,%10)")
                        .arg(window.className).arg(window.pid).arg(root.pid)
                        .arg(width).arg(height).arg(rendererDetached ? "true" : "false")
                        .arg(confirmedByOcr ? "true" : "false").arg(tokenCount)
                        .arg(recognizedClose.x()).arg(recognizedClose.y());
            }
            return window.hwnd;
        }
    }
    return nullptr;
}

bool Controller::ensureAdvertisementClosed(bool *recovered, QString *error) {
    if (recovered) *recovered = false;
    if (advertisementDetected_) {
        if (error) *error = "自动关闭广告失败，任务已安全退出";
        return false;
    }

    QString evidence;
    QPoint closePoint;
    const HWND window = findNativeAdvertisement(&evidence, &closePoint);
    if (!window) return true;

    advertisementHwnd_ = window;
    advertisementEvidence_ = evidence;
    const HWND foregroundBefore = GetForegroundWindow();
    emitEvent("advertisement_closing", {
            {"hwnd", flow::hwndToString(window)},
            {"evidence", evidence}
    });

    // Intermediate D3D Window is a persistent GPU composition surface: after
    // the ad closes it remains alive and starts showing the mini-program again.
    // Never WM_CLOSE it. OCR the ad surface and dispatch its own close box to
    // the root window, which is WeChat's actual mouse-input receiver.
    QString closeError;
    bool closeAccepted = false;
    int closeAttempts = 0;
    const auto closeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
    while (!stopRequested_ && std::chrono::steady_clock::now() < closeDeadline) {
        QString currentEvidence;
        QPoint currentClose;
        const HWND currentAdvertisement = findNativeAdvertisement(&currentEvidence, &currentClose);
        if (!currentAdvertisement) {
            closeAccepted = true;
            break;
        }
        advertisementHwnd_ = currentAdvertisement;
        advertisementEvidence_ = currentEvidence;
        if (currentClose.x() >= 0 && currentClose.y() >= 0) {
            ++closeAttempts;
            if (!flow::click(rootHwnd_, currentClose, &closeError)) break;
            pauseMs(650);
        } else {
            closeError = "广告尚未出现可识别的关闭控件";
            pauseMs(350);
        }
    }
    if (!closeAccepted) {
        advertisementDetected_ = true;
        if (error) *error = QString("45秒内未能点击广告自身的关闭控件：%1").arg(closeError);
        emitEvent("advertisement_detected", {
                {"hwnd", flow::hwndToString(window)},
                {"evidence", evidence},
                {"closeAttempts", closeAttempts},
                {"message", error ? *error : closeError}
        });
        return false;
    }

    const auto startedAt = std::chrono::steady_clock::now();
    const auto notBefore = startedAt + std::chrono::milliseconds(2500);
    const auto deadline = startedAt + std::chrono::seconds(25);
    int stableReadyScans = 0;
    while (!stopRequested_ && std::chrono::steady_clock::now() < deadline) {
        const QVector<flow::WindowInfo> renderers = flow::findDescendantsByClass(
                rootHwnd_, "Chrome_RenderWidgetHostHWND");
        if (renderers.size() == 1 && renderers.first().visible &&
            renderers.first().root == rootHwnd_ &&
            !findNativeAdvertisement() &&
            std::chrono::steady_clock::now() >= notBefore) {
            targetHwnd_ = renderers.first().hwnd;
            clientWidth_ = renderers.first().clientRect.right - renderers.first().clientRect.left;
            clientHeight_ = renderers.first().clientRect.bottom - renderers.first().clientRect.top;
            const flow::CaptureResult capture = flow::captureWindow(targetHwnd_);
            if (capture.ok) {
                const flow::OcrRunResult ocrResult = ocr_.recognize(capture.image);
                Snapshot page;
                page.ok = ocrResult.ok;
                page.width = capture.image.cols;
                page.height = capture.image.rows;
                page.tokens = ocrResult.tokens;
                const bool pageReady = page.ok &&
                        (contains(page, "组建朝堂") ||
                         (contains(page, "普通模式") && contains(page, "历史大乱斗")) ||
                         contains(page, "选择治国方略") || contains(page, "再战一局"));
                stableReadyScans = pageReady ? stableReadyScans + 1 : 0;
                if (stableReadyScans >= 2) {
                    ++advertisementsClosed_;
                    advertisementRecoveryPending_ = true;
                    if (recovered) *recovered = true;
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - startedAt).count();
                    emitEvent("advertisement_closed", {
                            {"hwnd", flow::hwndToString(window)},
                            {"targetHwnd", flow::hwndToString(targetHwnd_)},
                            {"elapsedMs", static_cast<qint64>(elapsed)},
                            {"closeAttempts", closeAttempts},
                            {"foregroundUnchanged", GetForegroundWindow() == foregroundBefore},
                            {"closedCount", advertisementsClosed_}
                    });
                    return true;
                }
            } else {
                stableReadyScans = 0;
            }
        } else {
            stableReadyScans = 0;
        }
        pauseMs(300);
    }

    advertisementDetected_ = true;
    const QString failure = stopRequested_ ? "收到停止请求" :
            "广告窗口已关闭，但25秒内未恢复可识别的小程序页面";
    if (error) *error = failure;
    emitEvent("advertisement_detected", {
            {"hwnd", flow::hwndToString(window)},
            {"evidence", evidence},
            {"message", failure}
    });
    return false;
}

bool Controller::isMidgameStateReset(const Snapshot &snapshot) const {
    const int selected = slots_.size() - slots_.count(QString());
    if (!snapshot.ok || selected < 1 || selected > 5 || !contains(snapshot, "第1/6抽")) return false;
    for (const QString &position: strategy_.positions()) {
        if (!contains(snapshot, position + "待选")) return false;
    }
    return true;
}

QString Controller::normalized(const QString &text) const {
    QString result;
    result.reserve(text.size());
    for (const QChar character: text) {
        if (character.isLetterOrNumber()) result.append(character.toLower());
    }
    return result;
}

bool Controller::contains(const Snapshot &snapshot, const QString &text) const {
    const QString wanted = normalized(text);
    if (wanted.isEmpty()) return false;
    for (const flow::OcrToken &token: snapshot.tokens) {
        if (normalized(token.text).contains(wanted)) return true;
    }
    return false;
}

const flow::OcrToken *Controller::findText(const Snapshot &snapshot, const QString &text,
                                           int minY, int maxY, bool exact) const {
    const QString wanted = normalized(text);
    const flow::OcrToken *best = nullptr;
    int bestScore = -1;
    for (const flow::OcrToken &token: snapshot.tokens) {
        if (minY >= 0 && token.center.y() < minY) continue;
        if (maxY >= 0 && token.center.y() > maxY) continue;
        const QString actual = normalized(token.text);
        const bool matches = exact ? actual == wanted : actual.contains(wanted);
        if (!matches) continue;
        const int score = (actual == wanted ? 10000 : 0) + wanted.size() * 100 - actual.size();
        if (score > bestScore) {
            bestScore = score;
            best = &token;
        }
    }
    return best;
}

const flow::OcrToken *Controller::findHeroText(const Snapshot &snapshot, const QString &heroName,
                                               const QString &faction, int stroke,
                                               int minY, int maxY, QString *correctedFrom) const {
    if (correctedFrom) correctedFrom->clear();
    if (const flow::OcrToken *exact = findText(snapshot, heroName, minY, maxY)) return exact;

    const QString wanted = normalized(heroName);
    QStringList candidates = strategy_.bucketHeroes(faction, stroke);
    for (const QString &picked: slots_) candidates.removeAll(picked);
    if (wanted.size() < 2 || !candidates.contains(heroName)) return nullptr;

    const flow::OcrToken *best = nullptr;
    QString bestOcrText;
    int bestDistance = 2;
    float bestConfidence = -1;
    for (const flow::OcrToken &token: snapshot.tokens) {
        if (token.center.y() < minY || token.center.y() > maxY) continue;
        if (token.box.left() > qRound(snapshot.width * 0.52) || token.confidence < 0.25f) continue;
        const QString actual = normalized(token.text);
        // Do not treat a truncated one-character detection as a two-character
        // name: another longer candidate with the same surname could be clicked.
        if (actual.size() < wanted.size()) continue;
        const int targetDistance = containedEditDistance(actual, wanted);
        if (targetDistance > 1) continue;

        int nearestOther = 1000;
        for (const QString &candidate: candidates) {
            if (candidate == heroName) continue;
            nearestOther = std::min(nearestOther, containedEditDistance(actual, normalized(candidate)));
        }
        // Accept only when the requested hero is the unique nearest name in
        // this exact faction/stroke bucket. Ambiguous OCR is never clicked.
        if (targetDistance >= nearestOther) continue;
        if (targetDistance < bestDistance ||
            (targetDistance == bestDistance && token.confidence > bestConfidence)) {
            best = &token;
            bestOcrText = token.text;
            bestDistance = targetDistance;
            bestConfidence = token.confidence;
        }
    }
    if (best && correctedFrom) *correctedFrom = bestOcrText;
    return best;
}

void Controller::remember(const Snapshot &snapshot) {
    static const QStringList labels{
            "普通模式", "抽", "只转阵营", "只转笔画", "分享给好友", "抽下一签",
            "选择国策", "无为而治", "确认方略", "再战一局"
    };
    for (const QString &label: labels) {
        if (const flow::OcrToken *token = findText(snapshot, label)) {
            rememberedPoints_.insert(normalized(label), token->center);
        }
    }
    for (const QString &position: strategy_.positions()) {
        if (const flow::OcrToken *token = findText(snapshot, position + "待选")) {
            rememberedPoints_.insert(normalized(position + "待选"), token->center);
        }
    }
}

bool Controller::clickPoint(QPoint point, const QString &label, QString *error) {
    bool advertisementRecovered = false;
    if (!ensureAdvertisementClosed(&advertisementRecovered, error)) return false;
    if (advertisementRecovered) {
        if (error) *error = "广告已自动关闭，需要重新识别点击位置";
        return false;
    }
    const HWND foregroundBefore = GetForegroundWindow();
    if (!flow::click(targetHwnd_, point, error)) return false;
    pauseMs(80);
    const HWND foregroundAfter = GetForegroundWindow();
    emitEvent("click", {
            {"label", label}, {"point", pointJson(point)},
            {"foregroundBefore", flow::hwndToString(foregroundBefore)},
            {"foregroundAfter", flow::hwndToString(foregroundAfter)},
            {"foregroundUnchanged", foregroundBefore == foregroundAfter}
    });
    return true;
}

bool Controller::clickText(const Snapshot &snapshot, const QString &text,
                           QString *error, int minY, int maxY, bool exact) {
    if (const flow::OcrToken *token = findText(snapshot, text, minY, maxY, exact)) {
        return clickPoint(token->center, text, error);
    }
    const QString key = normalized(text);
    if (rememberedPoints_.contains(key)) return clickPoint(rememberedPoints_.value(key), text + "(memory)", error);
    if (error) *error = "OCR中未找到可点击文本：" + text;
    return false;
}

bool Controller::repeatActionUntil(
        Snapshot *snapshot, const QString &label,
        const std::function<bool(const Snapshot &, QString *)> &action,
        const std::function<bool(const Snapshot &)> &predicate,
        int timeoutMs, int retryIntervalMs, QString *error) {
    Snapshot current = snapshot ? *snapshot : scan();
    auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(std::max(1, timeoutMs));
    retryIntervalMs = std::max(180, retryIntervalMs);
    QString lastError;
    int attempts = 0;
    std::chrono::steady_clock::time_point poolLoadingSince;
    bool poolLoadingAnnounced = false;

    while (!stopRequested_ && std::chrono::steady_clock::now() < deadline) {
        if (gameRestartRequired_) {
            if (snapshot && current.ok) *snapshot = std::move(current);
            if (error) *error = "广告关闭后对局状态失效，需要重开当前局";
            return false;
        }
        if (advertisementDetected_) {
            if (snapshot && current.ok) *snapshot = std::move(current);
            if (error) *error = "检测到广告页面，任务已安全退出";
            return false;
        }
        if (current.ok && predicate(current)) {
            emitEvent("click_until_satisfied", {{"label", label}, {"attempts", attempts}});
            if (snapshot) *snapshot = std::move(current);
            return true;
        }
        if (!current.ok) {
            lastError = current.error;
            pauseMs(180);
            current = scan();
            continue;
        }

        // The game shell can become interactive before its card pool has
        // finished loading.  A remembered button coordinate is unsafe in
        // this state: repeatedly clicking it can hit a reward/ad button once
        // the layout changes.  Loading time therefore pauses the normal
        // action timeout and never sends input, with a separate hard limit so
        // a permanently stalled server still recovers through the caller.
        bool candidateContentVisible = false;
        const int candidateTop = qRound(415 * current.height / 780.0);
        const int candidateBottom = qRound(718 * current.height / 780.0);
        for (const flow::OcrToken &token: current.tokens) {
            if (!normalized(token.text).isEmpty() && token.center.y() >= candidateTop &&
                token.center.y() <= candidateBottom) {
                candidateContentVisible = true;
                break;
            }
        }
        QString loadingFaction;
        int loadingStroke = 0;
        const bool choosingFromPool = contains(current, "请选择1位人才点击入朝");
        const bool incompletePool = choosingFromPool &&
                (!parseBucket(current, &loadingFaction, &loadingStroke) ||
                 !candidateContentVisible);
        const bool poolLoading = label != "返回首页" &&
                classify(current) == PageKind::Game &&
                (contains(current, "卡池加载中") || contains(current, "加载中") ||
                 incompletePool);
        if (poolLoading) {
            constexpr int kPoolLoadingPollMs = 450;
            constexpr int kPoolLoadingLimitMs = 180000;
            const auto now = std::chrono::steady_clock::now();
            if (poolLoadingSince == std::chrono::steady_clock::time_point()) {
                poolLoadingSince = now;
            }
            if (!poolLoadingAnnounced) {
                emitEvent("pool_loading_wait", {{"label", label}});
                poolLoadingAnnounced = true;
            }
            if (std::chrono::duration_cast<std::chrono::milliseconds>(
                        now - poolLoadingSince).count() >= kPoolLoadingLimitMs) {
                if (snapshot) *snapshot = std::move(current);
                if (error) *error = "卡池加载超过180秒";
                return false;
            }
            // OCR itself also takes time, so extending by only the sleep
            // interval still lets the normal action deadline expire.  Reset
            // it while loading and grant the action its full timeout once
            // the pool becomes ready.
            deadline = now + std::chrono::milliseconds(std::max(1, timeoutMs));
            lastError = "等待卡池加载";
            pauseMs(kPoolLoadingPollMs);
            current = scan();
            continue;
        }
        poolLoadingSince = std::chrono::steady_clock::time_point();

        QString actionError;
        const bool sent = action(current, &actionError);
        if (gameRestartRequired_) {
            if (snapshot && current.ok) *snapshot = std::move(current);
            if (error) *error = "广告关闭后对局状态失效，需要重开当前局";
            return false;
        }
        if (advertisementDetected_) {
            if (snapshot && current.ok) *snapshot = std::move(current);
            if (error) *error = actionError.isEmpty() ?
                    "检测到广告页面，任务已安全退出" : actionError;
            return false;
        }
        if (sent) ++attempts;
        if (!sent && !actionError.isEmpty()) lastError = actionError;
        emitEvent("click_until_attempt", {
                {"label", label}, {"attempt", attempts}, {"sent", sent},
                {"error", actionError}
        });

        const auto observeUntil = std::min(
                deadline, std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(retryIntervalMs));
        while (!stopRequested_ && std::chrono::steady_clock::now() < observeUntil) {
            pauseMs(180);
            Snapshot observed = scan();
            if (gameRestartRequired_) {
                if (snapshot && current.ok) *snapshot = std::move(current);
                if (error) *error = observed.error;
                return false;
            }
            if (advertisementDetected_) {
                if (snapshot && current.ok) *snapshot = std::move(current);
                if (error) *error = observed.error.isEmpty() ?
                        "检测到广告页面，任务已安全退出" : observed.error;
                return false;
            }
            if (!observed.ok) {
                lastError = observed.error;
                continue;
            }
            current = std::move(observed);
            if (predicate(current)) {
                emitEvent("click_until_satisfied", {{"label", label}, {"attempts", attempts}});
                if (snapshot) *snapshot = std::move(current);
                return true;
            }
        }
    }

    if (error) {
        if (stopRequested_) {
            *error = "收到停止请求";
        } else {
            *error = QString("重复操作“%1”%2次后仍未检测到预期状态")
                    .arg(label).arg(attempts);
            if (!lastError.isEmpty()) *error += "；最后错误：" + lastError;
        }
    }
    return false;
}

bool Controller::clickPointUntil(
        Snapshot *snapshot, QPoint point, const QString &label,
        const std::function<bool(const Snapshot &)> &predicate,
        int timeoutMs, int retryIntervalMs, QString *error) {
    return repeatActionUntil(
            snapshot, label,
            [this, point, label](const Snapshot &, QString *actionError) {
                return clickPoint(point, label, actionError);
            },
            predicate, timeoutMs, retryIntervalMs, error);
}

bool Controller::clickTextUntil(
        Snapshot *snapshot, const QString &text,
        const std::function<bool(const Snapshot &)> &predicate,
        int timeoutMs, int retryIntervalMs, QString *error,
        int minY, int maxY, bool exact) {
    return repeatActionUntil(
            snapshot, text,
            [this, text, minY, maxY, exact](const Snapshot &page, QString *actionError) {
                return clickText(page, text, actionError, minY, maxY, exact);
            },
            predicate, timeoutMs, retryIntervalMs, error);
}

QPoint Controller::scaledPoint(int x, int y) const {
    return QPoint(qRound(x * clientWidth_ / 414.0), qRound(y * clientHeight_ / 780.0));
}

QPoint Controller::positionPoint(int position, const Snapshot &snapshot) const {
    if (position >= 0 && position < strategy_.positions().size()) {
        const QString label = strategy_.positions()[position] + "待选";
        if (const flow::OcrToken *token = findText(snapshot, label, 280, 430)) return token->center;
        if (rememberedPoints_.contains(normalized(label))) return rememberedPoints_.value(normalized(label));
    }
    static const QPoint base[6] = {
            QPoint(207, 305), QPoint(147, 348), QPoint(267, 348),
            QPoint(87, 391), QPoint(207, 391), QPoint(327, 391)
    };
    return position >= 0 && position < 6 ? scaledPoint(base[position].x(), base[position].y()) : QPoint();
}

bool Controller::ensureHome(Snapshot *snapshot, QString *error) {
    Snapshot current = scan();
    if (current.ok && contains(current, "普通模式")) {
        if (snapshot) *snapshot = std::move(current);
        return true;
    }
    if (!repeatActionUntil(
                &current, "返回首页",
                [this](const Snapshot &, QString *actionError) {
                    // The mini-program navigation control is owned by the root
                    // window. Sending this coordinate to the renderer can tear
                    // down that child without completing the navigation.
                    return flow::click(rootHwnd_, scaledPoint(21, 41), actionError);
                },
                [this](const Snapshot &page) { return contains(page, "普通模式"); },
                6500, 900, error)) return false;
    if (snapshot) *snapshot = std::move(current);
    return true;
}

bool Controller::enterNormalMode(Snapshot *snapshot, QString *error) {
    Snapshot current = snapshot ? *snapshot : scan();
    if (contains(current, "组建朝堂")) {
        if (snapshot) *snapshot = std::move(current);
        return true;
    }
    if (classify(current) != PageKind::Home && !ensureHome(&current, error)) return false;
    if (!clickTextUntil(
                &current, "普通模式",
                [this](const Snapshot &page) { return contains(page, "组建朝堂"); },
                8000, 900, error)) return false;
    if (snapshot) *snapshot = std::move(current);
    return true;
}

bool Controller::startFirstDraw(Snapshot *snapshot, QString *error) {
    Snapshot current = snapshot ? *snapshot : scan();
    if (!repeatActionUntil(
                &current, "抽",
                [this](const Snapshot &page, QString *actionError) {
                    // Never use the remembered draw coordinate.  While the
                    // pool is incomplete the same point can belong to a
                    // reroll/reward control after the layout changes.
                    if (const flow::OcrToken *draw = findText(page, "抽", 175, 270, true)) {
                        return clickPoint(draw->center, "抽", actionError);
                    }
                    if (actionError) *actionError = "当前页面未显示可点击的抽签按钮";
                    return false;
                },
                [this](const Snapshot &page) {
                    QString faction;
                    int stroke = 0;
                    if (!contains(page, "请选择1位人才点击入朝") ||
                        !parseBucket(page, &faction, &stroke)) return false;
                    const int candidateTop = qRound(415 * page.height / 780.0);
                    const int candidateBottom = qRound(718 * page.height / 780.0);
                    for (const flow::OcrToken &token: page.tokens) {
                        if (!normalized(token.text).isEmpty() &&
                            token.center.y() >= candidateTop &&
                            token.center.y() <= candidateBottom) return true;
                    }
                    return false;
                },
                27000, 2400, error)) return false;
    if (snapshot) *snapshot = std::move(current);
    return true;
}

bool Controller::parseBucket(const Snapshot &snapshot, QString *faction, int *stroke) const {
    QString foundFaction;
    int foundStroke = 0;
    for (const QString &candidate: strategy_.factions()) {
        const flow::OcrToken *token = findText(snapshot, candidate,
                                               qRound(105 * snapshot.height / 780.0),
                                               qRound(180 * snapshot.height / 780.0), true);
        if (token && token->center.x() < snapshot.width / 2) {
            foundFaction = candidate;
            break;
        }
    }
    for (int candidate = 1; candidate <= 4; ++candidate) {
        const flow::OcrToken *token = findText(snapshot, strategy_.strokeText(candidate),
                                               qRound(105 * snapshot.height / 780.0),
                                               qRound(180 * snapshot.height / 780.0), true);
        if (token && token->center.x() > snapshot.width / 2) {
            foundStroke = candidate;
            break;
        }
    }
    if (faction) *faction = foundFaction;
    if (stroke) *stroke = foundStroke;
    return !foundFaction.isEmpty() && foundStroke > 0;
}

bool Controller::scrollCandidatesToTop(Snapshot *snapshot, QString *error) {
    Snapshot current = snapshot ? *snapshot : scan();
    int stationaryCount = 0;
    for (int step = 0; step < 90 && !stopRequested_; ++step) {
        const cv::Mat before = current.image.clone();
        QString wheelError;
        if (!flow::wheel(targetHwnd_, scaledPoint(207, 600), WHEEL_DELTA, &wheelError)) {
            if (error) *error = wheelError;
            return false;
        }
        pauseMs(160);
        Snapshot next = scan();
        if (!next.ok) {
            if (error) *error = next.error;
            return false;
        }
        if (!candidateImagesDiffer(before, next.image)) ++stationaryCount;
        else stationaryCount = 0;
        current = std::move(next);
        if (stationaryCount >= 2) break;
    }
    if (stopRequested_) {
        if (error) *error = "收到停止请求";
        return false;
    }
    if (snapshot) *snapshot = std::move(current);
    return true;
}

Controller::HeroPickOutcome Controller::findAndPickHero(const Decision &decision,
                                                        Snapshot *snapshot, QString *error) {
    Snapshot current = snapshot ? *snapshot : scan();
    QString expectedFaction;
    int expectedStroke = 0;
    if (!parseBucket(current, &expectedFaction, &expectedStroke)) {
        if (error) *error = "寻找候选人物前无法确认当前阵营和笔画";
        return HeroPickOutcome::Fatal;
    }
    // A wx scroll-view can preserve its offset after the candidate model is
    // replaced. Always normalize to the top before the one-way full scan.
    if (!scrollCandidatesToTop(&current, error)) return HeroPickOutcome::Fatal;

    int stationaryCount = 0;
    for (int pageIndex = 0; pageIndex < 90 && !stopRequested_; ++pageIndex) {
        QString currentFaction;
        int currentStroke = 0;
        if (!parseBucket(current, &currentFaction, &currentStroke) ||
            currentFaction != expectedFaction || currentStroke != expectedStroke) {
            emitEvent("hero_search_restart", {
                    {"hero", decision.hero}, {"reason", "wheel_changed"},
                    {"expectedFaction", expectedFaction}, {"expectedStroke", expectedStroke},
                    {"actualFaction", currentFaction}, {"actualStroke", currentStroke}
            });
            if (!restartFromGame(&current, error)) return HeroPickOutcome::Fatal;
            if (snapshot) *snapshot = std::move(current);
            return HeroPickOutcome::Restarted;
        }
        const int minCandidateY = qRound(415 * current.height / 780.0);
        const int maxCandidateY = qRound(718 * current.height / 780.0);
        QString correctedFrom;
        const flow::OcrToken *hero = findHeroText(current, decision.hero, expectedFaction, expectedStroke,
                                                  minCandidateY, maxCandidateY, &correctedFrom);
        flow::OcrToken focusedHero;
        if (!hero && maxCandidateY > minCandidateY && maxCandidateY <= current.image.rows) {
            // Cropping makes RapidOCR scale the small candidate names much
            // more aggressively than it can on the full 414x780 screenshot.
            const cv::Mat candidateCrop = current.image.rowRange(minCandidateY, maxCandidateY).clone();
            const flow::OcrRunResult focusedRun = ocr_.recognize(candidateCrop);
            if (focusedRun.ok) {
                Snapshot focused;
                focused.ok = true;
                focused.width = candidateCrop.cols;
                focused.height = candidateCrop.rows;
                focused.tokens = focusedRun.tokens;
                QString focusedCorrection;
                if (const flow::OcrToken *match = findHeroText(
                            focused, decision.hero, expectedFaction, expectedStroke,
                            0, candidateCrop.rows - 1, &focusedCorrection)) {
                    focusedHero = *match;
                    focusedHero.box.translate(0, minCandidateY);
                    focusedHero.center.ry() += minCandidateY;
                    hero = &focusedHero;
                    correctedFrom = focusedCorrection;
                }
            }
        }
        if (hero) {
            if (!correctedFrom.isEmpty()) {
                emitEvent("hero_ocr_corrected", {
                        {"hero", decision.hero}, {"ocrText", correctedFrom},
                        {"faction", expectedFaction}, {"stroke", expectedStroke},
                        {"confidence", hero->confidence}
                });
            }
            emitEvent("hero_found", {{"hero", decision.hero}, {"page", pageIndex},
                                      {"point", pointJson(hero->center)}});
            const QPoint fallbackHeroPoint = hero->center;
            Snapshot selected = current;
            const auto pickCompleted = [this](const Snapshot &page) {
                return contains(page, "抽下一签") || contains(page, "六位齐备") ||
                       contains(page, "选择国策");
            };
            if (!repeatActionUntil(
                        &selected, "选择人物“" + decision.hero + "”并放入" + decision.positionName,
                        [this, &decision, expectedFaction, expectedStroke, fallbackHeroPoint, pickCompleted]
                        (const Snapshot &page, QString *actionError) {
                            if (pickCompleted(page)) return true;
                            if (contains(page, "点击上方高亮位置")) {
                                const QPoint slotPoint = positionPoint(decision.position, page);
                                if (slotPoint.isNull()) {
                                    if (actionError) *actionError = "无法确定入朝位置：" + decision.positionName;
                                    return false;
                                }
                                return clickPoint(slotPoint, "放入位置:" + decision.positionName, actionError);
                            }

                            QPoint heroPoint = fallbackHeroPoint;
                            const int minY = qRound(415 * page.height / 780.0);
                            const int maxY = qRound(718 * page.height / 780.0);
                            if (const flow::OcrToken *retryHero = findHeroText(
                                        page, decision.hero, expectedFaction, expectedStroke,
                                        minY, maxY)) {
                                heroPoint = retryHero->center;
                            }
                            if (!clickPoint(heroPoint, "选择人物:" + decision.hero, actionError)) return false;
                            pauseMs(180);
                            Snapshot afterHero = scan();
                            if (!afterHero.ok) {
                                if (actionError) *actionError = afterHero.error;
                                return false;
                            }
                            if (pickCompleted(afterHero)) return true;
                            const QPoint slotPoint = positionPoint(decision.position, afterHero);
                            if (slotPoint.isNull()) {
                                if (actionError) *actionError = "无法确定入朝位置：" + decision.positionName;
                                return false;
                            }
                            return clickPoint(slotPoint, "放入位置:" + decision.positionName, actionError);
                        },
                        pickCompleted, 7000, 650, error)) return HeroPickOutcome::Fatal;
            slots_[decision.position] = decision.hero;
            emitEvent("hero_picked", {
                    {"hero", decision.hero}, {"position", decision.positionName},
                    {"slots", slotsJson(slots_)}
            });
            if (snapshot) *snapshot = std::move(selected);
            return HeroPickOutcome::Picked;
        }

        const cv::Mat before = current.image.clone();
        const HWND foregroundBefore = GetForegroundWindow();
        QString wheelError;
        if (!flow::wheel(targetHwnd_, scaledPoint(207, 600), -WHEEL_DELTA, &wheelError)) {
            if (error) *error = wheelError;
            return HeroPickOutcome::Fatal;
        }
        pauseMs(180);
        const HWND foregroundAfter = GetForegroundWindow();
        Snapshot next = scan();
        if (!next.ok) {
            if (error) *error = next.error;
            return HeroPickOutcome::Fatal;
        }
        emitEvent("candidate_scroll", {
                {"hero", decision.hero}, {"page", pageIndex + 1},
                {"foregroundUnchanged", foregroundBefore == foregroundAfter}
        });
        if (!candidateImagesDiffer(before, next.image)) ++stationaryCount;
        else stationaryCount = 0;
        current = std::move(next);
        if (stationaryCount >= 2) break;
    }
    if (stopRequested_) {
        if (error) *error = "收到停止请求";
        return HeroPickOutcome::Fatal;
    }
    emitEvent("hero_search_restart", {
            {"hero", decision.hero}, {"reason", "ocr_not_found"},
            {"faction", expectedFaction}, {"stroke", expectedStroke}
    });
    if (!restartFromGame(&current, error)) return HeroPickOutcome::Fatal;
    if (snapshot) *snapshot = std::move(current);
    return HeroPickOutcome::Restarted;
}

bool Controller::acquireShareReroll(Snapshot *snapshot, QString *error) {
    if (shareUsed_) {
        if (error) *error = "本局分享重转机会已经使用";
        return false;
    }
    Snapshot current = snapshot ? *snapshot : scan();
    if (!current.ok) {
        if (error) *error = current.error.isEmpty() ? "分享前无法识别当前页面" : current.error;
        return false;
    }

    // This operation is intentionally not retried. The share callback removes
    // the share button immediately; clicking its remembered position again can
    // hit the adjacent rewarded-ad button after the layout recenters.
    const flow::OcrToken *shareToken = findText(current, "分享给好友", 190, 270);
    if (!shareToken || normalized(shareToken->text).contains(normalized("广告"))) {
        if (error) *error = "当前帧OCR未可靠识别“分享给好友”，拒绝使用历史坐标";
        return false;
    }

    flow::WindowFilter allWindowsFilter;
    allWindowsFilter.includeInvisible = true;
    const auto nativeWindows = [this, &allWindowsFilter]() {
        QVector<flow::WindowInfo> windows = flow::enumerateTopLevelWindows(allWindowsFilter);
        if (flow::isValidWindow(rootHwnd_)) {
            windows += flow::enumerateDescendantWindows(rootHwnd_);
        }
        return windows;
    };
    QHash<HWND, bool> windowsBefore;
    for (const flow::WindowInfo &window: nativeWindows()) {
        windowsBefore.insert(window.hwnd, window.visible);
    }
    const flow::WindowInfo rootInfo = flow::inspectWindow(rootHwnd_);
    const QString wechatProcess = rootInfo.processName;
    const HWND foregroundBeforeShare = GetForegroundWindow();

    if (!clickPoint(shareToken->center, "分享给好友(单次)", error)) return false;

    HWND popup = nullptr;
    HWND advertisementWindow = nullptr;
    auto findNewNativeWindow = [&](bool advertisement) {
        for (const flow::WindowInfo &window: nativeWindows()) {
            const bool newlyVisible = window.visible &&
                    (!windowsBefore.contains(window.hwnd) || !windowsBefore.value(window.hwnd));
            if (!newlyVisible) continue;
            if (window.title == "微信发送给") {
                if (!advertisement) {
                    popup = window.hwnd;
                    return true;
                }
                continue;
            }
            if (!advertisement) continue;

            const QString identity = normalized(window.title + window.className);
            const bool explicitAd = identity.contains(normalized("广告")) ||
                                    identity.contains("rewardedvideo") ||
                                    identity.contains("rewardvideo");
            const bool wechatFamily = window.processName.startsWith(
                    "WeChat", Qt::CaseInsensitive) || window.root == rootHwnd_;
            const bool newMiniProgramSurface = window.root == rootHwnd_ &&
                    window.hwnd != targetHwnd_ &&
                    (identity.contains("chromerenderwidgethosthwnd") ||
                     identity.contains("intermediated3dwindow") ||
                     identity.contains("reward") || identity.contains("video"));
            const bool newWechatForeground = !wechatProcess.isEmpty() &&
                    window.processName.compare(wechatProcess, Qt::CaseInsensitive) == 0 &&
                    GetForegroundWindow() == window.hwnd;
            if ((explicitAd && wechatFamily) || newMiniProgramSurface || newWechatForeground) {
                advertisementWindow = window.hwnd;
                return true;
            }
        }
        return false;
    };

    bool rewardSeen = false;
    std::chrono::steady_clock::time_point rewardSeenAt;
    const auto rewardStable = [this, &rewardSeen, &rewardSeenAt](const Snapshot &page) {
        if (!page.ok || !contains(page, "免费重转1次")) {
            rewardSeen = false;
            return false;
        }
        if (!rewardSeen) {
            rewardSeen = true;
            rewardSeenAt = std::chrono::steady_clock::now();
            return false;
        }
        return std::chrono::steady_clock::now() - rewardSeenAt >= std::chrono::milliseconds(450);
    };

    QVector<UntilAnyCondition> initialConditions{
            {"advertisement", [this, &findNewNativeWindow](const Snapshot &page) {
                 return isAdvertisementPage(page) || findNewNativeWindow(true);
             }},
            {"share-popup", [&findNewNativeWindow](const Snapshot &) {
                 return findNewNativeWindow(false);
             }},
            {"reroll-reward", rewardStable}
    };
    int outcome = untilAny(initialConditions, 6500, &current, error);
    if (outcome < 0) {
        if (snapshot && current.ok) *snapshot = current;
        return false;
    }
    if (outcome == 0) {
        bool recovered = false;
        if (!ensureAdvertisementClosed(&recovered, error)) {
            if (snapshot && current.ok) *snapshot = current;
            return false;
        }
        if (!recovered) {
            advertisementDetected_ = true;
            advertisementHwnd_ = advertisementWindow;
            advertisementEvidence_ = advertisementWindow ?
                    "untilAny检测到广告窗口，但全局恢复器无法确认其类型" :
                    "untilAny仅通过页面OCR检测到广告，未找到可关闭的原生覆盖层";
            if (error) *error = "检测到广告，但无法定位可安全关闭的原生覆盖层";
            emitEvent("advertisement_detected", {
                    {"hwnd", flow::hwndToString(advertisementWindow)},
                    {"evidence", advertisementEvidence_},
                    {"message", error ? *error : advertisementEvidence_}
            });
            if (snapshot && current.ok) *snapshot = current;
            return false;
        }
        // A share click that opened an ad is not known to have granted the
        // reroll. Preserve continuous operation by abandoning only this game;
        // the outer game loop will re-enter normal mode automatically.
        current = scan();
        gameRestartRequired_ = true;
        if (error) *error = "分享奖励流程误入广告，广告已关闭；重开当前局";
        if (snapshot && current.ok) *snapshot = current;
        return false;
    }

    if (outcome == 1) {
        const flow::WindowInfo popupInfo = flow::inspectWindow(popup);
        if (popupInfo.title != "微信发送给") {
            if (error) *error = "分享窗口标题严格校验失败";
            if (snapshot && current.ok) *snapshot = current;
            return false;
        }
        QString closeError;
        if (!flow::closeWindow(popup, "微信发送给", 3000, &closeError)) {
            if (error) *error = closeError;
            if (snapshot && current.ok) *snapshot = current;
            return false;
        }
        const HWND foregroundAfterClose = GetForegroundWindow();
        if (foregroundBeforeShare && IsWindow(foregroundBeforeShare) &&
            foregroundAfterClose != foregroundBeforeShare &&
            (foregroundAfterClose == rootHwnd_ || foregroundAfterClose == targetHwnd_)) {
            SetForegroundWindow(foregroundBeforeShare);
        }
        emitEvent("share_popup_closed", {{"hwnd", flow::hwndToString(popup)},
                                          {"process", popupInfo.processName},
                                          {"foregroundRestored", GetForegroundWindow() == foregroundBeforeShare}});

        QVector<UntilAnyCondition> afterCloseConditions{
                {"advertisement", [this, &findNewNativeWindow](const Snapshot &page) {
                     return isAdvertisementPage(page) || findNewNativeWindow(true);
                 }},
                {"reroll-reward", rewardStable}
        };
        outcome = untilAny(afterCloseConditions, 5000, &current, error);
        if (outcome < 0) {
            if (snapshot && current.ok) *snapshot = current;
            return false;
        }
        if (outcome == 0) {
            bool recovered = false;
            if (!ensureAdvertisementClosed(&recovered, error)) {
                if (snapshot && current.ok) *snapshot = current;
                return false;
            }
            if (!recovered) {
                advertisementDetected_ = true;
                advertisementHwnd_ = advertisementWindow;
                advertisementEvidence_ = advertisementWindow ?
                        "关闭分享窗口后检测到广告窗口，但全局恢复器无法确认其类型" :
                        "关闭分享窗口后仅通过页面OCR检测到广告";
                if (error) *error = "关闭分享窗口后检测到广告，但无法安全定位覆盖层";
                emitEvent("advertisement_detected", {
                        {"hwnd", flow::hwndToString(advertisementWindow)},
                        {"evidence", advertisementEvidence_},
                        {"message", error ? *error : advertisementEvidence_}
                });
                if (snapshot && current.ok) *snapshot = current;
                return false;
            }
            current = scan();
            gameRestartRequired_ = true;
            if (error) *error = "分享窗口关闭后误入广告，广告已关闭；重开当前局";
            if (snapshot && current.ok) *snapshot = current;
            return false;
        }
    }

    shareUsed_ = true;
    if (snapshot) *snapshot = std::move(current);
    return true;
}

bool Controller::performReroll(DecisionType type, Snapshot *snapshot, QString *error) {
    if (rerollsUsed_ >= 2 || (type != DecisionType::RerollFaction && type != DecisionType::RerollStroke)) {
        if (error) *error = "策略请求了不可用的重转";
        return false;
    }
    Snapshot current = snapshot ? *snapshot : scan();
    if (rerollsUsed_ == 1 && !shareUsed_) {
        if (!acquireShareReroll(&current, error)) {
            if (snapshot) *snapshot = std::move(current);
            return false;
        }
    }
    if (!contains(current, "免费重转1次")) {
        if (!waitFor([this](const Snapshot &page) {
                    return contains(page, "免费重转1次");
                }, 3500, &current, error)) return false;
    }
    QString previousFaction;
    int previousStroke = 0;
    if (!parseBucket(current, &previousFaction, &previousStroke)) {
        if (error) *error = "重转前无法确认当前阵营和笔画";
        return false;
    }
    const QString button = type == DecisionType::RerollFaction ? "只转阵营" : "只转笔画";
    const auto rerollCompleted = [this, previousFaction, previousStroke](const Snapshot &page) {
        QString faction;
        int stroke = 0;
        if (!contains(page, "请选择1位人才点击入朝") ||
            !parseBucket(page, &faction, &stroke)) return false;
        const bool bucketChanged = faction != previousFaction || stroke != previousStroke;
        const bool rewardConsumed = contains(page, "免费重转已用完") ||
                (!contains(page, "免费重转1次") &&
                 (contains(page, "分享给好友") || contains(page, "观看广告")));
        return bucketChanged || rewardConsumed;
    };
    if (!repeatActionUntil(
                &current, button,
                [this, button, previousFaction, previousStroke]
                (const Snapshot &page, QString *actionError) {
                    QString faction;
                    int stroke = 0;
                    const bool stillReady = contains(page, "请选择1位人才点击入朝") &&
                                            parseBucket(page, &faction, &stroke);
                    // A reroll is not idempotent. Retry only while OCR still
                    // confirms the same ready wheel and the free token is
                    // visibly unspent; once accepted, poll without clicking.
                    if (!stillReady || !contains(page, "免费重转1次") ||
                        faction != previousFaction || stroke != previousStroke) {
                        return false;
                    }
                    return clickText(page, button, actionError, 190, 270);
                },
                rerollCompleted, 22000, 900, error)) return false;
    ++rerollsUsed_;
    emitEvent("reroll", {{"type", decisionTypeName(type)}, {"used", rerollsUsed_},
                          {"remaining", 2 - rerollsUsed_}});
    if (snapshot) *snapshot = std::move(current);
    return true;
}

bool Controller::drawNext(Snapshot *snapshot, QString *error) {
    Snapshot current = snapshot ? *snapshot : scan();
    if (!clickTextUntil(
                &current, "抽下一签",
                [this](const Snapshot &page) {
                    QString faction;
                    int stroke = 0;
                    return contains(page, "请选择1位人才点击入朝") &&
                           parseBucket(page, &faction, &stroke);
                },
                27000, 2400, error, 170, 280)) return false;
    if (snapshot) *snapshot = std::move(current);
    return true;
}

bool Controller::choosePolicy(Snapshot *snapshot, QString *error) {
    Snapshot current = snapshot ? *snapshot : scan();
    if (classify(current) != PageKind::Policy) {
        if (!clickTextUntil(
                    &current, "选择国策",
                    [this](const Snapshot &page) { return contains(page, "选择治国方略"); },
                    8000, 900, error)) return false;
    }

    const flow::OcrToken *policy = findText(current, "无为而治");
    for (int index = 0; !policy && index < 10; ++index) {
        QString wheelError;
        if (!flow::wheel(targetHwnd_, scaledPoint(207, 600), -WHEEL_DELTA, &wheelError)) {
            if (error) *error = wheelError;
            return false;
        }
        pauseMs(160);
        current = scan();
        policy = findText(current, "无为而治");
    }
    if (!policy) {
        if (error) *error = "国策页未找到“无为而治”";
        return false;
    }
    const QPoint fallbackPolicyPoint = policy->center;
    if (!repeatActionUntil(
                &current, "选择“无为而治”并确认方略",
                [this, fallbackPolicyPoint](const Snapshot &page, QString *actionError) {
                    QPoint policyPoint = fallbackPolicyPoint;
                    if (const flow::OcrToken *policyToken = findText(page, "无为而治")) {
                        policyPoint = policyToken->center;
                    }
                    if (!clickPoint(policyPoint, "无为而治", actionError)) return false;
                    pauseMs(180);
                    Snapshot selectedPolicy = scan();
                    if (!selectedPolicy.ok) {
                        if (actionError) *actionError = selectedPolicy.error;
                        return false;
                    }
                    if (classify(selectedPolicy) == PageKind::Result) return true;
                    return clickText(selectedPolicy, "确认方略", actionError);
                },
                [this](const Snapshot &page) { return classify(page) == PageKind::Result; },
                16000, 900, error)) return false;
    if (snapshot) *snapshot = std::move(current);
    return true;
}

bool Controller::restartFromGame(Snapshot *snapshot, QString *error) {
    Snapshot home;
    if (!ensureHome(&home, error)) return false;
    emitEvent("game_restarted", {{"reason", "strategy_restart"}, {"slots", slotsJson(slots_)}});
    if (snapshot) *snapshot = std::move(home);
    return true;
}

bool Controller::restartInvalidatedGame(Snapshot *snapshot, QString *error) {
    if (!gameRestartRequired_) return false;
    const QStringList abandonedSlots = slots_;
    gameRestartRequired_ = false;
    resetGameState();
    Snapshot home;
    if (!restartFromGame(&home, error)) return false;
    emitEvent("advertisement_game_restarted", {
            {"reason", "state_reset_after_advertisement"},
            {"abandonedSlots", slotsJson(abandonedSlots)},
            {"closedCount", advertisementsClosed_}
    });
    if (snapshot) *snapshot = std::move(home);
    return true;
}

bool Controller::playAgain(Snapshot *snapshot, QString *error) {
    Snapshot current = snapshot ? *snapshot : scan();
    if (!clickTextUntil(
                &current, "再战一局",
                [this](const Snapshot &page) { return contains(page, "组建朝堂"); },
                10000, 900, error)) return false;
    if (snapshot) *snapshot = std::move(current);
    return true;
}

Controller::GameOutcome Controller::playOneGame(Snapshot *snapshot, QString *error) {
    Snapshot current = snapshot ? *snapshot : scan();
    const auto restartAfterActionFailure =
            [this, &current, error](const QString &action, const QString &failure) {
        if (stopRequested_ || advertisementDetected_) return false;
        QString restartError;
        if (!restartFromGame(&current, &restartError)) {
            if (error) {
                *error = QString("%1；自动放弃当前局也失败：%2").arg(failure, restartError);
            }
            return false;
        }
        emitEvent("action_failure_restarted", {
                {"action", action},
                {"reason", failure},
                {"game", gamesStarted_},
                {"slots", slotsJson(slots_)}
        });
        return true;
    };
    while (!stopRequested_) {
        if (gameRestartRequired_) {
            if (!restartInvalidatedGame(&current, error)) return GameOutcome::Fatal;
            if (snapshot) *snapshot = std::move(current);
            return GameOutcome::Restarted;
        }
        if (slots_.count(QString()) == 0) {
            if (!validateTarget(error)) return GameOutcome::Fatal;
            if (!choosePolicy(&current, error)) return GameOutcome::Fatal;
            if (snapshot) *snapshot = std::move(current);
            return GameOutcome::ResultReady;
        }

        QString faction;
        int stroke = 0;
        if (!parseBucket(current, &faction, &stroke)) {
            if (error) *error = "无法从OCR结果解析当前阵营和笔画";
            return GameOutcome::Fatal;
        }
        const int tokensRemaining = 2 - rerollsUsed_;
        const Decision decision = strategy_.decide(slots_, tokensRemaining, faction, stroke);
        emitEvent("decision", {
                {"game", gamesStarted_}, {"round", 7 - slots_.count(QString())},
                {"faction", faction}, {"stroke", stroke},
                {"tokensRemaining", tokensRemaining},
                {"action", decisionTypeName(decision.type)},
                {"hero", decision.hero}, {"position", decision.positionName},
                {"remainingTargets", decision.remainingTargets},
                {"slots", slotsJson(slots_)}
        });

        if (decision.type == DecisionType::Restart) {
            if (!restartFromGame(&current, error)) return GameOutcome::Fatal;
            if (snapshot) *snapshot = std::move(current);
            return GameOutcome::Restarted;
        }
        if (decision.type == DecisionType::RerollFaction ||
            decision.type == DecisionType::RerollStroke) {
            if (!performReroll(decision.type, &current, error)) {
                if (gameRestartRequired_ && restartInvalidatedGame(&current, error)) {
                    if (snapshot) *snapshot = std::move(current);
                    return GameOutcome::Restarted;
                }
                const QString failure = error ? *error : "重转失败";
                if (restartAfterActionFailure("重转", failure)) {
                    if (snapshot) *snapshot = std::move(current);
                    return GameOutcome::Restarted;
                }
                if (snapshot) *snapshot = std::move(current);
                return GameOutcome::Fatal;
            }
            continue;
        }
        const HeroPickOutcome pickOutcome = findAndPickHero(decision, &current, error);
        if (pickOutcome == HeroPickOutcome::Fatal) {
            if (gameRestartRequired_ && restartInvalidatedGame(&current, error)) {
                if (snapshot) *snapshot = std::move(current);
                return GameOutcome::Restarted;
            }
            const QString failure = error ? *error : "选人失败";
            if (restartAfterActionFailure("选人", failure)) {
                if (snapshot) *snapshot = std::move(current);
                return GameOutcome::Restarted;
            }
            return GameOutcome::Fatal;
        }
        if (pickOutcome == HeroPickOutcome::Restarted) {
            if (snapshot) *snapshot = std::move(current);
            return GameOutcome::Restarted;
        }
        if (slots_.count(QString()) == 0) continue;
        if (!drawNext(&current, error)) {
            if (gameRestartRequired_ && restartInvalidatedGame(&current, error)) {
                if (snapshot) *snapshot = std::move(current);
                return GameOutcome::Restarted;
            }
            const QString failure = error ? *error : "抽下一签失败";
            if (restartAfterActionFailure("抽下一签", failure)) {
                if (snapshot) *snapshot = std::move(current);
                return GameOutcome::Restarted;
            }
            return GameOutcome::Fatal;
        }
    }
    if (error) *error = "收到停止请求";
    return GameOutcome::Fatal;
}

bool Controller::validateTarget(QString *error) const {
    if (strategy_.isTargetLineup(slots_)) return true;
    if (error) {
        *error = QString("六人阵容不在 level %1 的 %2 套“%3”目标中：%4")
                .arg(strategy_.level()).arg(strategy_.targetCount())
                .arg(strategy_.targetDescription(), slots_.join(" / "));
    }
    return false;
}

void Controller::resetGameState() {
    slots_ = QStringList() << QString() << QString() << QString() << QString() << QString() << QString();
    rerollsUsed_ = 0;
    shareUsed_ = false;
}

AutomationResult Controller::run() {
    AutomationResult result;
    Snapshot current;
    QString error;
    if (!ensureHome(&current, &error)) {
        result.error = error;
        saveFailure(error, &current);
        return result;
    }
    bool gamePageReady = false;
    while (!stopRequested_) {
        if (options_.maxGames > 0 && gamesStarted_ >= options_.maxGames) {
            result.ok = true;
            result.gamesStarted = gamesStarted_;
            result.gamesCompleted = gamesCompleted_;
            result.successes = successes_;
            result.achieved = successes_ > 0;
            emitEvent("max_games_reached", {{"games", gamesStarted_}});
            return result;
        }
        if (!gamePageReady && !enterNormalMode(&current, &error)) {
            result.error = error;
            saveFailure(error, &current);
            return result;
        }
        gamePageReady = false;
        resetGameState();
        ++gamesStarted_;
        emitEvent("game_started", {{"game", gamesStarted_}});
        if (!startFirstDraw(&current, &error)) {
            if (gameRestartRequired_ && restartInvalidatedGame(&current, &error)) {
                --gamesStarted_;
                continue;
            }
            const QString failure = error;
            if (!stopRequested_ && !advertisementDetected_) {
                QString restartError;
                if (restartFromGame(&current, &restartError)) {
                    emitEvent("action_failure_restarted", {
                            {"action", "首抽"},
                            {"reason", failure},
                            {"game", gamesStarted_},
                            {"slots", slotsJson(slots_)}
                    });
                    --gamesStarted_;
                    continue;
                }
                error = QString("%1；自动放弃当前局也失败：%2")
                        .arg(failure, restartError);
            }
            result.error = error;
            saveFailure(error, &current);
            return result;
        }

        const GameOutcome outcome = playOneGame(&current, &error);
        if (outcome == GameOutcome::Fatal) {
            result.error = error;
            result.gamesStarted = gamesStarted_;
            result.gamesCompleted = gamesCompleted_;
            result.successes = successes_;
            result.achieved = successes_ > 0;
            saveFailure(error, &current);
            return result;
        }
        if (outcome == GameOutcome::Restarted) continue;

        const QString grade = resultGrade(current);
        if (!saveCompletedGame(current, grade, &error)) {
            result.error = error;
            result.gamesStarted = gamesStarted_;
            result.gamesCompleted = gamesCompleted_;
            result.successes = successes_;
            result.achieved = successes_ > 0;
            saveFailure(error, &current);
            return result;
        }
        ++gamesCompleted_;
        const bool achieved = contains(current, "千秋万代");
        if (achieved) ++successes_;
        emitEvent("result_saved", {{"game", gamesStarted_}, {"grade", grade},
                                    {"successes", successes_},
                                    {"outputDirectory", options_.outputDirectory}});
        if (achieved && !options_.continueAfterSuccess) {
            result.ok = true;
            result.achieved = true;
            result.gamesStarted = gamesStarted_;
            result.gamesCompleted = gamesCompleted_;
            result.successes = successes_;
            emitEvent("success", {{"grade", "千秋万代"}, {"games", gamesStarted_},
                                   {"slots", slotsJson(slots_)}});
            return result;
        }
        if (options_.maxGames > 0 && gamesStarted_ >= options_.maxGames) {
            result.ok = true;
            result.achieved = successes_ > 0;
            result.gamesStarted = gamesStarted_;
            result.gamesCompleted = gamesCompleted_;
            result.successes = successes_;
            emitEvent("max_games_reached", {{"games", gamesStarted_},
                                             {"completed", gamesCompleted_},
                                             {"successes", successes_}});
            return result;
        }
        emitEvent("result_retry", {{"games", gamesStarted_}, {"grade", grade},
                                    {"achieved", achieved}, {"loop", options_.continueAfterSuccess},
                                    {"slots", slotsJson(slots_)}});
        if (!playAgain(&current, &error)) {
            result.error = error;
            result.gamesStarted = gamesStarted_;
            result.gamesCompleted = gamesCompleted_;
            result.successes = successes_;
            result.achieved = successes_ > 0;
            saveFailure(error, &current);
            return result;
        }
        gamePageReady = true;
    }
    result.error = "收到停止请求";
    result.gamesStarted = gamesStarted_;
    result.gamesCompleted = gamesCompleted_;
    result.successes = successes_;
    result.achieved = successes_ > 0;
    saveFailure(result.error, &current);
    return result;
}

void Controller::requestStop() {
    stopRequested_ = true;
}

void Controller::emitEvent(const QString &event, QJsonObject details) const {
    if (!options_.verbose) {
        emitConciseEvent(event, details);
        return;
    }
    details.insert("event", event);
    details.insert("time", QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    writeOutput(QString::fromUtf8(QJsonDocument(details).toJson(QJsonDocument::Compact)) + '\n');
}

void Controller::emitConciseEvent(const QString &event, const QJsonObject &details) const {
    QString output;
    if (event == "window_pick_required") {
        output = "未能唯一识别窗口，请点击“历史大乱斗”小程序窗口。\n";
    } else if (event == "game_started") {
        output = QString("\n========== 当前轮次：第 %1 局 ==========\n")
                .arg(details.value("game").toInt());
    } else if (event == "decision") {
        const int game = details.value("game").toInt();
        const int round = details.value("round").toInt();
        const QString faction = details.value("faction").toString();
        const int stroke = details.value("stroke").toInt();
        const int tokensRemaining = details.value("tokensRemaining").toInt();
        const QString action = details.value("action").toString();

        QStringList selected;
        const QJsonArray lineup = details.value("slots").toArray();
        for (int position = 0; position < lineup.size() && position < strategy_.positions().size(); ++position) {
            if (!lineup[position].isNull() && !lineup[position].toString().isEmpty()) {
                selected.append(strategy_.positions()[position] + "=" + lineup[position].toString());
            }
        }
        const QString selectedText = selected.isEmpty() ? "无" : selected.join("、");
        QString reason;
        bool shouldContinue = action != "restart";
        if (action == "pick") {
            reason = QString("识别到目标人物“%1”，放入%2后仍兼容 %3 套 level %4 目标阵容。")
                    .arg(details.value("hero").toString(), details.value("position").toString())
                    .arg(details.value("remainingTargets").toInt()).arg(strategy_.level());
        } else if (action == "faction") {
            reason = "当前盘面不宜直接选人；只转阵营的策略收益最高，消耗一次重转继续。";
        } else if (action == "stroke") {
            reason = "当前盘面不宜直接选人；只转笔画的策略收益最高，消耗一次重转继续。";
        } else {
            reason = "完整策略表中没有收益更高的选人或重转动作，立即重开优于继续。";
        }
        output = QString("[第 %1 局｜第 %2/6 抽]\n"
                         "识别：阵营=%3，笔画=%4；已选=%5；剩余重转=%6\n"
                         "是否继续：%7；原因：%8\n")
                .arg(game).arg(round).arg(faction, strategy_.strokeText(stroke), selectedText)
                .arg(tokensRemaining).arg(shouldContinue ? "是" : "否", reason);
    } else if (event == "hero_ocr_corrected") {
        output = QString("OCR容错：当前候选池中将“%1”唯一校正为目标人物“%2”。\n")
                .arg(details.value("ocrText").toString(), details.value("hero").toString());
    } else if (event == "hero_search_restart") {
        output = QString("OCR未能可靠确认目标人物“%1”，放弃当前局并重新开始；任务继续运行。\n")
                .arg(details.value("hero").toString());
    } else if (event == "advertisement_detected") {
        output = "广告自动关闭失败：任务停止并保存诊断。\n";
    } else if (event == "advertisement_closing") {
        output = "检测到广告页面：正在后台关闭并等待小程序恢复。\n";
    } else if (event == "advertisement_closed") {
        output = QString("广告已自动关闭，小程序在 %1 ms 后恢复；任务继续。\n")
                .arg(details.value("elapsedMs").toVariant().toLongLong());
    } else if (event == "advertisement_state_reset") {
        output = "广告关闭后当前对局状态已失效：放弃本局并自动重开。\n";
    } else if (event == "action_failure_restarted") {
        output = QString("操作“%1”未能稳定确认：已放弃当前局并自动进入下一局；任务继续。\n")
                .arg(details.value("action").toString());
    } else if (event == "pool_loading_wait") {
        output = "卡池仍在加载：暂停点击并等待，不重复操作。\n";
    } else if (event == "renderer_wait") {
        output = "微信渲染窗口暂不可用：暂停所有操作并等待恢复。\n";
    } else if (event == "renderer_reconnected") {
        output = "微信渲染窗口已恢复：重新绑定句柄并继续任务。\n";
    } else if (event == "result_retry") {
        const bool achieved = details.value("achieved").toBool();
        output = QString("[第 %1 局结算] 是否继续：是；原因：%2\n")
                .arg(details.value("games").toInt())
                .arg(achieved ? "已开启无限循环，命中“千秋万代”后仍开始下一局。"
                              : "结果不是“千秋万代”，开始下一局。");
    } else if (event == "result_saved") {
        output = QString("结算截图：第 %1 局“%2”已保存到 %3。\n")
                .arg(details.value("game").toInt())
                .arg(details.value("grade").toString(), details.value("outputDirectory").toString());
    } else if (event == "success") {
        output = QString("[第 %1 局结算] 是否继续：否；原因：已识别到“千秋万代”，保留结果页面。\n")
                .arg(details.value("games").toInt());
    }
    if (output.isEmpty()) return;
    writeOutput(output);
}

void Controller::writeOutput(const QString &text) const {
    if (options_.logSink) {
        options_.logSink(text);
        return;
    }
    const QByteArray bytes = text.toUtf8();
    fwrite(bytes.constData(), 1, static_cast<size_t>(bytes.size()), stdout);
    fflush(stdout);
}

void Controller::writeError(const QString &text) const {
    if (options_.logSink) {
        options_.logSink(text);
        return;
    }
    const QByteArray bytes = text.toUtf8();
    fwrite(bytes.constData(), 1, static_cast<size_t>(bytes.size()), stderr);
    fflush(stderr);
}

QString Controller::resultGrade(const Snapshot &snapshot) const {
    static const QStringList grades{
            "千秋万代", "一统天下", "问鼎中原", "半壁江山", "一方诸侯",
            "据地称雄", "偏安一隅", "霸业未成", "昙花一现"
    };
    for (const QString &grade: grades) {
        if (contains(snapshot, grade)) return grade;
    }
    return "未知结局";
}

bool Controller::saveCompletedGame(const Snapshot &snapshot, const QString &grade, QString *error) const {
    if (!snapshot.ok || snapshot.image.empty()) {
        if (error) *error = "完整对局结算截图无效";
        return false;
    }
    QDir directory(options_.outputDirectory);
    if (!directory.exists() && !directory.mkpath(".")) {
        if (error) *error = "无法创建结算截图目录：" + options_.outputDirectory;
        return false;
    }
    const QString fileName = QString("game-%1-%2-%3.png")
            .arg(gamesStarted_, 6, 10, QChar('0'))
            .arg(grade, QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz"));
    QString writeError;
    if (!flow::writePng(directory.filePath(fileName), snapshot.image, &writeError)) {
        if (error) *error = "保存完整对局结算截图失败：" + writeError;
        return false;
    }
    return true;
}

void Controller::saveFailure(const QString &reason, const Snapshot *snapshot) const {
    if (stopRequested_ || reason == "收到停止请求") return;
    QDir directory(options_.artifactsDirectory);
    if (!directory.exists()) directory.mkpath(".");
    const QString stem = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz");
    Snapshot owned;
    const Snapshot *page = snapshot;
    if (!page || !page->ok) {
        owned = const_cast<Controller *>(this)->scan();
        page = &owned;
    }
    if (page->ok) flow::writePng(directory.filePath(stem + ".png"), page->image, nullptr);

    QJsonArray tokenArray;
    if (page->ok) {
        for (const flow::OcrToken &token: page->tokens) {
            tokenArray.append(QJsonObject{
                    {"text", token.text}, {"confidence", token.confidence},
                    {"box", QJsonObject{{"left", token.box.left()}, {"top", token.box.top()},
                                         {"right", token.box.right()}, {"bottom", token.box.bottom()}}}
            });
        }
    }
    QJsonObject report{
            {"ok", false}, {"reason", reason}, {"gamesStarted", gamesStarted_},
            {"rootHwnd", flow::hwndToString(rootHwnd_)},
            {"targetHwnd", flow::hwndToString(targetHwnd_)},
            {"slots", slotsJson(slots_)}, {"rerollsUsed", rerollsUsed_},
            {"shareUsed", shareUsed_}, {"tokens", tokenArray},
            {"advertisement", QJsonObject{
                    {"detected", advertisementDetected_},
                    {"hwnd", flow::hwndToString(advertisementHwnd_)},
                    {"evidence", advertisementEvidence_},
                    {"closedCount", advertisementsClosed_},
                    {"gameRestartRequired", gameRestartRequired_}
            }}
    };
    QFile file(directory.filePath(stem + ".json"));
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write(QJsonDocument(report).toJson(QJsonDocument::Indented));
    }
    writeError(reason + '\n');
}

} // namespace history
