#include "deferreddeletionqueue.h"
#include "../database.h"
#include "../qtutil.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QFileInfo>
#include <QtCore/QTimer>

DeferredDeletionQueue* DeferredDeletionQueue::forDatabase(Database* db) {
  for (auto* queue : qApp->findChildren<DeferredDeletionQueue*>(QString(),
                                                              Qt::FindDirectChildrenOnly))
    if (queue->_db == db) return queue;
  return new DeferredDeletionQueue(db);
}

DeferredDeletionQueue::DeferredDeletionQueue(Database* db) : QObject(qApp), _db(db) {}

QStringList DeferredDeletionQueue::paths() const {
  QStringList result;
  for (const Entry& entry : _entries) result.append(entry.media.containerPath());
  return result;
}

void DeferredDeletionQueue::enqueue(const QVector<QPair<Media, Media>>& items) {
  if (_flushing) return;
  for (const auto& item : items) {
    const QString path = item.first.containerPath();
    if (_paths.contains(path)) continue;
    Entry entry{item.first, item.second};
    entry.media.setImage(QImage());
    entry.media.setData(QByteArray());
    entry.original.setImage(QImage());
    entry.original.setData(QByteArray());
    _entries.append(entry);
    _paths.insert(path);
  }
  _failures = 0;
  emit changed();
}

void DeferredDeletionQueue::clear() {
  if (_flushing) return;
  _entries.clear();
  _paths.clear();
  _failures = 0;
  emit changed();
}

void DeferredDeletionQueue::flush() {
  if (_flushing || _entries.isEmpty()) return;
  _flushing = true;
  _attempted = 0;
  _failures = 0;
  _total = _entries.size();
  _removedPaths.clear();
  _removedIds.clear();
  emit flushingStarted();
  emit changed();
  QTimer::singleShot(0, this, &DeferredDeletionQueue::flushNext);
}

void DeferredDeletionQueue::flushNext() {
  if (_attempted == _total) {
    if (_db && !_removedIds.isEmpty()) _db->remove(_removedIds.values().toVector());
    _entries.removeIf([this](const Entry& entry) {
      return _removedPaths.contains(entry.media.containerPath());
    });
    for (const QString& path : _removedPaths) _paths.remove(path);
    emit filesRemoved(_removedPaths);
    _flushing = false;
    emit changed();
    emit finished();
    return;
  }

  const Entry& entry = _entries.at(_attempted++);
  const Media& media = entry.media;
  const QString path = media.containerPath();
  bool unchanged = true;
  if (_db && media.id() != 0) {
    const Media current = _db->mediaWithId(media.id());
    unchanged = current.id() == media.id() && current.path() == media.path()
                && current.md5() == media.md5();
  }

  MediaGroup members;
  if (unchanged && _db && media.isArchived()) {
    QString like = _db->toVirtualPath(path);
    like.replace("\\", "\\\\").replace("%", "\\%").replace("_", "\\_");
    members = _db->mediaWithSql("select * from media where path like :path escape '\\'",
                               ":path", like + ":%");
  }

  if (!unchanged || !DesktopHelper::moveToTrash(path) || QFileInfo::exists(path)) {
    ++_failures;
    qWarning() << "deferred deletion failed; file and index were not removed:"
               << logSafePath(path);
  } else {
    _removedPaths.insert(path);
    if (_db) {
      if (media.isArchived()) {
        for (const Media& member : members) _removedIds.insert(member.id());
      } else {
        if (media.id() != 0) _removedIds.insert(media.id());
        if (!entry.original.md5().isEmpty() && media.md5() != entry.original.md5() &&
            !_paths.contains(entry.original.containerPath()))
          _db->addWeed(media, entry.original);
      }
    }
  }
  qInfo("deferred deletion: %d/%d attempted, %d failed", _attempted, _total, _failures);
  emit changed();
  QTimer::singleShot(0, this, &DeferredDeletionQueue::flushNext);
}
