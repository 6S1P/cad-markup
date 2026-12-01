// "#3" / "feature #3" in Claude's replies become links to the tree's features.
#include <doctest/doctest.h>

#include "featurelinks.h"

TEST_CASE("feature references become links") {
  CHECK(linkFeatureRefs("I made #3 thicker.") == "I made [#3](cadfeature:3) thicker.");
  CHECK(linkFeatureRefs("Changed feature #12 and Feature #4.") ==
        "Changed [feature #12](cadfeature:12) and [Feature #4](cadfeature:4).");
  CHECK(linkFeatureRefs("(#2), #5: done") == "([#2](cadfeature:2)), [#5](cadfeature:5): done");
  CHECK(linkFeatureRefs("features #1") == "[features #1](cadfeature:1)");
}

TEST_CASE("marks, code, headings, urls and links stay as they are") {
  CHECK(linkFeatureRefs("The pin #1 is on the wall") == "The pin #1 is on the wall");
  CHECK(linkFeatureRefs("mark #2 and Arrow #3") == "mark #2 and Arrow #3");
  CHECK(linkFeatureRefs("use `#3` here") == "use `#3` here");
  CHECK(linkFeatureRefs("```\nid #3\n```\nthen #4") == "```\nid #3\n```\nthen [#4](cadfeature:4)");
  CHECK(linkFeatureRefs("# Heading\n## 2") == "# Heading\n## 2");
  CHECK(linkFeatureRefs("see http://x.org/a#3") == "see http://x.org/a#3");
  CHECK(linkFeatureRefs("[docs](page#3)") == "[docs](page#3)");
  CHECK(linkFeatureRefs("#3a or ##3 or &#3;") == "#3a or ##3 or &#3;");
  CHECK(linkFeatureRefs("#1234") == "#1234");
}

TEST_CASE("link numbers") {
  CHECK(featureRefNumber("cadfeature:7") == 7);
  CHECK(featureRefNumber("https://example.com") == 0);
}
