#pragma once

#include "ol/text.hpp"

namespace ol {

/* Translate visible English text and shape Arabic glyphs for the game's text fields. */
void writeArabicForDisplay(TextWriter &out, const char *text);
/* Shape and reorder Arabic text only, without translating English words. */
void writeArabicShapedForDisplay(TextWriter &out, const char *text);
bool hasArabicLetters(const char *text);

} // namespace ol
