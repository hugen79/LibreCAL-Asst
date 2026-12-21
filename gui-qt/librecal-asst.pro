# LibreCAL electronic calibration GUI for the E5071C (Qt 5.5.1, Windows XP)
# Build with the Qt 5.5.1 mingw492 environment on PATH.
QT += core gui widgets network serialport
CONFIG += c++11
# GUI subsystem: no black console window on launch. The command-line modes (--selftest etc.)
# still work because they attach to the parent console when one exists.
CONFIG -= console
CONFIG += windows
TARGET = librecal-asst
TEMPLATE = app

SOURCES += main.cpp mainwindow.cpp calworker.cpp av3656worker.cpp av3629worker.cpp instrumentreader.cpp scpi.cpp vxi11.cpp selftest.cpp diagqueries.cpp serialcal.cpp solver.cpp coeffcache.cpp
HEADERS += mainwindow.h calworker.h instrumentreader.h scpi.h vxi11.h serialcal.h solver.h thrucheck.h noisolation.h
FORMS += mainwindow.ui

# Application icon: embedded in the .exe (Explorer) and as a Qt resource (window/taskbar).
RESOURCES += resources/icons.qrc
win32: RC_FILE = resources/appicon.rc
