#include "platefea.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>

namespace cad::fea {
namespace {
Vec3 vertex(const Mesh& m, int i) {
  return {m.positions.at(3 * i), m.positions.at(3 * i + 1), m.positions.at(3 * i + 2)};
}
using Span = std::pair<double, double>;
}  // namespace

Plane platePlane(const Mesh& mesh) {
  if (mesh.positions.empty()) throw std::invalid_argument("No solid to mesh");
  double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
  for (size_t i = 0; i < mesh.positions.size(); ++i) {
    lo[i % 3] = std::min(lo[i % 3], double(mesh.positions[i]));
    hi[i % 3] = std::max(hi[i % 3], double(mesh.positions[i]));
  }
  int thin = 0;
  for (int i = 1; i < 3; ++i)
    if (hi[i] - lo[i] < hi[thin] - lo[thin]) thin = i;
  Vec3 axes[] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  Frame f;
  f.normal = axes[thin];
  f.origin = f.normal * (0.5 * (lo[thin] + hi[thin]));
  const int a = (thin + 1) % 3, b = (thin + 2) % 3;
  f.xdir = axes[hi[a] - lo[a] >= hi[b] - lo[b] ? a : b];
  f.ydir = cross(f.normal, f.xdir);
  if (hi[thin] - lo[thin] <= 1e-6 || std::max(hi[a] - lo[a], hi[b] - lo[b]) < 3 * (hi[thin] - lo[thin]))
    throw std::invalid_argument("Choose a flat plate aligned with its local XY, XZ or YZ plane");
  return {f, hi[thin] - lo[thin]};
}

// Union of projected triangles. Sampling each grid interval in eight strips
// keeps outline queries cheap even for imported parts. Holes remain empty.
Section discretize(const Mesh& mesh, const Plane& plane, const std::vector<Point>& mounts, double pitch) {
  std::vector<Point> p;
  double xmin = 1e30, xmax = -1e30, ymin = 1e30, ymax = -1e30;
  for (size_t i = 0; i < mesh.positions.size() / 3; ++i) {
    Point v = plane.project(vertex(mesh, int(i)));
    p.push_back(v);
    xmin = std::min(xmin, v.x);
    xmax = std::max(xmax, v.x);
    ymin = std::min(ymin, v.y);
    ymax = std::max(ymax, v.y);
  }
  const double width = xmax - xmin, height = ymax - ymin;
  if (width <= 0 || height <= 0) throw std::invalid_argument("Empty plate footprint");
  if (pitch <= 0) pitch = std::max(width / 260, std::sqrt(width * height / 55000));
  if (width / pitch > 1000 || height / pitch > 1000 || width * height / (pitch * pitch) > 120000)
    throw std::invalid_argument("Mesh is too large for the live plate preview");
  const int nx = int(std::ceil(width / pitch)) + 3, ny = int(std::ceil(height / pitch)) + 3;
  const double ox = (xmin + xmax - (nx - 1) * pitch) / 2, oy = (ymin + ymax - (ny - 1) * pitch) / 2;
  constexpr int sub = 8;
  std::vector<std::vector<Span>> rows(ny * sub);
  for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
    Point v[3];
    for (int k = 0; k < 3; ++k) v[k] = p.at(mesh.indices[i + k]);
    std::sort(v, v + 3, [](Point a, Point b) { return a.y < b.y; });
    const int first = int(std::ceil((v[0].y - oy) * sub / pitch)), last = int(std::ceil((v[2].y - oy) * sub / pitch));
    for (int r = first; r < last; ++r) {
      double y = oy + r * pitch / sub;
      auto cut = [&](Point a, Point b) { return a.x + (b.x - a.x) * (y - a.y) / (b.y - a.y); };
      double a = cut(v[0], v[2]), b = y < v[1].y ? cut(v[0], v[1]) : cut(v[1], v[2]);
      if (std::isfinite(b)) rows[r].emplace_back(std::min(a, b), std::max(a, b));
    }
  }
  for (auto& row : rows) {
    std::sort(row.begin(), row.end());
    size_t count = 0;
    for (Span s : row) {
      if (!count || s.first > row[count - 1].second + 1e-6)
        row[count++] = s;
      else
        row[count - 1].second = std::max(row[count - 1].second, s.second);
    }
    row.resize(count);
  }
  auto inside = [&](Point v) {
    for (Span s : rows.at(size_t(std::lround((v.y - oy) * sub / pitch)))) {
      if (v.x < s.first) break;
      if (v.x <= s.second) return true;
    }
    return false;
  };
  Section out;
  out.thickness = plane.thickness;
  out.pitch = pitch;
  auto point = [&](int i) { return Point{ox + (i % nx) * pitch, oy + (i / nx) * pitch}; };
  auto append = [&](Point x) {
    out.nodes.push_back(x);
    return int(out.nodes.size() - 1);
  };
  std::vector<int> node(nx * ny, -1);
  for (int i = 0; i < nx * ny; ++i)
    if (inside(point(i))) node[i] = append(point(i));
  // Clip each triangle against the outline. Share cut nodes between neighbors.
  std::map<std::pair<int, int>, int> cuts;
  auto clip = [&](int a, int b) {
    if (node[a] < 0) std::swap(a, b);
    auto [it, added] = cuts.emplace(std::make_pair(a, b), -1);
    if (added) {
      Point x = point(a), y = point(b);
      for (int i = 0; i < 3; ++i) {
        Point mid = (x + y) * 0.5;
        (inside(mid) ? x : y) = mid;
      }
      it->second = append((x + y) * 0.5);
    }
    return it->second;
  };
  auto tri = [&](int a, int b, int c) {
    int poly[4], n = 0;
    const int corners[] = {a, b, c, a};
    for (int k = 0; k < 3; ++k) {
      int u = corners[k], v = corners[k + 1];
      if (node[u] >= 0) poly[n++] = node[u];
      if ((node[u] >= 0) != (node[v] >= 0)) poly[n++] = clip(u, v);
    }
    for (int j = 2; j < n; ++j) out.triangles.push_back({poly[0], poly[j - 1], poly[j]});
  };
  for (int j = 0; j < ny - 1; ++j)
    for (int i = 0; i < nx - 1; ++i) {
      int a = i + j * nx;
      if ((i + j) % 2) {
        tri(a, a + 1, a + nx);
        tri(a + 1, a + nx + 1, a + nx);
      } else {
        tri(a, a + 1, a + nx + 1);
        tri(a, a + nx + 1, a + nx);
      }
    }
  if (out.nodes.size() < 10 || out.nodes.size() > 65000) throw std::invalid_argument("Use a different mesh pitch for this plate");
  std::vector<bool> fixed(out.nodes.size());
  if (mounts.empty()) {
    for (size_t i = 0; i < out.nodes.size(); ++i) fixed[i] = out.nodes[i].x < xmin + pitch;
  } else
    for (Point mount : mounts) {
      double d = 1e30;
      for (Point v : out.nodes) d = std::min(d, (v - mount).norm2());
      const double radius = std::sqrt(d) + 1.5 * pitch;
      for (size_t i = 0; i < fixed.size(); ++i)
        if ((out.nodes[i] - mount).norm2() < radius * radius) fixed[i] = true;
    }
  for (size_t i = 0; i < fixed.size(); ++i)
    if (fixed[i]) out.fixed.push_back(int(i));
  return out;
}

// Intersect a rigid solid with the flexible part's middle plane. Even-odd
// crossing tests on these segments work for holes as well as outer walls.
Stop slice(const Mesh& m, const Plane& plane) {
  Stop stop;
  for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
    std::array<Point, 2> edge;
    int n = 0;
    for (int j = 0; j < 3; ++j) {
      Vec3 a = vertex(m, m.indices[i + j]), b = vertex(m, m.indices[i + (j + 1) % 3]);
      double u = dot(a - plane.frame.origin, plane.frame.normal), v = dot(b - plane.frame.origin, plane.frame.normal);
      if ((u < 0) != (v < 0)) edge[n++] = plane.project(a + (b - a) * (u / (u - v)));
    }
    if (n == 2 && (edge[0] - edge[1]).norm2() > 1e-16) stop.edges.push_back(edge);
  }
  return stop;
}
}  // namespace cad::fea
