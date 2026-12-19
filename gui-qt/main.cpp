#include "mainwindow.h"
#include "vxi11.h"
#include <QApplication>
#include <QCheckBox>
#include <QSpinBox>
#include <QIcon>
#include <QTimer>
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
    a.setApplicationName("LibreCAL-Asst");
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

    const bool headless = args.contains("--dump-plan") || args.contains("--run-plan");
    MainWindow::setHeadless(headless);
    MainWindow w;
    // --host <ip> pre-selects the instrument, so a shortcut can target a specific analyzer.
    const int h = args.indexOf("--host");
    if (h >= 0 && h + 1 < args.size())
        w.setHost(args.at(h + 1));
    const int portOption = args.indexOf("--port");
    if (portOption >= 0) {
        const int port = args.value(portOption + 1).toInt();
        QSpinBox *field = w.findChild<QSpinBox *>("spPort");
        if (!field || port < 1 || port > 65535) return 2;
        field->setValue(port);
    }

    const int target = args.indexOf("--channel");
    if (target >= 0) {
        const int channel = args.value(target + 1).toInt();
        if (channel < 1 || channel > 64 || !headless) return 2;
        w.setTargetChannel(channel);
    }
    if (args.contains("--dump-plan")) {
        // Diagnostic: read the instrument, print the detected calibration plan and exit. Useful to
        // check what a multi-channel instrument will be asked to calibrate.
        QMetaObject::invokeMethod(&w, "readInstrumentSettingsSync", Qt::DirectConnection);
        const QString text = w.planText();
        int li = args.indexOf("--log");
        if (li >= 0 && li + 1 < args.size()) {
            QFile f(args.at(li + 1));
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream ts(&f);
                ts.setCodec("UTF-8");
                ts << text << "\n";
            }
        }
        attachParentConsole();
        QTextStream out(stdout);
        out << text << "\n";
        return w.hasPlan() ? 0 : 1;
    }

    if (args.contains("--run-plan")) {
        // Headless run of exactly what the Start button does, including the per-channel chain.
        w.setAutoConfirm(true);
        // The temperature gate would otherwise wait for a click; an automated run accepts it.
        if (QCheckBox *allow = w.findChild<QCheckBox *>("chkAllowUnstable"))
            allow->setChecked(true);
        QMetaObject::invokeMethod(&w, "readInstrumentSettingsSync", Qt::DirectConnection);
        QMetaObject::invokeMethod(&w, "startCalibration", Qt::DirectConnection);
        QTimer *poll = new QTimer(&w);
        poll->setInterval(500);
        QObject::connect(poll, &QTimer::timeout, [&w, poll]() {
            if (!w.isBusy()) { poll->stop(); QCoreApplication::exit(w.runSucceeded() ? 0 : 1); }
        });
        poll->start();
        return a.exec();
    }

    w.show();
    return a.exec();
}
