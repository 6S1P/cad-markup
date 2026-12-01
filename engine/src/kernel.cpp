// Kernel-neutral helpers declared in kernel.h.
#include "kernel.h"

#include <cmath>

namespace cad {

Vec3 normalized(Vec3 v) {
  double len = std::sqrt(dot(v, v));
  if (len < 1e-12) return {0, 0, 0};
  return v * (1.0 / len);
}

}  // namespace cad
