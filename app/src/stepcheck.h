// Checks a STEP file in a separate process before the app loads it.
//
// Some STEP files crash OpenCascade while it reads them (an access violation deep in the
// kernel), and a crash in the app's own process takes the whole window and the chat with it.
// So before a STEP file is imported, the engine's command-line tool (cadengine.exe, next to
// the app) loads and meshes it on its own. If that process crashes or hangs, the file is
// refused with a message instead. Results are remembered per file (path, size, date), so a
// file is checked once (passes are kept on disk, in the cache folder, across runs).
#pragma once

#include <QObject>
#include <QString>
#include <functional>
#include <nlohmann/json.hpp>

namespace stepcheck {

// "" if the file is safe to load (or it could not be checked); otherwise why not. Runs the
// helper and waits for it while the app keeps painting (a nested event loop).
QString check(const QString& file);

// The same check without waiting: `done` runs later (in ctx's thread) with "" or why not, and
// the helper's report (bbox, faces...; empty if it has none). Use it for big files (a PCB).
void checkLater(const QString& file, QObject* ctx, std::function<void(QString error, nlohmann::json report)> done);

// Every import feature in a document (not suppressed): checks its file, and suppresses the
// ones that would crash. Returns a message per suppressed feature (empty: all fine).
QStringList guardDocument(nlohmann::ordered_json& doc);

}  // namespace stepcheck
