// Geometry kernel interface. The rebuild engine talks only to this interface, so the
// kernel (OpenCascade today) can be swapped for another one later without touching the
// feature tree, the file format or the apps.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace cad {

struct Vec2 {
  double x = 0, y = 0;
};

struct Vec3 {
  double x = 0, y = 0, z = 0;
};

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
Vec3 normalized(Vec3 v);

// A sketch plane: origin plus right-handed axes (ydir = normal x xdir).
struct Frame {
  Vec3 origin;
  Vec3 xdir{1, 0, 0};
  Vec3 ydir{0, 1, 0};
  Vec3 normal{0, 0, 1};
  Vec3 toWorld(Vec2 p) const { return origin + xdir * p.x + ydir * p.y; }
  Vec2 toLocal(Vec3 p) const { Vec3 d = p - origin; return {dot(d, xdir), dot(d, ydir)}; }
};

// One closed loop of a sketch, in plane coordinates.
struct Segment {
  enum class Kind { Line, Arc } kind = Kind::Line;
  Vec2 a, b;    // start, end
  Vec2 mid;     // a point on the arc (arcs only)
};
struct Loop {
  bool circle = false;  // full circle: uses center + radius, no segments
  Vec2 center;
  double radius = 0;
  std::vector<Segment> segments;
};
struct Profile {
  Frame frame;
  std::vector<Loop> loops;  // nesting decides outer boundaries and holes
};

enum class SurfaceKind { Plane, Cylinder, Cone, Sphere, Torus, Other };
enum class CurveKind { Line, Circle, Other };

struct FaceInfo {
  SurfaceKind kind = SurfaceKind::Other;
  Vec3 normal;      // outward normal (planes)
  Vec3 axis;        // axis direction (cylinders, cones)
  Vec3 center;      // a point on the axis (cylinders, cones)
  double radius = 0;
  Vec3 centroid;
  double area = 0;
  std::array<Vec3, 2> bounds{};
};

struct EdgeInfo {
  CurveKind kind = CurveKind::Other;
  Vec3 dir;         // line direction, or circle axis
  Vec3 center;      // circle center
  double radius = 0;
  Vec3 mid;         // middle point of the edge
  double length = 0;
  std::array<Vec3, 2> bounds{};
  std::vector<int> faces;  // indices of the faces this edge borders
  bool seam = false;       // seam of a closed surface or a degenerate edge: rules never pick it
};

// Mass properties of a solid (SolidWorks' Mass Properties): mm, mm², mm³, and the moments of
// inertia per unit density (mm⁵) about the center of mass, along the world axes.
struct MassProps {
  double volume = 0, area = 0;
  Vec3 centroid;
  std::array<double, 6> inertia{};  // Ixx, Iyy, Izz, Ixy, Ixz, Iyz
  std::array<double, 3> principal{};  // principal moments, small to large
};

// Common materials and their density in g/cm³ (the document's or a part's "material").
struct Material { const char* name; double density; };
inline const std::vector<Material>& materials() {
  static const std::vector<Material> m = {
      {"Aluminum 6061", 2.70}, {"Aluminum 7075", 2.81}, {"Stainless steel 316", 8.00}, {"Steel 1018", 7.87},
      {"Titanium Ti-6Al-4V", 4.43}, {"Brass", 8.50}, {"Copper", 8.96}, {"ABS", 1.04}, {"PLA", 1.24},
      {"PETG", 1.27}, {"Nylon (PA12)", 1.01}, {"Polycarbonate", 1.20}, {"Acetal (POM)", 1.41},
      {"Acrylic (PMMA)", 1.18}, {"Silicone", 1.10}, {"FR-4", 1.85},
      {"Carbon fiber (quasi-isotropic)", 1.55}};
  return m;
}
inline double densityOf(const std::string& material) {
  for (const auto& m : materials())
    if (material == m.name) return m.density;
  return 0;
}

// A drawing view (SolidWorks drawings): the solid's edges seen along a direction, flattened to
// 2D (mm, x right, y up), split into visible and hidden lines.
struct View2D {
  std::vector<std::vector<std::array<double, 2>>> visible, hidden;
  std::array<double, 4> box{};  // xmin, ymin, xmax, ymax of the visible lines
  std::vector<std::vector<std::array<double, 2>>> cut;  // section views: the cut face's edges (to hatch)
};

struct Mesh {
  std::vector<float> positions;   // xyz per vertex
  std::vector<float> normals;     // xyz per vertex
  std::vector<uint32_t> indices;  // 3 per triangle
  std::vector<std::array<uint32_t, 2>> faceRanges;  // per face: first index, index count
};

// How a face looks, and which component of an imported assembly it belongs to (from the
// STEP file's colors and names). Shared by all faces that look the same.
struct FaceLook {
  bool colored = false;
  float r = 0, g = 0, b = 0;  // the file's color (linear RGB 0..1, as OpenCascade reads it)
  std::string component;      // e.g. "U3 · ESP32-S3-MINI-1" ("" when not in an assembly)
};
using FaceLookPtr = std::shared_ptr<const FaceLook>;

class KernelError : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

// Opaque handle to a shape owned by the kernel. Shapes are immutable and shared.
struct ShapeData;
using Shape = std::shared_ptr<const ShapeData>;

// Result of an operation on an existing body. faceSource[i] says where face i of the
// new shape came from: the index of a face of the input body, or -1 if the operation
// created it. This is how every face keeps track of the feature that made it.
struct OpResult {
  Shape shape;
  std::vector<int> faceSource;
};

class Kernel {
public:
  virtual ~Kernel() = default;
  virtual std::string name() const = 0;

  // Planar region(s) bounded by the profile's loops.
  virtual Shape region(const Profile& profile) = 0;
  virtual Shape translate(const Shape& s, Vec3 by) = 0;
  virtual Shape rotate(const Shape& s, Vec3 origin, Vec3 axis, double angleDeg) = 0;
  // Places a whole part: rotate about the origin (angle 0 = none), then move. Unlike
  // translate/rotate it shares the geometry (and its display mesh) with `s` instead of copying it.
  virtual Shape place(const Shape& s, Vec3 axis, double angleDeg, Vec3 by) = 0;
  // Mirror image across the plane through `point` with normal `normal`.
  virtual Shape mirror(const Shape& s, Vec3 point, Vec3 normal) = 0;
  virtual Shape prism(const Shape& region, Vec3 vec) = 0;
  // A prism whose sides lean in by angleDeg (draft while extruding; negative leans out).
  virtual Shape draftPrism(const Shape& region, Vec3 vec, double angleDeg) { (void)angleDeg; return prism(region, vec); }
  // An open wire through the segments (a sweep path), in the frame's plane.
  virtual Shape spine(const Loop& open, const Frame& frame) { (void)open; (void)frame; throw KernelError("this kernel cannot sweep"); }
  // A 3D polyline through the points (a 3D sketch), optionally with rounded corners.
  virtual Shape polyline3d(const std::vector<Vec3>& points, double cornerRadius) { (void)points; (void)cornerRadius; throw KernelError("this kernel cannot draw 3D sketches"); }
  // The region moved along the spine (Sweep).
  virtual Shape sweep(const Shape& region, const Shape& spine) { (void)region; (void)spine; throw KernelError("this kernel cannot sweep"); }
  // Sweep with the profile turning twistDeg about the path and growing to endScale times its size
  // by the end (a loft through copies of the profile placed along the path).
  virtual Shape sweepTwist(const Shape& region, const Shape& spine, double twistDeg, double endScale) { (void)twistDeg; (void)endScale; return sweep(region, spine); }
  // Knit (sew) faces into closed solids, joining edges closer than tol. Throws when nothing closes.
  virtual Shape knit(const Shape& faces, double tol) { (void)faces; (void)tol; throw KernelError("this kernel cannot knit"); }
  // Wrap (true unroll): the profile, drawn on a plane parallel to a cylinder's axis, rolled onto the
  // cylinder (sketch distance across the axis = arc length at radius R) and filled between radii r0
  // and r1. xdir points from the axis toward where the profile touches the cylinder.
  virtual Shape wrapOnCylinder(const Profile& profile, Vec3 center, Vec3 axis, Vec3 xdir, double R, double r0, double r1) {
    (void)profile; (void)center; (void)axis; (void)xdir; (void)R; (void)r0; (void)r1;
    throw KernelError("this kernel cannot wrap");
  }
  // A solid through the outer boundaries of the regions, in order (Loft).
  virtual Shape loft(const std::vector<Shape>& regions) { (void)regions; throw KernelError("this kernel cannot loft"); }
  // Thin feature: the band of the region within t of its edges (a wall t thick, inside).
  virtual Shape thinRegion(const Shape& region, double t) { (void)t; return region; }
  virtual Shape revolve(const Shape& region, Vec3 origin, Vec3 axis, double angleDeg) = 0;
  virtual Shape cylinder(Vec3 base, Vec3 dir, double radius, double height) = 0;
  // Groups several shapes into one (e.g. all the drill bodies of one hole feature).
  virtual Shape compound(const std::vector<Shape>& parts) = 0;

  enum class Bool { Fuse, Cut };
  virtual OpResult boolean(const Shape& body, const Shape& tool, Bool op) = 0;
  virtual OpResult fillet(const Shape& body, const std::vector<int>& edges, double radius) = 0;
  virtual OpResult chamfer(const Shape& body, const std::vector<int>& edges, double distance) = 0;
  // The shortest distance between two shapes (0 when they touch or overlap).
  virtual double minDistance(const Shape& a, const Shape& b) { (void)a; (void)b; throw KernelError("this kernel cannot measure distances"); }
  // Draft: the faces lean angleDeg away from the pull direction, keeping their size on the neutral plane.
  virtual OpResult draft(const Shape& body, const std::vector<int>& faces, Vec3 pull, Vec3 neutralPoint, double angleDeg) {
    (void)body; (void)faces; (void)pull; (void)neutralPoint; (void)angleDeg;
    throw KernelError("this kernel cannot draft");
  }
  // Variable radius: r1 at each edge's start, r2 at its end.
  virtual OpResult filletVariable(const Shape& body, const std::vector<int>& edges, double r1, double r2) { (void)r2; return fillet(body, edges, r1); }
  // Distance-distance chamfer: d1 on the edge's first face, d2 on the other.
  virtual OpResult chamferTwo(const Shape& body, const std::vector<int>& edges, double d1, double d2) { (void)d2; return chamfer(body, edges, d1); }
  virtual OpResult shell(const Shape& body, const std::vector<int>& openFaces, double thickness) = 0;

  virtual const std::vector<FaceInfo>& faces(const Shape& s) = 0;
  virtual const std::vector<EdgeInfo>& edges(const Shape& s) = 0;
  virtual double distanceToFace(const Shape& s, int face, Vec3 point) = 0;
  virtual double distanceToEdge(const Shape& s, int edge, Vec3 point) = 0;
  virtual int solidCount(const Shape& s) = 0;
  virtual double volume(const Shape& s) = 0;
  virtual MassProps massProps(const Shape& s) { MassProps m; m.volume = volume(s); return m; }
  // Surfacing Thicken (SolidWorks): each face swept t mm along its outward normal (inward when t < 0).
  virtual Shape thicken(const Shape& body, const std::vector<int>& faces, double t) { (void)body; (void)faces; (void)t; throw KernelError("this kernel cannot thicken"); }
  // The shape scaled about a point (mold shrinkage).
  virtual Shape scale(const Shape& s, Vec3 center, double factor) { (void)s; (void)center; (void)factor; throw KernelError("this kernel cannot scale"); }
  // Hidden-line projection: looking along -dir (dir points at the viewer), x along xdir.
  virtual View2D project(const Shape& s, Vec3 dir, Vec3 xdir, bool withHidden) { (void)s; (void)dir; (void)xdir; (void)withHidden; throw KernelError("this kernel cannot make drawings"); }
  // Thickness analysis: per face, the wall thickness straight in from a point inside the face
  // (along its inward normal to the other side of the solid; -1 when it cannot tell).
  // A point inside face `face` (0-based, faces() order) and the outward normal there.
  virtual bool facePointNormal(const Shape& s, int face, Vec3& point, Vec3& normal) { (void)s; (void)face; (void)point; (void)normal; return false; }
  virtual std::vector<double> faceThickness(const Shape& s) { (void)s; throw KernelError("this kernel cannot measure thickness"); }
  // Undercut analysis: per face, 1 when the solid blocks it from being pulled out along +pull
  // (faces facing +pull) or -pull (faces facing -pull); 0 otherwise (also side faces).
  virtual std::vector<int> undercutFaces(const Shape& s, Vec3 pull) { (void)s; (void)pull; throw KernelError("this kernel cannot find undercuts"); }
  // Section view: the part of the solid behind the plane through `origin` (dir points at the
  // viewer, so the half on that side is cut away), projected as project() does, with the outline
  // of the cut face in `cut`.
  virtual View2D sectionView(const Shape& s, Vec3 origin, Vec3 dir, Vec3 xdir, bool withHidden) {
    (void)s; (void)origin; (void)dir; (void)xdir; (void)withHidden;
    throw KernelError("this kernel cannot make section views");
  }
  // Section properties: the area and centroid of the solid's cut by a plane (SolidWorks' Section
  // Properties). centroid is the area's center; area 0 when the plane misses.
  virtual MassProps sectionProps(const Shape& s, Vec3 origin, Vec3 normal) { (void)s; (void)origin; (void)normal; throw KernelError("this kernel cannot cut sections"); }
  virtual std::array<Vec3, 2> bounds(const Shape& s) = 0;
  // Bounding box of some faces of a shape (indices as in faces()).
  virtual std::array<Vec3, 2> faceBounds(const Shape& s, const std::vector<int>& faces) = 0;
  virtual bool isValid(const Shape& s) = 0;

  virtual Mesh mesh(const Shape& s, double tolerance) = 0;
  virtual void writeStep(const Shape& s, const std::string& path, const std::string& name) = 0;
  virtual void writeStl(const Shape& s, const std::string& path, double tolerance) = 0;
  // Reads every solid of a STEP file. With `looks`, also fills one entry per face of the
  // result (null = no color and no component).
  virtual Shape readStep(const std::string& path, std::vector<FaceLookPtr>* looks = nullptr) = 0;
  // A folder where readStep keeps what it read (a binary copy, much faster to load than the
  // STEP), keyed by the file's path, size and date. Empty (the default): no cache.
  virtual void setStepCache(const std::string& dir) { (void)dir; }
  // Call once on each extra thread that uses this kernel (crash handling is per thread).
  virtual void prepareThread() {}
};

std::unique_ptr<Kernel> makeOcctKernel();

}  // namespace cad
