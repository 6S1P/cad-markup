#include "platefea.h"
#include <Eigen/Cholesky>
#include <Eigen/LU>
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

  Matrix2d deformation(const Matrix<double, 6, 1>& u) const {
    Matrix2d f = Matrix2d::Identity();
    for (int j = 0; j < 3; ++j) {
      f.col(0) += B(0, 2 * j) * u.segment<2>(2 * j);
      f.col(1) += B(1, 2 * j + 1) * u.segment<2>(2 * j);
    }
    return f;
  }
};

// Closest proper rotation in the polar decomposition of a 2D deformation.
Matrix2d rotation(const Matrix2d& f) {
  const double x = f.trace(), y = f(1, 0) - f(0, 1);
  Matrix2d r;
  r << x, -y, y, x;
  return r / std::hypot(x, y);
}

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
  std::vector<double> compliance;
  Matrix3d D;
  SimplicialLDLT<SparseMatrix<double>> factor;
  SimplicialLDLT<SparseMatrix<double>> tangent;
  SparseMatrix<double> stiffness;
  std::vector<std::array<int, 36>> slots;
  // Lower bound to try after a failed unshifted factorization. A successful
  // unshifted factorization always wins, even when the last step buckled.
  double lastShift = 0;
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
    compliance.resize(mesh.nodes.size());
    for (auto [edge, count] : edges)
      if (count == 1) {
        boundary.insert(edge.first);
        boundary.insert(edge.second);
        double half = 0.5 * std::sqrt((mesh.nodes[edge.first] - mesh.nodes[edge.second]).norm2());
        compliance[edge.first] += half;
        compliance[edge.second] += half;
      }
    for (int i : boundary)
      if (!fixed[i]) {
        rim.push_back(i);
        // Penalty contact integrates pressure over each node's tributary
        // length. Tiny clipped triangles must not carry an entire point load.
        compliance[i] = 20 * mesh.pitch / (E * mesh.thickness * compliance[i]);
      }
    SparseMatrix<double> K(n, n);
    K.setFromTriplets(entries.begin(), entries.end());
    factor.compute(K);
    if (factor.info() != Success || factor.vectorD().minCoeff() <= 1e-12 * factor.vectorD().maxCoeff() || rim.empty())
      throw std::invalid_argument("Mesh has a disconnected or unsupported region. Try a finer mesh or a different support.");
    stiffness = std::move(K);
  }

  // Cache compliance columns only for nodes the mouse or an obstacle actually touches.
  const VectorXd& column(int dof) {
    auto [it, added] = columns.try_emplace(dof);
    if (added) it->second = factor.solve(VectorXd::Unit(2 * mesh.nodes.size(), dof));
    return it->second;
  }

  // Reuse the sparsity pattern across all Newton iterations. Only the
  // lower triangle is read by LDLT. The original linear factor stays intact.
  void prepareTangent() {
    if (!slots.empty()) return;
    tangent.analyzePattern(stiffness);
    for (const auto& tri : mesh.triangles) {
      auto& index = slots.emplace_back();
      index.fill(-1);
      for (int i = 0; i < 6; ++i)
        for (int j = 0; j < 6; ++j) {
          int a = 2 * tri[i / 2] + i % 2, b = 2 * tri[j / 2] + j % 2;
          if (a >= b && !fixed[a / 2] && !fixed[b / 2])
            index[6 * i + j] = int(&stiffness.coeffRef(a, b) - stiffness.valuePtr());
        }
    }
  }

  // Plane-stress energy per volume = mu ||F-R||^2 + lambda/2 (tr(R^T F)-2)^2.
  // Differentiate the rotation as well as F. A rigid turn stores no energy.
  bool linearize(const VectorXd& u, VectorXd& residual) {
    prepareTangent();
    std::fill_n(stiffness.valuePtr(), stiffness.nonZeros(), 0.);
    for (int i : mesh.fixed) stiffness.coeffRef(2 * i, 2 * i) = stiffness.coeffRef(2 * i + 1, 2 * i + 1) = 1;
    residual.setZero();
    double mu2 = 2 * D(2, 2), lambda = D(0, 1);
    for (size_t k = 0; k < elements.size(); ++k) {
      const auto& e = elements[k];
      const auto& tri = mesh.triangles[k];
      Matrix<double, 6, 1> local, dr, ds;
      for (int j = 0; j < 3; ++j) local.segment<2>(2 * j) = u.segment<2>(2 * tri[j]);
      Matrix2d f = e.deformation(local);
      if (!(f(0, 0) * f(1, 1) - f(0, 1) * f(1, 0) > 0)) return false;
      Matrix2d r = rotation(f);
      double trace = (r.transpose() * f).trace(), stress = lambda * (trace - 2) - mu2;
      Matrix2d P = mu2 * f + stress * r;
      double volume = e.area * mesh.thickness;
      for (int j = 0; j < 3; ++j) {
        Vector2d gradient(e.B(0, 2 * j), e.B(1, 2 * j + 1));
        dr.segment<2>(2 * j) = r * gradient;
        ds.segment<2>(2 * j) << -dr[2 * j + 1], dr[2 * j];
        if (!fixed[tri[j]]) residual.segment<2>(2 * tri[j]) -= volume * (P * gradient);
      }
      for (int i = 0; i < 6; ++i)
        for (int j = 0; j < 6; ++j) {
          int pos = slots[k][6 * i + j];
          if (pos < 0) continue;
          double v = lambda * dr[i] * dr[j] + (stress / trace) * ds[i] * ds[j];
          if (i % 2 == j % 2) v += mu2 * dr.segment<2>(i - i % 2).dot(dr.segment<2>(j - j % 2));
          stiffness.valuePtr()[pos] += volume * v;
        }
    }
    // Stabilize compressive buckling directions only in the search matrix.
    // Residuals and reported stress always use the unmodified energy.
    for (double shift = 0; shift < 1e4; shift = shift ? 10 * shift : std::max(1e-5, lastShift / 10)) {
      if (shift) stiffness.diagonal().array() += shift;
      tangent.factorize(stiffness);
      if (tangent.info() == Success && tangent.vectorD().minCoeff() > 0) {
        lastShift = shift;
        return true;
      }
    }
    return false;
  }

  // A point reaction has a single nonzero entry. In the forward solve only
  // its ancestors in the elimination tree can change. The first row below
  // each diagonal is its parent (the LDLT factor is column-major).
  using Column = std::vector<std::pair<int,double>>;
  Column forward(int dof) const {
    Column column;
    const auto& L = tangent.matrixL().nestedExpression();
    VectorXd v = VectorXd::Zero(L.rows());
    int j = tangent.permutationP().indices()[dof];
    v[j] = 1;
    while (true) {
      column.emplace_back(j, v[j]);
      const int first = L.outerIndexPtr()[j], end = L.outerIndexPtr()[j + 1];
      if (first == end) break;
      for (int k = first; k < end; ++k) v[L.innerIndexPtr()[k]] -= L.valuePtr()[k] * v[j];
      j = L.innerIndexPtr()[first];
    }
    return column;
  }

  // e_i^T K^-1 e_j is a weighted dot product of two sparse L^-1 P columns.
  // Do one back substitution for the combined load, not two per rim node.
  double coupling(const Column& x,const Column& y,const VectorXd& diagonal) const {
    auto a=x.begin(),b=y.begin();
    double sum = 0;
    while(a!=x.end() && b!=y.end()){
      if (a->first < b->first) ++a;
      else if (b->first < a->first) ++b;
      else {
        sum += a->second * b->second / diagonal[a->first];
        ++a;
        ++b;
      }
    }
    return sum;
  }

  Field recover(const VectorXd& u, bool large = false) const {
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
      Vector3d eps = e.B * local;
      if (large) {
        auto f = e.deformation(local);
        Matrix2d stretch = rotation(f).transpose() * f;
        eps << stretch(0, 0) - 1, stretch(1, 1) - 1, stretch(0, 1) + stretch(1, 0);
      }
      Vector3d s = D * eps;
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

// Translate a rim node with the rigid stop before measuring relative slip.
static Point carry(Point p, const Stop& a, const Stop& b) {
  if (a.edges.size() != b.edges.size()) throw std::invalid_argument("Stop topology changed");
  for (size_t i = 0; i < a.edges.size(); ++i) {
    Point v = a.edges[i][1] - a.edges[i][0], w = b.edges[i][1] - b.edges[i][0];
    if (v.norm2() < 1e-12) continue;
    Point q = p - a.edges[i][0];
    return b.edges[i][0] + (w * v.dot(q) + Point{-w.y, w.x} * (v.x * q.y - v.y * q.x)) * (1 / v.norm2());
  }
  return p;
}

Field Plate::bend(const std::vector<Grip>& grips, const std::vector<Stop>& stops, const Field* previous, double friction,
                  const std::vector<Stop>* priorStops) {
  auto& m = *impl_;
  auto& points = m.mesh.nodes;
  const int n = int(points.size());
  if (previous && previous->displacement.size() != points.size()) throw std::invalid_argument("Plate mesh changed");
  if (!(friction >= 0) || !std::isfinite(friction) || (priorStops && priorStops->size() != stops.size()))
    throw std::invalid_argument("Invalid contact data");
  std::vector<Surface> surfaces;
  for (const auto& stop : stops) surfaces.emplace_back(stop);
  // The linear solve only seeds an initially intersecting assembly. All
  // accepted fields are equilibrated on the rotated elements.
  Field seed;
  if (!previous) {
    seed = solve({}, stops);
    if (!seed.converged || (!seed.contacts && grips.empty())) return seed;
  }
  VectorXd u(2 * n), residual(2 * n);
  for (int i = 0; i < n; ++i) {
    Point d = (previous ? previous : &seed)->displacement[i];
    u.segment<2>(2 * i) << d.x, d.y;
  }
  Field failed;
  failed.converged = false;
  const double tol = std::max(0.0002, section().pitch * 0.001);
  std::vector<std::pair<int,int>> candidates;
  if (previous)
    for (const auto& c : previous->reactions)
      if (c.stop >= 0 && c.stop < int(stops.size()) && c.node >= 0 && c.node < n)
        candidates.emplace_back(c.node, c.stop);
  for (int iteration = 0; iteration < 40; ++iteration) {
    if (!m.linearize(u, residual)) return failed;
    VectorXd free = m.tangent.solve(residual), step = free;
    struct Row {
      int node;
      Point dir;
      double target, softness;
      int stop = -1;
      double slip = 0;
      int sliding = 0;
    };
    std::vector<Row> rows;
    for (auto [i, d, k] : grips) {
      if (m.fixed.at(i)) throw std::invalid_argument("Grab a free part of the plate.");
      rows.push_back({i, {1, 0}, d.x - u[2 * i], k > 0 ? 1 / k : 0});
      rows.push_back({i, {0, 1}, d.y - u[2 * i + 1], k > 0 ? 1 / k : 0});
    }
    const int prescribed = int(rows.size());
    const bool frictional = friction > 0 && previous && priorStops;
    // Reuse the contact patch, never a stale normal or reaction. The
    // active-set loop still releases tension and sweeps the entire rim.
    auto contact = [&](int i, int j, Point p, Point d, double gap, Point trial) {
      Point normal = d * (1 / gap);
      Row row{i, normal, normal.dot(trial) + gap - stops[j].clearance, m.compliance[i], j};
      if (frictional) {
        Point anchor = carry(points[i] + previous->displacement[i], priorStops->at(j), stops[j]);
        row.slip = Point{-normal.y, normal.x}.dot(anchor-p);
      }
      return row;
    };
    for (auto [i,j] : candidates) {
      if (stops[j].edges.empty()) continue;
      Point p = points[i] + at(u,i), d = surfaces[j].correction(p,p);
      double gap = std::sqrt(d.norm2());
      if (gap > stops[j].clearance + tol) rows.push_back(contact(i,j,p,d,gap,{}));
    }
    const VectorXd diagonal = m.tangent.vectorD();
    std::map<int,Impl::Column> columns;
    auto column = [&](int dof) -> const Impl::Column& {
      auto [it, added] = columns.try_emplace(dof);
      if (added) it->second = m.forward(dof);
      return it->second;
    };
    std::map<std::pair<int,int>,Matrix2d> blocks;
    auto response = [&](int i,int j) -> const Matrix2d& {
      auto [it,add] = blocks.try_emplace(std::make_pair(i,j));
      if (add)
        for(int x=0;x<2;++x)
          for(int y=0;y<2;++y)
            it->second(x,y) = m.coupling(column(2*i+x),column(2*j+y),diagonal);
      return it->second;
    };
    auto perp = [](Point d) { return Point{-d.y, d.x}; };
    VectorXd forces;
    bool settled = false;
    for (int active = 0; active < 128; ++active) {
      // Eliminate the mesh DOFs. Stick until the tangential reaction
      // reaches the Coulomb cone, then couple it to the normal reaction.
      int nr = int(rows.size());
      std::vector<Row> eq = rows;
      if (frictional)
        for (int i = prescribed; i < nr; ++i) {
          auto& a = rows[i];
          if (!a.sliding) eq.push_back({a.node, perp(a.dir), a.slip, a.softness, i});
        }
      const int size = int(eq.size());
      MatrixXd A(size, size);
      VectorXd b(size);
      step = free;
      for (int i = 0; i < size; ++i) {
        auto& a = eq[i];
        Point d = a.dir + perp(a.dir) * (a.sliding * friction);
        b[i] = a.target - a.dir.dot(at(free, a.node));
        for (int j = 0; j < size; ++j) {
          int k = eq[j].node;
          Vector2d v = response(k,a.node) * Vector2d(d.x,d.y);
          A(j, i) = eq[j].dir.dot({v.x(),v.y()});
        }
        A(i, i) += a.softness;
      }
      if (size) {
        forces = A.partialPivLu().solve(b);
        if (!forces.allFinite() || (A * forces - b).norm() > 1e-5) return failed;
        bool changed = false;
        for (int i = nr; i < size; ++i) {
          int j = eq[i].stop;
          if (std::abs(forces[i]) > friction * std::max(0., forces[j]) + 1e-7) {
            rows[j].sliding = forces[i] > 0 ? 1 : -1;
            changed = true;
          }
        }
        if (changed) continue;
        int release = -1;
        for (int i = prescribed; i < nr; ++i)
          if (forces[i] < -1e-6 && (release < 0 || forces[i] < forces[release])) release = i;
        if (release >= 0) {
          rows.erase(rows.begin() + release);
          continue;
        }
        VectorXd load = VectorXd::Zero(2*n);
        for (int i = 0; i < size; ++i) {
          auto& a = eq[i];
          Point d = (a.dir + perp(a.dir) * (a.sliding * friction)) * forces[i];
          for (auto [j,v] : column(2*a.node)) load[j]+=v*d.x;
          for (auto [j,v] : column(2*a.node+1)) load[j]+=v*d.y;
        }
        load.array() /= diagonal.array();
        m.tangent.matrixU().solveInPlace(load);
        step += m.tangent.permutationPinv()*load;
      }
      if (frictional) {
        bool stick = false;
        for (int i = prescribed; i < nr; ++i) {
          auto& a = rows[i];
          if (!a.sliding) continue;
          double motion = a.slip - perp(a.dir).dot(at(step, a.node));
          if (motion * a.sliding < a.softness * friction * forces[i] - 1e-7) {
            a.sliding = 0;
            stick = true;
          }
        }
        if (stick) continue;
      }
      Row worst{-1, {}, 0, 0};
      double depth = tol;
      for (int j = 0; j < int(stops.size()); ++j) {
        if (stops[j].edges.empty()) continue;
        for (int i : m.rim) {
          Point p = points[i] + at(u, i), q = p + at(step, i);
          Point correction = surfaces[j].correction(q, p);
          double gap = std::sqrt(correction.norm2());
          if (gap <= depth + stops[j].clearance) continue;
          if (std::any_of(rows.begin() + prescribed, rows.end(), [&](const Row& a) { return a.node == i && a.stop == j; }))
            continue;
          depth = gap - stops[j].clearance;
          worst = contact(i,j,p,correction,gap,at(step,i));
        }
      }
      if (worst.node < 0) {
        settled = true;
        if (step.cwiseAbs().maxCoeff() < tol) {
          auto result = m.recover(u + step, true);
          for (int i = 0; i < prescribed; i += 2) result.reaction += std::hypot(forces[i], forces[i + 1]);
          for (int i = prescribed; i < nr; ++i) {
            auto& a = rows[i];
            double shear = a.sliding * friction * forces[i];
            for (int k = nr; k < size; ++k)
              if (eq[k].stop == i) shear = forces[k];
            result.reactions.push_back({a.node, a.stop, a.dir, forces[i], shear});
            result.contactForce += forces[i];
          }
          result.contacts = int(result.reactions.size());
          return result;
        }
        break;
      }
      rows.push_back(worst);
    }
    if (!settled) return failed;
    candidates.clear();
    for (int i = prescribed; i < int(rows.size()); ++i) candidates.emplace_back(rows[i].node, rows[i].stop);
    // Limit rotation per update. Dampen oscillations between nearby facets.
    u += step * std::min(iteration < 7 ? 1. : 0.5, 2. / step.cwiseAbs().maxCoeff());
  }
  return failed;
}
}  // namespace cad::fea
