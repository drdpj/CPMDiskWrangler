# CP/M Disk Wrangler - Copyright (C) 2026 Daniel Jameson
# Licensed under the GNU General Public License v3 or later (see LICENSE).
QT += widgets
CONFIG += c++17 console
CONFIG -= app_bundle
TARGET = chartest
SOURCES += chartest.cpp ../src/natchars.cpp ../src/natsets.cpp ../src/cpmformat.cpp ../src/cpmfs.cpp \
    ../src/cpmfs_map.cpp ../src/cpmfs_new.cpp \
    ../src/torchfs.cpp ../src/detect.cpp ../src/detect_score.cpp
HEADERS += ../src/natchars.h ../src/natsets.h ../src/cpmformat.h ../src/cpmfs.h ../src/torchfs.h ../src/detect.h \
    ../src/detect_p.h
RESOURCES += ../src/resources.qrc
!include(../core/diskwrangler-dfs.pri): error("core/ is empty: run 'git submodule update --init'")   # the disc image containers and the DFS module (Acorn Z80's catalogue)
