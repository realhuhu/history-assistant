#include "ui/history_window.h"

#include <QApplication>
#include <QFont>

int main(int argc, char *argv[]) {
    QApplication application(argc, argv);
    application.setApplicationName("history_ui");
    application.setFont(QFont("Microsoft YaHei UI", 10));

    HistoryWindow window;
    window.show();
    return application.exec();
}
