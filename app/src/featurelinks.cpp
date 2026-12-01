#include "featurelinks.h"

#include <QRegularExpression>
#include <QStringList>

namespace {

// Words that mean the number is a mark's, not a feature's.
bool markWord(const QString& w) {
  static const QStringList words = {"mark", "marks", "pin", "pins", "stroke", "strokes", "arrow", "arrows",
                                    "measure", "measurement", "badge"};
  return words.contains(w.toLower());
}

QString linkPlain(const QString& s) {
  // "#12" not after a word char, '#', '/', '&' or '[' (already a link), and not followed by a word char or '#'.
  static const QRegularExpression re(R"((?<![\w#/&\[])((?:[Ff]eatures?\s+)?#(\d{1,3}))(?![\w#]))");
  QString out;
  int last = 0;
  auto it = re.globalMatch(s);
  while (it.hasNext()) {
    auto m = it.next();
    // The word before the reference ("pin #1" is a mark).
    int start = m.capturedStart(1);
    int i = start - 1;
    while (i >= 0 && s[i].isSpace()) --i;
    int end = i + 1;
    while (i >= 0 && s[i].isLetter()) --i;
    QString before = s.mid(i + 1, end - i - 1);
    // Inside a markdown link target: "](...#3)".
    bool inLink = s.lastIndexOf("](", start) > s.lastIndexOf(')', start) && s.lastIndexOf("](", start) >= 0;
    if (markWord(before) || inLink) continue;
    out += s.mid(last, start - last);
    out += QString("[%1](cadfeature:%2)").arg(m.captured(1), m.captured(2));
    last = m.capturedEnd(1);
  }
  out += s.mid(last);
  return out;
}

}  // namespace

QString linkFeatureRefs(const QString& md) {
  // Leave code alone: fenced blocks (```), then inline `code`.
  QString out;
  const QStringList fences = md.split("```");
  for (int f = 0; f < fences.size(); ++f) {
    if (f) out += "```";
    if (f % 2) { out += fences[f]; continue; }
    const QStringList ticks = fences[f].split('`');
    for (int t = 0; t < ticks.size(); ++t) {
      if (t) out += '`';
      out += t % 2 ? ticks[t] : linkPlain(ticks[t]);
    }
  }
  return out;
}

int featureRefNumber(const QString& url) {
  if (!url.startsWith("cadfeature:")) return 0;
  return url.mid(11).toInt();
}
