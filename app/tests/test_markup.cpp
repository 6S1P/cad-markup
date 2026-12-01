// Markup: the list of marks and the text Claude gets for them (Markup::describe).
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <QSignalSpy>

#include "markup.h"

namespace {
QString name(const QString& id) { return id == "wall" ? "\"Upright wall\" [wall]" : id; }
Mark pin(P3 at, QString note = {}, QString owner = {}, int face = -1) {
  Mark m;
  m.type = "pin";
  m.points = {at};
  m.normal = {0, -1, 0};
  m.note = note;
  m.owner = owner;
  m.face = face;
  return m;
}
}  // namespace

TEST_CASE("numbers follow the list; uids stay") {
  Markup mk;
  int a = mk.add(pin({0, 0, 0}, "a"));
  int b = mk.add(pin({1, 0, 0}, "b"));
  int c = mk.add(pin({2, 0, 0}, "c"));
  CHECK(mk.count() == 3);
  mk.remove(b);
  CHECK(mk.indexOf(a) == 0);
  CHECK(mk.indexOf(c) == 1);
  CHECK(mk.indexOf(b) == -1);
  CHECK(mk.describe(name).split('\n').value(1).startsWith("#2 Pin"));
  int d = mk.add(pin({3, 0, 0}));
  CHECK(d > c);  // never reuses a uid
}

TEST_CASE("a new mark takes the current intent unless it has one") {
  Markup mk;
  mk.setIntent("remove");
  int a = mk.add(pin({0, 0, 0}));
  Mark m = pin({0, 0, 0});
  m.intent = "note";
  int b = mk.add(m);
  CHECK(mk.marks()[mk.indexOf(a)].intent == "remove");
  CHECK(mk.marks()[mk.indexOf(b)].intent == "note");
}

TEST_CASE("describe: pin with face, owner, normal and note") {
  Markup mk;
  mk.add(pin({10, 0, 25.04}, "  make it 5 mm thick ", "wall", 3));
  CHECK(mk.describe(name) ==
        "#1 Pin (change) at (10, 0, 25) on face 3 of \"Upright wall\" [wall], surface normal (0, -1, 0): make it 5 mm thick");
}

TEST_CASE("describe: no note, no owner, tiny negatives print as 0") {
  Markup mk;
  mk.add(pin({-0.00001, 1.25, 2}));
  CHECK(mk.describe(name) == "#1 Pin (change) at (0, 1.3, 2), surface normal (0, -1, 0) (no note)");
}

TEST_CASE("describe: arrow, measure and stroke") {
  Markup mk;
  Mark arrow;
  arrow.type = "arrow";
  arrow.points = {{0, 0, 0}, {0, 0, 10}};
  mk.add(arrow);
  Mark measure;
  measure.type = "measure";
  measure.points = {{0, 0, 0}, {3, 4, 0}};
  measure.note = "too short";
  mk.add(measure);
  Mark stroke;
  stroke.type = "stroke";
  stroke.points = {{0, 0, 0}, {5, -2, 1}, {10, 1, 0}};
  stroke.owner = "wall";
  mk.add(stroke);
  QStringList lines = mk.describe(name).split('\n');
  REQUIRE(lines.size() == 3);
  CHECK(lines[0] == "#1 Arrow (change) from (0, 0, 0) to (0, 0, 10) (pointing at the surface) (no note)");
  CHECK(lines[1] == "#2 Measure (change) 5 mm between (0, 0, 0) and (3, 4, 0): too short");
  CHECK(lines[2] == "#3 Stroke (change) drawn from (0, 0, 0) to (10, 1, 0), spanning (0, -2, 0) to (10, 1, 1) on \"Upright wall\" [wall] (no note)");
  CHECK(mk.marks()[1].length() == doctest::Approx(5));
}

TEST_CASE("signals: changed on add/remove/clear, noteChanged only on a real change") {
  Markup mk;
  QSignalSpy changed(&mk, &Markup::changed), note(&mk, &Markup::noteChanged);
  int a = mk.add(pin({0, 0, 0}));
  mk.setNote(a, "x");
  mk.setNote(a, "x");
  mk.setNote(999, "y");
  mk.remove(999);
  mk.clear();
  mk.clear();
  CHECK(changed.count() == 2);
  CHECK(note.count() == 1);
  CHECK(mk.isEmpty());
}

TEST_CASE("type labels") {
  CHECK(markTypeLabel("measure") == "Measure");
  CHECK(markTypeLabel("weird") == "weird");
}

TEST_CASE("move: new points and owner; moved while dragging, changed when done") {
  Markup mk;
  int a = mk.add(pin({0, 0, 0}, "here", "wall", 3));
  QSignalSpy changed(&mk, &Markup::changed), moved(&mk, &Markup::moved);
  Mark m = mk.marks()[0];
  m.points = {{5, 5, 5}};
  m.owner = "base";
  m.face = 0;
  mk.move(a, m, false);
  CHECK(moved.count() == 1);
  CHECK(changed.count() == 0);
  mk.move(a, m, true);
  CHECK(changed.count() == 1);
  CHECK(mk.marks()[0].note == "here");  // the note stays
  CHECK(mk.describe(name).startsWith("#1 Pin (change) at (5, 5, 5) on face 0 of base"));
  mk.move(999, m, true);  // unknown uid: nothing
  CHECK(changed.count() == 1);
}
