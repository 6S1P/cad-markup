// OpenCascade-only access to engine shapes, for code that is OCCT-specific by design
// (the desktop app's OpenCascade 3D viewer). The engine itself never uses this; if the
// kernel is swapped, only the viewer has to change.
#pragma once

#include <TopoDS_Shape.hxx>

#include "kernel.h"

namespace cad {

const TopoDS_Shape& occtShape(const Shape& s);

}  // namespace cad
