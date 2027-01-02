#pragma once

#include "core/host.hpp"
#include "ol/types.hpp"

/* Arabic lines drawn by the menu itself. No font of the game has Arabic letters for its text
 * fields (the Arabic patch puts them in the Korean slot, and $font11 still shows boxes), so a
 * line with Arabic in it is rasterised from embedded glyphs (Noto Sans Arabic, OFL) into a
 * transparent picture and shown as an image over the text field. */

namespace ol {

struct ArabicLine {
    uint32_t id = 0;    /* of the picture, for its URL and as the image key */
    float width = 0.0F; /* in stage units */
    float height = 0.0F;
    int32_t align = 0; /* 0 left, 1 center, 2 right, as in the html */
};

/* Rasterises the html line when it has Arabic letters. False when it has none, or cannot be
 * read, and the text field should show it as usual. */
bool renderArabicHtml(const char *html, bool shadow, ArabicLine &out);

/* The picture of a rendered line for its URL, or an empty one. */
Picture arabicPictureAt(const char *url);

} // namespace ol
