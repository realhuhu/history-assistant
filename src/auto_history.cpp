#include "auto/controller.h"
#include "auto/strategy.h"

#include <windows.h>

#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <cmath>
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

bool doubleOption(const QStringList &arguments, const QString &name, double *value, QString *error) {
    const QString raw = valueOption(arguments, name);
    if (raw.isEmpty()) return true;
    bool ok = false;
    const double parsed = raw.toDouble(&ok);
    if (!ok || !std::isfinite(parsed) || parsed < 0 || parsed > 100) {
        if (error) *error = "参数 --" + name + " 必须是 0 到 100 之间的有限数值";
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
                {"usage", "auto_history.exe [--level 0|1|2] [--first-reroll-min-gain n] [--last-reroll-min-gain n] [--loop] [--output dir] [--strategy path] [--models dir] [--artifacts dir] [--max-games n] [--no-pick] [--verbose]"},
                {"levels", QJsonObject{{"0", "仅50%"}, {"1", "50%或10%"}, {"2", "50%/10%/3%"}}},
                {"rerollParameters", QJsonObject{
                        {"first-reroll-min-gain", "剩余2次时，刷新预期收益/直接选人收益的最低倍率"},
                        {"last-reroll-min-gain", "剩余1次时，刷新预期收益/直接选人收益的最低倍率"}
                }},
                {"validation", "auto_history.exe --validate-data [--level 0|1|2]"}
        });
        return 0;
    }

    const QString strategyPath = valueOption(arguments, "strategy", QDir(appDirectory).filePath("strategy_policy.json"));
    QString error;
    int level = 0;
    if (!intOption(arguments, "level", &level, &error) || level > 2) {
        return fail(1, error.isEmpty() ? "参数 --level 必须是 0、1 或 2" : error);
    }
    history::Strategy strategy;
    if (!strategy.load(strategyPath, level, &error)) return fail(5, error);
    history::RerollParameters rerollParameters = strategy.rerollParameters();
    if (!doubleOption(arguments, "first-reroll-min-gain", &rerollParameters.firstMinGain, &error) ||
        !doubleOption(arguments, "last-reroll-min-gain", &rerollParameters.lastMinGain, &error) ||
        !strategy.setRerollParameters(
                rerollParameters.firstMinGain, rerollParameters.lastMinGain, &error)) {
        return fail(1, error);
    }
    if (arguments.contains("--validate-data")) {
        QJsonObject output = strategy.metadata();
        QStringList emptyLineup;
        for (int position = 0; position < 6; ++position) emptyLineup.append(QString());
        const history::Decision sample = strategy.decide(
                emptyLineup, 2, strategy.factions().first(), 1);
        output.insert("sampleDecision", QJsonObject{
                {"bucket", strategy.factions().first() + "#1"},
                {"action", history::decisionTypeName(sample.type)},
                {"hero", sample.hero}, {"position", sample.positionName},
                {"remainingTargets", sample.remainingTargets}
        });
        if (level == 2) {
            const QStringList lookAheadLineup{"李世民", "", "", "", "", ""};
            const history::Decision lookAhead = strategy.decide(
                    lookAheadLineup, 2, "三代·春秋", 1);
            output.insert("lookAheadSampleDecision", QJsonObject{
                    {"lineup", QJsonArray::fromStringList(lookAheadLineup)},
                    {"bucket", "三代·春秋#1"},
                    {"action", history::decisionTypeName(lookAhead.type)},
                    {"hero", lookAhead.hero}, {"position", lookAhead.positionName},
                    {"remainingTargets", lookAhead.remainingTargets}
            });
        }
        output.insert("ok", true);
        output.insert("command", "validate-data");
        output.insert("strategyPath", QDir::toNativeSeparators(strategyPath));
        emitJson(output);
        return 0;
    }

    history::AutomationOptions options;
    options.modelsDirectory = valueOption(arguments, "models", QDir(appDirectory).filePath("models"));
    options.artifactsDirectory = valueOption(arguments, "artifacts", QDir(appDirectory).filePath("logs"));
    options.outputDirectory = valueOption(arguments, "output", QDir(appDirectory).filePath("output"));
    options.manualWindowFallback = !arguments.contains("--no-pick");
    options.verbose = arguments.contains("--verbose");
    options.continueAfterSuccess = arguments.contains("--loop");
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
                {"gamesStarted", result.gamesStarted}, {"gamesCompleted", result.gamesCompleted},
                {"successes", result.successes}, {"level", level},
                {"firstRerollMinGain", rerollParameters.firstMinGain},
                {"lastRerollMinGain", rerollParameters.lastMinGain},
                {"loop", options.continueAfterSuccess}, {"error", result.error}
        });
    } else {
        const QString summary = result.ok && result.achieved && !options.continueAfterSuccess
                                ? QString("任务结束：已获得千秋万代，共开始 %1 局；结算截图 %2 张。\n")
                                  .arg(result.gamesStarted).arg(result.gamesCompleted)
                                : result.ok
                                  ? QString("任务结束：共开始 %1 局，完整结算 %2 局，千秋万代 %3 次。\n")
                                    .arg(result.gamesStarted).arg(result.gamesCompleted).arg(result.successes)
                                  : QString("任务停止：%1；完整结算 %2 局，千秋万代 %3 次。\n")
                                    .arg(result.error).arg(result.gamesCompleted).arg(result.successes);
        const QByteArray output = summary.toUtf8();
        fwrite(output.constData(), 1, static_cast<size_t>(output.size()), stdout);
        fflush(stdout);
    }
    if (result.ok) return 0;
    return result.error == "收到停止请求" ? 130 : 5;
}
