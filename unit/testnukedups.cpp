#include <QtTest/QtTest>
#include <QtCore/QDirIterator>
#include <QtCore/QProcess>
#include <QtCore/QProcessEnvironment>
#include <QtCore/QTemporaryDir>
#include <QtCore/QUuid>
#include <QtGui/QImage>
#include <QtSql/QSqlDatabase>
#include <QtSql/QSqlError>
#include <QtSql/QSqlQuery>
#include <quazip/JlCompress.h>

class TestNukeDups : public QObject {
  Q_OBJECT

  QString _cbird;
  QString _fixtures;

  void makeImage(const QString& path, Qt::GlobalColor color = Qt::red) {
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
    QImage image(128, 96, QImage::Format_RGB32);
    image.fill(color);
    QVERIFY(image.save(path));
  }

  void run(const QString& root, const QStringList& args, const QByteArray& input,
           QByteArray& output, bool success = true, const QString& trash = {}) {
    const QString trashDir = trash.isEmpty() ? QFileInfo(root).dir().filePath("trash") : trash;
    if (trash.isEmpty()) QVERIFY(QDir().mkpath(trashDir));
    QProcess process;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("CBIRD_NO_COLORS", "1");
    env.insert("CBIRD_TRASH_DIR", trashDir);
    process.setProcessEnvironment(env);
    QStringList command{"-headless", "-args", "none", "-use", root};
    command += args;
    process.start(_cbird, command);
    QVERIFY2(process.waitForStarted(), qPrintable(process.errorString()));
    if (!input.isEmpty()) QCOMPARE(process.write(input), input.size());
    process.closeWriteChannel();
    QVERIFY2(process.waitForFinished(30000), qPrintable(process.errorString()));
    output = process.readAllStandardOutput();
    const QByteArray errors = process.readAllStandardError();
    QCOMPARE(process.exitStatus(), QProcess::NormalExit);
    const QByteArray diagnostic = output + errors;
    if (success)
      QVERIFY2(process.exitCode() == 0, diagnostic.constData());
    else
      QVERIFY2(process.exitCode() != 0, diagnostic.constData());
  }

  void index(const QString& root) {
    QByteArray output;
    run(root, {"-create", "-i.fsize", "0", "-i.idxthr", "2",
               "-i.algos", "dct", "-update"}, {}, output);
  }

  void readPaths(const QString& root, QSet<QString>& paths) {
    const QString name = QUuid::createUuid().toString();
    QString error;
    {
      auto db = QSqlDatabase::addDatabase("QSQLITE", name);
      db.setDatabaseName(QDir(root).filePath("_index/media0.db"));
      db.setConnectOptions("QSQLITE_OPEN_READONLY");
      if (!db.open()) {
        error = db.lastError().text();
      } else {
        QSqlQuery query(db);
        if (!query.exec("select path from media"))
          error = query.lastError().text();
        else
          while (query.next()) paths.insert(query.value(0).toString());
      }
      db.close();
    }
    QSqlDatabase::removeDatabase(name);
    QVERIFY2(error.isEmpty(), qPrintable(error));
  }

  void makeArchive(const QString& path, const QStringList& sources) {
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
    QuaZip archive(path);
    QVERIFY(archive.open(QuaZip::mdCreate));
    for (const QString& source : sources)
      QVERIFY(JlCompress::compressFile(&archive, source, QFileInfo(source).fileName()));
    archive.close();
    QCOMPARE(archive.getZipError(), 0);
  }

  int countImages(const QString& dir) {
    QDirIterator files(dir, {"*.png"}, QDir::Files, QDirIterator::Subdirectories);
    int count = 0;
    while (files.hasNext()) {
      files.next();
      ++count;
    }
    return count;
  }

 private slots:
  void initTestCase() {
    _cbird = qEnvironmentVariable("CBIRD_TEST_EXE");
    _fixtures = qEnvironmentVariable("CBIRD_TEST_ROOT");
    QVERIFY(QFileInfo(_cbird).isExecutable());
    QVERIFY(QFileInfo(_fixtures).isDir());
#ifdef Q_OS_WIN
    QVERIFY(QDir::fromNativeSeparators(_fixtures).startsWith("D:/", Qt::CaseInsensitive));
#endif
  }

  void repeatedCleanupAndFolderBoundary_data() {
    QTest::addColumn<bool>("repeat");
    QTest::newRow("until-clean") << true;
    QTest::newRow("legacy-single-pass") << false;
  }

  void repeatedCleanupAndFolderBoundary() {
    QFETCH(bool, repeat);
    QTemporaryDir temp(QDir(_fixtures).filePath("cbird-cleanup-XXXXXX"));
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("media");
    const QString target = QDir(root).filePath("Photos");
    for (const char* name : {"a.png", "b.png", "sub/c.png", "d.png"})
      makeImage(QDir(target).filePath(name));
    makeImage(QDir(root).filePath("Photos-old/sibling.png"), Qt::blue);
    makeImage(QDir(root).filePath("Outside/keeper.png"), Qt::blue);
    index(root);

    const QString command = repeat ? "-nuke-dups-in-until-clean" : "-nuke-dups-in";
    QByteArray output;
    run(root, {command, target}, "y\n", output);
    QCOMPARE(countImages(target), repeat ? 1 : 3);
    QCOMPARE(countImages(temp.filePath("trash")), repeat ? 3 : 1);
    QVERIFY(QFileInfo::exists(QDir(root).filePath("Photos-old/sibling.png")));
    QVERIFY(QFileInfo::exists(QDir(root).filePath("Outside/keeper.png")));
    QSet<QString> paths;
    readPaths(root, paths);
    QCOMPARE(paths.size(), repeat ? 3 : 5);
    QVERIFY(paths.contains("Photos-old/sibling.png"));
    QVERIFY(paths.contains("Outside/keeper.png"));
    QCOMPARE(output.count("proceed [y/N]"), 1);

    if (repeat) {
      for (int pass = 1; pass <= 3; ++pass)
        QVERIFY2(output.contains(QString("pass %1: starting").arg(pass).toUtf8()),
                 output.constData());
      QVERIFY2(output.contains("0 duplicate groups remain"), output.constData());
      QVERIFY2(output.contains("clean after 3 passes; 3 files trashed"), output.constData());
      QFile log(QDir(root).filePath("_index/nuke-dups-in-until-clean.log"));
      QVERIFY(log.open(QFile::ReadOnly));
      const QByteArray recorded = log.readAll();
      QVERIFY(recorded.contains("pass 1: starting"));
      QVERIFY(recorded.contains("pass 3: starting"));
      QVERIFY(recorded.contains("clean after 3 passes; 3 files trashed"));
      log.close();

      run(root, {command, target}, {}, output);
      QVERIFY2(output.contains("clean after 0 passes; 0 files trashed"), output.constData());
      QVERIFY(!output.contains("proceed [y/N]"));
      QCOMPARE(countImages(target), 1);
    }
  }

  void keepsOutsideSurvivor() {
    QTemporaryDir temp(QDir(_fixtures).filePath("cbird-cleanup-XXXXXX"));
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("media");
    const QString target = QDir(root).filePath("Photos");
    for (const char* name : {"a.png", "b.png", "c.png"})
      makeImage(QDir(target).filePath(name));
    makeImage(QDir(root).filePath("Outside/keeper.png"));
    index(root);
    QByteArray output;
    run(root, {"-nuke-dups-in-until-clean", target}, "y\n", output);
    QCOMPARE(countImages(target), 0);
    QCOMPARE(countImages(temp.filePath("trash")), 3);
    QSet<QString> paths;
    readPaths(root, paths);
    QCOMPARE(paths, QSet<QString>{"Outside/keeper.png"});
    QVERIFY(QFileInfo::exists(QDir(root).filePath("Outside/keeper.png")));
  }

  void declinedCleanupPreservesEverything() {
    QTemporaryDir temp(QDir(_fixtures).filePath("cbird-cleanup-XXXXXX"));
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("media");
    const QString target = QDir(root).filePath("Photos");
    makeImage(QDir(target).filePath("a.png"));
    makeImage(QDir(target).filePath("b.png"));
    index(root);
    QByteArray output;
    run(root, {"-nuke-dups-in-until-clean", target}, "n\n", output);
    QCOMPARE(countImages(target), 2);
    QCOMPARE(countImages(temp.filePath("trash")), 0);
    QSet<QString> paths;
    readPaths(root, paths);
    QCOMPARE(paths.size(), 2);
    QVERIFY2(output.contains("cancelled"), output.constData());
  }

  void trashFailurePreservesIndex_data() {
    QTest::addColumn<QString>("command");
    QTest::newRow("until-clean") << "-nuke-dups-in-until-clean";
    QTest::newRow("legacy") << "-nuke-dups-in";
    QTest::newRow("selection") << "-nuke";
  }

  void trashFailurePreservesIndex() {
    QFETCH(QString, command);
    QTemporaryDir temp(QDir(_fixtures).filePath("cbird-cleanup-XXXXXX"));
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("media");
    const QString target = QDir(root).filePath("Photos");
    makeImage(QDir(target).filePath("a.png"));
    makeImage(QDir(target).filePath("b.png"));
    index(root);
    QStringList args{command, target};
    if (command == "-nuke")
      args = {"-select-one", QDir(target).filePath("a.png"), "-nuke"};
    QByteArray output;
    run(root, args, "y\n", output, false, temp.filePath("missing-trash"));
    QCOMPARE(countImages(target), 2);
    QSet<QString> paths;
    readPaths(root, paths);
    QCOMPARE(paths.size(), 2);
    QVERIFY2(output.contains("trash failed"), output.constData());
  }

  void missingSurvivorStopsSafely() {
    QTemporaryDir temp(QDir(_fixtures).filePath("cbird-cleanup-XXXXXX"));
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("media");
    const QString target = QDir(root).filePath("Photos");
    makeImage(QDir(target).filePath("a.png"));
    const QString keeper = QDir(root).filePath("Outside/keeper.png");
    makeImage(keeper);
    index(root);
    QVERIFY(QFile::remove(keeper));
    QByteArray output;
    run(root, {"-nuke-dups-in-until-clean", target}, "y\n", output, false);
    QCOMPARE(countImages(target), 1);
    QSet<QString> paths;
    readPaths(root, paths);
    QCOMPARE(paths.size(), 2);
    QVERIFY2(output.contains("no safe progress"), output.constData());
  }

  void archiveConfirmation_data() {
    QTest::addColumn<bool>("approve");
    QTest::newRow("declined") << false;
    QTest::newRow("approved") << true;
  }

  void archiveConfirmation() {
    QFETCH(bool, approve);
    QTemporaryDir temp(QDir(_fixtures).filePath("cbird-cleanup-XXXXXX"));
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("media");
    const QString target = QDir(root).filePath("Photos");
    const QString red = temp.filePath("seed/red.png");
    const QString green = temp.filePath("seed/green.png");
    makeImage(red);
    makeImage(green, Qt::green);
    const QString archive = QDir(target).filePath("album.zip");
    makeArchive(archive, {red, green});
    makeImage(QDir(root).filePath("Outside/keeper.png"));
    index(root);
    QByteArray output;
    run(root, {"-nuke-dups-in-until-clean", target}, approve ? "y\ny\n" : "y\nn\n",
        output, approve);
    QCOMPARE(QFileInfo::exists(archive), !approve);
    QSet<QString> paths;
    readPaths(root, paths);
    if (approve) {
      QCOMPARE(paths, QSet<QString>{"Outside/keeper.png"});
      QVERIFY(QFileInfo::exists(temp.filePath("trash/album.zip")));
    } else {
      QCOMPARE(paths.size(), 3);
      QVERIFY(paths.contains("Photos/album.zip:red.png"));
      QVERIFY(paths.contains("Photos/album.zip:green.png"));
      QVERIFY2(output.contains("no safe progress"), output.constData());
    }
    QCOMPARE(output.count("trash entire zip?"), 1);
  }

  void archiveSurvivorsStayProtectedAcrossPasses() {
    QTemporaryDir temp(QDir(_fixtures).filePath("cbird-cleanup-XXXXXX"));
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("media");
    const QString target = QDir(root).filePath("Photos");
    const QString red = temp.filePath("seed/red.png");
    const QString green = temp.filePath("seed/green.png");
    const QString blue = temp.filePath("seed/blue.png");
    makeImage(red);
    makeImage(green, Qt::green);
    makeImage(blue, Qt::blue);
    makeArchive(QDir(target).filePath("a.zip"), {red, green});
    makeArchive(QDir(target).filePath("b.zip"), {red, blue});
    makeArchive(QDir(target).filePath("c.zip"), {blue, green});
    index(root);
    QByteArray output;
    run(root, {"-nuke-dups-in-until-clean", target}, "y\na\n", output, false);
    QCOMPARE(QDir(temp.filePath("trash")).entryList({"*.zip"}, QDir::Files).size(), 1);
    QCOMPARE(QDir(target).entryList({"*.zip"}, QDir::Files).size(), 2);
    QSet<QString> paths;
    readPaths(root, paths);
    QCOMPARE(paths.size(), 4);
    QVERIFY2(output.contains("no safe progress"), output.constData());
    QVERIFY(!output.contains("clean after"));
  }
};

QTEST_GUILESS_MAIN(TestNukeDups)
#include "testnukedups.moc"
