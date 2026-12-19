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

// The nearest point in the undeformed state may be on the far side of
// a corner or even inside a bore. Linearize on the *approach* side.
Point correction(Point p, const Stop& stop, Point prior) {
  bool inside = false;
  bool priorInside = false;
  double best = 1e100;
  Point delta;
  for (auto [a, b] : stop.edges) {
    Point v = b - a;
    if ((a.y > p.y) != (b.y > p.y) && a.x + v.x * (p.y - a.y) / v.y > p.x) inside = !inside;
    if ((a.y > prior.y) != (b.y > prior.y) && a.x + v.x * (prior.y - a.y) / v.y > prior.x) priorInside = !priorInside;
    if (v.norm2() < 1e-18) continue;
    Point d = a + v * std::clamp((prior - a).dot(v) / v.norm2(), 0., 1.) - prior;
    if (d.norm2() < best) {
      best = d.norm2();
      delta = d;
    }
  }
  if (!inside) return {};
  if (best > 1e-18) {
    Point normal = delta * ((priorInside ? 1. : -1.) / std::sqrt(best));
    double depth = normal.dot(prior + delta - p);
    if (depth > 0) return normal * depth;
  }
  return (prior - p).norm2() > 1e-18 ? correction(p, stop, p) : Point{};
}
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
    for (const Stop& stop : stops) {
      double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
      for (const auto& edge : stop.edges)
        for (Point p : edge) {
          x0 = std::min(x0, p.x);
          x1 = std::max(x1, p.x);
          y0 = std::min(y0, p.y);
          y1 = std::max(y1, p.y);
        }
      for (int i : m.rim) {
        Point p = points[i] + at(u, i);
        if (p.x < x0 || p.x > x1 || p.y < y0 || p.y > y1) continue;
        Point prior = previous && i < int(previous->displacement.size()) ? points[i] + previous->displacement[i] : p;
        Point d = correction(p, stop, prior);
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
