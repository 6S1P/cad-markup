#include "platefea.h"
#include <Eigen/Cholesky>
#include <Eigen/SparseCholesky>
#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace cad::fea {
using namespace Eigen;
namespace {
struct Element {
  Matrix<double, 3, 6> B;
  double area;
};

struct Constraint {
  int node;
  Point direction;
  double target, softness;
};

Point at(const VectorXd& u, int i) {
  return {u[2 * i], u[2 * i + 1]};
}

// Group nearby cut segments once per pose. Each active-set iteration tests
// many rim nodes against the same (possibly perforated) rigid cross-section.
struct Surface {
  using Edge = std::array<Point, 2>;
  struct Box {
    double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
    int first, end, skip;
    bool misses(Point a, Point b) const {
      return std::max(a.x, b.x) < x0 || std::min(a.x, b.x) > x1 || std::max(a.y, b.y) < y0 || std::min(a.y, b.y) > y1;
    }
  };
  double clearance;
  std::vector<Edge> edges;
  std::vector<Box> boxes;

  explicit Surface(const Stop& stop) : clearance(stop.clearance), edges(stop.edges) { build(0, int(edges.size())); }

  void build(int first, int end) {
    Box box{};
    for (int i = first; i < end; ++i)
      for (auto v : edges[i]) {
        box.x0 = std::min(box.x0, v.x);
        box.y0 = std::min(box.y0, v.y);
        box.x1 = std::max(box.x1, v.x);
        box.y1 = std::max(box.y1, v.y);
      }
    int index = int(boxes.size());
    boxes.emplace_back();
    if (end - first > 8) {
      int mid = (first + end) / 2;
      auto center = [&](const Edge& e) {
        auto c = e[0] + e[1];
        return box.x1 - box.x0 > box.y1 - box.y0 ? c.x : c.y;
      };
      std::nth_element(edges.begin() + first, edges.begin() + mid, edges.begin() + end,
                       [&](const Edge& a, const Edge& b) { return center(a) < center(b); });
      build(first, mid);
      build(mid, end);
    } else {
      box.first = first;
      box.end = end;
    }
    box.skip = int(boxes.size());
    boxes[index] = box;
  }

  template <class Skip, class Visit>
  void query(Skip skip, Visit visit) const {
    for (int k = 0; k < int(boxes.size());) {
      const auto& b = boxes[k++];
      if (skip(b))
        k = b.skip;
      else
        for (int i = b.first; i < b.end; ++i) visit(edges[i][0], edges[i][1]);
    }
  }

  bool inside(Point p) const {
    bool odd = false;
    query([&](const Box& b) { return p.y < b.y0 || p.y >= b.y1 || p.x >= b.x1; },
          [&](Point a, Point b) {
            if ((a.y > p.y) != (b.y > p.y) && a.x + (b.x - a.x) * (p.y - a.y) / (b.y - a.y) > p.x) odd = !odd;
          });
    return odd;
  }

  Point nearest(Point p) const {
    double best = 1e100;
    Point delta;
    query(
        [&](const Box& b) {
          Point q{std::clamp(p.x, b.x0, b.x1), std::clamp(p.y, b.y0, b.y1)};
          return (q - p).norm2() >= best;
        },
        [&](Point a, Point b) {
          Point v = b - a;
          if (v.norm2() < 1e-18) return;
          Point d = a + v * std::clamp((p - a).dot(v) / v.norm2(), 0., 1.) - p;
          if (d.norm2() < best) {
            best = d.norm2();
            delta = d;
          }
        });
    return delta;
  }

  Point correction(Point p, Point prior) const {
    if (boxes.front().misses(p, prior)) return {};
    // Removing the reactions for a trial solve can spring the rim clear
    // through a stop. Sweep to the first entry, including a return into a
    // bore. Sample just along the path to distinguish liftoff at zero gap.
    Point path = p - prior;
    Point start = prior + path * 1e-7;
    if (inside(start)) {
      Point d = nearest(start);
      if (d.norm2() > 1e-24) {
        Point n = d * (1 / std::sqrt(d.norm2()));
        double depth = n.dot(start + d - p);
        if (depth > 0 && (n.dot(path) <= 0 || inside(p))) return n * depth;
      }
      return inside(p) ? nearest(p) : Point{};
    }
    if (path.norm2() < 1e-18) return {};
    double entry = 1;
    Point normal;
    auto cross = [](Point a, Point b) { return a.x * b.y - a.y * b.x; };
    query([&](const Box& b) { return b.misses(start, p); },
          [&](Point a, Point b) {
            Point v = b - a;
            double det = cross(path, v);
            if (std::abs(det) < 1e-12) return;
            double t = cross(a - prior, v) / det;
            if (t <= 1e-7 || t >= entry) return;
            double s = cross(a - prior, path) / det;
            if (s >= 0 && s <= 1) {
              entry = t;
              normal = Point{-v.y, v.x} * (std::copysign(1., det) / std::sqrt(v.norm2()));
            }
          });
    return normal * (normal.dot(path) * (entry - 1));
  }
};
}  // namespace

struct Plate::Impl {
  Section mesh;
  std::vector<Element> elements;
  std::vector<bool> fixed;
  std::vector<int> rim;
  Matrix3d D;
  SimplicialLDLT<SparseMatrix<double>> factor;
  std::map<int, VectorXd> columns;

  Impl(Section section, double E, double nu) : mesh(std::move(section)), fixed(mesh.nodes.size()) {
    if (!(E > 0 && E < 1e9 && nu > -1 && nu < 0.5 && mesh.thickness > 0) || mesh.fixed.size() < 2 || mesh.triangles.empty())
      throw std::invalid_argument("Plate needs elastic properties, positive thickness and at least two supported nodes");
    D << 1, nu, 0, nu, 1, 0, 0, 0, (1 - nu) / 2;
    D *= E / (1 - nu * nu);
    const int n = int(mesh.nodes.size()) * 2;
    std::vector<Triplet<double>> entries;
    entries.reserve(mesh.triangles.size() * 36);
    for (int i : mesh.fixed) {
      if (fixed.at(i)) continue;
      fixed.at(i) = true;
      for (int j : {2 * i, 2 * i + 1}) entries.emplace_back(j, j, 1);
    }
    std::map<std::pair<int, int>, int> edges;
    for (auto tri : mesh.triangles) {
      Point a = mesh.nodes.at(tri[0]), b = mesh.nodes.at(tri[1]), c = mesh.nodes.at(tri[2]);
      double twice = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
      if (!(std::abs(twice) > 1e-14)) throw std::invalid_argument("Degenerate plate element");
      Element element;
      element.area = std::abs(twice) * 0.5;
      for (int i = 0; i < 3; ++i) {
        int j = tri[(i + 1) % 3], k = tri[(i + 2) % 3];
        ++edges[std::minmax(j, k)];
        Point v = (mesh.nodes[j] - mesh.nodes[k]) * (1 / twice);
        element.B.block<3, 2>(0, 2 * i) << v.y, 0, 0, -v.x, -v.x, v.y;
      }
      Matrix<double, 6, 6> K = element.B.transpose() * D * element.B * (mesh.thickness * element.area);
      for (int i = 0; i < 6; ++i)
        for (int j = 0; j < 6; ++j)
          if (!fixed[tri[i / 2]] && !fixed[tri[j / 2]])
            entries.emplace_back(2 * tri[i / 2] + i % 2, 2 * tri[j / 2] + j % 2, K(i, j));
      elements.push_back(element);
    }
    std::set<int> boundary;
    for (auto [edge, count] : edges)
      if (count == 1) {
        boundary.insert(edge.first);
        boundary.insert(edge.second);
      }
    for (int i : boundary)
      if (!fixed[i]) rim.push_back(i);
    SparseMatrix<double> K(n, n);
    K.setFromTriplets(entries.begin(), entries.end());
    factor.compute(K);
    if (factor.info() != Success || factor.vectorD().minCoeff() <= 1e-12 * factor.vectorD().maxCoeff() || rim.empty())
      throw std::invalid_argument("Mesh has a disconnected or unsupported region. Try a finer mesh or a different support.");
  }

  // Cache compliance columns only for nodes the mouse or an obstacle actually touches.
  const VectorXd& column(int dof) {
    auto [it, added] = columns.try_emplace(dof);
    if (added) it->second = factor.solve(VectorXd::Unit(2 * mesh.nodes.size(), dof));
    return it->second;
  }

  Field recover(const VectorXd& u) const {
    Field result;
    size_t n = mesh.nodes.size();
    std::vector<double> weight(n);
    result.stress.resize(n);
    result.strain.resize(n);
    for (size_t i = 0; i < n; ++i) {
      Point d = at(u, int(i));
      result.displacement.push_back(d);
      result.maxMove = std::max(result.maxMove, std::sqrt(d.norm2()));
    }
    for (size_t i = 0; i < elements.size(); ++i) {
      const auto& e = elements[i];
      const auto& tri = mesh.triangles[i];
      Matrix<double, 6, 1> local;
      for (int j = 0; j < 3; ++j) local.segment<2>(2 * j) = u.segment<2>(2 * tri[j]);
      Vector3d eps = e.B * local, s = D * eps;
      double vm = std::sqrt(s[0] * s[0] - s[0] * s[1] + s[1] * s[1] + 3 * s[2] * s[2]);
      double principal = (std::abs(eps[0] + eps[1]) + std::hypot(eps[0] - eps[1], eps[2])) / 2;
      result.energy += 0.5 * mesh.thickness * e.area * eps.dot(s);
      for (int j : tri) {
        weight[j] += e.area;
        result.stress[j] += vm * e.area;
        result.strain[j] += principal * e.area;
      }
    }
    for (size_t i = 0; i < n; ++i) {
      result.stress[i] /= weight[i];
      result.strain[i] /= weight[i];
      result.peakStress = std::max(result.peakStress, result.stress[i]);
    }
    return result;
  }
};

Plate::Plate(Section mesh, double E, double nu) : impl_(std::make_unique<Impl>(std::move(mesh), E, nu)) {}
Plate::~Plate() = default;
const Section& Plate::section() const {
  return impl_->mesh;
}
int Plate::nearest(Point p, const Field* field) const {
  int node = -1;
  double best = 1e100;
  for (size_t i = 0; i < section().nodes.size(); ++i) {
    Point d = section().nodes[i] - p;
    if (field) d = d + field->displacement.at(i);
    if (d.norm2() < best) {
      best = d.norm2();
      node = int(i);
    }
  }
  return node;
}

Field Plate::load(const std::vector<Load>& loads) const {
  VectorXd f = VectorXd::Zero(2 * section().nodes.size());
  for (auto [i, p] : loads)
    if (!impl_->fixed.at(i)) {
      f[2 * i] += p.x;
      f[2 * i + 1] += p.y;
    }
  return impl_->recover(impl_->factor.solve(f));
}

Field Plate::solve(const std::vector<Grip>& grips, const std::vector<Stop>& stops, const Field* previous) {
  auto& m = *impl_;
  if (m.columns.size() > 64) m.columns.clear();
  const auto& points = m.mesh.nodes;
  VectorXd u = VectorXd::Zero(2 * points.size());
  std::vector<Constraint> constraints;
  for (auto [i, d, k] : grips) {
    if (m.fixed.at(i)) throw std::invalid_argument("This point is supported. Grab a free part of the plate.");
    constraints.push_back({i, {1, 0}, d.x, k > 0 ? 1 / k : 0});
    constraints.push_back({i, {0, 1}, d.y, k > 0 ? 1 / k : 0});
  }
  const int prescribed = int(constraints.size());
  VectorXd forces;
  std::vector<Surface> surfaces;
  for (const auto& stop : stops)
    if (!stop.edges.empty()) surfaces.emplace_back(stop);
  bool settled = false;
  // Solve the small contact system C K^-1 C^T. Compression only: release an
  // active contact as soon as it would pull on the plate. No artificial latch.
  for (int iter = 0; iter < 18; ++iter) {
    const int n = int(constraints.size());
    MatrixXd compliance(n, n);
    VectorXd target(n);
    for (int i = 0; i < n; ++i) {
      auto [a, v, t, s] = constraints[i];
      target[i] = t;
      const auto& x = m.column(2 * a);
      const auto& y = m.column(2 * a + 1);
      for (int j = 0; j < n; ++j) {
        int b = constraints[j].node;
        compliance(j, i) = constraints[j].direction.dot(at(x, b) * v.x + at(y, b) * v.y);
      }
      compliance(i, i) += s;
    }
    if (n) {
      LDLT<MatrixXd> solver(compliance);
      if (solver.info() != Success || solver.vectorD().minCoeff() <= 1e-15) break;
      forces = solver.solve(target);
      int release = -1;
      for (int i = prescribed; i < n; ++i)
        if (forces[i] < -1e-7 && (release < 0 || forces[i] < forces[release])) release = i;
      if (release >= 0) {
        constraints.erase(constraints.begin() + release);
        continue;
      }
    }
    u.setZero();
    for (int i = 0; i < n; ++i) {
      auto [a, v, t, s] = constraints[i];
      u += m.column(2 * a) * (forces[i] * v.x) + m.column(2 * a + 1) * (forces[i] * v.y);
    }
    double worst = std::max(0.002, section().pitch * 0.015);
    Constraint next{};
    next.node = -1;
    for (const auto& stop : surfaces) {
      for (int i : m.rim) {
        Point p = points[i] + at(u, i);
        Point prior = previous && i < int(previous->displacement.size()) ? points[i] + previous->displacement[i] : p;
        Point d = stop.correction(p, prior);
        const double gap = std::sqrt(d.norm2());
        if (gap <= worst + stop.clearance) continue;
        Point normal = d * (1 / std::sqrt(d.norm2()));
        next = {i, normal, normal.dot(at(u, i) + d) - stop.clearance, 0};
        worst = gap - stop.clearance;
      }
    }
    if (next.node < 0) {
      settled = true;
      break;
    }
    constraints.push_back(next);
  }
  Field result = m.recover(u);
  result.converged = settled;
  if (settled) {
    result.contacts = int(constraints.size()) - prescribed;
    for (int i = 0; i < prescribed; i += 2) result.reaction += std::hypot(forces[i], forces[i + 1]);
    for (int i = prescribed; i < forces.size(); ++i) result.contactForce += std::max(0., forces[i]);
  }
  return result;
}
}  // namespace cad::fea
