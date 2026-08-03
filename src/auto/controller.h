#ifndef HISTORY_AUTO_CONTROLLER_H
#define HISTORY_AUTO_CONTROLLER_H

#include "auto/strategy.h"
#include "flow/ocr.h"

#include <windows.h>

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <functional>

namespace history {

struct AutomationOptions {
    QString modelsDirectory;
    QString artifactsDirectory;
    QString outputDirectory;
    int maxGames = 0;
    bool manualWindowFallback = true;
    bool verbose = false;
    bool continueAfterSuccess = false;
    std::function<void(const QString &)> logSink;
};

struct AutomationResult {
    bool ok = false;
    bool achieved = false;
    int gamesStarted = 0;
    int gamesCompleted = 0;
    int successes = 0;
    QString error;
};

class Controller {
public:
    Controller(const Strategy &strategy, AutomationOptions options);

    bool discoverWindow(QString *error = nullptr);
    AutomationResult run();
    void requestStop();

private:
    struct Snapshot {
        bool ok = false;
        int width = 0;
        int height = 0;
        cv::Mat image;
        QVector<flow::OcrToken> tokens;
        QString error;
    };

    enum class PageKind { Unknown, Home, Game, Policy, Result };
    enum class GameOutcome { Restarted, ResultReady, Fatal };
    enum class HeroPickOutcome { Picked, Restarted, Fatal };

    struct UntilAnyCondition {
        QString name;
        std::function<bool(const Snapshot &)> predicate;
    };

    Snapshot scan();
    bool reconnectRenderer(int timeoutMs, QString *error);
    bool waitFor(const std::function<bool(const Snapshot &)> &predicate,
                 int timeoutMs, Snapshot *snapshot, QString *error);
    int untilAny(const QVector<UntilAnyCondition> &conditions,
                 int timeoutMs, Snapshot *snapshot, QString *error);
    PageKind classify(const Snapshot &snapshot) const;
    bool isAdvertisementPage(const Snapshot &snapshot) const;
    HWND findNativeAdvertisement(QString *evidence = nullptr, QPoint *closePoint = nullptr);
    bool ensureAdvertisementClosed(bool *recovered = nullptr, QString *error = nullptr);
    bool isMidgameStateReset(const Snapshot &snapshot) const;
    bool contains(const Snapshot &snapshot, const QString &text) const;
    const flow::OcrToken *findText(const Snapshot &snapshot, const QString &text,
                                   int minY = -1, int maxY = -1,
                                   bool exact = false) const;
    const flow::OcrToken *findHeroText(const Snapshot &snapshot, const QString &heroName,
                                      const QString &faction, int stroke,
                                      int minY, int maxY, QString *correctedFrom = nullptr) const;
    QString normalized(const QString &text) const;
    void remember(const Snapshot &snapshot);

    bool clickPoint(QPoint point, const QString &label, QString *error);
    bool clickText(const Snapshot &snapshot, const QString &text,
                   QString *error, int minY = -1, int maxY = -1,
                   bool exact = false);
    bool repeatActionUntil(
            Snapshot *snapshot, const QString &label,
            const std::function<bool(const Snapshot &, QString *)> &action,
            const std::function<bool(const Snapshot &)> &predicate,
            int timeoutMs, int retryIntervalMs, QString *error);
    bool clickPointUntil(
            Snapshot *snapshot, QPoint point, const QString &label,
            const std::function<bool(const Snapshot &)> &predicate,
            int timeoutMs, int retryIntervalMs, QString *error);
    bool clickTextUntil(
            Snapshot *snapshot, const QString &text,
            const std::function<bool(const Snapshot &)> &predicate,
            int timeoutMs, int retryIntervalMs, QString *error,
            int minY = -1, int maxY = -1, bool exact = false);
    QPoint scaledPoint(int x, int y) const;
    QPoint positionPoint(int position, const Snapshot &snapshot) const;

    bool ensureHome(Snapshot *snapshot, QString *error);
    bool enterNormalMode(Snapshot *snapshot, QString *error);
    bool startFirstDraw(Snapshot *snapshot, QString *error);
    bool parseBucket(const Snapshot &snapshot, QString *faction, int *stroke) const;
    bool scrollCandidatesToTop(Snapshot *snapshot, QString *error);
    HeroPickOutcome findAndPickHero(const Decision &decision, Snapshot *snapshot, QString *error);
    bool acquireShareReroll(Snapshot *snapshot, QString *error);
    bool performReroll(DecisionType type, Snapshot *snapshot, QString *error);
    bool drawNext(Snapshot *snapshot, QString *error);
    bool choosePolicy(Snapshot *snapshot, QString *error);
    bool restartFromGame(Snapshot *snapshot, QString *error);
    bool restartInvalidatedGame(Snapshot *snapshot, QString *error);
    bool playAgain(Snapshot *snapshot, QString *error);
    GameOutcome playOneGame(Snapshot *snapshot, QString *error);

    bool validateTarget(QString *error) const;
    void resetGameState();
    void emitEvent(const QString &event, QJsonObject details = {}) const;
    void emitConciseEvent(const QString &event, const QJsonObject &details) const;
    void writeOutput(const QString &text) const;
    void writeError(const QString &text) const;
    bool saveCompletedGame(const Snapshot &snapshot, const QString &grade, QString *error) const;
    QString resultGrade(const Snapshot &snapshot) const;
    void saveFailure(const QString &reason, const Snapshot *snapshot = nullptr) const;

    const Strategy &strategy_;
    AutomationOptions options_;
    flow::OcrEngine ocr_;
    HWND rootHwnd_ = nullptr;
    HWND targetHwnd_ = nullptr;
    int clientWidth_ = 414;
    int clientHeight_ = 780;
    QStringList slots_;
    int rerollsUsed_ = 0;
    bool shareUsed_ = false;
    int gamesStarted_ = 0;
    int gamesCompleted_ = 0;
    int successes_ = 0;
    QHash<QString, QPoint> rememberedPoints_;
    bool advertisementDetected_ = false;
    HWND advertisementHwnd_ = nullptr;
    QString advertisementEvidence_;
    int advertisementsClosed_ = 0;
    bool advertisementRecoveryPending_ = false;
    bool gameRestartRequired_ = false;
    std::atomic_bool stopRequested_{false};
};

} // namespace history

#endif // HISTORY_AUTO_CONTROLLER_H
