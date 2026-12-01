// Feature references in Claude's replies: "#3" or "feature #3" (the numbers in the tree)
// become links that select and highlight that feature. References to marks ("pin #1",
// "mark #2") and anything in code stay plain text.
#pragma once

#include <QString>

// Markdown in, markdown out: references wrapped as [#3](cadfeature:3).
QString linkFeatureRefs(const QString& markdown);
// The feature number a link points at ("cadfeature:3" -> 3), or 0 for other links.
int featureRefNumber(const QString& url);
