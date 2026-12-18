#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include "claudeprocess.h"

TEST_CASE("provider switches carry dialogue across the same chat only") {
  ClaudeProcess chat("a", "Part", ".", false);
  chat.setModel("auto");
  CHECK(chat.withHistory("Make a plate") == "Make a plate");
  chat.remember("Plate made");
  chat.setModel("gpt");
  QString prompt = chat.withHistory("Add holes");
  CHECK(prompt.contains("Make a plate"));
  CHECK(prompt.contains("Plate made"));
  chat.remember("Four holes added");
  chat.setModel("sonnet");
  prompt = chat.withHistory("Make them larger");
  CHECK(prompt.contains("Add holes"));
  CHECK(prompt.contains("Four holes added"));
  CHECK_FALSE(prompt.contains("Plate made"));
  chat.remember("Done");
  CHECK(chat.withHistory("Next") == "Next");
  ClaudeProcess other("b", "Part", ".", false);
  other.setModel("gpt");
  CHECK(other.withHistory("Next") == "Next");
}
