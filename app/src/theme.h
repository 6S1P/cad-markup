// The app's look: color tokens (light/dark, the same as the old web app), one Qt style
// sheet built from them, and line icons drawn from small inline SVGs in the text color.
#pragma once

#include <QColor>
#include <QIcon>
#include <QString>

namespace theme {

struct Tokens {
  QColor bg, panel, panel2, line, text, muted, accent, accentInk, stage, danger, ok;
};

void apply(bool dark);          // palette + style sheet for the whole app
bool dark();
const Tokens& t();               // the current tokens
QString css(const QString& tpl); // replaces {bg} {panel} {accent} ... in a style sheet snippet

// A line icon by name (see theme.cpp for the list), in the text color (or `color`).
QIcon icon(const QString& name, const QColor& color = {});
// A round number badge, as used on the model and in the chat (n = 1, 2, 3 ...).
QPixmap badge(int n, const QColor& color, int px = 22);

// Markup colors: the five kinds of marks.
QColor markColor(const QString& kind);

}  // namespace theme
