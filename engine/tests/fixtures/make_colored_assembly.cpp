// Writes colored_assembly.step: a tiny made-up "board" assembly with named, colored parts, for
// the STEP color/name import test. Not built by CMake; to regenerate (MSYS2 UCRT64):
//   g++ make_colored_assembly.cpp -I/ucrt64/include/opencascade -o make.exe -lTKDESTEP -lTKXSBase \
//     -lTKXCAF -lTKLCAF -lTKCAF -lTKCDF -lTKBRep -lTKMath -lTKernel -lTKG3d -lTKTopAlgo -lTKPrim -lTKDE
//   ./make.exe colored_assembly.step
#include <BRepPrimAPI_MakeBox.hxx>
#include <Quantity_Color.hxx>
#include <STEPCAFControl_Writer.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <XCAFApp_Application.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <gp_Trsf.hxx>

int main(int argc, char** argv) {
  Handle(XCAFApp_Application) app = XCAFApp_Application::GetApplication();
  Handle(TDocStd_Document) doc;
  app->NewDocument("BinXCAF", doc);
  Handle(XCAFDoc_ShapeTool) st = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
  Handle(XCAFDoc_ColorTool) ct = XCAFDoc_DocumentTool::ColorTool(doc->Main());

  TDF_Label board = st->NewShape();
  TDataStd_Name::Set(board, "TestBoard");
  auto place = [&](const TDF_Label& part, const char* ref, double x) {
    gp_Trsf t;
    t.SetTranslation(gp_Vec(x, 0, 0));
    TDF_Label c = st->AddComponent(board, part, TopLoc_Location(t));
    TDataStd_Name::Set(c, ref);
  };
  // A red chip, used twice (U1, U2).
  TDF_Label chip = st->AddShape(BRepPrimAPI_MakeBox(3, 3, 1).Shape(), false);
  TDataStd_Name::Set(chip, "QFN-16");
  ct->SetColor(chip, Quantity_Color(0.8, 0.1, 0.1, Quantity_TOC_RGB), XCAFDoc_ColorSurf);
  place(chip, "U1", 0);
  place(chip, "U2", 10);
  // A blue resistor whose top face is green.
  TopoDS_Shape r = BRepPrimAPI_MakeBox(1, 0.5, 0.5).Shape();
  TDF_Label res = st->AddShape(r, false);
  TDataStd_Name::Set(res, "R_0402");
  ct->SetColor(res, Quantity_Color(0.1, 0.1, 0.8, Quantity_TOC_RGB), XCAFDoc_ColorSurf);
  TopoDS_Face top;
  for (TopExp_Explorer e(r, TopAbs_FACE); e.More(); e.Next()) top = TopoDS::Face(e.Current());  // the last face
  TDF_Label topLabel = st->AddSubShape(res, top);
  ct->SetColor(topLabel, Quantity_Color(0.1, 0.8, 0.1, Quantity_TOC_RGB), XCAFDoc_ColorSurf);
  place(res, "R1", 20);
  // A header without a color.
  TDF_Label hdr = st->AddShape(BRepPrimAPI_MakeBox(2, 2, 4).Shape(), false);
  TDataStd_Name::Set(hdr, "PinHeader");
  place(hdr, "J1", 30);
  st->UpdateAssemblies();

  STEPCAFControl_Writer w;
  w.SetColorMode(true);
  w.SetNameMode(true);
  if (!w.Transfer(doc, STEPControl_AsIs)) return 1;
  return w.Write(argc > 1 ? argv[1] : "colored_assembly.step") == IFSelect_RetDone ? 0 : 2;
}
