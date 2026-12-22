// OpenCascade implementation of the Kernel interface. This is the ONLY file that may
// include OCCT headers; everything else talks to kernel.h.
// OCCT turns a crash inside it (access violation, ...) into a Standard_Failure only at an
// OCC_CATCH_SIGNALS point; on MinGW that is a setjmp, enabled by this define (see guarded()).
#define OCC_CONVERT_SIGNALS
#include "kernel.h"

#include <mutex>
#include "referencecache.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <tuple>
#include <sstream>

#include <filesystem>
#include <fstream>

#include <BinTools.hxx>
#include <Standard_Version.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_CompCurve.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepFill.hxx>
#include <BRepLib.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <GCE2d_MakeSegment.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <ShapeFix_Solid.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBndLib.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <GCPnts_QuasiUniformDeflection.hxx>
#include <HLRAlgo_Projector.hxx>
#include <HLRBRep_Algo.hxx>
#include <HLRBRep_HLRToShape.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepFilletAPI_MakeChamfer.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepGProp.hxx>
#include <BRepGProp_Face.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepOffsetAPI_MakeThickSolid.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <gp_Lin.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepOffsetAPI_DraftAngle.hxx>
#include <BRepOffsetAPI_MakePipe.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepTools.hxx>
#include <BRepOffsetAPI_MakeOffset.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepLProp_SLProps.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <BRepTools.hxx>
#include <BRepTools_History.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GCPnts_AbscissaPoint.hxx>
#include <GC_MakeArcOfCircle.hxx>
#include <GProp_GProps.hxx>
#include <GProp_PrincipalProps.hxx>
#include <gp_Mat.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <Message.hxx>
#include <Message_Messenger.hxx>
#include <Message_PrinterOStream.hxx>
#include <Interface_Static.hxx>
#include <Poly_Triangulation.hxx>
#include <Quantity_Color.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPControl_Reader.hxx>
#include <STEPControl_Writer.hxx>
#include <ShapeFix_Face.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <OSD.hxx>
#include <Standard_ErrorHandler.hxx>
#include <Standard_Failure.hxx>
#include <StepBasic_Product.hxx>
#include <StepData_StepModel.hxx>
#include <StepShape_BrepWithVoids.hxx>
#include <StepShape_HArray1OfOrientedClosedShell.hxx>
#include <XSControl_Reader.hxx>
#include <StlAPI_Writer.hxx>
#include <TCollection_HAsciiString.hxx>
#include <TDF_Label.hxx>
#include <TDF_LabelSequence.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Document.hxx>
#include <TopTools_DataMapOfShapeInteger.hxx>
#include <TopoDS_Iterator.hxx>
#include <XCAFApp_Application.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <gp_Ax2.hxx>
#include <gp_Ax3.hxx>
#include <gp_Circ.hxx>
#include <gp_Pln.hxx>

namespace cad {

// What a Shape handle points to. The face/edge maps define the face and edge indices
// used everywhere (selectors, faceSource, fillet edges, mesh face ranges); they are built
// once per shape and cached, like the FaceInfo/EdgeInfo lists.
struct ShapeData {
  explicit ShapeData(TopoDS_Shape s) : shape(std::move(s)) {}
  TopoDS_Shape shape;
  mutable bool indexed = false;
  mutable TopTools_IndexedMapOfShape faceMap;
  mutable TopTools_IndexedDataMapOfShapeListOfShape edgeFaces;
  mutable bool infoDone = false;
  mutable std::vector<FaceInfo> faces;
  mutable std::vector<EdgeInfo> edges;

  void index() const {
    if (indexed) return;
    TopExp::MapShapes(shape, TopAbs_FACE, faceMap);
    TopExp::MapShapesAndAncestors(shape, TopAbs_EDGE, TopAbs_FACE, edgeFaces);
    indexed = true;
  }
};

namespace {

const double kPi = 3.14159265358979323846;

gp_Pnt P(Vec3 v) { return gp_Pnt(v.x, v.y, v.z); }
gp_Dir D(Vec3 v) { return gp_Dir(v.x, v.y, v.z); }
gp_Vec V(Vec3 v) { return gp_Vec(v.x, v.y, v.z); }
Vec3 toVec(const gp_XYZ& p) { return {p.X(), p.Y(), p.Z()}; }

Shape wrap(const TopoDS_Shape& s) { return std::make_shared<const ShapeData>(s); }

const ShapeData& data(const Shape& s) {
  if (!s) throw KernelError("internal error: empty shape handle");
  return *s;
}
const TopoDS_Shape& occ(const Shape& s) { return data(s).shape; }

// A readable message from an OCCT exception (they often have an empty message).
std::string describe(const Standard_Failure& e) {
  std::string msg = e.GetMessageString() ? e.GetMessageString() : "";
  std::string type = e.DynamicType()->Name();
  if (msg.empty()) return type;
  return msg + " (" + type + ")";
}

// Runs f and turns OCCT exceptions into KernelError("<what> failed: ..."), including a crash
// inside OCCT (OSD::SetSignal in the kernel constructor makes it one): a bad fillet then fails
// as a feature instead of closing the app, which runs the engine in its own process.
template <class F>
auto guarded(const char* what, F&& f) -> decltype(f()) {
  try {
    OCC_CATCH_SIGNALS
    return f();
  } catch (const KernelError&) {
    throw;
  } catch (const Standard_Failure& e) {
    throw KernelError(std::string(what) + " failed: " + describe(e));
  }
}

// OCCT 7.9 crashes (access violation in Extrema / Geom2dAdaptor while it classifies the solid,
// in ShapeFix_Solid on reading and in BRepCheck after) on some solids with voids (STEP
// BREP_WITH_VOIDS), e.g. the crystal inside Espressif's ESP32-S3-MINI-1 model that KiCad boards
// with that module export. A void is a closed cavity inside a solid: it can't be seen or touched
// from outside, so it is dropped before the transfer and the solid keeps its outer shell.
// Returns how many solids lost their voids. Call after ReadFile, before transferring.
int dropStepVoids(XSControl_Reader& r) {
  Handle(Interface_InterfaceModel) model = r.Model();
  if (model.IsNull()) return 0;
  int n = 0;
  for (int i = 1; i <= model->NbEntities(); ++i) {
    Handle(StepShape_BrepWithVoids) b = Handle(StepShape_BrepWithVoids)::DownCast(model->Value(i));
    if (b.IsNull() || b->NbVoids() == 0) continue;
    b->SetVoids(new StepShape_HArray1OfOrientedClosedShell(1, 0));
    ++n;
  }
  return n;
}

// ---- STEP with colors and names (XCAF) ------------------------------------------------

std::string labelName(const TDF_Label& l) {
  Handle(TDataStd_Name) n;
  if (l.IsNull() || !l.FindAttribute(TDataStd_Name::GetID(), n)) return "";
  const TCollection_ExtendedString& e = n->Get();
  std::string out(size_t(e.LengthOfCString()) + 1, '\0');
  char* p = out.data();
  out.resize(size_t(e.ToUTF8CString(p)));
  while (!out.empty() && (out.back() == ' ' || out.back() == '\0')) out.pop_back();
  return out;
}

// "U3 · ESP32-S3-MINI-1": the instance name (a KiCad reference) and the part's name. Names
// that only number the occurrence (NAUO12, =>[0:1:1:3]) or repeat the part name are left out.
std::string componentName(const std::string& instance, const std::string& part) {
  bool generic = instance.empty() || instance == part || instance.rfind("NAUO", 0) == 0 || instance.rfind("=>", 0) == 0;
  if (generic) return part;
  if (part.empty()) return instance;
  return instance + " \xC2\xB7 " + part;  // middle dot
}

struct StyledRead {
  Handle(XCAFDoc_ShapeTool) shapes;
  Handle(XCAFDoc_ColorTool) colors;
  BRep_Builder builder;
  TopoDS_Compound all;
  int count = 0;
  std::vector<FaceLookPtr> lookTable;  // distinct looks
  std::map<std::tuple<int, int, int, std::string>, int> lookIndex;
  TopTools_DataMapOfShapeInteger faceLook;  // placed face -> index in lookTable

  bool colorOf(const TDF_Label& l, Quantity_Color& c) const {
    return colors->GetColor(l, XCAFDoc_ColorSurf, c) || colors->GetColor(l, XCAFDoc_ColorGen, c);
  }
  int look(bool colored, const Quantity_Color& c, const std::string& component) {
    if (!colored && component.empty()) return -1;
    auto key = std::make_tuple(colored ? int(c.Red() * 10000) : -1, colored ? int(c.Green() * 10000) : -1,
                               colored ? int(c.Blue() * 10000) : -1, component);
    auto it = lookIndex.find(key);
    if (it != lookIndex.end()) return it->second;
    auto fl = std::make_shared<FaceLook>();
    fl->colored = colored;
    if (colored) {
      fl->r = float(c.Red());
      fl->g = float(c.Green());
      fl->b = float(c.Blue());
    }
    fl->component = component;
    lookTable.push_back(fl);
    lookIndex[key] = int(lookTable.size()) - 1;
    return int(lookTable.size()) - 1;
  }

  // A part (a shape that isn't an assembly), placed with `loc`. Its color: its sub-shape labels
  // (solids, faces...), else its own label, else what it inherited from its instances.
  void part(const TDF_Label& l, const TopLoc_Location& loc, bool colored, Quantity_Color c, const std::string& component) {
    TopoDS_Shape s = shapes->GetShape(l);
    if (s.IsNull()) return;
    Quantity_Color own;
    if (colorOf(l, own)) {
      colored = true;
      c = own;
    }
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(s, TopAbs_FACE, faces);
    std::vector<int> looks(size_t(faces.Extent()), look(colored, c, component));
    TDF_LabelSequence subs;
    if (shapes->GetSubShapes(l, subs)) {
      // General (compound, solid, shell) before specific (face): the more specific color wins.
      std::vector<std::pair<int, TDF_Label>> order;
      for (int i = 1; i <= subs.Length(); ++i) {
        TopoDS_Shape sub = shapes->GetShape(subs.Value(i));
        if (!sub.IsNull()) order.push_back({int(sub.ShapeType()), subs.Value(i)});
      }
      std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
      for (const auto& [type, sl] : order) {
        Quantity_Color sc;
        if (!colorOf(sl, sc)) continue;
        int li = look(true, sc, component);
        for (TopExp_Explorer e(shapes->GetShape(sl), TopAbs_FACE); e.More(); e.Next()) {
          int k = faces.FindIndex(e.Current());
          if (k > 0) looks[size_t(k - 1)] = li;
        }
      }
    }
    TopoDS_Shape placed = s.Moved(loc);
    TopTools_IndexedMapOfShape placedFaces;
    TopExp::MapShapes(placed, TopAbs_FACE, placedFaces);
    for (int k = 1; k <= placedFaces.Extent() && k <= int(looks.size()); ++k)
      if (looks[size_t(k - 1)] >= 0) faceLook.Bind(placedFaces(k), looks[size_t(k - 1)]);
    builder.Add(all, placed);
    ++count;
  }

  // Walks an assembly. The first level under the root names the component (a KiCad footprint).
  void walk(const TDF_Label& l, const TopLoc_Location& loc, bool colored, Quantity_Color c, const std::string& component, int depth) {
    if (!shapes->IsAssembly(l)) {
      part(l, loc, colored, c, component);
      return;
    }
    TDF_LabelSequence kids;
    shapes->GetComponents(l, kids, false);
    for (int i = 1; i <= kids.Length(); ++i) {
      const TDF_Label& inst = kids.Value(i);
      TDF_Label ref;
      if (!shapes->GetReferredShape(inst, ref)) continue;
      bool kidColored = colored;
      Quantity_Color kc = c;
      Quantity_Color own;
      if (colorOf(inst, own)) {
        kidColored = true;
        kc = own;
      }
      std::string name = depth == 0 ? componentName(labelName(inst), labelName(ref)) : component;
      walk(ref, loc * shapes->GetLocation(inst), kidColored, kc, name, depth + 1);
    }
  }
};

std::string bopErrors(const BRepAlgoAPI_BooleanOperation& op) {
  std::ostringstream ss;
  op.DumpErrors(ss);
  std::string s = ss.str();
  s.erase(std::remove(s.begin(), s.end(), '\n'), s.end());
  return s.empty() ? "unknown reason" : s;
}

// Face images through an operation's history (deleted -> none, untouched -> itself).
template <class H>
TopTools_ListOfShape images(H& history, const TopoDS_Shape& s) {
  TopTools_ListOfShape out;
  if (history.IsDeleted(s)) return out;
  const TopTools_ListOfShape& mod = history.Modified(s);
  if (mod.IsEmpty()) out.Append(s);
  else out = mod;
  return out;
}

// Sets source[k] = i for every face k of `result` that is an image of input face i.
void mapImages(const TopTools_IndexedMapOfShape& inFaces, const TopTools_IndexedMapOfShape& outFaces,
               const std::function<TopTools_ListOfShape(const TopoDS_Shape&)>& imagesOf,
               std::vector<int>& source) {
  for (int i = 1; i <= inFaces.Extent(); ++i) {
    for (const TopoDS_Shape& img : imagesOf(inFaces(i))) {
      int k = outFaces.FindIndex(img);
      if (k > 0 && source[k - 1] < 0) source[k - 1] = i - 1;
    }
  }
}

// A point that is really inside a face (the centroid of a ring face is not).
bool pointInside(const TopoDS_Face& f, gp_Pnt& out) {
  double u1, u2, v1, v2;
  BRepTools::UVBounds(f, u1, u2, v1, v2);
  BRepAdaptor_Surface s(f);
  const int n = 7;
  for (int a = 0; a < n; ++a) {
    for (int b = 0; b < n; ++b) {
      // start in the middle and spiral out a little: (a, b) -> fractions
      double fu = (0.5 + ((a % 2) ? -1 : 1) * (a / 2 + (a % 2)) / double(n + 1));
      double fv = (0.5 + ((b % 2) ? -1 : 1) * (b / 2 + (b % 2)) / double(n + 1));
      gp_Pnt2d uv(u1 + fu * (u2 - u1), v1 + fv * (v2 - v1));
      BRepClass_FaceClassifier cls(f, uv, 1e-7);
      if (cls.State() == TopAbs_IN) {
        out = s.Value(uv.X(), uv.Y());
        return true;
      }
    }
  }
  return false;
}

// For faces the history did not explain: a result face that lies on an input face
// (same surface, touching it) came from that face. Used for shell, whose history
// maps faces to their offset copies instead.
void mapByGeometry(const TopTools_IndexedMapOfShape& inFaces, const TopTools_IndexedMapOfShape& outFaces,
                   const std::vector<int>& skip,
                   std::vector<int>& source) {
  std::vector<Bnd_Box> boxes(inFaces.Extent());
  for (int i = 1; i <= inFaces.Extent(); ++i) {
    BRepBndLib::Add(inFaces(i), boxes[i - 1]);
    boxes[i - 1].Enlarge(1e-4);
  }
  for (int k = 1; k <= outFaces.Extent(); ++k) {
    if (source[k - 1] >= 0) continue;
    const TopoDS_Face& f = TopoDS::Face(outFaces(k));
    gp_Pnt p;
    if (!pointInside(f, p)) continue;
    TopoDS_Vertex v = BRepBuilderAPI_MakeVertex(p);
    for (int i = 1; i <= inFaces.Extent(); ++i) {
      if (boxes[i - 1].IsOut(p) || std::count(skip.begin(), skip.end(), i - 1)) continue;
      BRepExtrema_DistShapeShape dist(v, inFaces(i));
      if (dist.IsDone() && dist.Value() < 1e-5) {
        source[k - 1] = i - 1;
        break;
      }
    }
  }
}

// ---- profile helpers -------------------------------------------------------------

struct BuiltLoop {
  TopoDS_Wire wire;
  std::vector<Vec2> poly;  // polygon approximation, for nesting and orientation
  double area = 0;         // signed, + = counter-clockwise
};

double signedArea(const std::vector<Vec2>& p) {
  double a = 0;
  for (size_t i = 0; i < p.size(); ++i) {
    const Vec2& q = p[i];
    const Vec2& r = p[(i + 1) % p.size()];
    a += q.x * r.y - r.x * q.y;
  }
  return a / 2;
}

bool insidePoly(const std::vector<Vec2>& poly, Vec2 pt) {
  bool in = false;
  for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
    const Vec2& a = poly[i];
    const Vec2& b = poly[j];
    if ((a.y > pt.y) != (b.y > pt.y) && pt.x < (b.x - a.x) * (pt.y - a.y) / (b.y - a.y) + a.x) in = !in;
  }
  return in;
}

void sampleEdge(const TopoDS_Edge& e, const Frame& fr, int n, std::vector<Vec2>& out) {
  BRepAdaptor_Curve c(e);
  double t0 = c.FirstParameter(), t1 = c.LastParameter();
  bool rev = e.Orientation() == TopAbs_REVERSED;
  for (int i = 0; i < n; ++i) {  // excludes the end point (it is the next edge's start)
    double f = double(i) / n;
    double t = rev ? t1 - f * (t1 - t0) : t0 + f * (t1 - t0);
    out.push_back(fr.toLocal(toVec(c.Value(t).XYZ())));
  }
}

BuiltLoop buildLoop(const Loop& loop, const Frame& fr, size_t index) {
  BuiltLoop out;
  std::string where = "sketch loop " + std::to_string(index + 1);
  if (loop.circle) {
    if (!(loop.radius > 0)) throw KernelError(where + ": circle radius must be > 0");
    gp_Circ circ(gp_Ax2(P(fr.toWorld(loop.center)), D(fr.normal), D(fr.xdir)), loop.radius);
    TopoDS_Edge e = BRepBuilderAPI_MakeEdge(circ);
    out.wire = BRepBuilderAPI_MakeWire(e);
    for (int i = 0; i < 96; ++i) {
      double a = 2 * kPi * i / 96;
      out.poly.push_back({loop.center.x + loop.radius * std::cos(a), loop.center.y + loop.radius * std::sin(a)});
    }
  } else {
    if (loop.segments.empty()) throw KernelError(where + " is empty");
    BRepBuilderAPI_MakeWire mw;
    for (size_t i = 0; i < loop.segments.size(); ++i) {
      const Segment& s = loop.segments[i];
      const Segment& next = loop.segments[(i + 1) % loop.segments.size()];
      double gap = std::hypot(s.b.x - next.a.x, s.b.y - next.a.y);
      if (gap > 1e-6) {
        throw KernelError(where + " is not closed: segment " + std::to_string(i + 1) +
                          " ends " + std::to_string(gap) + " mm away from where the next one starts");
      }
      gp_Pnt a = P(fr.toWorld(s.a)), b = P(fr.toWorld(s.b));
      TopoDS_Edge e;
      if (s.kind == Segment::Kind::Line) {
        if (a.Distance(b) < 1e-9) continue;
        e = BRepBuilderAPI_MakeEdge(a, b);
        out.poly.push_back(s.a);
      } else {
        GC_MakeArcOfCircle arc(a, P(fr.toWorld(s.mid)), b);
        if (!arc.IsDone()) {
          throw KernelError(where + ": arc " + std::to_string(i + 1) +
                            " cannot be made (are its 3 points on one line?)");
        }
        e = BRepBuilderAPI_MakeEdge(arc.Value());
        sampleEdge(e, fr, 24, out.poly);
      }
      mw.Add(e);
      if (!mw.IsDone()) throw KernelError(where + ": segment " + std::to_string(i + 1) + " does not connect");
    }
    if (out.poly.size() < 3) throw KernelError(where + " has no area");
    out.wire = mw.Wire();
  }
  out.area = signedArea(out.poly);
  if (std::fabs(out.area) < 1e-12) throw KernelError(where + " has no area");
  return out;
}

void addFace(const gp_Pln& pln, BuiltLoop& outer, std::vector<BuiltLoop*>& holes, const Frame& fr,
             std::vector<TopoDS_Face>& faces) {
  // Outer boundary counter-clockwise and holes clockwise (seen along the normal).
  TopoDS_Wire ow = outer.wire;
  if (outer.area < 0) ow.Reverse();
  BRepBuilderAPI_MakeFace mf(pln, ow, true);
  for (BuiltLoop* h : holes) {
    TopoDS_Wire hw = h->wire;
    if (h->area > 0) hw.Reverse();
    mf.Add(hw);
  }
  if (!mf.IsDone()) throw KernelError("cannot make a face from the sketch loops");
  ShapeFix_Face fix(mf.Face());
  fix.FixOrientationMode() = 1;
  fix.Perform();
  TopoDS_Face face = fix.Face();
  // The face normal must match the sketch plane normal.
  BRepGProp_Face pf(face);
  double u1, u2, v1, v2;
  pf.Bounds(u1, u2, v1, v2);
  gp_Pnt p;
  gp_Vec n;
  pf.Normal((u1 + u2) / 2, (v1 + v2) / 2, p, n);
  if (n.Dot(V(fr.normal)) < 0) face.Reverse();
  faces.push_back(face);
}

// ---- the kernel ------------------------------------------------------------------

class OcctKernel : public Kernel {
public:
  OcctKernel() {
    // OCCT prints progress and statistics to stdout by default; the CLI uses stdout
    // for its JSON report, and errors reach us as exceptions anyway.
    Message::DefaultMessenger()->RemovePrinters(STANDARD_TYPE(Message_PrinterOStream));
    // Crashes inside OCCT become exceptions (caught in guarded()); no floating-point traps.
    OSD::SetSignal(false);
  }

  std::string name() const override { return "OpenCascade"; }

  void prepareThread() override { OSD::SetThreadLocalSignal(OSD_SignalMode_Set, false); }

  // Fillets, chamfers and shells are not safe to run on several threads at once in OCCT 7.9
  // (parallel part builds gave different, failing fillets): one at a time.
  static std::mutex& blendMutex() {
    static std::mutex m;
    return m;
  }

  Shape region(const Profile& profile) override {
    return guarded("sketch region", [&] {
      const Frame& fr = profile.frame;
      if (profile.loops.empty()) throw KernelError("the sketch has nothing closed to make a region from");
      std::vector<BuiltLoop> loops;
      for (size_t i = 0; i < profile.loops.size(); ++i) loops.push_back(buildLoop(profile.loops[i], fr, i));

      // Nesting depth: even = outer boundary, odd = hole in its nearest container.
      size_t n = loops.size();
      std::vector<int> depth(n, 0), parent(n, -1);
      for (size_t j = 0; j < n; ++j) {
        Vec2 a = loops[j].poly[0], b = loops[j].poly[1];
        Vec2 probe{(a.x + b.x) / 2, (a.y + b.y) / 2};
        for (size_t i = 0; i < n; ++i) {
          if (i == j || std::fabs(loops[i].area) <= std::fabs(loops[j].area)) continue;
          if (!insidePoly(loops[i].poly, probe)) continue;
          ++depth[j];
          if (parent[j] < 0 || std::fabs(loops[i].area) < std::fabs(loops[parent[j]].area)) parent[j] = int(i);
        }
      }
      gp_Pln pln(gp_Ax3(P(fr.origin), D(fr.normal), D(fr.xdir)));
      std::vector<TopoDS_Face> faces;
      for (size_t i = 0; i < n; ++i) {
        if (depth[i] % 2) continue;
        std::vector<BuiltLoop*> holes;
        for (size_t j = 0; j < n; ++j) {
          if (depth[j] % 2 && parent[j] == int(i)) holes.push_back(&loops[j]);
        }
        addFace(pln, loops[i], holes, fr, faces);
      }
      if (faces.size() == 1) return wrap(faces[0]);
      TopoDS_Compound c;
      BRep_Builder bb;
      bb.MakeCompound(c);
      for (auto& f : faces) bb.Add(c, f);
      return wrap(c);
    });
  }

  Shape translate(const Shape& s, Vec3 by) override {
    return guarded("move", [&] {
      gp_Trsf t;
      t.SetTranslation(V(by));
      return wrap(BRepBuilderAPI_Transform(occ(s), t, true).Shape());
    });
  }

  // A location, not a copy: the placed part shares its faces' geometry (and their display
  // triangulation) with the unplaced one, so placing is instant and keeps the mesh.
  Shape place(const Shape& s, Vec3 axis, double angleDeg, Vec3 by) override {
    return guarded("place", [&] {
      gp_Trsf rotation, move;
      if (angleDeg != 0) rotation.SetRotation(gp_Ax1(gp_Pnt(0, 0, 0), D(axis)), angleDeg * M_PI / 180.0);
      move.SetTranslation(V(by));
      return wrap(occ(s).Moved(TopLoc_Location(move * rotation)));
    });
  }

  Shape rotate(const Shape& s, Vec3 origin, Vec3 axis, double angleDeg) override {
    return guarded("rotate", [&] {
      gp_Trsf t;
      t.SetRotation(gp_Ax1(P(origin), D(axis)), angleDeg * M_PI / 180.0);
      return wrap(BRepBuilderAPI_Transform(occ(s), t, true).Shape());
    });
  }

  Shape mirror(const Shape& s, Vec3 point, Vec3 normal) override {
    return guarded("mirror", [&] {
      gp_Trsf t;
      t.SetMirror(gp_Ax2(P(point), D(normal)));
      return wrap(BRepBuilderAPI_Transform(occ(s), t, true).Shape());
    });
  }

  Shape prism(const Shape& region, Vec3 vec) override {
    return guarded("extrude", [&] {
      BRepPrimAPI_MakePrism mk(occ(region), V(vec));
      if (!mk.IsDone()) throw KernelError("extrude failed");
      return wrap(mk.Shape());
    });
  }

  Shape draftPrism(const Shape& region, Vec3 vec, double angleDeg) override {
    return guarded("extrude with draft", [&] {
      BRepPrimAPI_MakePrism mk(occ(region), V(vec));
      if (!mk.IsDone()) throw KernelError("extrude failed");
      const TopoDS_Shape prism = mk.Shape();
      if (std::abs(angleDeg) < 1e-9) return wrap(prism);
      const gp_Dir pull(V(vec));
      // The neutral plane is the sketch's: the profile keeps its size there.
      Bnd_Box box;
      BRepBndLib::Add(occ(region), box);
      double x0, y0, z0, x1, y1, z1;
      box.Get(x0, y0, z0, x1, y1, z1);
      const gp_Pln neutral(gp_Pnt((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2), pull);
      BRepOffsetAPI_DraftAngle draft(prism);
      for (TopExp_Explorer x(prism, TopAbs_FACE); x.More(); x.Next()) {
        const TopoDS_Face face = TopoDS::Face(x.Current());
        BRepAdaptor_Surface s(face);
        const double u = (s.FirstUParameter() + s.LastUParameter()) / 2, v = (s.FirstVParameter() + s.LastVParameter()) / 2;
        BRepLProp_SLProps props(s, u, v, 1, 1e-6);
        if (!props.IsNormalDefined() || std::abs(props.Normal().Dot(pull)) > 1e-6) continue;  // caps
        draft.Add(face, pull, angleDeg * M_PI / 180, neutral);
        if (!draft.AddDone()) throw KernelError("draft: a side face cannot lean that far");
      }
      draft.Build();
      if (!draft.IsDone()) throw KernelError("extrude with draft failed");
      return wrap(draft.Shape());
    });
  }

  Shape spine(const Loop& open, const Frame& fr) override {
    return guarded("sweep path", [&] {
      BRepBuilderAPI_MakeWire mw;
      for (const Segment& s : open.segments) {
        const gp_Pnt a = P(fr.toWorld(s.a)), b = P(fr.toWorld(s.b));
        if (a.Distance(b) < 1e-9) continue;
        if (s.kind == Segment::Kind::Line) mw.Add(BRepBuilderAPI_MakeEdge(a, b).Edge());
        else {
          GC_MakeArcOfCircle arc(a, P(fr.toWorld(s.mid)), b);
          if (!arc.IsDone()) throw KernelError("sweep path: an arc's three points are in a line");
          mw.Add(BRepBuilderAPI_MakeEdge(arc.Value()).Edge());
        }
      }
      if (!mw.IsDone()) throw KernelError("sweep path: the pieces do not join up");
      return wrap(mw.Wire());
    });
  }

  Shape polyline3d(const std::vector<Vec3>& pts, double r) override {
    return guarded("3D sketch", [&] {
      if (pts.size() < 2) throw KernelError("a 3D sketch needs two or more points");
      BRepBuilderAPI_MakeWire mw;
      // Rounded corners: each inner corner becomes an arc of radius r tangent to both lines.
      gp_Pnt from = P(pts[0]);
      for (size_t i = 1; i < pts.size(); ++i) {
        const gp_Pnt at = P(pts[i]);
        if (r > 0 && i + 1 < pts.size()) {
          const gp_Vec in(at, from), out(at, P(pts[i + 1]));
          const double angle = in.Angle(out);  // between the two legs at the corner
          if (in.Magnitude() > 1e-9 && out.Magnitude() > 1e-9 && angle > 1e-6 && angle < M_PI - 1e-6) {
            const double cut = r / std::tan(angle / 2);
            if (cut < in.Magnitude() && cut < out.Magnitude()) {
              const gp_Pnt a = at.Translated(in.Normalized() * cut), b = at.Translated(out.Normalized() * cut);
              const gp_Vec bis = (in.Normalized() + out.Normalized()).Normalized();
              const gp_Pnt c = at.Translated(bis * (r / std::sin(angle / 2)));
              const gp_Pnt m = c.Translated(gp_Vec(c, at).Normalized() * r);
              if (from.Distance(a) > 1e-9) mw.Add(BRepBuilderAPI_MakeEdge(from, a).Edge());
              mw.Add(BRepBuilderAPI_MakeEdge(GC_MakeArcOfCircle(a, m, b).Value()).Edge());
              from = b;
              continue;
            }
          }
        }
        if (from.Distance(at) > 1e-9) mw.Add(BRepBuilderAPI_MakeEdge(from, at).Edge());
        from = at;
      }
      if (!mw.IsDone()) throw KernelError("3D sketch: the pieces do not join up");
      return wrap(mw.Wire());
    });
  }

  Shape sweep(const Shape& region, const Shape& path) override {
    return guarded("sweep", [&] {
      BRepOffsetAPI_MakePipe pipe(TopoDS::Wire(occ(path)), occ(region));
      pipe.Build();
      if (!pipe.IsDone()) throw KernelError("sweep failed: check the path's bends are wider than the profile");
      return wrap(pipe.Shape());
    });
  }

  Shape loft(const std::vector<Shape>& regions) override {
    return guarded("loft", [&] {
      BRepOffsetAPI_ThruSections thru(Standard_True, Standard_False);
      for (const Shape& r : regions) {
        TopExp_Explorer x(occ(r), TopAbs_FACE);
        if (!x.More()) throw KernelError("loft: a profile has no closed region");
        thru.AddWire(BRepTools::OuterWire(TopoDS::Face(x.Current())));
      }
      thru.CheckCompatibility(Standard_True);
      thru.Build();
      if (!thru.IsDone()) throw KernelError("loft failed: the profiles do not connect");
      return wrap(thru.Shape());
    });
  }

  Shape sweepTwist(const Shape& region, const Shape& path, double twistDeg, double endScale) override {
    if (std::abs(twistDeg) < 1e-9 && std::abs(endScale - 1) < 1e-9) return sweep(region, path);
    return guarded("twisted sweep", [&] {
      if (!(endScale > 0)) throw KernelError("sweep end scale must be > 0");
      TopExp_Explorer fx(occ(region), TopAbs_FACE);
      if (!fx.More()) throw KernelError("sweep: the profile has no closed region");
      const TopoDS_Wire profile = BRepTools::OuterWire(TopoDS::Face(fx.Current()));
      BRepAdaptor_CompCurve cc(TopoDS::Wire(occ(path)));
      const double t0 = cc.FirstParameter(), t1 = cc.LastParameter();
      const int n = std::min(64, std::max(8, int(std::abs(twistDeg) / 10) + 8));
      gp_Pnt p0;
      gp_Vec d0;
      cc.D1(t0, p0, d0);
      gp_Dir tan0(d0);
      gp_Dir x = std::abs(tan0.Z()) < 0.9 ? tan0.Crossed(gp_Dir(0, 0, 1)) : tan0.Crossed(gp_Dir(1, 0, 0));
      const gp_Ax3 from(p0, tan0, x);
      BRepOffsetAPI_ThruSections thru(Standard_True, Standard_False);
      for (int i = 0; i <= n; ++i) {
        const double f = double(i) / n;
        gp_Pnt pt;
        gp_Vec dv;
        cc.D1(t0 + f * (t1 - t0), pt, dv);
        const gp_Dir tan(dv);
        gp_Vec xv = gp_Vec(x) - gp_Vec(tan) * gp_Vec(x).Dot(gp_Vec(tan));  // parallel transport
        if (xv.Magnitude() < 1e-9) xv = gp_Vec(tan.Crossed(gp_Dir(0, 0, 1)));
        x = gp_Dir(xv);
        const double a = twistDeg * f * kPi / 180;
        const gp_Dir xr(gp_Vec(x) * std::cos(a) + gp_Vec(tan.Crossed(x)) * std::sin(a));
        gp_Trsf move;
        move.SetDisplacement(from, gp_Ax3(pt, tan, xr));
        gp_Trsf grow;
        grow.SetScale(pt, 1 + (endScale - 1) * f);
        thru.AddWire(TopoDS::Wire(BRepBuilderAPI_Transform(profile, grow * move, true).Shape()));
      }
      thru.CheckCompatibility(Standard_False);
      thru.Build();
      if (!thru.IsDone()) throw KernelError("twisted sweep failed: try less twist or a smoother path");
      return wrap(thru.Shape());
    });
  }

  Shape knit(const Shape& faces, double tol) override {
    return guarded("knit", [&] {
      BRepBuilderAPI_Sewing sew(tol);
      for (TopExp_Explorer x(occ(faces), TopAbs_FACE); x.More(); x.Next()) sew.Add(x.Current());
      sew.Perform();
      TopoDS_Compound c;
      BRep_Builder b;
      b.MakeCompound(c);
      int solids = 0, open = 0;
      for (TopExp_Explorer x(sew.SewedShape(), TopAbs_SHELL); x.More(); x.Next()) {
        const TopoDS_Shell shell = TopoDS::Shell(x.Current());
        if (!BRep_Tool::IsClosed(shell)) { ++open; continue; }
        BRepBuilderAPI_MakeSolid ms(shell);
        if (!ms.IsDone()) { ++open; continue; }
        ShapeFix_Solid fix(ms.Solid());
        fix.Perform();
        b.Add(c, fix.Solid());
        ++solids;
      }
      if (!solids) throw KernelError(open ? "knit: the faces leave gaps, so they do not close up a solid (raise the tolerance?)" : "knit: no faces to knit");
      return wrap(c);
    });
  }

  Shape wrapOnCylinder(const Profile& profile, Vec3 center, Vec3 axis, Vec3 xdir, double R, double r0, double r1) override {
    return guarded("wrap", [&] {
      if (!(R > 0) || !(r0 > 0) || !(r1 > r0)) throw KernelError("wrap: bad radii");
      const gp_Ax3 ax(P(center), D(axis), D(xdir));
      const Vec3 ydir = cross(normalized(axis), normalized(xdir));
      const Vec3 touch = center + normalized(xdir) * R;
      // Each loop as a polygon in sketch coordinates, then in the cylinder's (angle, height).
      std::vector<std::vector<Vec2>> polys;
      for (size_t i = 0; i < profile.loops.size(); ++i) polys.push_back(buildLoop(profile.loops[i], profile.frame, i).poly);
      auto uv = [&](Vec2 q) {
        const Vec3 w = profile.frame.toWorld(q);
        return gp_Pnt2d(dot(w - touch, ydir) / R, dot(w - center, normalized(axis)));
      };
      auto solidAt = [&](const std::vector<Vec2>& poly) {
        std::vector<gp_Pnt2d> pts;
        for (Vec2 q : poly) pts.push_back(uv(q));
        double area = 0;
        for (size_t i = 0; i < pts.size(); ++i) {
          const gp_Pnt2d& a = pts[i];
          const gp_Pnt2d& b = pts[(i + 1) % pts.size()];
          area += a.X() * b.Y() - b.X() * a.Y();
        }
        if (area < 0) std::reverse(pts.begin(), pts.end());
        if (std::abs(area) < 1e-12) throw KernelError("wrap: a loop has no area");
        // One face per radius with the same (angle, height) outline, then sides between them.
        auto faceAt = [&](double r) {
          Handle(Geom_CylindricalSurface) surf = new Geom_CylindricalSurface(ax, r);
          BRepBuilderAPI_MakeWire mw;
          for (size_t i = 0; i < pts.size(); ++i) {
            const gp_Pnt2d& a = pts[i];
            const gp_Pnt2d& b = pts[(i + 1) % pts.size()];
            if (a.Distance(b) < 1e-12) continue;
            Handle(Geom2d_TrimmedCurve) seg = GCE2d_MakeSegment(a, b).Value();
            mw.Add(BRepBuilderAPI_MakeEdge(seg, surf).Edge());
          }
          TopoDS_Wire w = mw.Wire();
          BRepLib::BuildCurves3d(w);
          BRepBuilderAPI_MakeFace mf(surf, w, true);
          if (!mf.IsDone()) throw KernelError("wrap: cannot lay the profile on the cylinder");
          ShapeFix_Face fix(mf.Face());
          fix.Perform();
          return std::make_pair(fix.Face(), w);
        };
        const auto inner = faceAt(r0), outer = faceAt(r1);
        BRepBuilderAPI_Sewing sew(1e-6);
        sew.Add(inner.first);
        sew.Add(outer.first);
        BRepTools_WireExplorer ei(inner.second), eo(outer.second);
        for (; ei.More() && eo.More(); ei.Next(), eo.Next()) sew.Add(BRepFill::Face(ei.Current(), eo.Current()));
        sew.Perform();
        TopExp_Explorer sx(sew.SewedShape(), TopAbs_SHELL);
        if (!sx.More()) throw KernelError("wrap: the wrapped profile does not close up");
        BRepBuilderAPI_MakeSolid ms(TopoDS::Shell(sx.Current()));
        ShapeFix_Solid fix(ms.Solid());
        fix.Perform();
        return fix.Solid();
      };
      // Nesting: even depth adds, odd depth (holes) cuts.
      TopoDS_Shape result;
      std::vector<TopoDS_Shape> holes;
      for (size_t i = 0; i < polys.size(); ++i) {
        int depth = 0;
        for (size_t j = 0; j < polys.size(); ++j)
          if (j != i && insidePoly(polys[j], polys[i].front())) ++depth;
        const TopoDS_Shape s = solidAt(polys[i]);
        if (depth % 2) holes.push_back(s);
        else result = result.IsNull() ? s : BRepAlgoAPI_Fuse(result, s).Shape();
      }
      if (result.IsNull()) throw KernelError("wrap: nothing to wrap");
      for (const TopoDS_Shape& h : holes) result = BRepAlgoAPI_Cut(result, h).Shape();
      return wrap(result);
    });
  }

  Shape thinRegion(const Shape& region, double t) override {
    return guarded("thin feature", [&] {
      TopoDS_Shape result = occ(region);
      for (TopExp_Explorer x(occ(region), TopAbs_FACE); x.More(); x.Next()) {
        const TopoDS_Face face = TopoDS::Face(x.Current());
        BRepOffsetAPI_MakeOffset inner(face, GeomAbs_Arc);
        inner.Perform(-t);
        if (!inner.IsDone()) throw KernelError("thin feature: the wall is too thick for this profile");
        BRepAdaptor_Surface s(face);
        if (s.GetType() != GeomAbs_Plane) continue;
        for (TopExp_Explorer w(inner.Shape(), TopAbs_WIRE); w.More(); w.Next()) {
          BRepBuilderAPI_MakeFace hole(s.Plane(), TopoDS::Wire(w.Current()));
          if (!hole.IsDone()) continue;
          BRepAlgoAPI_Cut cut(result, hole.Face());
          if (cut.IsDone()) result = cut.Shape();
        }
      }
      return wrap(result);
    });
  }

  Shape revolve(const Shape& region, Vec3 origin, Vec3 axis, double angleDeg) override {
    return guarded("revolve", [&] {
      gp_Ax1 ax(P(origin), D(axis));
      if (std::fabs(angleDeg) >= 360 - 1e-9) {
        BRepPrimAPI_MakeRevol mk(occ(region), ax, true);
        return wrap(mk.Shape());
      }
      BRepPrimAPI_MakeRevol mk(occ(region), ax, angleDeg * kPi / 180, true);
      return wrap(mk.Shape());
    });
  }

  Shape cylinder(Vec3 base, Vec3 dir, double radius, double height) override {
    return guarded("cylinder", [&] {
      return wrap(BRepPrimAPI_MakeCylinder(gp_Ax2(P(base), D(dir)), radius, height).Shape());
    });
  }

  Shape compound(const std::vector<Shape>& parts) override {
    TopoDS_Compound c;
    BRep_Builder bb;
    bb.MakeCompound(c);
    for (const auto& p : parts) bb.Add(c, occ(p));
    return wrap(c);
  }

  OpResult boolean(const Shape& body, const Shape& tool, Bool op) override {
    const char* what = op == Bool::Fuse ? "add (boolean union)" : "cut (boolean subtract)";
    return guarded(what, [&] {
      TopTools_ListOfShape args, tools;
      args.Append(occ(body));
      for (TopExp_Explorer ex(occ(tool), TopAbs_SOLID); ex.More(); ex.Next()) tools.Append(ex.Current());
      if (tools.IsEmpty()) tools.Append(occ(tool));

      std::unique_ptr<BRepAlgoAPI_BooleanOperation> bop;
      if (op == Bool::Fuse) bop = std::make_unique<BRepAlgoAPI_Fuse>();
      else bop = std::make_unique<BRepAlgoAPI_Cut>();
      bop->SetArguments(args);
      bop->SetTools(tools);
      // Serial: when a parallel boolean fails inside OCCT 7.9 (e.g. BOPAlgo_AlertBuilderFailed on
      // coincident cylinders), it leaves state behind that makes later booleans crash ("stack
      // smashing detected") or hang. Non-destructive: the body is shared with the previous step's
      // cached state, so a boolean (failed or not) must not change its tolerances in place.
      bop->SetNonDestructive(true);
      bop->SetRunParallel(false);
      bop->Build();
      if (!bop->IsDone() || bop->HasErrors()) throw KernelError(std::string(what) + " failed: " + bopErrors(*bop));

      // Merge coplanar / co-cylindrical pieces so the result has clean faces.
      ShapeUpgrade_UnifySameDomain unify(bop->Shape(), true, true, false);
      unify.Build();
      Handle(BRepTools_History) uh = unify.History();
      TopoDS_Shape result = unify.Shape();

      const ShapeData& in = data(body);
      in.index();
      TopTools_IndexedMapOfShape outFaces;
      TopExp::MapShapes(result, TopAbs_FACE, outFaces);
      std::vector<int> source(outFaces.Extent(), -1);
      mapImages(in.faceMap, outFaces, [&](const TopoDS_Shape& f) {
        TopTools_ListOfShape out;
        for (const TopoDS_Shape& a : images(*bop, f)) {
          if (uh->IsRemoved(a)) continue;
          const TopTools_ListOfShape& um = uh->Modified(a);
          if (um.IsEmpty()) out.Append(a);
          else for (const TopoDS_Shape& b : um) out.Append(b);
        }
        return out;
      }, source);
      return OpResult{wrap(result), source};
    });
  }

  OpResult fillet(const Shape& body, const std::vector<int>& edges, double radius) override {
    std::lock_guard<std::mutex> lock(blendMutex());
    return guarded("fillet", [&] {
      const ShapeData& in = data(body);
      in.index();
      BRepFilletAPI_MakeFillet mk(in.shape);
      for (int e : edges) mk.Add(radius, TopoDS::Edge(edgeAt(in, e)));
      mk.Build();
      if (!mk.IsDone()) throw KernelError("fillet failed");
      return finish(in, mk, false);
    });
  }

  OpResult chamfer(const Shape& body, const std::vector<int>& edges, double distance) override {
    std::lock_guard<std::mutex> lock(blendMutex());
    return guarded("chamfer", [&] {
      const ShapeData& in = data(body);
      in.index();
      BRepFilletAPI_MakeChamfer mk(in.shape);
      for (int e : edges) mk.Add(distance, TopoDS::Edge(edgeAt(in, e)));
      mk.Build();
      if (!mk.IsDone()) throw KernelError("chamfer failed");
      return finish(in, mk, false);
    });
  }

  double minDistance(const Shape& a, const Shape& b) override {
    return guarded("distance", [&] {
      BRepExtrema_DistShapeShape d(occ(a), occ(b));
      if (!d.IsDone()) throw KernelError("distance failed");
      return d.Value();
    });
  }

  OpResult draft(const Shape& body, const std::vector<int>& faces, Vec3 pull, Vec3 neutralPoint, double angleDeg) override {
    std::lock_guard<std::mutex> lock(blendMutex());
    return guarded("draft", [&] {
      const ShapeData& in = data(body);
      in.index();
      const gp_Dir dir(V(pull));
      const gp_Pln neutral(P(neutralPoint), dir);
      BRepOffsetAPI_DraftAngle mk(in.shape);
      for (int f : faces) {
        if (f < 0 || f >= in.faceMap.Extent()) throw KernelError("face index out of range");
        mk.Add(TopoDS::Face(in.faceMap(f + 1)), dir, angleDeg * M_PI / 180, neutral);
        if (!mk.AddDone()) throw KernelError("draft: a face cannot lean that far (or is parallel to the neutral plane)");
      }
      mk.Build();
      if (!mk.IsDone()) throw KernelError("draft failed");
      return finish(in, mk, false);
    });
  }

  OpResult filletVariable(const Shape& body, const std::vector<int>& edges, double r1, double r2) override {
    std::lock_guard<std::mutex> lock(blendMutex());
    return guarded("variable fillet", [&] {
      const ShapeData& in = data(body);
      in.index();
      BRepFilletAPI_MakeFillet mk(in.shape);
      for (int e : edges) mk.Add(r1, r2, TopoDS::Edge(edgeAt(in, e)));
      mk.Build();
      if (!mk.IsDone()) throw KernelError("variable fillet failed");
      return finish(in, mk, false);
    });
  }

  OpResult chamferTwo(const Shape& body, const std::vector<int>& edges, double d1, double d2) override {
    std::lock_guard<std::mutex> lock(blendMutex());
    return guarded("chamfer", [&] {
      const ShapeData& in = data(body);
      in.index();
      BRepFilletAPI_MakeChamfer mk(in.shape);
      for (int e : edges) {
        const TopoDS_Edge edge = TopoDS::Edge(edgeAt(in, e));
        const TopTools_ListOfShape& faces = in.edgeFaces.FindFromKey(edge);
        if (faces.IsEmpty()) throw KernelError("chamfer: an edge with no face");
        mk.Add(d1, d2, edge, TopoDS::Face(faces.First()));
      }
      mk.Build();
      if (!mk.IsDone()) throw KernelError("chamfer failed");
      return finish(in, mk, false);
    });
  }

  OpResult shell(const Shape& body, const std::vector<int>& openFaces, double thickness) override {
    std::lock_guard<std::mutex> lock(blendMutex());
    return guarded("shell", [&] {
      const ShapeData& in = data(body);
      in.index();
      TopTools_ListOfShape closing;
      for (int f : openFaces) {
        if (f < 0 || f >= in.faceMap.Extent()) throw KernelError("face index out of range");
        closing.Append(in.faceMap(f + 1));
      }
      BRepOffsetAPI_MakeThickSolid mk;
      mk.MakeThickSolidByJoin(in.shape, closing, -thickness, 1e-4, BRepOffset_Skin, false, false,
                              GeomAbs_Intersection);
      if (!mk.IsDone()) throw KernelError("shell failed");
      // MakeThickSolid's history maps faces to their inner offset copies, so the
      // outer faces are matched by geometry instead.
      TopTools_IndexedMapOfShape outFaces;
      TopExp::MapShapes(mk.Shape(), TopAbs_FACE, outFaces);
      std::vector<int> source(outFaces.Extent(), -1);
      for (int i = 1; i <= in.faceMap.Extent(); ++i) {
        int k = outFaces.FindIndex(in.faceMap(i));
        if (k > 0) source[k - 1] = i - 1;
      }
      mapByGeometry(in.faceMap, outFaces, openFaces, source);  // removed faces own nothing
      return OpResult{wrap(mk.Shape()), source};
    });
  }

  const std::vector<FaceInfo>& faces(const Shape& s) override {
    fillInfo(data(s));
    return data(s).faces;
  }
  const std::vector<EdgeInfo>& edges(const Shape& s) override {
    fillInfo(data(s));
    return data(s).edges;
  }

  double distanceToFace(const Shape& s, int face, Vec3 point) override {
    return guarded("point-to-face distance", [&] {
      const ShapeData& d = data(s);
      d.index();
      if (face < 0 || face >= d.faceMap.Extent()) throw KernelError("face index out of range");
      BRepExtrema_DistShapeShape dist(BRepBuilderAPI_MakeVertex(P(point)), d.faceMap(face + 1));
      if (!dist.IsDone()) throw KernelError("point-to-face distance failed");
      return dist.Value();
    });
  }

  double distanceToEdge(const Shape& s, int edge, Vec3 point) override {
    return guarded("point-to-edge distance", [&] {
      const ShapeData& d = data(s);
      d.index();
      BRepExtrema_DistShapeShape dist(BRepBuilderAPI_MakeVertex(P(point)), edgeAt(d, edge));
      if (!dist.IsDone()) throw KernelError("point-to-edge distance failed");
      return dist.Value();
    });
  }

  int solidCount(const Shape& s) override {
    int n = 0;
    for (TopExp_Explorer ex(occ(s), TopAbs_SOLID); ex.More(); ex.Next()) ++n;
    return n;
  }

  MassProps massProps(const Shape& s) override {
    return guarded("mass properties", [&] {
      MassProps m;
      GProp_GProps v, a;
      BRepGProp::VolumeProperties(occ(s), v);
      BRepGProp::SurfaceProperties(occ(s), a);
      m.volume = v.Mass();
      m.area = a.Mass();
      const gp_Pnt c = v.CentreOfMass();
      m.centroid = {c.X(), c.Y(), c.Z()};
      const gp_Mat I = v.MatrixOfInertia();  // about the center of mass
      m.inertia = {I(1, 1), I(2, 2), I(3, 3), I(1, 2), I(1, 3), I(2, 3)};
      double p1 = 0, p2 = 0, p3 = 0;
      v.PrincipalProperties().Moments(p1, p2, p3);
      std::array<double, 3> p{p1, p2, p3};
      std::sort(p.begin(), p.end());
      m.principal = p;
      return m;
    });
  }

  MassProps sectionProps(const Shape& s, Vec3 o, Vec3 n) override {
    return guarded("section properties", [&] {
      MassProps m;
      Bnd_Box box;
      BRepBndLib::Add(occ(s), box);
      if (box.IsVoid()) return m;
      const double size = std::sqrt(box.SquareExtent()) * 2 + 10;
      const TopoDS_Face plane = BRepBuilderAPI_MakeFace(gp_Pln(P(o), gp_Dir(n.x, n.y, n.z)), -size, size, -size, size).Face();
      BRepAlgoAPI_Common cut(occ(s), plane);
      if (!cut.IsDone()) throw KernelError("the section cut failed");
      GProp_GProps g;
      BRepGProp::SurfaceProperties(cut.Shape(), g);
      m.area = g.Mass();
      if (m.area > 1e-12) {
        const gp_Pnt c = g.CentreOfMass();
        m.centroid = {c.X(), c.Y(), c.Z()};
      }
      return m;
    });
  }

  Shape thicken(const Shape& body, const std::vector<int>& faces, double t) override {
    return guarded("thicken", [&] {
      const ShapeData& in = data(body);
      in.index();
      TopoDS_Compound c;
      BRep_Builder b;
      b.MakeCompound(c);
      for (int f : faces) {
        if (f < 0 || f >= in.faceMap.Extent()) throw KernelError("face index out of range");
        const TopoDS_Face face = TopoDS::Face(in.faceMap(f + 1));
        double u0, u1, v0, v1;
        BRepTools::UVBounds(face, u0, u1, v0, v1);
        BRepAdaptor_Surface ad(face);
        BRepLProp_SLProps props(ad, (u0 + u1) / 2, (v0 + v1) / 2, 1, 1e-7);
        if (!props.IsNormalDefined()) throw KernelError("a face has no normal to thicken along");
        gp_Dir n = props.Normal();
        if (face.Orientation() == TopAbs_REVERSED) n.Reverse();
        BRepPrimAPI_MakePrism mk(face, gp_Vec(n) * t);
        if (!mk.IsDone()) throw KernelError("thicken failed");
        b.Add(c, mk.Shape());
      }
      return wrap(c);
    });
  }

  Shape scale(const Shape& s, Vec3 center, double factor) override {
    return guarded("scale", [&] {
      gp_Trsf t;
      t.SetScale(P(center), factor);
      BRepBuilderAPI_Transform mk(occ(s), t, true);
      return wrap(mk.Shape());
    });
  }

  View2D project(const Shape& s, Vec3 dir, Vec3 xdir, bool withHidden) override {
    return guarded("drawing view", [&] {
      View2D v;
      Handle(HLRBRep_Algo) algo = new HLRBRep_Algo();
      algo->Add(occ(s));
      algo->Projector(HLRAlgo_Projector(gp_Ax2(gp_Pnt(0, 0, 0), gp_Dir(dir.x, dir.y, dir.z), gp_Dir(xdir.x, xdir.y, xdir.z))));
      algo->Update();
      algo->Hide();
      HLRBRep_HLRToShape out(algo);
      bool first = true;
      auto flatten = [&](const TopoDS_Shape& c, std::vector<std::vector<std::array<double, 2>>>& lines, bool box) {
        if (c.IsNull()) return;
        for (TopExp_Explorer e(c, TopAbs_EDGE); e.More(); e.Next()) {
          BRepAdaptor_Curve curve(TopoDS::Edge(e.Current()));
          std::vector<std::array<double, 2>> line;
          if (curve.GetType() == GeomAbs_Line) {
            const gp_Pnt a = curve.Value(curve.FirstParameter()), b = curve.Value(curve.LastParameter());
            line = {{a.X(), a.Y()}, {b.X(), b.Y()}};
          } else {
            GCPnts_QuasiUniformDeflection pts(curve, 0.02);
            if (!pts.IsDone()) continue;
            for (int i = 1; i <= pts.NbPoints(); ++i) line.push_back({pts.Value(i).X(), pts.Value(i).Y()});
          }
          if (box)
            for (const auto& p : line) {
              if (first) { v.box = {p[0], p[1], p[0], p[1]}; first = false; }
              v.box = {std::min(v.box[0], p[0]), std::min(v.box[1], p[1]), std::max(v.box[2], p[0]), std::max(v.box[3], p[1])};
            }
          if (line.size() >= 2) lines.push_back(std::move(line));
        }
      };
      flatten(out.VCompound(), v.visible, true);         // sharp edges
      flatten(out.OutLineVCompound(), v.visible, true);  // silhouettes of round faces
      flatten(out.Rg1LineVCompound(), v.visible, true);  // smooth (tangent) edges
      if (withHidden) {
        flatten(out.HCompound(), v.hidden, false);
        flatten(out.OutLineHCompound(), v.hidden, false);
      }
      return v;
    });
  }

  // A point well inside face i and its outward normal there.
  static bool faceSample(const TopoDS_Face& f, gp_Pnt& p, gp_Dir& n) {
    if (!pointInside(f, p)) return false;
    BRepAdaptor_Surface ad(f);
    double u0, u1, v0, v1;
    BRepTools::UVBounds(f, u0, u1, v0, v1);
    // pointInside gives the 3D point; find its uv again by projecting (cheap enough per face).
    GeomAPI_ProjectPointOnSurf proj(p, BRep_Tool::Surface(f));
    if (!proj.NbPoints()) return false;
    double u = 0, v = 0;
    proj.LowerDistanceParameters(u, v);
    BRepLProp_SLProps props(ad, u, v, 1, 1e-7);
    if (!props.IsNormalDefined()) return false;
    n = props.Normal();
    if (f.Orientation() == TopAbs_REVERSED) n.Reverse();
    return true;
  }
  // Distance along the ray to the first hit beyond `skip`, or -1.
  static double firstHit(IntCurvesFace_ShapeIntersector& inter, const gp_Pnt& from, const gp_Dir& d, double skip) {
    inter.Perform(gp_Lin(from, d), skip, 1e12);
    double best = -1;
    if (inter.IsDone())
      for (int i = 1; i <= inter.NbPnt(); ++i)
        if (inter.WParameter(i) > skip && (best < 0 || inter.WParameter(i) < best)) best = inter.WParameter(i);
    return best;
  }

  bool facePointNormal(const Shape& s, int face, Vec3& point, Vec3& normal) override {
    return guarded("face point", [&] {
      const ShapeData& in = data(s);
      in.index();
      if (face < 0 || face >= in.faceMap.Extent()) return false;
      gp_Pnt p;
      gp_Dir n;
      if (!faceSample(TopoDS::Face(in.faceMap(face + 1)), p, n)) return false;
      point = {p.X(), p.Y(), p.Z()};
      normal = {n.X(), n.Y(), n.Z()};
      return true;
    });
  }

  std::vector<double> faceThickness(const Shape& s) override {
    return guarded("thickness analysis", [&] {
      const ShapeData& in = data(s);
      in.index();
      IntCurvesFace_ShapeIntersector inter;
      inter.Load(occ(s), 1e-7);
      std::vector<double> out;
      for (int i = 1; i <= in.faceMap.Extent(); ++i) {
        gp_Pnt p;
        gp_Dir n;
        if (!faceSample(TopoDS::Face(in.faceMap(i)), p, n)) { out.push_back(-1); continue; }
        out.push_back(firstHit(inter, p, n.Reversed(), 1e-5));
      }
      return out;
    });
  }

  std::vector<int> undercutFaces(const Shape& s, Vec3 pull) override {
    return guarded("undercut analysis", [&] {
      const ShapeData& in = data(s);
      in.index();
      IntCurvesFace_ShapeIntersector inter;
      inter.Load(occ(s), 1e-7);
      const gp_Dir up(pull.x, pull.y, pull.z);
      std::vector<int> out;
      for (int i = 1; i <= in.faceMap.Extent(); ++i) {
        gp_Pnt p;
        gp_Dir n;
        int blocked = 0;
        if (faceSample(TopoDS::Face(in.faceMap(i)), p, n)) {
          const double c = n.Dot(up);
          if (std::abs(c) > 1e-3) blocked = firstHit(inter, p, c > 0 ? up : up.Reversed(), 1e-5) > 0;
        }
        out.push_back(blocked);
      }
      return out;
    });
  }

  View2D sectionView(const Shape& s, Vec3 o, Vec3 dir, Vec3 xdir, bool withHidden) override {
    const auto parts = guarded("section view", [&] {
      Bnd_Box box;
      BRepBndLib::Add(occ(s), box);
      if (box.IsVoid()) throw KernelError("nothing to cut");
      const double size = std::sqrt(box.SquareExtent()) * 2 + 10;
      const gp_Dir z(dir.x, dir.y, dir.z), x(xdir.x, xdir.y, xdir.z);
      const gp_Dir y = z.Crossed(x);
      const gp_Pnt corner = P(o).Translated(gp_Vec(x) * -size + gp_Vec(y) * -size);
      const TopoDS_Shape half = BRepPrimAPI_MakeBox(gp_Ax2(corner, z, x), 2 * size, 2 * size, size).Shape();
      BRepAlgoAPI_Cut rest(occ(s), half);
      if (!rest.IsDone()) throw KernelError("the section cut failed");
      const TopoDS_Face plane = BRepBuilderAPI_MakeFace(gp_Pln(P(o), z), -size, size, -size, size).Face();
      BRepAlgoAPI_Common face(occ(s), plane);
      std::vector<std::vector<std::array<double, 2>>> cut;
      if (face.IsDone())
        for (TopExp_Explorer e(face.Shape(), TopAbs_EDGE); e.More(); e.Next()) {
          BRepAdaptor_Curve curve(TopoDS::Edge(e.Current()));
          std::vector<std::array<double, 2>> line;
          auto add = [&](const gp_Pnt& p) { line.push_back({gp_Vec(p.XYZ()).Dot(gp_Vec(x)), gp_Vec(p.XYZ()).Dot(gp_Vec(y))}); };
          if (curve.GetType() == GeomAbs_Line) {
            add(curve.Value(curve.FirstParameter()));
            add(curve.Value(curve.LastParameter()));
          } else {
            GCPnts_QuasiUniformDeflection pts(curve, 0.02);
            if (!pts.IsDone()) continue;
            for (int i = 1; i <= pts.NbPoints(); ++i) add(pts.Value(i));
          }
          if (line.size() >= 2) cut.push_back(std::move(line));
        }
      return std::make_pair(wrap(rest.Shape()), cut);
    });
    View2D v = project(parts.first, dir, xdir, withHidden);
    v.cut = parts.second;
    return v;
  }

  double volume(const Shape& s) override {
    return guarded("volume", [&] {
      GProp_GProps g;
      BRepGProp::VolumeProperties(occ(s), g);
      return g.Mass();
    });
  }

  std::array<Vec3, 2> bounds(const Shape& s) override {
    return guarded("bounding box", [&] {
      Bnd_Box box;
      BRepBndLib::AddOptimal(occ(s), box, false, false);
      if (box.IsVoid()) return std::array<Vec3, 2>{};
      double x0, y0, z0, x1, y1, z1;
      box.Get(x0, y0, z0, x1, y1, z1);
      return std::array<Vec3, 2>{Vec3{x0, y0, z0}, Vec3{x1, y1, z1}};
    });
  }

  std::array<Vec3, 2> faceBounds(const Shape& s, const std::vector<int>& faces) override {
    return guarded("bounding box", [&] {
      const ShapeData& d = data(s);
      d.index();
      Bnd_Box box;
      for (int i : faces)
        if (i >= 0 && i < d.faceMap.Extent()) BRepBndLib::AddOptimal(d.faceMap(i + 1), box, false, false);
      if (box.IsVoid()) return std::array<Vec3, 2>{};
      double x0, y0, z0, x1, y1, z1;
      box.Get(x0, y0, z0, x1, y1, z1);
      return std::array<Vec3, 2>{Vec3{x0, y0, z0}, Vec3{x1, y1, z1}};
    });
  }

  bool isValid(const Shape& s) override {
    try {
      return BRepCheck_Analyzer(occ(s)).IsValid();
    } catch (const Standard_Failure&) {
      return false;
    }
  }

  Mesh mesh(const Shape& s, double tolerance) override {
    return guarded("mesh", [&] {
      const ShapeData& d = data(s);
      d.index();
      BRepMesh_IncrementalMesh(d.shape, tolerance, false, 0.35, true);
      Mesh m;
      for (int i = 1; i <= d.faceMap.Extent(); ++i) {
        const TopoDS_Face& f = TopoDS::Face(d.faceMap(i));
        uint32_t first = uint32_t(m.indices.size());
        TopLoc_Location loc;
        Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(f, loc);
        if (tri.IsNull()) {
          m.faceRanges.push_back({first, 0});
          continue;
        }
        const gp_Trsf tr = loc.Transformation();
        const uint32_t base = uint32_t(m.positions.size() / 3);
        const bool reversed = f.Orientation() == TopAbs_REVERSED;
        // Normals from the surface itself (BRepGProp_Face handles orientation and location).
        BRepGProp_Face pf(f);
        std::vector<gp_Vec> normals(tri->NbNodes() + 1);
        for (int k = 1; k <= tri->NbNodes(); ++k) {
          gp_Pnt p = tri->Node(k).Transformed(tr);
          m.positions.insert(m.positions.end(), {float(p.X()), float(p.Y()), float(p.Z())});
          if (tri->HasUVNodes()) {
            gp_Pnt2d uv = tri->UVNode(k);
            gp_Pnt q;
            pf.Normal(uv.X(), uv.Y(), q, normals[k]);
          }
        }
        std::vector<gp_Vec> flat(tri->NbNodes() + 1, gp_Vec(0, 0, 0));
        for (int k = 1; k <= tri->NbTriangles(); ++k) {
          int a, b, c;
          tri->Triangle(k).Get(a, b, c);
          if (reversed) std::swap(b, c);
          m.indices.insert(m.indices.end(), {base + a - 1, base + b - 1, base + c - 1});
          gp_Pnt pa = tri->Node(a).Transformed(tr), pb = tri->Node(b).Transformed(tr), pc = tri->Node(c).Transformed(tr);
          gp_Vec fn = gp_Vec(pa, pb).Crossed(gp_Vec(pa, pc));
          flat[a] += fn;
          flat[b] += fn;
          flat[c] += fn;
        }
        for (int k = 1; k <= tri->NbNodes(); ++k) {
          gp_Vec n = normals[k].Magnitude() > 1e-12 ? normals[k] : flat[k];
          if (n.Magnitude() > 1e-12) n.Normalize();
          m.normals.insert(m.normals.end(), {float(n.X()), float(n.Y()), float(n.Z())});
        }
        m.faceRanges.push_back({first, uint32_t(m.indices.size()) - first});
      }
      return m;
    });
  }

  void writeStep(const Shape& s, const std::string& path, const std::string& name) override {
    std::lock_guard<std::mutex> lock(stepMutex());
    guarded("STEP export", [&] {
      Interface_Static::SetCVal("write.step.unit", "MM");
      Interface_Static::SetCVal("write.step.schema", "AP214IS");
      STEPControl_Writer w;
      if (w.Transfer(occ(s), STEPControl_AsIs) != IFSelect_RetDone) throw KernelError("STEP export failed");
      Handle(StepData_StepModel) model = w.Model();
      for (int i = 1; i <= model->NbEntities(); ++i) {
        Handle(StepBasic_Product) p = Handle(StepBasic_Product)::DownCast(model->Value(i));
        if (p.IsNull()) continue;
        p->SetName(new TCollection_HAsciiString(name.c_str()));
        p->SetId(new TCollection_HAsciiString(name.c_str()));
      }
      if (w.Write(path.c_str()) != IFSelect_RetDone) throw KernelError("cannot write " + path);
    });
  }

  void writeStl(const Shape& s, const std::string& path, double tolerance) override {
    guarded("STL export", [&] {
      BRepMesh_IncrementalMesh(occ(s), tolerance, false, 0.35, true);
      StlAPI_Writer w;
      w.ASCIIMode() = false;
      if (!w.Write(occ(s), path.c_str())) throw KernelError("cannot write " + path);
    });
  }

  void setStepCache(const std::string& dir) override { stepCache_ = dir; }
  std::string referenceBase(const std::string& key) const {
    return stepCache_.empty() ? "" : stepCache_+"/ref-v1-" OCC_VERSION_COMPLETE "-"+key;
  }
  Shape cachedRef(const std::string& key, std::vector<FaceLookPtr>& looks) {
    auto base=referenceBase(key);
    return base.empty() ? Shape{} : readCachedStep(base,looks);
  }
  void saveRef(const std::string& key,const Shape& shape,const std::vector<FaceLookPtr>& looks) {
    auto base=referenceBase(key);
    if (!base.empty()) writeCachedStep(base,shape,looks);
  }

  Shape readStep(const std::string& path, std::vector<FaceLookPtr>* looks) override {
    const std::string cached = stepCacheFile(path);
    if (cached.empty()) return readStepFile(path, looks);
    std::vector<FaceLookPtr> all;
    Shape s = readCachedStep(cached, all);
    if (!s) {
      s = readStepFile(path, &all);
      writeCachedStep(cached, s, all);
    }
    if (looks) *looks = std::move(all);
    return s;
  }

private:
  std::string stepCache_;
  static bool writeCachedShape(const std::string& base, const TopoDS_Shape& s) {
    namespace fs = std::filesystem;
    std::error_code ec;
    {
      std::ofstream out(fs::u8path(base + ".brep.tmp"), std::ios::binary);
      BinTools::Write(s, out, Standard_False, Standard_False, BinTools_FormatVersion_CURRENT);
      if (!out) return false;
    }
    fs::rename(fs::u8path(base + ".brep.tmp"), fs::u8path(base + ".brep"), ec);
    return !ec;
  }

  // "<cache>/<hash>" for a STEP file ("" = no cache, or the file can't be looked at).
  std::string stepCacheFile(const std::string& path) {
    if (stepCache_.empty()) return {};
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path p = fs::u8path(path);
    const auto size = fs::file_size(p, ec);
    if (ec) return {};
    const auto time = fs::last_write_time(p, ec).time_since_epoch().count();
    if (ec) return {};
    std::string text = fs::absolute(p, ec).u8string() + "|" + std::to_string(size) + "|" + std::to_string(time) +
                       "|" OCC_VERSION_COMPLETE "|step cache 1";
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : text) h = (h ^ c) * 1099511628211ull;
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return stepCache_ + "/" + buf;
  }

  // The cached shape and its looks, or null if there is none (or it doesn't fit).
  Shape readCachedStep(const std::string& base, std::vector<FaceLookPtr>& looks) {
    namespace fs = std::filesystem;
    try {
      std::ifstream shapeIn(fs::u8path(base + ".brep"), std::ios::binary);
      std::ifstream looksIn(fs::u8path(base + ".looks"), std::ios::binary);
      if (!shapeIn || !looksIn) return nullptr;
      std::string magic;
      size_t nLooks = 0, nFaces = 0;
      looksIn >> magic >> nLooks >> nFaces;
      if (magic != "cadlooks1" || !looksIn) return nullptr;
      std::vector<FaceLookPtr> table;
      for (size_t i = 0; i < nLooks; ++i) {
        auto l = std::make_shared<FaceLook>();
        looksIn >> l->colored >> l->r >> l->g >> l->b;
        looksIn.get();  // the space before the component
        std::getline(looksIn, l->component);
        table.push_back(l);
      }
      looks.assign(nFaces, nullptr);
      for (size_t i = 0; i < nFaces; ++i) {
        long k = -1;
        looksIn >> k;
        if (k >= 0 && size_t(k) < table.size()) looks[i] = table[size_t(k)];
      }
      if (!looksIn) return nullptr;
      TopoDS_Shape s;
      guarded("STEP cache read", [&] {
        BinTools::Read(s, shapeIn);
        return 0;
      });
      if (s.IsNull()) return nullptr;
      TopTools_IndexedMapOfShape faces;
      TopExp::MapShapes(s, TopAbs_FACE, faces);
      if (size_t(faces.Extent()) != nFaces) return nullptr;
      std::error_code ec;  // used now: the cache keeps what was used last
      fs::last_write_time(fs::u8path(base + ".brep"), fs::file_time_type::clock::now(), ec);
      return wrap(s);
    } catch (...) {
      return nullptr;  // a broken cache file: read the STEP instead
    }
  }

  void writeCachedStep(const std::string& base, const Shape& s, const std::vector<FaceLookPtr>& looks) {
    namespace fs = std::filesystem;
    try {
      std::error_code ec;
      fs::create_directories(fs::u8path(stepCache_), ec);
      std::map<const FaceLook*, size_t> index;
      std::vector<const FaceLook*> table;
      for (const auto& l : looks)
        if (l && !index.count(l.get())) {
          index[l.get()] = table.size();
          table.push_back(l.get());
        }
      std::ostringstream text;
      text.precision(9);  // a float, exactly
      text << "cadlooks1 " << table.size() << " " << looks.size() << "\n";
      for (const FaceLook* l : table) {
        std::string component = l->component;
        std::replace(component.begin(), component.end(), '\n', ' ');
        text << int(l->colored) << " " << l->r << " " << l->g << " " << l->b << " " << component << "\n";
      }
      for (const auto& l : looks) text << (l ? long(index[l.get()]) : -1L) << "\n";
      // Write next to the target and rename, so a half-written file is never read.
      {
        std::ofstream out(fs::u8path(base + ".looks.tmp"), std::ios::binary);
        out << text.str();
        if (!out) return;
      }
      fs::rename(fs::u8path(base + ".looks.tmp"), fs::u8path(base + ".looks"), ec);
      if (ec || !writeCachedShape(base, occ(s))) return;
      pruneStepCache();
    } catch (...) {
      // No cache this time; the import itself worked.
    }
  }

  // Retain enough linked components for a large assembly and its next revision.
  void pruneStepCache() {
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    for (const auto& e : fs::directory_iterator(fs::u8path(stepCache_), ec))
      if (e.path().extension() == ".brep") files.emplace_back(e.last_write_time(ec), e.path());
    if (files.size() <= 128) return;
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = 128; i < files.size(); ++i) {
      fs::remove(files[i].second, ec);
      fs::path looks = files[i].second;
      fs::remove(looks.replace_extension(".looks"), ec);
    }
  }

public:
  // STEP reading and writing use OpenCascade's global settings and XCAF application: one at a
  // time, also when several kernels build parts in parallel.
  static std::mutex& stepMutex() {
    static std::mutex m;
    return m;
  }

  Shape readStepFile(const std::string& path, std::vector<FaceLookPtr>* looks) {
    std::lock_guard<std::mutex> lock(stepMutex());
    return guarded("STEP import", [&] {
      // Read as an XCAF document so the file's colors and names come along.
      Handle(XCAFApp_Application) app = XCAFApp_Application::GetApplication();
      Handle(TDocStd_Document) doc;
      app->NewDocument("BinXCAF", doc);
      struct Closer {
        Handle(XCAFApp_Application) app;
        Handle(TDocStd_Document) doc;
        ~Closer() {
          if (!doc.IsNull() && doc->IsOpened()) app->Close(doc);
        }
      } closer{app, doc};
      STEPCAFControl_Reader r;
      r.SetColorMode(true);
      r.SetNameMode(true);
      r.SetLayerMode(false);
      r.SetPropsMode(false);
      if (r.ReadFile(path.c_str()) != IFSelect_RetDone) throw KernelError("cannot read STEP file " + path);
      dropStepVoids(r.ChangeReader());
      if (!r.Transfer(doc)) throw KernelError("cannot read the shapes in STEP file " + path);
      StyledRead sr;
      sr.shapes = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
      sr.colors = XCAFDoc_DocumentTool::ColorTool(doc->Main());
      sr.builder.MakeCompound(sr.all);
      TDF_LabelSequence roots;
      sr.shapes->GetFreeShapes(roots);
      for (int i = 1; i <= roots.Length(); ++i) sr.walk(roots.Value(i), TopLoc_Location(), false, Quantity_Color(), "", 0);
      if (sr.count == 0) throw KernelError("STEP file " + path + " has no shape");
      // A file with one part gives that shape itself (as before), not a compound around it.
      TopoDS_Shape s = sr.all;
      if (sr.count == 1) s = TopoDS_Iterator(sr.all).Value();
      if (looks) {
        TopTools_IndexedMapOfShape faces;
        TopExp::MapShapes(s, TopAbs_FACE, faces);
        looks->assign(size_t(faces.Extent()), nullptr);
        for (int k = 1; k <= faces.Extent(); ++k) {
          int li = -1;
          if (sr.faceLook.Find(faces(k), li) && li >= 0) (*looks)[size_t(k - 1)] = sr.lookTable[size_t(li)];
        }
      }
      return wrap(s);
    });
  }

private:
  static const TopoDS_Shape& edgeAt(const ShapeData& d, int e) {
    if (e < 0 || e >= d.edgeFaces.Extent()) throw KernelError("edge index out of range");
    return d.edgeFaces.FindKey(e + 1);
  }

  template <class Mk>
  static OpResult finish(const ShapeData& in, Mk& mk, bool byGeometry) {
    TopoDS_Shape result = mk.Shape();
    TopTools_IndexedMapOfShape outFaces;
    TopExp::MapShapes(result, TopAbs_FACE, outFaces);
    std::vector<int> source(outFaces.Extent(), -1);
    mapImages(in.faceMap, outFaces, [&](const TopoDS_Shape& f) { return images(mk, f); }, source);
    if (byGeometry) mapByGeometry(in.faceMap, outFaces, {}, source);
    return OpResult{wrap(result), source};
  }

  static std::array<Vec3, 2> infoBounds(const TopoDS_Shape& shape) {
    Bnd_Box box;
    BRepBndLib::Add(shape, box);
    if (box.IsVoid()) return {};
    double x0, y0, z0, x1, y1, z1;
    box.Get(x0, y0, z0, x1, y1, z1);
    return {Vec3{x0, y0, z0}, Vec3{x1, y1, z1}};
  }

  static void fillInfo(const ShapeData& d) {
    if (d.infoDone) return;
    d.index();
    guarded("face/edge info", [&] {
      for (int i = 1; i <= d.faceMap.Extent(); ++i) {
        const TopoDS_Face& f = TopoDS::Face(d.faceMap(i));
        FaceInfo info;
        info.bounds = infoBounds(f);
        GProp_GProps g;
        BRepGProp::SurfaceProperties(f, g);
        info.area = g.Mass();
        info.centroid = toVec(g.CentreOfMass().XYZ());
        BRepAdaptor_Surface s(f, true);
        switch (s.GetType()) {
          case GeomAbs_Plane: {
            info.kind = SurfaceKind::Plane;
            BRepGProp_Face pf(f);
            double u1, u2, v1, v2;
            pf.Bounds(u1, u2, v1, v2);
            gp_Pnt p;
            gp_Vec n;
            pf.Normal((u1 + u2) / 2, (v1 + v2) / 2, p, n);
            if (n.Magnitude() > 1e-12) n.Normalize();
            info.normal = {n.X(), n.Y(), n.Z()};
            break;
          }
          case GeomAbs_Cylinder: {
            info.kind = SurfaceKind::Cylinder;
            gp_Cylinder c = s.Cylinder();
            info.axis = toVec(c.Axis().Direction().XYZ());
            info.center = toVec(c.Location().XYZ());
            info.radius = c.Radius();
            break;
          }
          case GeomAbs_Cone: {
            info.kind = SurfaceKind::Cone;
            gp_Cone c = s.Cone();
            info.axis = toVec(c.Axis().Direction().XYZ());
            info.center = toVec(c.Location().XYZ());
            info.radius = c.RefRadius();
            break;
          }
          case GeomAbs_Sphere: {
            info.kind = SurfaceKind::Sphere;
            info.center = toVec(s.Sphere().Location().XYZ());
            info.radius = s.Sphere().Radius();
            break;
          }
          case GeomAbs_Torus: {
            info.kind = SurfaceKind::Torus;
            gp_Torus t = s.Torus();
            info.axis = toVec(t.Axis().Direction().XYZ());
            info.center = toVec(t.Location().XYZ());
            info.radius = t.MajorRadius();
            break;
          }
          default:
            break;
        }
        d.faces.push_back(info);
      }
      for (int i = 1; i <= d.edgeFaces.Extent(); ++i) {
        const TopoDS_Edge& e = TopoDS::Edge(d.edgeFaces.FindKey(i));
        EdgeInfo info;
        info.bounds = infoBounds(e);
        for (const TopoDS_Shape& f : d.edgeFaces(i)) {
          int k = d.faceMap.FindIndex(f) - 1;
          if (std::find(info.faces.begin(), info.faces.end(), k) == info.faces.end()) info.faces.push_back(k);
          if (BRep_Tool::IsClosed(e, TopoDS::Face(f))) info.seam = true;
        }
        if (BRep_Tool::Degenerated(e)) {
          info.seam = true;
          d.edges.push_back(info);
          continue;
        }
        BRepAdaptor_Curve c(e);
        info.mid = toVec(c.Value((c.FirstParameter() + c.LastParameter()) / 2).XYZ());
        info.length = GCPnts_AbscissaPoint::Length(c);
        if (c.GetType() == GeomAbs_Line) {
          info.kind = CurveKind::Line;
          info.dir = toVec(c.Line().Direction().XYZ());
        } else if (c.GetType() == GeomAbs_Circle) {
          info.kind = CurveKind::Circle;
          gp_Circ circ = c.Circle();
          info.dir = toVec(circ.Axis().Direction().XYZ());
          info.center = toVec(circ.Location().XYZ());
          info.radius = circ.Radius();
        }
        d.edges.push_back(info);
      }
      return 0;
    });
    d.infoDone = true;
  }
};

}  // namespace

std::unique_ptr<Kernel> makeOcctKernel() { return std::make_unique<OcctKernel>(); }
Shape readReferenceCache(Kernel& k,const std::string& key,std::vector<FaceLookPtr>& looks) {
  if(auto* oc=dynamic_cast<OcctKernel*>(&k)) return oc->cachedRef(key,looks);
  return {};
}
void writeReferenceCache(Kernel& k,const std::string& key,const Shape& shape,const std::vector<FaceLookPtr>& looks) {
  if(auto* oc=dynamic_cast<OcctKernel*>(&k)) oc->saveRef(key,shape,looks);
}

}  // namespace cad

#include "occt_access.h"

namespace cad {
const TopoDS_Shape& occtShape(const Shape& s) { return occ(s); }
}  // namespace cad
