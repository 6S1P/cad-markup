// Sketchbook sheets: the text Claude gets (sheet::describe), bounds and ids.
#include <doctest/doctest.h>

#include <QStringList>

#include "sheet.h"

using sheet::json;

TEST_CASE("sheet: describe every entity type in mm") {
  json s = sheet::make("sheet1", "Bracket idea");
  s["entities"] = json::parse(R"([
    {"type": "line", "a": [0, 0], "b": [30, 40]},
    {"type": "rect", "a": [60, 40], "b": [0, 0]},
    {"type": "circle", "center": [15, 20], "r": 2.5},
    {"type": "arc", "center": [30, 40], "r": 8, "start": 0, "end": 180},
    {"type": "dim", "a": [0, 0], "b": [60, 0], "offset": -8},
    {"type": "dim", "a": [0, 0], "b": [0, 40], "offset": 8, "text": "45"},
    {"type": "text", "at": [10, 30], "text": "M3 here", "size": 4}])");
  QStringList lines = sheet::describe(s, 2).split('\n');
  REQUIRE(lines.size() == 8);
  CHECK(lines[0] == "Sheet S2 \"Bracket idea\" (2D sketch, mm, y up; 7 entities):");
  CHECK(lines[1] == "- line (0, 0) to (30, 40), 50 mm");
  CHECK(lines[2] == "- rectangle 60 x 40 mm, corners (0, 0) and (60, 40), center (30, 20)");
  CHECK(lines[3] == "- circle center (15, 20), d 5 mm (r 2.5)");
  CHECK(lines[4] == "- arc center (30, 40), r 8 mm, from 0° to 180° (counter-clockwise)");
  CHECK(lines[5] == "- dimension between (0, 0) and (60, 0): 60 mm");
  CHECK(lines[6] == "- dimension between (0, 0) and (0, 40): the user wants \"45\" (drawn 40 mm)");
  CHECK(lines[7] == "- note \"M3 here\" at (10, 30)");
  CHECK(sheet::summary(s) == "7 entities");
}

TEST_CASE("sheet: empty sheets, numbers, points") {
  json s = sheet::make("sheet1", "Empty");
  CHECK(sheet::describe(s, 1) == "Sheet S1 \"Empty\" (2D sketch, mm, y up; empty):");
  CHECK(sheet::bounds(s).isNull());
  CHECK(sheet::num(12.5) == "12.5");
  CHECK(sheet::num(40.0) == "40");
  CHECK(sheet::num(-0.00001) == "0");
  CHECK(sheet::num(1.255) == "1.25");  // two decimals (banker-ish rounding of 1.255 in binary)
  CHECK(sheet::pt(QPointF(1.234, -5.678)) == json::array({1.23, -5.68}));
  CHECK(sheet::pt(json::array({1.5, -2})) == QPointF(1.5, -2));
  CHECK(sheet::pt(json("nope")) == QPointF(0, 0));
}

TEST_CASE("sheet: bounds include circles and the dimension line") {
  json s = sheet::make("a", "a");
  s["entities"] = json::parse(R"([{"type": "circle", "center": [0, 0], "r": 5},
                                  {"type": "dim", "a": [0, 0], "b": [10, 0], "offset": -8}])");
  QRectF b = sheet::bounds(s);
  CHECK(b.left() == doctest::Approx(-5));
  CHECK(b.right() == doctest::Approx(10));
  CHECK(b.top() == doctest::Approx(-12));  // offset 8 below + 4 for the label
  CHECK(b.bottom() == doctest::Approx(5));
}

TEST_CASE("sheet: next id skips used ones") {
  json all = json::array({sheet::make("sheet1", "A"), sheet::make("sheet3", "B")});
  CHECK(sheet::nextId(all) == "sheet2");
  CHECK(sheet::nextId(json::array()) == "sheet1");
}
