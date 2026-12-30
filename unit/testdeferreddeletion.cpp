#include <QtTest/QtTest>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QRegularExpression>
#include <QtCore/QSettings>
#include <QtCore/QTemporaryDir>
#include <QtCore/QThread>
#include <QtCore/QTimer>
#include <QtGui/QAction>
#include <QtGui/QFontDatabase>
#include <QtGui/QFontMetrics>
#include <QtGui/QPixmap>
#include <QtWidgets/QApplication>
#include <QtWidgets/QLabel>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <quazip/JlCompress.h>

#include <memory>
#include <utility>

#include "database.h"
#include "gui/mediagrouplistwidget.h"
#include "gui/theme.h"
#include "qtutil.h"
#include "scanner.h"

using Viewer = MediaGroupListWidget;

namespace {

QByteArray readFile(const QString& path) {
  QFile file(path);
  if (!file.open(QFile::ReadOnly)) qFatal("Cannot read synthetic fixture");
  return file.readAll();
}

QAction* action(Viewer* viewer, const QString& text) {
  if (!viewer) return nullptr;
  for (QAction* candidate : viewer->actions())
    if (candidate->text() == text) return candidate;
  return nullptr;
}

QListWidgetItem* visibleItem(Viewer* viewer, const QString& name) {
  if (!viewer) return nullptr;
  for (int i = 0; i < viewer->count(); ++i) {
    auto* item = viewer->item(i);
    if (!item->isHidden() && item->toolTip().contains(name)) return item;
  }
  return nullptr;
}

bool selectVisible(Viewer* viewer, const QString& name) {
  auto* item = visibleItem(viewer, name);
  if (!item) return false;
  viewer->clearSelection();
  viewer->setCurrentItem(item);
  item->setSelected(true);
  return true;
}

int pendingCount(Viewer* viewer) {
  if (!viewer) return -1;
  auto* count = viewer->findChild<QLabel*>("queuedDeletionCount");
  if (!count) return -1;
  const auto queued = QRegularExpression("queued[^\\d\\n]*(\\d+)",
      QRegularExpression::CaseInsensitiveOption).match(count->text());
  if (queued.hasMatch()) return queued.captured(1).toInt();
  const auto match = QRegularExpression("\\b(\\d+)\\b").match(count->text());
  return match.hasMatch() ? match.captured(1).toInt() : -1;
}

bool flushAvailable(Viewer* viewer) {
  if (!viewer) return false;
  auto* button = viewer->findChild<QPushButton*>("flushDeletionsButton");
  return button && button->isEnabled();
}

class DialogAnswers : public QObject {
 public:
  bool approveArchive = true;
  QString closeChoice = "cancelPendingClose";
  int archiveQuestions = 0;
  int closeQuestions = 0;
  QString unexpected;

  DialogAnswers() : _baseLoopLevel(QThread::currentThread()->loopLevel()) {
    _timer.setInterval(5);
    connect(&_timer, &QTimer::timeout, this, [this] {
      auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
      if (!box || !box->isVisible()) return;
      if (QThread::currentThread()->loopLevel() <= _baseLoopLevel || _answered.data() == box)
        return;
      _answered = box;

      QPushButton* button = nullptr;
      if (box->objectName() == "pendingDeletionCloseDialog") {
        ++closeQuestions;
        button = box->findChild<QPushButton*>(closeChoice);
      } else if (box->windowTitle() == "Delete Zip Confirmation") {
        ++archiveQuestions;
        button = qobject_cast<QPushButton*>(
            box->button(approveArchive ? QMessageBox::Yes : QMessageBox::No));
      } else if (box->windowTitle() == "Delete File Confirmation"
                 || box->windowTitle() == "Delete Entire Group?"
                 || box->windowTitle() == "Delete All Siblings?") {
        button = qobject_cast<QPushButton*>(box->button(QMessageBox::Yes));
      } else if (box->standardButtons() == QMessageBox::Ok) {
        button = qobject_cast<QPushButton*>(box->button(QMessageBox::Ok));
      }

      if (button) {
        qInfo() << "dialog-answer" << static_cast<const void*>(box)
                << "title" << box->windowTitle() << "objectName" << box->objectName()
                << "loopLevel" << QThread::currentThread()->loopLevel()
                << "baseLoopLevel" << _baseLoopLevel;
        QTest::mouseClick(button, Qt::LeftButton);
      } else {
        unexpected = box->windowTitle();
        box->reject();
      }
    });
    _timer.start();
  }

 private:
  const int _baseLoopLevel;
  QPointer<QMessageBox> _answered;
  QTimer _timer;
};

}

class TestDeferredDeletion : public QObject {
  Q_OBJECT

 public:
  explicit TestDeferredDeletion(const QString& root) : _root(root) {}

 private:
  QString _root;
  std::unique_ptr<QTemporaryDir> _temp;
  std::unique_ptr<Database> _db;
  QVector<QPointer<Viewer>> _viewers;

  QString trashPath() const { return _temp->filePath("trash"); }

  Media image(const QString& relativePath, Qt::GlobalColor color) {
    const QString path = QDir(_db->path()).filePath(relativePath);
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
      qFatal("Cannot create synthetic image directory");
    QImage png(32, 24, QImage::Format_RGB32);
    png.fill(color);
    if (!png.save(path)) qFatal("Cannot save synthetic PNG");
    MediaGroup group{
        Media(path, Media::TypeImage, png.width(), png.height(),
              QString::fromLatin1(QCryptographicHash::hash(
                  readFile(path), QCryptographicHash::Md5).toHex()), 0)};
    _db->add(group);
    return group.first();
  }

  QPointer<Viewer> viewer(const MediaGroupList& groups, int flags = 0) {
    MediaWidgetOptions options;
    options.db = _db.get();
    options.basePath = _db->path();
    options.flags = flags;
    auto* view = new Viewer(groups, options);
    _viewers.append(view);
    view->resize(800, 600);
    view->QWidget::show();
    return view;
  }

  void trigger(Viewer* view, const QString& text) {
    auto* command = action(view, text);
    QVERIFY2(command, qPrintable(text));
    command->trigger();
  }

  void click(Viewer* view, const char* objectName) {
    QVERIFY(view);
    auto* button = view->findChild<QPushButton*>(objectName);
    QVERIFY2(button, objectName);
    QVERIFY(button->isEnabled());
    QTest::mouseClick(button, Qt::LeftButton);
  }

  void verifyEmptyControls(Viewer* view) {
    QVERIFY(view);
    QCOMPARE(pendingCount(view), 0);
    for (const char* name : {"flushDeletionsButton", "clearDeletionQueueButton"}) {
      auto* button = view->findChild<QPushButton*>(name);
      QVERIFY2(button, name);
      QVERIFY(!button->isEnabled());
    }
  }

 private slots:
  void initTestCase() {
    QCOMPARE(QGuiApplication::platformName(), QString("offscreen"));
    Theme::setDefaultStyle("Qt");
    Theme::setup();
  }

  void init() {
    _temp = std::make_unique<QTemporaryDir>(QDir(_root).filePath("case-XXXXXX"));
    QVERIFY(_temp->isValid());
    const QString settingsPath = _temp->filePath("settings.ini");
    qputenv("CBIRD_SETTINGS_FILE", settingsPath.toUtf8());
    QCOMPARE(DesktopHelper::settingsFile(), settingsPath);
    QSettings settings(settingsPath, QSettings::IniFormat);
    QVERIFY(settings.allKeys().isEmpty());
    QVERIFY(QDir().mkpath(trashPath()));
    qputenv("CBIRD_TRASH_DIR", trashPath().toUtf8());
    const QString mediaRoot = _temp->filePath("media");
    QVERIFY(QDir().mkpath(mediaRoot));
    _db = std::make_unique<Database>(mediaRoot);
    _db->setup();
    QCOMPARE(_db->count(), 0);
  }

  void cleanup() {
    for (const auto& view : std::as_const(_viewers)) {
      if (!view) continue;
      QElapsedTimer wait;
      wait.start();
      while (view && pendingCount(view) > 0 && !flushAvailable(view) && wait.elapsed() < 5000)
        QTest::qWait(10);
      if (!view) continue;
      if (pendingCount(view) > 0 && !flushAvailable(view))
        qFatal("Cannot destroy fixture database while deletion is still flushing");
      if (auto* clear = view->findChild<QPushButton*>("clearDeletionQueueButton")) {
        if (clear->isEnabled()) QTest::mouseClick(clear, Qt::LeftButton);
        if (pendingCount(view) != 0)
          qFatal("Cannot destroy fixture database with pending deletion intent");
      }
      delete view.data();
    }
    _viewers.clear();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    _db.reset();
    Database::disconnectAll();
    _temp.reset();
  }

  void enqueueAcrossWindowsAndClearRestoresFiles() {
    const Media keeper = image("keeper.png", Qt::blue);
    const Media pending = image("pending.png", Qt::red);
    const Media other = image("other.png", Qt::green);
    const QByteArray original = readFile(pending.path());
    const QByteArray databaseBefore = readFile(_db->dbPath());
    const MediaGroupList groups{{keeper, pending, other}};
    auto first = viewer(groups);
    auto second = viewer(groups);
    DialogAnswers answers;
    QVERIFY(selectVisible(first, "pending.png"));
    QVERIFY(action(first, "Delete File"));
    QCOMPARE(action(first, "Delete File")->shortcut(), QKeySequence(Qt::Key_D));
    trigger(first, "Delete File");

    QVERIFY(QFileInfo::exists(pending.path()));
    QCOMPARE(readFile(pending.path()), original);
    QCOMPARE(_db->count(), 3);
    QVERIFY(_db->mediaExists(pending.path()));
    QCOMPARE(readFile(_db->dbPath()), databaseBefore);
    QVERIFY(!_db->isWeed(pending));
    QVERIFY(QDir(trashPath()).entryList(QDir::Files).isEmpty());
    QTRY_COMPARE(pendingCount(first), 1);
    QTRY_COMPARE(pendingCount(second), 1);
    QTRY_VERIFY(!visibleItem(first, "pending.png"));
    QTRY_VERIFY(!visibleItem(second, "pending.png"));
    QVERIFY(visibleItem(first, "keeper.png"));
    QVERIFY(visibleItem(second, "other.png"));

    auto late = viewer(groups);
    QTRY_COMPARE(pendingCount(late), 1);
    QVERIFY(!visibleItem(late, "pending.png"));
    click(second, "clearDeletionQueueButton");
    for (const auto& view : {first, second, late}) {
      QTRY_VERIFY(visibleItem(view, "pending.png"));
      verifyEmptyControls(view);
    }
    QCOMPARE(readFile(pending.path()), original);
    QCOMPARE(readFile(_db->dbPath()), databaseBefore);
    QCOMPARE(_db->count(), 3);
    QVERIFY(QDir(trashPath()).entryList(QDir::Files).isEmpty());
    QVERIFY(answers.unexpected.isEmpty());
  }

  void browsingPastLastPairDoesNotFlush() {
    const Media keepA = image("keep-a.png", Qt::blue);
    const Media dropA = image("drop-a.png", Qt::red);
    const Media keepB = image("keep-b.png", Qt::green);
    const Media dropB = image("drop-b.png", Qt::yellow);
    const Media keepC = image("keep-c.png", Qt::cyan);
    const Media dropC = image("drop-c.png", Qt::magenta);
    const MediaGroup drops{dropA, dropB, dropC};
    auto view = viewer({{keepA, dropA}, {keepB, dropB}, {keepC, dropC}});
    DialogAnswers answers;
    for (int i = 0; i < drops.size(); ++i) {
      QVERIFY(view);
      const QString name = QFileInfo(drops[i].path()).fileName();
      QTRY_VERIFY(visibleItem(view, name));
      QVERIFY(selectVisible(view, name));
      trigger(view, i == 0 ? "Delete File" : "Force Delete File");
      QVERIFY(QFileInfo::exists(drops[i].path()));
      QCOMPARE(_db->count(), 6);
      QTRY_COMPARE(pendingCount(view), i + 1);
      QVERIFY(!_db->isWeed(drops[i]));
    }
    QVERIFY(view);
    QVERIFY(view->isVisible());
    auto* empty = view->findChild<QLabel*>("deletionQueueEmpty");
    QVERIFY(empty);
    QVERIFY(empty->isVisible());
    QCOMPARE(answers.closeQuestions, 0);
    QVERIFY(QDir(trashPath()).entryList(QDir::Files).isEmpty());
    auto* flush = view->findChild<QPushButton*>("flushDeletionsButton");
    QVERIFY(flush);
    QCOMPARE(flush->text(), QString("Flush"));
    click(view, "flushDeletionsButton");
    QVERIFY(view);
    QVERIFY(!flushAvailable(view));
    auto* clear = view->findChild<QPushButton*>("clearDeletionQueueButton");
    QVERIFY(clear);
    QVERIFY(!clear->isEnabled());
    trigger(view, "Close Window");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(view);
    QVERIFY(view->isVisible());
    QCOMPARE(answers.closeQuestions, 0);
    QTRY_COMPARE(_db->count(), 3);
    for (const Media& drop : drops) {
      QVERIFY(!QFileInfo::exists(drop.path()));
      QVERIFY(!_db->mediaExists(drop.path()));
      QVERIFY(QFileInfo::exists(QDir(trashPath()).filePath(QFileInfo(drop.path()).fileName())));
      QVERIFY(_db->isWeed(drop));
    }
    for (const Media& keep : {keepA, keepB, keepC}) {
      QVERIFY(QFileInfo::exists(keep.path()));
      QVERIFY(_db->mediaExists(keep.path()));
    }
    QCOMPARE(QDir(trashPath()).entryList(QDir::Files).size(), 3);
    QVERIFY(answers.unexpected.isEmpty());
  }

  void failedFlushKeepsIntentAndRetries_data() {
    QTest::addColumn<bool>("missingSource");
    QTest::newRow("one-success-one-missing-source") << true;
    QTest::newRow("unavailable-trash") << false;
  }

  void failedFlushKeepsIntentAndRetries() {
    QFETCH(bool, missingSource);
    const Media keepA = image("keep-a.png", Qt::blue);
    const Media good = image("good.png", Qt::red);
    const Media keepB = image("keep-b.png", Qt::green);
    const Media retry = image("retry.png", Qt::yellow);
    auto view = viewer({{keepA, good}, {keepB, retry}});
    DialogAnswers answers;
    for (const Media& drop : {good, retry}) {
      QVERIFY(selectVisible(view, QFileInfo(drop.path()).fileName()));
      trigger(view, "Force Delete File");
      QVERIFY(QFileInfo::exists(drop.path()));
    }
    QCOMPARE(pendingCount(view), 2);
    const QString held = _temp->filePath("held.png");
    const QString unavailableTrash = _temp->filePath("unavailable-trash");
    if (missingSource)
      QVERIFY(QFile::rename(retry.path(), held));
    else
      qputenv("CBIRD_TRASH_DIR", unavailableTrash.toUtf8());

    click(view, "flushDeletionsButton");
    QTRY_VERIFY(view);
    QTRY_VERIFY(flushAvailable(view));
    QCOMPARE(_db->count(), missingSource ? 3 : 4);
    QCOMPARE(pendingCount(view), missingSource ? 1 : 2);
    QVERIFY(_db->mediaExists(retry.path()));
    QVERIFY(!_db->isWeed(retry));
    QCOMPARE(_db->mediaExists(good.path()), !missingSource);
    QCOMPARE(_db->isWeed(good), missingSource);
    QVERIFY(view->findChild<QLabel*>("queuedDeletionCount")->text()
                .contains("retry", Qt::CaseInsensitive));
    if (missingSource) {
      QVERIFY(QFileInfo::exists(QDir(trashPath()).filePath("good.png")));
      QVERIFY(QFile::rename(held, retry.path()));
    } else {
      QVERIFY(QFileInfo::exists(good.path()));
      QVERIFY(QFileInfo::exists(retry.path()));
      QVERIFY(QDir(trashPath()).entryList(QDir::Files).isEmpty());
      QVERIFY(QDir().mkpath(unavailableTrash));
    }

    click(view, "flushDeletionsButton");
    QTRY_COMPARE(_db->count(), 2);
    QVERIFY(!_db->mediaExists(good.path()));
    QVERIFY(!_db->mediaExists(retry.path()));
    QVERIFY(_db->isWeed(good));
    QVERIFY(_db->isWeed(retry));
    QVERIFY(!QFileInfo::exists(good.path()));
    QVERIFY(!QFileInfo::exists(retry.path()));
    const QString destination = missingSource ? trashPath() : unavailableTrash;
    QCOMPARE(QDir(destination).entryList(QDir::Files).size(), 2);
    QVERIFY(answers.unexpected.isEmpty());
  }

  void closeCancelThenDiscardPreservesFiles() {
    const Media keep = image("keep.png", Qt::blue);
    const Media pending = image("pending.png", Qt::red);
    const Media other = image("other.png", Qt::green);
    const MediaGroupList groups{{keep, pending, other}};
    auto first = viewer(groups);
    auto second = viewer(groups);
    DialogAnswers answers;
    QVERIFY(selectVisible(first, "pending.png"));
    trigger(first, "Delete File");
    QVERIFY(QFileInfo::exists(pending.path()));
    QCOMPARE(pendingCount(first), 1);

    trigger(first, "Close Window");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(first);
    QVERIFY(first->isVisible());
    QCOMPARE(answers.closeQuestions, 1);
    QCOMPARE(pendingCount(first), 1);
    QVERIFY(!visibleItem(second, "pending.png"));
    QCOMPARE(_db->count(), 3);

    answers.closeChoice = "discardPendingOnClose";
    trigger(first, "Close Window");
    QTRY_VERIFY(!first || !first->isVisible());
    QCOMPARE(answers.closeQuestions, 2);
    QVERIFY(second);
    QTRY_VERIFY(visibleItem(second, "pending.png"));
    verifyEmptyControls(second);
    QVERIFY(QFileInfo::exists(pending.path()));
    QCOMPARE(_db->count(), 3);
    QVERIFY(!_db->isWeed(pending));
    QVERIFY(QDir(trashPath()).entryList(QDir::Files).isEmpty());
    QVERIFY(answers.unexpected.isEmpty());
  }

  void closeFlushOnlyClosesAfterSuccess_data() {
    QTest::addColumn<bool>("failFirst");
    QTest::newRow("successful-close-flush") << false;
    QTest::newRow("failed-close-flush-retry") << true;
  }

  void closeFlushOnlyClosesAfterSuccess() {
    QFETCH(bool, failFirst);
    const Media keep = image("keep.png", Qt::blue);
    const Media pending = image("pending.png", Qt::red);
    const Media other = image("other.png", Qt::green);
    auto view = viewer({{keep, pending, other}});
    DialogAnswers answers;
    answers.closeChoice = "flushPendingOnClose";
    QVERIFY(selectVisible(view, "pending.png"));
    trigger(view, "Delete File");
    QVERIFY(QFileInfo::exists(pending.path()));
    QCOMPARE(_db->count(), 3);
    if (failFirst)
      qputenv("CBIRD_TRASH_DIR", _temp->filePath("missing-trash").toUtf8());
    trigger(view, "Close Window");
    QCOMPARE(answers.closeQuestions, 1);
    if (failFirst) {
      QTRY_VERIFY(view);
      QTRY_VERIFY(flushAvailable(view));
      QVERIFY(view->isVisible());
      QCOMPARE(pendingCount(view), 1);
      QCOMPARE(_db->count(), 3);
      QVERIFY(QFileInfo::exists(pending.path()));
      QVERIFY(!_db->isWeed(pending));
      qputenv("CBIRD_TRASH_DIR", trashPath().toUtf8());
      trigger(view, "Close Window");
      QCOMPARE(answers.closeQuestions, 2);
    }
    QTRY_VERIFY(!view || !view->isVisible());
    QCOMPARE(_db->count(), 2);
    QVERIFY(!_db->mediaExists(pending.path()));
    QVERIFY(!QFileInfo::exists(pending.path()));
    QVERIFY(QFileInfo::exists(QDir(trashPath()).filePath("pending.png")));
    QVERIFY(answers.unexpected.isEmpty());
  }

  void archiveConfirmationDeduplicatesContainerAcrossWindows() {
    const Media keep = image("keep.png", Qt::blue);
    const Media red = image("seed-red.png", Qt::red);
    const Media green = image("seed-green.png", Qt::green);
    const QString zipPath = QDir(_db->path()).filePath("album.zip");
    QuaZip zip(zipPath);
    QVERIFY(zip.open(QuaZip::mdCreate));
    QVERIFY(JlCompress::compressFile(&zip, red.path(), "red.png"));
    QVERIFY(JlCompress::compressFile(&zip, green.path(), "green.png"));
    zip.close();
    QCOMPARE(zip.getZipError(), 0);
    MediaGroup members{
        Media(zipPath + ":red.png", Media::TypeImage, 32, 24, red.md5(), 0),
        Media(zipPath + ":green.png", Media::TypeImage, 32, 24, green.md5(), 0)};
    _db->add(members);
    const QByteArray archiveBefore = readFile(zipPath);
    const MediaGroupList groups{{keep, members[0], members[1]}};
    auto first = viewer(groups);
    auto second = viewer(groups);
    DialogAnswers answers;
    answers.approveArchive = false;
    QVERIFY(selectVisible(first, "red.png"));
    trigger(first, "Delete File");
    QCOMPARE(answers.archiveQuestions, 1);
    QCOMPARE(readFile(zipPath), archiveBefore);
    QCOMPARE(_db->count(), 5);
    verifyEmptyControls(first);
    QVERIFY(visibleItem(second, "green.png"));

    answers.approveArchive = true;
    QVERIFY(selectVisible(first, "red.png"));
    auto* greenItem = visibleItem(first, "green.png");
    QVERIFY(greenItem);
    greenItem->setSelected(true);
    trigger(first, "Force Delete File");
    QCOMPARE(answers.archiveQuestions, 2);
    QCOMPARE(readFile(zipPath), archiveBefore);
    QCOMPARE(_db->count(), 5);
    QTRY_COMPARE(pendingCount(first), 1);
    QTRY_COMPARE(pendingCount(second), 1);
    QVERIFY(!visibleItem(second, "red.png"));
    QVERIFY(!visibleItem(second, "green.png"));
    QVERIFY(QDir(trashPath()).entryList(QDir::Files).isEmpty());

    click(second, "flushDeletionsButton");
    QTRY_COMPARE(_db->count(), 3);
    QVERIFY(!QFileInfo::exists(zipPath));
    QCOMPARE(readFile(QDir(trashPath()).filePath("album.zip")), archiveBefore);
    QCOMPARE(QDir(trashPath()).entryList(QDir::Files).size(), 1);
    for (const Media& member : members) QVERIFY(!_db->mediaExists(member.path()));
    QVERIFY(_db->mediaExists(keep.path()));
    QVERIFY(_db->mediaExists(red.path()));
    QVERIFY(_db->mediaExists(green.path()));
    QVERIFY(answers.unexpected.isEmpty());
  }

  void deleteAllQueuesUniqueSiblingsAcrossGroups() {
    const Media keepA = image("outside/keep-a.png", Qt::blue);
    const Media keepB = image("outside/keep-b.png", Qt::green);
    const Media first = image("siblings/first.png", Qt::red);
    const Media second = image("siblings/second.png", Qt::yellow);
    const Media notShown = image("siblings/not-shown.png", Qt::cyan);
    auto view = viewer({{keepA, first, second}, {keepB, first}});
    DialogAnswers answers;
    QVERIFY(selectVisible(view, "first.png"));
    trigger(view, "Delete All");
    QVERIFY(QFileInfo::exists(first.path()));
    QVERIFY(QFileInfo::exists(second.path()));
    QCOMPARE(_db->count(), 5);
    QTRY_COMPARE(pendingCount(view), 2);
    QVERIFY(QDir(trashPath()).entryList(QDir::Files).isEmpty());
    click(view, "flushDeletionsButton");
    QTRY_COMPARE(_db->count(), 3);
    QVERIFY(!_db->mediaExists(first.path()));
    QVERIFY(!_db->mediaExists(second.path()));
    QVERIFY(_db->mediaExists(notShown.path()));
    QVERIFY(QFileInfo::exists(notShown.path()));
    QVERIFY(QFileInfo::exists(keepA.path()));
    QVERIFY(QFileInfo::exists(keepB.path()));
    QCOMPARE(QDir(trashPath()).entryList(QDir::Files).size(), 2);
    QVERIFY(answers.unexpected.isEmpty());
  }

  void noDeleteAndFolderLockProtectFiles() {
    const Media keep = image("keep.png", Qt::blue);
    const Media locked = image("locked/red.png", Qt::red);
    const Media other = image("locked/green.png", Qt::green);
    const MediaGroupList groups{{keep, locked, other}};
    auto disabled = viewer(groups, MediaWidgetOptions::FlagDisableDelete);
    QVERIFY(selectVisible(disabled, "red.png"));
    for (const char* name : {"Delete File", "Force Delete File", "Delete All", "Replace File"}) {
      auto* command = action(disabled, name);
      QVERIFY(command);
      QVERIFY(!command->isEnabled());
      command->trigger();
    }
    QCOMPARE(_db->count(), 3);
    QVERIFY(QFileInfo::exists(locked.path()));

    auto view = viewer(groups);
    DialogAnswers answers;
    QVERIFY(selectVisible(view, "red.png"));
    trigger(view, "Toggle Folder Lock");
    for (const char* name : {"Delete File", "Force Delete File", "Delete All"})
      trigger(view, name);
    QCOMPARE(_db->count(), 3);
    QVERIFY(QFileInfo::exists(locked.path()));
    QVERIFY(QFileInfo::exists(other.path()));
    verifyEmptyControls(view);
    QVERIFY(QDir(trashPath()).entryList(QDir::Files).isEmpty());
    QVERIFY(selectVisible(view, "red.png"));
    trigger(view, "Toggle Folder Lock");
    trigger(view, "Delete File");
    QVERIFY(QFileInfo::exists(locked.path()));
    QCOMPARE(pendingCount(view), 1);
    click(view, "clearDeletionQueueButton");
    QVERIFY(visibleItem(view, "red.png"));
    QVERIFY(answers.unexpected.isEmpty());
  }

  void replaceFileRemainsImmediate() {
    const Media target = image("target.png", Qt::red);
    const Media replacement = image("replacement.png", Qt::blue);
    const QByteArray targetBefore = readFile(target.path());
    const QByteArray replacementBefore = readFile(replacement.path());
    auto view = viewer({{target, replacement}});
    DialogAnswers answers;
    QVERIFY(selectVisible(view, "target.png"));
    QVERIFY(action(view, "Replace File"));
    QCOMPARE(action(view, "Replace File")->shortcut(), QKeySequence(Qt::Key_F));
    trigger(view, "Replace File");
    QTRY_COMPARE(_db->count(), 1);
    QVERIFY(!QFileInfo::exists(replacement.path()));
    QCOMPARE(readFile(target.path()), replacementBefore);
    QCOMPARE(readFile(QDir(trashPath()).filePath("target.png")), targetBefore);
    QCOMPARE(_db->mediaWithPath(target.path()).id(), replacement.id());
    QVERIFY(answers.unexpected.isEmpty());
  }

  void minimumSizeQueueBarKeyboardAcrossThemeStylesheets() {
    struct RestoreStyleSheet {
      QString original = qApp->styleSheet();
      ~RestoreStyleSheet() { qApp->setStyleSheet(original); }
    } restore;
    struct RestoreApplicationFont {
      QFont original = qApp->font();
      int id = -1;
      ~RestoreApplicationFont() {
        qApp->setFont(original);
        if (id >= 0) QFontDatabase::removeApplicationFont(id);
      }
    } restoreFont;
    restoreFont.id = QFontDatabase::addApplicationFont("C:\\WINDOWS\\Fonts\\segoeui.ttf");
    QVERIFY(restoreFont.id >= 0);
    const QStringList families = QFontDatabase::applicationFontFamilies(restoreFont.id);
    QVERIFY(!families.isEmpty());
    QFont screenshotFont = restoreFont.original;
    screenshotFont.setFamily(families.first());
    qApp->setFont(screenshotFont);
    qInfo() << "screenshot-font" << families;
    const QDir output(qEnvironmentVariable("CBIRD_TEST_ROOT"));
    QFile palettes(output.filePath("queue-bar-enabled-palettes.txt"));
    QVERIFY(palettes.open(QFile::WriteOnly | QFile::Truncate));
    const QByteArray caveat(
        "Bundled Light/Dark application stylesheets, as loaded by Theme::setup().\n"
        "Theme::setup() is one-shot; this scenario does not reinitialize its cached richtext colors.\n"
        "Stylesheet color/background rules may override QPalette or use transparency.\n"
        "These enabled palette pairs are diagnostics, not measured rendered contrast.\n");
    QCOMPARE(palettes.write(caveat), qint64(caveat.size()));

    for (const QString& mode : {QString("Light"), QString("Dark")}) {
      const QString name = mode.toLower();
      const QString resource = ":qdarkstyle/" + name + "/" + name + "style.qss";
      qApp->setStyleSheet(QString::fromUtf8(readFile(resource))
                         + QString::fromUtf8(readFile(":res/cbird.qss")));
      const Media keep = image(name + "-keep.png", Qt::blue);
      const Media pending = image(name + "-pending.png", Qt::red);
      const Media other = image(name + "-other.png", Qt::green);
      const int indexedBefore = _db->count();
      auto view = viewer({{keep, pending, other}});
      view->resize(320, 240);
      view->activateWindow();
      QCoreApplication::processEvents();
      QCOMPARE(view->size(), QSize(320, 240));
      auto* bar = view->findChild<QWidget*>("deletionQueueBar");
      auto* label = view->findChild<QLabel*>("queuedDeletionCount");
      auto* clear = view->findChild<QPushButton*>("clearDeletionQueueButton");
      auto* flush = view->findChild<QPushButton*>("flushDeletionsButton");
      QVERIFY(bar);
      QVERIFY(label);
      QVERIFY(clear);
      QVERIFY(flush);
      const auto glyphsSupported = [&] {
        for (QWidget* control : QList<QWidget*>{label, clear, flush}) {
          const QString text = control == label ? label->text()
              : (control == clear ? clear->text() : flush->text());
          const QFontMetrics metrics(control->font());
          for (QChar character : text)
            if (!character.isSpace() && !metrics.inFont(character)) return false;
        }
        return true;
      };
      const auto fits = [&] {
        const QRect barInWindow(bar->mapTo(view, QPoint()), bar->size());
        if (!view->rect().contains(barInWindow)) return false;
        if (barInWindow.top() > view->viewport()->geometry().top() +
                                    view->fontMetrics().height()) return false;
        if (view->viewport()->height() != view->height() - 2 * view->frameWidth()) return false;
        const QList<QWidget*> controls{label, clear, flush};
        QList<QRect> occupied;
        for (QWidget* control : controls) {
          const QRect rect(control->mapTo(bar, QPoint()), control->size());
          if (!control->isVisible() || rect.isEmpty() || !bar->rect().contains(rect))
            return false;
          for (const QRect& previous : occupied)
            if (previous.intersects(rect)) return false;
          occupied.append(rect);
        }
        return true;
      };
      DialogAnswers answers;
      const QString fileName = QFileInfo(pending.path()).fileName();
      QVERIFY(selectVisible(view, fileName));
      trigger(view, "Delete File");
      QCOMPARE(pendingCount(view), 1);
      QVERIFY(QFileInfo::exists(pending.path()));
      QCOMPARE(_db->count(), indexedBefore);
      QVERIFY(clear->isEnabled());
      QVERIFY(flush->isEnabled());
      clear->setFocus();
      QTRY_VERIFY(clear->hasFocus());
      QCoreApplication::processEvents();
      const QString stem = "queue-bar-" + name + "-320x240-";
      QVERIFY(glyphsSupported());
      QVERIFY(view->grab().save(output.filePath(stem + "queued.png"), "PNG"));

      for (QWidget* control : QList<QWidget*>{label, clear, flush}) {
        QVERIFY(control->isEnabled());
        const bool button = control != label;
        const auto foreground = button ? QPalette::ButtonText : QPalette::WindowText;
        const auto background = button ? QPalette::Button : QPalette::Window;
        const QString pair = QString("%1 %2 enabled=%3 paletteGroup=%4 foreground=%5 background=%6 "
                                     "(QSS override possible; no contrast assertion)\n")
                                 .arg(mode, control->objectName())
                                 .arg(control->isEnabled())
                                 .arg(int(control->palette().currentColorGroup()))
                                 .arg(control->palette().color(foreground)
                                          .name(QColor::HexArgb),
                                      control->palette().color(background)
                                          .name(QColor::HexArgb));
        QCOMPARE(palettes.write(pair.toUtf8()), qint64(pair.toUtf8().size()));
        qInfo().noquote() << pair.trimmed();
      }
      QVERIFY(palettes.flush());
      QVERIFY(bar->mapTo(view, QPoint()).y() <= view->viewport()->geometry().top() +
                                                   view->fontMetrics().height());
      QCOMPARE(view->viewport()->height(), view->height() - 2 * view->frameWidth());
      QTRY_VERIFY(fits());
      view->resize(1000, 600);
      QCoreApplication::processEvents();
      QTRY_VERIFY(fits());
      QVERIFY(view->grab().save(output.filePath(
          "queue-header-" + name + "-1000x600-queued.png"), "PNG"));
      view->resize(320, 240);
      QCoreApplication::processEvents();
      QCOMPARE(view->size(), QSize(320, 240));
      QTRY_VERIFY(fits());
      QTest::keyClick(clear, Qt::Key_Space);
      QTRY_COMPARE(pendingCount(view), 0);
      QTRY_VERIFY(visibleItem(view, fileName));
      verifyEmptyControls(view);
      QCOMPARE(_db->count(), indexedBefore);
      QVERIFY(QFileInfo::exists(pending.path()));
      QVERIFY(QDir(trashPath()).entryList({fileName}, QDir::Files).isEmpty());
      QTRY_VERIFY(fits());
      QVERIFY(glyphsSupported());
      QVERIFY(view->grab().save(output.filePath(stem + "cleared.png"), "PNG"));

      QVERIFY(selectVisible(view, fileName));
      trigger(view, "Delete File");
      QCOMPARE(pendingCount(view), 1);
      flush->setFocus();
      QTRY_VERIFY(flush->hasFocus());
      QTest::keyClick(flush, Qt::Key_Space);
      QTRY_COMPARE(_db->count(), indexedBefore - 1);
      QTRY_COMPARE(pendingCount(view), 0);
      verifyEmptyControls(view);
      QVERIFY(!QFileInfo::exists(pending.path()));
      QVERIFY(QFileInfo::exists(QDir(trashPath()).filePath(fileName)));
      QVERIFY(_db->mediaExists(keep.path()));
      QVERIFY(_db->mediaExists(other.path()));
      QTRY_VERIFY(fits());
      QVERIFY(glyphsSupported());
      QVERIFY(view->grab().save(output.filePath(stem + "flushed.png"), "PNG"));
      QVERIFY(answers.unexpected.isEmpty());
      delete view.data();
    }
  }

  void videoDeletionPreservesIndexUntilFlush() {
    const QString ffmpeg = qEnvironmentVariable("CBIRD_TEST_FFMPEG");
    QVERIFY2(QFileInfo(ffmpeg).isExecutable(),
             "Set CBIRD_TEST_FFMPEG to the existing packaged ffmpeg executable");
    Scanner scanner;
    IndexParams params;
    params.algos = 1 << SearchParams::AlgoVideo;
    params.types = IndexParams::TypeVideo;
    params.decoderThreads = 1;
    params.indexThreads = 1;
    scanner.setIndexParams(params);
    QSet<QString> expected;
    qInfo() << "Initializing Scanner context in empty synthetic media root";
    scanner.scanDirectory(_db->path(), expected);
    scanner.finish();

    const QString selectedPath = QDir(_db->path()).filePath("queued-video.mp4");
    const QString survivorPath = QDir(_db->path()).filePath("survivor-video.mp4");
    QProcess encode;
    encode.setProcessChannelMode(QProcess::MergedChannels);
    qInfo() << "Generating 1 second of synthetic MP4 video";
    encode.start(ffmpeg, {"-hide_banner", "-loglevel", "error", "-nostdin",
                         "-f", "lavfi", "-i", "testsrc2=size=128x96:rate=12",
                         "-t", "1", "-an", "-c:v", "mpeg4", "-f", "mp4", selectedPath});
    QVERIFY2(encode.waitForStarted(), qPrintable(encode.errorString()));
    QVERIFY2(encode.waitForFinished(30000), qPrintable(encode.errorString()));
    const QByteArray output = encode.readAllStandardOutput();
    QCOMPARE(encode.exitStatus(), QProcess::NormalExit);
    QVERIFY2(encode.exitCode() == 0, output.constData());
    QVERIFY(QFileInfo(selectedPath).size() > 0);
    QVERIFY(QFile::copy(selectedPath, survivorPath));

    MediaGroup videos;
    for (const QString& path : {selectedPath, survivorPath}) {
      qInfo() << "Indexing synthetic video" << videos.size() + 1 << "of 2";
      const IndexResult result = scanner.processVideoFile(path);
      QVERIFY(result.ok);
      QCOMPARE(result.media.type(), Media::TypeVideo);
      QVERIFY(result.media.width() > 0);
      QVERIFY(result.media.height() > 0);
      QVERIFY(!result.media.videoIndex().isEmpty());
      videos.append(result.media);
    }
    _db->add(videos);
    QCOMPARE(_db->count(), 2);
    const Media selected = _db->mediaWithPath(selectedPath);
    const Media survivor = _db->mediaWithPath(survivorPath);
    QVERIFY(selected.isValid());
    QVERIFY(survivor.isValid());
    const QString selectedIndex = QDir(_db->videoPath()).filePath(
        QString::number(selected.id()) + ".vdx");
    const QString survivorIndex = QDir(_db->videoPath()).filePath(
        QString::number(survivor.id()) + ".vdx");
    for (const QString& path : {selectedIndex, survivorIndex}) {
      QVERIFY(VideoIndex::isValid(path));
      VideoIndex persisted;
      persisted.load(path);
      QVERIFY(!persisted.isEmpty());
    }
    const QByteArray selectedBefore = readFile(selectedPath);
    const QByteArray survivorBefore = readFile(survivorPath);
    const QByteArray selectedIndexBefore = readFile(selectedIndex);
    const QByteArray survivorIndexBefore = readFile(survivorIndex);
    const QByteArray databaseBefore = readFile(_db->dbPath());

    auto view = viewer({{selected, survivor}});
    QCOMPARE(view->count(), 2);
    QVERIFY(visibleItem(view, "survivor-video.mp4"));
    QVERIFY(selectVisible(view, "queued-video.mp4"));
    DialogAnswers answers;
    trigger(view, "Delete File");
    QCOMPARE(pendingCount(view), 1);
    QVERIFY(!visibleItem(view, "queued-video.mp4"));
    QCOMPARE(_db->count(), 2);
    QVERIFY(_db->mediaExists(selectedPath));
    QVERIFY(_db->mediaExists(survivorPath));
    QCOMPARE(readFile(selectedPath), selectedBefore);
    QCOMPARE(readFile(survivorPath), survivorBefore);
    QCOMPARE(readFile(selectedIndex), selectedIndexBefore);
    QCOMPARE(readFile(survivorIndex), survivorIndexBefore);
    QCOMPARE(readFile(_db->dbPath()), databaseBefore);
    QVERIFY(QDir(trashPath()).entryList(QDir::Files).isEmpty());

    click(view, "flushDeletionsButton");
    QTRY_COMPARE(_db->count(), 1);
    QVERIFY(!_db->mediaExists(selectedPath));
    QVERIFY(!QFileInfo::exists(selectedPath));
    QVERIFY(!QFileInfo::exists(selectedIndex));
    QCOMPARE(readFile(QDir(trashPath()).filePath("queued-video.mp4")), selectedBefore);
    QCOMPARE(QDir(trashPath()).entryList(QDir::Files).size(), 1);
    QCOMPARE(_db->mediaWithPath(survivorPath).id(), survivor.id());
    QCOMPARE(readFile(survivorPath), survivorBefore);
    QCOMPARE(readFile(survivorIndex), survivorIndexBefore);
    QVERIFY(VideoIndex::isValid(survivorIndex));
    QVERIFY(answers.unexpected.isEmpty());
  }
};

int main(int argc, char** argv) {
  if (qgetenv("QT_QPA_PLATFORM") != "offscreen") {
    qCritical("QT_QPA_PLATFORM=offscreen is required; desktop execution is forbidden");
    return 2;
  }
  const QString fixtures = qEnvironmentVariable("CBIRD_TEST_ROOT");
  if (!QFileInfo(fixtures).isDir()
      || !QDir::fromNativeSeparators(QFileInfo(fixtures).absoluteFilePath())
              .startsWith("D:/", Qt::CaseInsensitive)) {
    qCritical("CBIRD_TEST_ROOT must name an existing disposable fixture directory on D:");
    return 2;
  }
  QTemporaryDir session(QDir(fixtures).filePath("deferred-session-XXXXXX"));
  if (!session.isValid()) return 2;
  const QString state = session.filePath("state");
  if (!QDir().mkpath(state)) return 2;
  for (const char* name : {"TEMP", "TMP", "APPDATA", "LOCALAPPDATA",
                           "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "HOME", "USERPROFILE"})
    qputenv(name, state.toUtf8());
  qputenv("CBIRD_SETTINGS_FILE", session.filePath("settings.ini").toUtf8());
  qputenv("CBIRD_TRASH_DIR", session.filePath("trash").toUtf8());
  qunsetenv("CBIRD_THEME_TOOLBOX");
  qunsetenv("BENCHMARK_LISTWIDGET");
  QApplication app(argc, argv);
  app.setApplicationName("cbird-deferred-deletion-test");
  app.setQuitOnLastWindowClosed(false);
  TestDeferredDeletion test(session.path());
  return QTest::qExec(&test, argc, argv);
}

#include "testdeferreddeletion.moc"
