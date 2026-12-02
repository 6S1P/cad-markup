// Checks a STEP file in a separate process before the app loads it.
//
// Some STEP files crash OpenCascade while it reads them (an access violation deep in the
// kernel), and a crash in the app's own process takes the whole window and the chat with it.
// So before a STEP file is imported, the engine's command-line tool (cadengine.exe, next to
// the app) loads and meshes it on its own. If that process crashes or hangs, the file is
// refused with a message instead. Results are remembered per file (path, size, date), so a
// file is checked once.
#pragma once

#include <QString>
#include <nlohmann/json.hpp>

namespace stepcheck {

// "" if the file is safe to load (or it could not be checked); otherwise why not. Runs the
// helper and waits for it while the app keeps painting (a nested event loop).
QString check(const QString& file);

// Every import feature in a document (not suppressed): checks its file, and suppresses the
// ones that would crash. Returns a message per suppressed feature (empty: all fine).
QStringList guardDocument(nlohmann::ordered_json& doc);

}  // namespace stepcheck
