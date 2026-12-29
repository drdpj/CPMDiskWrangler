# CP/M Disk Wrangler - Copyright (C) 2026 Daniel Jameson
# Licensed under the GNU General Public License v3 or later (see LICENSE).
QT -= gui
CONFIG += c++17 console
CONFIG -= app_bundle
TARGET = detecttest
SOURCES += detecttest.cpp ../src/cpmformat.cpp ../src/cpmfs.cpp ../src/cpmfs_map.cpp ../src/cpmfs_new.cpp \
    ../src/torchfs.cpp \
    ../src/detect.cpp \
    ../src/detect_score.cpp ../src/cpmvolume.cpp ../src/natsets.cpp ../src/viewtext.cpp
HEADERS += ../src/cpmformat.h ../src/cpmfs.h ../src/torchfs.h ../src/detect.h ../src/detect_p.h ../src/cpmvolume.h \
    ../src/natsets.h
RESOURCES += ../src/resources.qrc
!include(../core/diskwrangler-dfs.pri): error("core/ is empty: run 'git submodule update --init'")   # the disc image containers and the DFS module (Acorn Z80's catalogue)
