#pragma once

#include "../media.h"
#include <QtCore/QObject>
#include <QtCore/QSet>

class Database;

class DeferredDeletionQueue : public QObject {
  Q_OBJECT

 public:
  static DeferredDeletionQueue* forDatabase(Database* db);

  bool contains(const QString& path) const { return _paths.contains(path); }
  int count() const { return _entries.size(); }
  bool isFlushing() const { return _flushing; }
  int attempted() const { return _attempted; }
  int total() const { return _total; }
  int failures() const { return _failures; }
  QStringList paths() const;

  void enqueue(const QVector<QPair<Media, Media>>& items);
  void clear();
  void flush();

 Q_SIGNALS:
  void changed();
  void flushingStarted();
  void filesRemoved(const QSet<QString>& paths);
  void finished();

 private:
  explicit DeferredDeletionQueue(Database* db);
  void flushNext();

  struct Entry {
    Media media;
    Media original;
  };

  Database* _db;
  QVector<Entry> _entries;
  QSet<QString> _paths;
  QSet<QString> _removedPaths;
  QSet<int> _removedIds;
  bool _flushing = false;
  int _attempted = 0;
  int _total = 0;
  int _failures = 0;
};
