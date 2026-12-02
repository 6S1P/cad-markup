// KiCad boards: a .kicad_pcb becomes a colored STEP assembly through KiCad's own kicad-cli.
//
// kicad-cli is found the way it would be on any PC (KICAD_CLI, PATH, then the KiCad install
// folders); the STEP is exported in the background with tracks, pads and silkscreen, and kept
// in a cache per board file and modification time, so opening a board again is instant.
#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>

namespace kicad {

bool isBoard(const QString& path);  // a .kicad_pcb file

// Full path of kicad-cli, or "" if KiCad isn't installed. `tried` lists where it looked.
QString findCli(QStringList* tried = nullptr);

// A clear message for when kicad-cli can't be found.
QString notFoundMessage();

// Where the STEP for this board, as it is now (its size and date), is (or will be) cached.
QString cachedStep(const QString& board);

struct Export {
  QString step;   // the STEP file (in the cache)
  QString error;  // why there is none
  bool reused = false;  // it was in the cache already
};

// Exports the board's STEP (or reuses the cached one) without blocking; `done` runs in ctx's
// thread. Exports of the same board that overlap share one kicad-cli run.
void exportStep(const QString& board, QObject* ctx, std::function<void(Export)> done);

}  // namespace kicad
