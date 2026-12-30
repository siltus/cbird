include("pre.pri")

win32 { INCLUDEPATH += ../_win32 }

FILES += $$FILES_INDEX $$FILES_GUI gui/deferreddeletionqueue
RESOURCES += ../src/cbird.qrc ../src/qdarkstyle/dark/darkstyle.qrc ../src/qdarkstyle/light/lightstyle.qrc

DESTDIR = $$clean_path($$_PRO_FILE_PWD_/../_win32/workflow-tests)
OBJECTS_DIR = $$DESTDIR/deferred-obj
MOC_DIR = $$OBJECTS_DIR
RCC_DIR = $$OBJECTS_DIR
UI_DIR = $$OBJECTS_DIR
PRECOMPILED_DIR = $$OBJECTS_DIR

include("post.pri")
