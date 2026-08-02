#include "ui/history_window.h"

#include <QApplication>
#include <QFont>
#include <QMessageBox>
#include <QStringList>

#include <cmath>

namespace {

bool gainOption(const QStringList &arguments, const QString &name,
                double *value, QString *error) {
    const int index = arguments.indexOf("--" + name);
    if (index < 0) return true;
    bool ok = false;
    const double parsed = index + 1 < arguments.size()
                          ? arguments[index + 1].toDouble(&ok) : -1;
    if (!ok || !std::isfinite(parsed) || parsed < 0 || parsed > 100) {
        if (error) *error = "--" + name + " 必须是 0 到 100 之间的有限数值";
        return false;
    }
    *value = parsed;
    return true;
}

} // namespace

int main(int argc, char *argv[]) {
    QApplication application(argc, argv);
    application.setApplicationName("history_ui");
    application.setFont(QFont("Microsoft YaHei UI", 10));

    const QStringList arguments = application.arguments();
    int level = 0;
    const int levelIndex = arguments.indexOf("--level");
    if (levelIndex >= 0) {
        bool ok = false;
        if (levelIndex + 1 < arguments.size()) level = arguments[levelIndex + 1].toInt(&ok);
        if (!ok || level < 0 || level > 2) {
            QMessageBox::critical(nullptr, "参数错误", "--level 必须是 0、1 或 2");
            return 1;
        }
    }

    double firstRerollMinGain = -1;
    double lastRerollMinGain = -1;
    QString parameterError;
    if (!gainOption(arguments, "first-reroll-min-gain", &firstRerollMinGain, &parameterError) ||
        !gainOption(arguments, "last-reroll-min-gain", &lastRerollMinGain, &parameterError)) {
        QMessageBox::critical(nullptr, "参数错误", parameterError);
        return 1;
    }

    HistoryWindow window(level, arguments.contains("--loop"),
                         firstRerollMinGain, lastRerollMinGain);
    window.show();
    return application.exec();
}
