#include "ui/history_window.h"

#include <QApplication>
#include <QFont>
#include <QMessageBox>
#include <QStringList>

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

    HistoryWindow window(level, arguments.contains("--loop"));
    window.show();
    return application.exec();
}
