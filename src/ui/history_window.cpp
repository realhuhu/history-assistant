#include "history_window.h"

#include "auto/strategy.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QHBoxLayout>
#include <QMetaObject>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QThread>
#include <QVBoxLayout>

#include <utility>

HistoryWindow::HistoryWindow(int level, bool continueAfterSuccess, QWidget *parent)
    : QWidget(parent), level_(level), continueAfterSuccess_(continueAfterSuccess) {
    setWindowTitle(QString("历史大乱斗助手 - Level %1%2")
                           .arg(level_).arg(continueAfterSuccess_ ? " - 循环" : ""));
    resize(640, 440);

    startButton_ = new QPushButton("开始", this);
    stopButton_ = new QPushButton("结束", this);
    stopButton_->setEnabled(false);

    logView_ = new QPlainTextEdit(this);
    logView_->setReadOnly(true);
    logView_->setPlaceholderText("运行日志将在这里显示");
    logView_->document()->setMaximumBlockCount(3000);

    auto *buttonLayout = new QHBoxLayout;
    buttonLayout->addWidget(startButton_);
    buttonLayout->addWidget(stopButton_);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(buttonLayout);
    layout->addWidget(logView_, 1);
    setLayout(layout);

    connect(startButton_, &QPushButton::clicked, this, [this] { startAutomation(); });
    connect(stopButton_, &QPushButton::clicked, this, [this] { stopAutomation(); });
}

HistoryWindow::~HistoryWindow() {
    stopAutomation();
    if (workerThread_) workerThread_->wait();
}

void HistoryWindow::startAutomation() {
    if (workerThread_) return;

    stopPending_ = false;
    startButton_->setEnabled(false);
    stopButton_->setEnabled(true);
    appendLog(QString("开始运行：Level %1%2。")
                      .arg(level_).arg(continueAfterSuccess_ ? "，无限循环" : ""));

    const auto result = std::make_shared<history::AutomationResult>();
    workerThread_ = QThread::create([this, result] {
        const QString appDirectory = QApplication::applicationDirPath();
        history::Strategy strategy;
        QString error;
        const QString strategyPath = QDir(appDirectory).filePath("strategy_policy.json");
        if (!strategy.load(strategyPath, level_, &error)) {
            postLog("启动失败：" + error);
            result->error = error;
            return;
        }

        history::AutomationOptions options;
        options.modelsDirectory = QDir(appDirectory).filePath("models");
        options.artifactsDirectory = QDir(appDirectory).filePath("logs");
        options.outputDirectory = QDir(appDirectory).filePath("output");
        options.manualWindowFallback = false;
        options.continueAfterSuccess = continueAfterSuccess_;
        options.logSink = [this](const QString &text) { postLog(text); };

        auto controller = std::make_shared<history::Controller>(strategy, std::move(options));
        {
            QMutexLocker locker(&controllerMutex_);
            controller_ = controller;
        }
        if (stopPending_) controller->requestStop();

        if (!controller->discoverWindow(&error)) {
            result->error = error;
            postLog("启动失败：" + error);
        } else {
            postLog("已识别“历史大乱斗”窗口。");
            *result = controller->run();
        }

        {
            QMutexLocker locker(&controllerMutex_);
            controller_.reset();
        }
    });
    QThread *const thread = workerThread_;
    connect(thread, &QThread::finished, this, [this, thread, result] {
        if (workerThread_ != thread) return;
        workerThread_ = nullptr;
        automationFinished(*result);
    });
    connect(workerThread_, &QThread::finished, workerThread_, &QObject::deleteLater);
    workerThread_->start();
}

void HistoryWindow::stopAutomation() {
    if (!workerThread_) return;
    const bool alreadyRequested = stopPending_.exchange(true);
    std::shared_ptr<history::Controller> controller;
    {
        QMutexLocker locker(&controllerMutex_);
        controller = controller_;
    }
    if (controller) controller->requestStop();
    stopButton_->setEnabled(false);
    if (!alreadyRequested) appendLog("正在安全停止……");
}

void HistoryWindow::automationFinished(const history::AutomationResult &result) {
    startButton_->setEnabled(true);
    stopButton_->setEnabled(false);
    stopPending_ = false;

    if (result.error == "收到停止请求") {
        appendLog(QString("任务已停止：完整结算 %1 局，千秋万代 %2 次。")
                          .arg(result.gamesCompleted).arg(result.successes));
    } else if (!result.ok && !result.error.isEmpty()) {
        appendLog(QString("任务停止：%1；完整结算 %2 局，千秋万代 %3 次。")
                          .arg(result.error).arg(result.gamesCompleted).arg(result.successes));
    } else if (result.achieved) {
        appendLog(QString("任务结束：已获得千秋万代，共开始 %1 局；结算截图 %2 张。")
                          .arg(result.gamesStarted).arg(result.gamesCompleted));
    } else if (result.ok) {
        appendLog(QString("任务结束，共开始 %1 局。").arg(result.gamesStarted));
    }

    if (closePending_) close();
}

void HistoryWindow::appendLog(const QString &text) {
    const QString normalized = QString(text).replace("\r\n", "\n").trimmed();
    if (normalized.isEmpty()) return;
    logView_->appendPlainText(normalized);
    logView_->verticalScrollBar()->setValue(logView_->verticalScrollBar()->maximum());
}

void HistoryWindow::postLog(const QString &text) {
    QMetaObject::invokeMethod(this, [this, text] { appendLog(text); }, Qt::QueuedConnection);
}

void HistoryWindow::closeEvent(QCloseEvent *event) {
    if (!workerThread_) {
        event->accept();
        return;
    }
    closePending_ = true;
    stopAutomation();
    event->ignore();
}
