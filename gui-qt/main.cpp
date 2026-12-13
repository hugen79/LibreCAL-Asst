#include "mainwindow.h"
#include "vxi11.h"
#include <QApplication>
#include <QIcon>
#include <QStringList>
#include <QTextStream>
#include <QFile>

#ifdef Q_OS_WIN
#  include <windows.h>
#  include <cstdio>
// The exe is linked as a GUI subsystem binary so double-clicking never shows a black console.
// When a command-line mode is requested and a console already exists (started from cmd.exe or a
// script), attach to it so the output is visible.
static void attachParentConsole()
{
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) {
        // no parent console: allocate one so redirected output has somewhere to go
        AllocConsole();
    }
    freopen("CONOUT$", "w", stdout);
    freopen("CONOUT$", "w", stderr);
}
#else
static void attachParentConsole() {}
#endif

int vxiSelfTest(const QStringList &args, QTextStream &out);

int main(int argc, char *argv[])
{
    QApplication a(argc, argv);
    // Used by QSettings to remember the last instrument address (HKCU\Software\...).
    a.setOrganizationName("Librecal");
    a.setApplicationName("Librecal-ENA");
    a.setWindowIcon(QIcon(":/icons/librecal.ico"));   // taskbar / title bar icon
    QStringList args = QApplication::arguments();
    if (args.contains("--selftest")) {
        // A GUI-subsystem binary has no console of its own. When run from a terminal, attach to
        // that one; when run from a script with redirected output, the inherited handles are
        // already usable. Writing to a file works in both cases, so --log is also offered.
        attachParentConsole();
        QTextStream out(stdout);
        int idx = args.indexOf("--log");
        if (idx >= 0 && idx + 1 < args.size()) {
            static QFile logFile(args.at(idx + 1));
            if (logFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream fileOut(&logFile);
                int rc = vxiSelfTest(args, fileOut);
                fileOut.flush();
                logFile.close();
                return rc;
            }
        }
        return vxiSelfTest(args, out);
    }

    MainWindow w;
    // --host <ip> pre-selects the instrument, so a shortcut can target a specific analyzer.
    const int h = args.indexOf("--host");
    if (h >= 0 && h + 1 < args.size())
        w.setHost(args.at(h + 1));
    w.show();
    return a.exec();
}
