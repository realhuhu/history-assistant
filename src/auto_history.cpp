#include "auto/controller.h"
#include "auto/strategy.h"

#include <windows.h>

#include <QCoreApplication>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <cstdio>

namespace {

history::Controller *activeController = nullptr;

BOOL WINAPI consoleHandler(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT || event == CTRL_CLOSE_EVENT) {
        if (activeController) activeController->requestStop();
        return TRUE;
    }
    return FALSE;
}

void emitJson(QJsonObject object) {
    const QByteArray line = QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
    fwrite(line.constData(), 1, static_cast<size_t>(line.size()), stdout);
    fflush(stdout);
}

QString valueOption(const QStringList &arguments, const QString &name, const QString &fallback = {}) {
    const int index = arguments.indexOf("--" + name);
    if (index < 0 || index + 1 >= arguments.size()) return fallback;
    return arguments[index + 1];
}

bool intOption(const QStringList &arguments, const QString &name, int *value, QString *error) {
    const QString raw = valueOption(arguments, name);
    if (raw.isEmpty()) return true;
    bool ok = false;
    const int parsed = raw.toInt(&ok);
    if (!ok || parsed < 0) {
        if (error) *error = "参数 --" + name + " 必须是非负整数";
        return false;
    }
    *value = parsed;
    return true;
}

int fail(int exitCode, const QString &message) {
    emitJson({{"ok", false}, {"exitCode", exitCode}, {"error", message}});
    const QByteArray diagnostic = (message + '\n').toUtf8();
    fwrite(diagnostic.constData(), 1, static_cast<size_t>(diagnostic.size()), stderr);
    return exitCode;
}

} // namespace

int main(int argc, char *argv[]) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    SetConsoleCtrlHandler(consoleHandler, TRUE);
    QCoreApplication application(argc, argv);
    application.setApplicationName("auto_history");

    const QStringList arguments = application.arguments();
    const QString appDirectory = QCoreApplication::applicationDirPath();
    if (arguments.contains("--help")) {
        emitJson({
                {"ok", true}, {"command", "help"},
                {"usage", "auto_history.exe [--strategy path] [--models dir] [--artifacts dir] [--max-games n] [--no-pick] [--verbose]"},
                {"validation", "auto_history.exe --validate-data"}
        });
        return 0;
    }

    const QString strategyPath = valueOption(arguments, "strategy", QDir(appDirectory).filePath("strategy_policy.json"));
    history::Strategy strategy;
    QString error;
    if (!strategy.load(strategyPath, &error)) return fail(5, error);
    if (arguments.contains("--validate-data")) {
        QJsonObject output = strategy.metadata();
        output.insert("ok", true);
        output.insert("command", "validate-data");
        output.insert("strategyPath", QDir::toNativeSeparators(strategyPath));
        emitJson(output);
        return 0;
    }

    history::AutomationOptions options;
    options.modelsDirectory = valueOption(arguments, "models", QDir(appDirectory).filePath("models"));
    options.artifactsDirectory = valueOption(arguments, "artifacts", QDir(appDirectory).filePath("logs"));
    options.manualWindowFallback = !arguments.contains("--no-pick");
    options.verbose = arguments.contains("--verbose");
    if (!intOption(arguments, "max-games", &options.maxGames, &error)) return fail(1, error);

    history::Controller controller(strategy, options);
    activeController = &controller;
    if (!controller.discoverWindow(&error)) {
        activeController = nullptr;
        return fail(2, error);
    }
    const history::AutomationResult result = controller.run();
    activeController = nullptr;
    if (options.verbose) {
        emitJson({
                {"ok", result.ok}, {"achieved", result.achieved},
                {"gamesStarted", result.gamesStarted}, {"error", result.error}
        });
    } else {
        const QString summary = result.achieved
                                ? QString("任务结束：已获得千秋万代，共开始 %1 局。\n").arg(result.gamesStarted)
                                : result.ok
                                  ? QString("任务结束：已达到局数上限，共开始 %1 局。\n").arg(result.gamesStarted)
                                  : QString("任务停止：%1\n").arg(result.error);
        const QByteArray output = summary.toUtf8();
        fwrite(output.constData(), 1, static_cast<size_t>(output.size()), stdout);
        fflush(stdout);
    }
    if (result.ok) return 0;
    return result.error == "收到停止请求" ? 130 : 5;
}
