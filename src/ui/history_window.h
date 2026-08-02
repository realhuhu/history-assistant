#ifndef HISTORY_UI_HISTORY_WINDOW_H
#define HISTORY_UI_HISTORY_WINDOW_H

#include "auto/controller.h"

#include <QMutex>
#include <QWidget>

#include <atomic>
#include <memory>

class QCloseEvent;
class QCheckBox;
class QComboBox;
class QPlainTextEdit;
class QPushButton;
class QThread;

class HistoryWindow final : public QWidget {
public:
    explicit HistoryWindow(int level = 0, bool continueAfterSuccess = false,
                           double firstRerollMinGain = -1,
                           double lastRerollMinGain = -1,
                           QWidget *parent = nullptr);
    ~HistoryWindow() override;

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    void startAutomation();
    void stopAutomation();
    void automationFinished(const history::AutomationResult &result);
    void appendLog(const QString &text);
    void postLog(const QString &text);
    void updateWindowTitle();

    QComboBox *levelBox_ = nullptr;
    QCheckBox *loopCheck_ = nullptr;
    QPushButton *startButton_ = nullptr;
    QPushButton *stopButton_ = nullptr;
    QPlainTextEdit *logView_ = nullptr;
    QThread *workerThread_ = nullptr;
    QMutex controllerMutex_;
    std::shared_ptr<history::Controller> controller_;
    std::atomic_bool stopPending_{false};
    bool closePending_ = false;
    double firstRerollMinGain_ = -1;
    double lastRerollMinGain_ = -1;
};

#endif // HISTORY_UI_HISTORY_WINDOW_H
