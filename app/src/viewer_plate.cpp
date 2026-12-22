#include "viewer.h"
#include "platefea.h"
#include "transient.h"

#include <Graphic3d_ArrayOfTriangles.hxx>
#include <Graphic3d_ArrayOfSegments.hxx>
#include <Graphic3d_AspectFillArea3d.hxx>
#include <Graphic3d_AspectLine3d.hxx>
#include <Graphic3d_Group.hxx>
#include <Prs3d_Presentation.hxx>
#include <cmath>

using namespace cad::fea;
namespace {
gp_Pnt point(cad::Vec3 v) {
  return {v.x, v.y, v.z};
}

Quantity_Color ramp(double fraction) {
  static const Quantity_Color colors[] = {{0.10, 0.30, 0.95, Quantity_TOC_sRGB},
                                          {0, 0.84, 1, Quantity_TOC_sRGB},
                                          {0.09, 0.83, 0.45, Quantity_TOC_sRGB},
                                          {1, 0.85, 0.10, Quantity_TOC_sRGB},
                                          {1, 0.15, 0.10, Quantity_TOC_sRGB}};
  const double t = std::clamp(fraction, 0., 1.) * 4;
  const int i = std::min(3, int(t));
  const auto& a = colors[i];
  const auto& b = colors[i + 1];
  auto mix = [=](double x, double y) { return x + (t - i) * (y - x); };
  return {mix(a.Red(), b.Red()), mix(a.Green(), b.Green()), mix(a.Blue(), b.Blue()), Quantity_TOC_RGB};
}

// A transient analysis overlay. Selection is handled against the deformed
// nodes below so there is no CAD tessellation or selection rebuild per step.
class PlateOverlay final : public AIS_InteractiveObject {
 public:
  Handle(Graphic3d_ArrayOfTriangles) faces;
  Handle(Graphic3d_ArrayOfSegments) outlines, anchors;
  void Compute(const Handle(PrsMgr_PresentationManager) &, const Handle(Prs3d_Presentation) & p, int) override {
    Handle(Graphic3d_AspectFillArea3d) fill = new Graphic3d_AspectFillArea3d();
    fill->SetInteriorStyle(Aspect_IS_SOLID);
    fill->SetInteriorColor(Quantity_NOC_WHITE);
    fill->SetShadingModel(Graphic3d_TypeOfShadingModel_Unlit);
    auto g = p->NewGroup();
    g->SetGroupPrimitivesAspect(fill);
    g->AddPrimitiveArray(faces);
    auto lines = [&](const Handle(Graphic3d_ArrayOfSegments) & a, Quantity_NameOfColor color) {
      if (a.IsNull()) return;
      auto layer = p->NewGroup();
      layer->SetGroupPrimitivesAspect(new Graphic3d_AspectLine3d(color, Aspect_TOL_SOLID, 2));
      layer->AddPrimitiveArray(a);
    };
    lines(outlines, Quantity_NOC_ORANGE);
    lines(anchors, Quantity_NOC_WHITE);
  }
  void ComputeSelection(const Handle(SelectMgr_Selection) &, int) override {}
};
}  // namespace

struct Viewer::DynamicView {
  struct Body {
    QString id;
    bool hidden=false, transparent=false;
    Handle(PlateOverlay) overlay=new PlateOverlay;
  };
  std::vector<Body> bodies;
  std::vector<std::vector<std::array<int,3>>> faces;
  std::vector<std::vector<cad::Vec3>> points;
};

void Viewer::showTransient(const Replay& replay, size_t index, double scale) {
  if (ctx_.IsNull() || view_.IsNull() || index>=replay.samples.size()) return;
  if(!dynamicView_) {
    dynamicView_=std::make_shared<DynamicView>();
    for (const auto& b:replay.bodies) {
      auto id=QString::fromStdString(b.id);
      dynamicView_->bodies.push_back({id,hiddenParts_.contains(id),transparentParts_.contains(id)});
      dynamicView_->faces.push_back(b.triangles);
      setPartHidden(id,true);
    }
  }
  const auto& frame=replay.samples[index];
  dynamicView_->points=frame.points;
  for (size_t i=0;i<replay.bodies.size();++i) {
    auto& overlay=dynamicView_->bodies.at(i).overlay;
    const auto& surface=replay.bodies[i];
    auto& mesh=overlay->faces;
    bool fresh=mesh.IsNull();
    if(fresh) mesh=new Graphic3d_ArrayOfTriangles(int(surface.rest.size()),int(surface.triangles.size()*3),
        Graphic3d_ArrayFlags_VertexColor|Graphic3d_ArrayFlags_AttribsMutable|Graphic3d_ArrayFlags_IndexesMutable);
    for(int j=0;j<int(surface.rest.size());++j) {
      mesh->SetVertice(j+1,point(frame.points[i][j]));
      mesh->SetVertexColor(j+1,ramp(std::sqrt(frame.stress[i][j]/scale)));
    }
    if(fresh) {
      for(const auto& t:surface.triangles) for(int j:t) mesh->AddEdge(j+1);
      ctx_->Display(overlay,0,-1,false);
    } else {
      mesh->Attributes()->Invalidate();
      ctx_->Redisplay(overlay,false);
    }
  }
  view_->Invalidate();
  update();
}

void Viewer::clearTransient() {
  auto session=std::move(dynamicView_);
  if(!session || ctx_.IsNull()) return;
  for(auto& body:session->bodies) {
    ctx_->Remove(body.overlay,false);
    setPartHidden(body.id,body.hidden);
    if(body.transparent) setPartTransparent(body.id,true);
  }
  view_->Invalidate();
  update();
}

struct Viewer::PlateView {
  QString part;
  bool wasHidden, wasTransparent;
  Plane plane;
  double pitch;
  std::vector<Point> points;
  std::vector<std::pair<int, int>> sides;
  Handle(PlateOverlay) overlay = new PlateOverlay;
};

void Viewer::showPlate(const QString& id, const Plane& plane, const Section& s, const Field& f, const std::vector<Stop>& stops,
                       const std::vector<int>& grips, int quantity, double scale) {
  if (ctx_.IsNull() || view_.IsNull()) return;
  if (!plateView_) {
    plateView_ = std::make_shared<PlateView>();
    auto& v = *plateView_;
    v.part = id;
    v.wasHidden = hiddenParts_.contains(id);
    v.wasTransparent = transparentParts_.contains(id);
    setPartHidden(id, true);
    v.pitch = s.pitch;
    v.points.resize(s.nodes.size());
    std::set<std::pair<int, int>> edges;
    for (auto tri : s.triangles)
      for (int i = 0; i < 3; ++i) {
        int a = tri[i], b = tri[(i + 1) % 3];
        if (!edges.erase({b, a})) edges.insert({a, b});
      }
    v.sides.assign(edges.begin(), edges.end());
    v.overlay->SetZLayer(Graphic3d_ZLayerId_Topmost);
  }
  auto& v = *plateView_;
  v.plane = plane;
  const int n = int(s.nodes.size());
  auto& mesh = v.overlay->faces;
  // Retain topology and update only attributes on each display tick.
  const bool fresh = mesh.IsNull();
  if (fresh)
    mesh = new Graphic3d_ArrayOfTriangles(2*n, 6*int(s.triangles.size()+v.sides.size()),
        Graphic3d_ArrayFlags_VertexColor | Graphic3d_ArrayFlags_AttribsMutable | Graphic3d_ArrayFlags_IndexesMutable);
  for (int i=0; i<n; ++i) {
    v.points[i] = s.nodes[i] + f.displacement[i];
    const double value = quantity == 0 ? f.stress[i] : quantity == 1 ? 100 * f.strain[i] : std::sqrt(f.displacement[i].norm2());
    const double fraction = value / scale;
    const auto color = ramp(quantity == 0 ? std::sqrt(fraction) : fraction);
    for (int side : {1,-1}) {
      int index = i + 1 + (side == 1 ? 0 : n);
      mesh->SetVertice(index,point(plane.lift(v.points[i],side*s.thickness/2)));
      mesh->SetVertexColor(index,color);
    }
  }
  if (fresh) {
    auto triangle = [&](int a, int b, int c) {
      mesh->AddEdge(a + 1);
      mesh->AddEdge(b + 1);
      mesh->AddEdge(c + 1);
    };
    for (auto [a, b, c] : s.triangles) {
      triangle(a, b, c);
      triangle(n + a, n + c, n + b);
    }
    for (auto [a, b] : v.sides) {
      triangle(a, n + a, n + b);
      triangle(a, n + b, b);
    }
  } else {
    mesh->Attributes()->Invalidate();
  }
  // Trace both sides so the stops and grips can be read from either face.
  auto lines = [&](auto& array, int count, auto emitLines) {
    array.Nullify();
    if (!count) return;
    array = new Graphic3d_ArrayOfSegments(4 * count);
    for (int sign : {-1, 1}) emitLines([&](Point p) { array->AddVertex(point(plane.lift(p, sign * (s.thickness / 2 + 0.05)))); });
  };
  int edges = 0;
  for (const auto& stop : stops) edges += int(stop.edges.size());
  lines(v.overlay->outlines, edges, [&](auto add) {
    for (const auto& stop : stops)
      for (auto [a, b] : stop.edges) {
        add(a);
        add(b);
      }
  });
  lines(v.overlay->anchors, 2 * int(grips.size()), [&](auto add) {
    for (int i : grips)
      for (Point d : {Point{2 * s.pitch, 0}, Point{0, 2 * s.pitch}}) {
        add(v.points[i] - d);
        add(v.points[i] + d);
      }
  });
  if (!ctx_->IsDisplayed(v.overlay))
    ctx_->Display(v.overlay, 0, -1, false);
  else
    ctx_->Redisplay(v.overlay, false);
  view_->Invalidate();
  update();
}

void Viewer::clearPlate() {
  if (!plateView_) return;
  auto v = std::move(plateView_);
  if (ctx_.IsNull()) return;
  ctx_->Remove(v->overlay, false);
  setPartHidden(v->part, v->wasHidden);
  if (v->wasTransparent) setPartTransparent(v->part, true);
  view_->Invalidate();
  update();
}

bool Viewer::grabPlate(const QPointF& p) {
  if(dynamicView_ && !view_.IsNull()) {
    const auto px=pos(p);
    cad::Vec3 o,d;
    view_->ConvertWithProj(px.x(),px.y(),o.x,o.y,o.z,d.x,d.y,d.z);
    double nearest=1e30;
    // ConvertWithProj supplies a direction toward the eye.
    for(size_t body=0;body<dynamicView_->points.size();++body) {
      const auto& pts=dynamicView_->points[body];
      for(auto tri:dynamicView_->faces[body]) {
        auto a=pts[tri[0]],u=pts[tri[1]]-a,v=pts[tri[2]]-a;
        auto n=cad::cross(u,v);
        double den=cad::dot(n,d);
        if(std::abs(den)<1e-12) continue;
        double t=cad::dot(o-a,n)/den;
        if(t>=nearest) continue;
        auto hit=o-d*t;
        double s=cad::dot(cad::cross(hit-a,v),n),r=cad::dot(cad::cross(u,hit-a),n);
        if(s<0 || r<0 || s+r>cad::dot(n,n)) continue;
        nearest=t;
        dragGrab_=point(hit);
        dragPart_=dynamicView_->bodies[body].id;
      }
    }
    return !dragPart_.isEmpty();
  }
  if (!plateView_ || view_.IsNull()) return false;
  const auto& v = *plateView_;
  const auto px = pos(p);
  cad::Vec3 o, d;
  view_->ConvertWithProj(px.x(), px.y(), o.x, o.y, o.z, d.x, d.y, d.z);
  const auto& plane = v.plane;
  const double cos = cad::dot(plane.frame.normal, d);
  if (std::abs(cos) < 0.05) return false;
  for (int side : {1, -1, 0}) {
    auto q = o + d * ((cad::dot(plane.frame.origin - o, plane.frame.normal) + side * plane.thickness / 2) / cos);
    Point at = plane.project(q);
    for (Point node : v.points)
      if ((node - at).norm2() < v.pitch * v.pitch) {
        dragGrab_ = point(q);
        dragPart_ = v.part;
        return true;
      }
  }
  return false;
}

void Viewer::focusPlate() {
  if (!plateView_ || view_.IsNull()) return;
  rememberView();
  const auto& f = plateView_->plane.frame;
  view_->SetProj(f.normal.x, f.normal.y, f.normal.z);
  view_->SetUp(f.ydir.x, f.ydir.y, f.ydir.z);
  Bnd_Box box;
  for (auto p : plateView_->points) box.Add(point(plateView_->plane.lift(p)));
  view_->FitAll(box, 0.12, false);
  view_->Invalidate();
  update();
}
