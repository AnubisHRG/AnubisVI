#include "core/arabic_text.hpp"

#include "core/arabic.hpp"
#include "core/arabic_glyphs.hpp"
#include "ol/text.hpp"

namespace ol {

namespace {

using arabicGlyphs::Glyph;

/* --- Reading the html line ------------------------------------------------------------------ */

struct Span {
    char text[256];
    int32_t size = 0;
    uint32_t color = 0xFFFFFF;
};

constexpr int32_t mostSpans = 6;

bool startsWith(const char *text, const char *start) {
    for (; *start != '\0'; start++, text++) {
        if (*text != *start) {
            return false;
        }
    }
    return true;
}

const char *findText(const char *text, const char *wanted) {
    for (; *text != '\0'; text++) {
        if (startsWith(text, wanted)) {
            return text;
        }
    }
    return nullptr;
}

int32_t readNumber(const char *&text) {
    int32_t number = 0;
    for (; *text >= '0' && *text <= '9'; text++) {
        number = (number * 10) + (*text - '0');
    }
    return number;
}

uint32_t readColor(const char *text) {
    uint32_t color = 0;
    for (int32_t i = 0; i < 6 && text[i] != '\0'; i++) {
        const char letter = text[i];
        const uint32_t digit = letter >= '0' && letter <= '9'   ? static_cast<uint32_t>(letter - '0')
                               : letter >= 'a' && letter <= 'f' ? static_cast<uint32_t>(letter - 'a' + 10)
                               : letter >= 'A' && letter <= 'F' ? static_cast<uint32_t>(letter - 'A' + 10)
                                                                : 0;
        color = (color << 4) | digit;
    }
    return color;
}

/* The spans of one html line, and how it is aligned. False when it is not one. */
bool parseHtml(const char *html, Span *spans, int32_t &count, int32_t &align) {
    count = 0;
    align = 0;
    if (!html || !startsWith(html, "<p align=\"")) {
        return false;
    }
    const char *at = html + 10;
    align = startsWith(at, "center") ? 1 : startsWith(at, "right") ? 2 : 0;
    while (count < mostSpans) {
        const char *font = findText(at, "<font ");
        if (!font) {
            break;
        }
        Span &span = spans[count];
        span = Span{};
        const char *size = findText(font, "size=\"");
        const char *color = findText(font, "color=\"#");
        const char *body = findText(font, "\">");
        if (!size || !color || !body || body < size || body < color) {
            return false;
        }
        size += 6;
        span.size = readNumber(size);
        span.color = readColor(color + 8);
        const char *text = body + 2;
        int32_t length = 0;
        for (; *text != '\0' && !startsWith(text, "</font>"); text++) {
            char letter = *text;
            if (startsWith(text, "&amp;")) {
                letter = '&';
                text += 4;
            } else if (startsWith(text, "&lt;")) {
                letter = '<';
                text += 3;
            } else if (startsWith(text, "&gt;")) {
                letter = '>';
                text += 3;
            }
            if (length < static_cast<int32_t>(sizeof span.text) - 1) {
                span.text[length++] = letter;
            }
        }
        span.text[length] = '\0';
        if (span.size > 0) {
            count++;
        }
        at = text;
    }
    return count > 0;
}

/* --- Letters -------------------------------------------------------------------------------- */

constexpr bool isArabicLetter(uint32_t letter) {
    return letter >= 0x0621 && letter <= 0x064A && letter != 0x0640;
}

constexpr bool isDiacritic(uint32_t letter) {
    return (letter >= 0x064B && letter <= 0x0652) || letter == 0x0670;
}

constexpr bool isDigit(uint32_t letter) {
    return (letter >= '0' && letter <= '9') || (letter >= 0x0660 && letter <= 0x0669);
}

constexpr bool isLatin(uint32_t letter) {
    return (letter >= 'A' && letter <= 'Z') || (letter >= 'a' && letter <= 'z');
}

/* Joins to the letter after it (in reading order). */
constexpr bool joinsForward(uint32_t letter) {
    switch (letter) {
    case 0x0621: /* hamza */
    case 0x0622:
    case 0x0623:
    case 0x0625:
    case 0x0627: /* alefs */
    case 0x0629: /* teh marbuta */
    case 0x062F:
    case 0x0630: /* dal, thal */
    case 0x0631:
    case 0x0632: /* reh, zain */
    case 0x0648:
    case 0x0624: /* waw */
    case 0x0649: /* alef maksura */
        return false;
    default:
        return isArabicLetter(letter) || letter == 0x0640;
    }
}

/* Joins to the letter before it. */
constexpr bool joinsBackward(uint32_t letter) {
    return letter != 0x0621 && (isArabicLetter(letter) || letter == 0x0640);
}

/* The presentation form of a letter in each place: isolated, final, initial, medial. 0 for none. */
constexpr uint32_t formOf(uint32_t letter, int32_t place) {
    /* U+0621..U+064A in order; the forms of each follow one another. */
    constexpr uint16_t firstForm[] = {
        0xFE80, 0xFE81, 0xFE83, 0xFE85, 0xFE87, 0xFE89, 0xFE8D, 0xFE8F, 0xFE93, 0xFE95, 0xFE99, 0xFE9D, 0xFEA1,
        0xFEA5, 0xFEA9, 0xFEAB, 0xFEAD, 0xFEAF, 0xFEB1, 0xFEB5, 0xFEB9, 0xFEBD, 0xFEC1, 0xFEC5, 0xFEC9, 0xFECD,
        0,      0,      0,      0,      0,      0x0640, 0xFED1, 0xFED5, 0xFED9, 0xFEDD, 0xFEE1, 0xFEE5,
        0xFEE9, 0xFEED, 0xFEEF, 0xFEF1,
    };
    /* How many forms each has: 1, 2 (isolated and final) or 4. */
    constexpr uint8_t formCount[] = {1, 2, 2, 2, 2, 4, 2, 4, 2, 4, 4, 4, 4, 4, 2, 2, 2, 2, 4, 4, 4,
                                     4, 4, 4, 4, 4, 0, 0, 0, 0, 0, 1, 4, 4, 4, 4, 4, 4, 4, 2, 2, 4};
    if (letter < 0x0621 || letter > 0x064A) {
        return letter;
    }
    const int32_t index = static_cast<int32_t>(letter - 0x0621);
    if (index >= static_cast<int32_t>(sizeof formCount)) {
        return letter;
    }
    const int32_t count = formCount[index];
    if (count == 1) {
        return firstForm[index];
    }
    if (count == 2) {
        return firstForm[index] + (place == 1 || place == 3 ? 1 : 0);
    }
    return firstForm[index] + static_cast<uint32_t>(place);
}

/* One cluster: a letter with its marks, or a ligature. */
struct Cluster {
    uint32_t glyph = 0;    /* presentation form, or the letter itself */
    uint32_t marks[3] = {};
    int32_t markCount = 0;
    int32_t level = 0; /* bidi level */
    int32_t span = 0;
};

constexpr int32_t mostClusters = 256;

uint32_t readLetter(const char *&text) {
    const auto first = static_cast<uint8_t>(*text);
    if (first < 0x80) {
        text += first != 0 ? 1 : 0;
        return first;
    }
    const int32_t bytes = (first & 0xE0) == 0xC0 ? 2 : (first & 0xF0) == 0xE0 ? 3 : 4;
    uint32_t letter = first & (0x7F >> bytes);
    for (int32_t i = 1; i < bytes && text[i] != '\0'; i++) {
        letter = (letter << 6) | (static_cast<uint8_t>(text[i]) & 0x3F);
    }
    text += bytes;
    return letter;
}

/* The clusters of every span in reading order, shaped, with bidi levels. */
int32_t shape(const Span *spans, int32_t spanCount, Cluster *clusters) {
    /* First the letters, span by span. */
    struct Letter {
        uint32_t letter;
        int32_t span;
    };
    Letter letters[mostClusters];
    int32_t count = 0;
    for (int32_t span = 0; span < spanCount; span++) {
        const char *text = spans[span].text;
        while (*text != '\0' && count < mostClusters) {
            const uint32_t letter = readLetter(text);
            if (letter != 0) {
                letters[count++] = {.letter = letter, .span = span};
            }
        }
    }
    /* The way the line runs: that of its first strong letter. */
    bool rtl = false;
    for (int32_t i = 0; i < count; i++) {
        if (isArabicLetter(letters[i].letter)) {
            rtl = true;
            break;
        }
        if (isLatin(letters[i].letter)) {
            break;
        }
    }
    int32_t made = 0;
    for (int32_t i = 0; i < count && made < mostClusters; i++) {
        const uint32_t letter = letters[i].letter;
        if (isDiacritic(letter)) {
            if (made > 0 && clusters[made - 1].markCount < 3) {
                clusters[made - 1].marks[clusters[made - 1].markCount++] = letter;
            }
            continue;
        }
        Cluster &cluster = clusters[made];
        cluster = Cluster{};
        cluster.span = letters[i].span;
        cluster.glyph = letter;
        if (isArabicLetter(letter) || letter == 0x0640) {
            /* The neighbours that join, past any marks. */
            uint32_t before = 0;
            uint32_t after = 0;
            for (int32_t j = i - 1; j >= 0; j--) {
                if (!isDiacritic(letters[j].letter)) {
                    before = letters[j].letter;
                    break;
                }
            }
            for (int32_t j = i + 1; j < count; j++) {
                if (!isDiacritic(letters[j].letter)) {
                    after = letters[j].letter;
                    break;
                }
            }
            const bool joinedBefore = joinsForward(before) && joinsBackward(letter);
            const bool joinedAfter = joinsForward(letter) && joinsBackward(after);
            /* Lam-alef is one glyph. */
            if (letter == 0x0644 && after >= 0x0622 && after <= 0x0627 && after != 0x0626) {
                const uint32_t ligature = after == 0x0622   ? 0xFEF5
                                          : after == 0x0623 ? 0xFEF7
                                          : after == 0x0625 ? 0xFEF9
                                                            : 0xFEFB;
                cluster.glyph = ligature + (joinedBefore ? 1 : 0);
                /* The alef and its marks belong to the ligature. */
                i++;
                while (i + 1 < count && isDiacritic(letters[i + 1].letter)) {
                    i++;
                    if (cluster.markCount < 3) {
                        cluster.marks[cluster.markCount++] = letters[i].letter;
                    }
                }
            } else {
                const int32_t place = joinedBefore && joinedAfter ? 3 : joinedBefore ? 1 : joinedAfter ? 2 : 0;
                cluster.glyph = letter == 0x0640 ? 0x0640 : formOf(letter, place);
            }
            cluster.level = rtl ? 1 : 1;
        } else if (isDigit(letter) || isLatin(letter)) {
            cluster.level = rtl ? 2 : 0;
        } else {
            cluster.level = -1; /* a neutral: a space or punctuation */
        }
        made++;
    }
    /* Neutrals take the level around them, or the line's own. */
    for (int32_t i = 0; i < made; i++) {
        if (clusters[i].level >= 0) {
            continue;
        }
        int32_t before = rtl ? 1 : 0;
        int32_t after = rtl ? 1 : 0;
        for (int32_t j = i - 1; j >= 0; j--) {
            if (clusters[j].level >= 0) {
                before = clusters[j].level;
                break;
            }
        }
        for (int32_t j = i + 1; j < made; j++) {
            if (clusters[j].level >= 0) {
                after = clusters[j].level;
                break;
            }
        }
        clusters[i].level = before == after ? before : (rtl ? 1 : 0);
    }
    /* Into the order they are drawn: reverse each run of a level or more, from the deepest. */
    for (int32_t level = 2; level >= 1; level--) {
        for (int32_t i = 0; i < made;) {
            if (clusters[i].level < level) {
                i++;
                continue;
            }
            int32_t end = i;
            while (end < made && clusters[end].level >= level) {
                end++;
            }
            for (int32_t a = i, b = end - 1; a < b; a++, b--) {
                const Cluster held = clusters[a];
                clusters[a] = clusters[b];
                clusters[b] = held;
            }
            i = end;
        }
    }
    return made;
}

/* --- Drawing -------------------------------------------------------------------------------- */

constexpr int32_t mostLines = 32;
constexpr int32_t mostWidth = 1024;
constexpr int32_t mostHeight = 128;

struct Rendered {
    uint32_t id;
    uint32_t hash;
    uint32_t used;
    int32_t width;
    int32_t height;
    float shownWidth;
    float shownHeight;
    int32_t align;
    char html[512];
    bool shadow;
    uint8_t pixels[mostWidth * mostHeight * 4];
};

Rendered lines[mostLines];
uint32_t nextId = 1;
uint32_t tick;

uint32_t hashOf(const char *text, bool shadow) {
    uint32_t hash = shadow ? 0x9E3779B9U : 0x811C9DC5U;
    for (; *text != '\0'; text++) {
        hash = (hash ^ static_cast<uint8_t>(*text)) * 0x01000193U;
    }
    return hash;
}

float advanceOf(const Cluster &cluster, const Span *spans) {
    const Glyph *glyph = arabicGlyphs::find(cluster.glyph);
    const float size = static_cast<float>(spans[cluster.span].size);
    /* The advance is in 1/64 pixels at a 64px em. */
    return glyph ? static_cast<float>(glyph->advance) * size / 4096.0F : size * 0.5F;
}

/* One glyph's alpha at a point of the picture, sampled smoothly. */
float alphaAt(const Glyph &glyph, float x, float y) {
    if (x < -0.5F || y < -0.5F || x > static_cast<float>(glyph.width) - 0.5F ||
        y > static_cast<float>(glyph.height) - 0.5F) {
        return 0.0F;
    }
    const auto sample = [&glyph](int32_t px, int32_t py) {
        if (px < 0 || py < 0 || px >= glyph.width || py >= glyph.height) {
            return 0.0F;
        }
        const uint32_t at = glyph.offset + static_cast<uint32_t>((py * glyph.width + px) / 2);
        const uint8_t packed = arabicGlyphs::alpha[at];
        const uint32_t value = ((py * glyph.width + px) % 2 == 0) ? packed >> 4 : packed & 0xF;
        return static_cast<float>(value) / 15.0F;
    };
    const int32_t x0 = static_cast<int32_t>(x < 0.0F ? x - 1.0F : x);
    const int32_t y0 = static_cast<int32_t>(y < 0.0F ? y - 1.0F : y);
    const float fx = x - static_cast<float>(x0);
    const float fy = y - static_cast<float>(y0);
    const float top = sample(x0, y0) * (1.0F - fx) + sample(x0 + 1, y0) * fx;
    const float bottom = sample(x0, y0 + 1) * (1.0F - fx) + sample(x0 + 1, y0 + 1) * fx;
    return top * (1.0F - fy) + bottom * fy;
}

void drawGlyph(Rendered &line, const Glyph &glyph, float penX, float baseline, float scale, uint32_t color,
               float strength) {
    const float size = scale; /* picture pixels for one stage unit */
    const float glyphScale = size / 64.0F * 64.0F; /* the glyphs are drawn at 64 to the em; see below */
    (void)glyphScale;
    const float left = penX + (static_cast<float>(glyph.left) * size / 64.0F);
    const float top = baseline - (static_cast<float>(glyph.top) * size / 64.0F);
    const float width = static_cast<float>(glyph.width) * size / 64.0F;
    const float height = static_cast<float>(glyph.height) * size / 64.0F;
    const int32_t x0 = static_cast<int32_t>(left < 0.0F ? left - 1.0F : left);
    const int32_t y0 = static_cast<int32_t>(top < 0.0F ? top - 1.0F : top);
    const int32_t x1 = static_cast<int32_t>(left + width) + 1;
    const int32_t y1 = static_cast<int32_t>(top + height) + 1;
    for (int32_t y = y0; y <= y1; y++) {
        if (y < 0 || y >= line.height) {
            continue;
        }
        for (int32_t x = x0; x <= x1; x++) {
            if (x < 0 || x >= line.width) {
                continue;
            }
            const float gx = (static_cast<float>(x) + 0.5F - left) * 64.0F / size - 0.5F;
            const float gy = (static_cast<float>(y) + 0.5F - top) * 64.0F / size - 0.5F;
            const float alpha = alphaAt(glyph, gx, gy) * strength;
            if (alpha <= 0.003F) {
                continue;
            }
            uint8_t *pixel = line.pixels + (((y * line.width) + x) * 4);
            const float old = static_cast<float>(pixel[3]) / 255.0F;
            const float solid = alpha + (old * (1.0F - alpha));
            if (solid <= 0.003F) {
                continue;
            }
            for (int32_t part = 0; part < 3; part++) {
                const float wanted = static_cast<float>((color >> (16 - (8 * part))) & 0xFFU);
                const float mixed = (wanted * alpha + static_cast<float>(pixel[part]) * old * (1.0F - alpha)) / solid;
                pixel[part] = static_cast<uint8_t>(mixed + 0.5F);
            }
            pixel[3] = static_cast<uint8_t>((solid * 255.0F) + 0.5F);
        }
    }
}

bool draw(Rendered &line, const Span *spans, int32_t spanCount) {
    Cluster clusters[mostClusters];
    const int32_t count = shape(spans, spanCount, clusters);
    if (count == 0) {
        return false;
    }
    float width = 0.0F;
    int32_t largest = 0;
    for (int32_t i = 0; i < count; i++) {
        width += advanceOf(clusters[i], spans);
        largest = spans[clusters[i].span].size > largest ? spans[clusters[i].span].size : largest;
    }
    (void)spanCount;
    if (width <= 0.0F || largest <= 0) {
        return false;
    }
    const float height = static_cast<float>(largest) * 1.5F;
    float scale = 2.0F;
    if (width * scale > static_cast<float>(mostWidth - 4)) {
        scale = static_cast<float>(mostWidth - 4) / width;
    }
    if (height * scale > static_cast<float>(mostHeight - 2)) {
        scale = static_cast<float>(mostHeight - 2) / height;
    }
    line.width = static_cast<int32_t>((width * scale) + 0.5F) + 4;
    line.height = static_cast<int32_t>((height * scale) + 0.5F) + 2;
    line.shownWidth = static_cast<float>(line.width) / scale;
    line.shownHeight = static_cast<float>(line.height) / scale;
    __builtin_memset(line.pixels, 0, static_cast<size_t>(line.width * line.height * 4));
    const float baseline = static_cast<float>(largest) * 1.08F * scale;
    float pen = 2.0F;
    for (int32_t pass = line.shadow ? 0 : 1; pass < 2; pass++) {
        float at = pen;
        const float shift = pass == 0 ? 1.5F * scale : 0.0F;
        for (int32_t i = 0; i < count; i++) {
            const Cluster &cluster = clusters[i];
            const Span &span = spans[cluster.span];
            const float size = static_cast<float>(span.size) * scale;
            const uint32_t color = pass == 0 ? 0x000000 : span.color;
            const float strength = pass == 0 ? 0.65F : 1.0F;
            if (const Glyph *glyph = arabicGlyphs::find(cluster.glyph)) {
                drawGlyph(line, *glyph, at + shift, baseline + shift, size, color, strength);
            }
            for (int32_t mark = 0; mark < cluster.markCount; mark++) {
                if (const Glyph *glyph = arabicGlyphs::find(cluster.marks[mark])) {
                    drawGlyph(line, *glyph, at + shift, baseline + shift, size, color, strength);
                }
            }
            at += advanceOf(cluster, spans) * scale;
        }
    }
    return true;
}

} // namespace

bool renderArabicHtml(const char *html, bool shadow, ArabicLine &out) {
    if (!html || !hasArabicLetters(html)) {
        return false;
    }
    Span spans[mostSpans];
    int32_t spanCount = 0;
    int32_t align = 0;
    if (!parseHtml(html, spans, spanCount, align)) {
        return false;
    }
    const uint32_t hash = hashOf(html, shadow);
    tick++;
    Rendered *chosen = nullptr;
    for (Rendered &line : lines) {
        if (line.id != 0 && line.hash == hash && line.shadow == shadow && sameText(line.html, html)) {
            chosen = &line;
            break;
        }
        if (!chosen || line.used < chosen->used) {
            chosen = &line;
        }
    }
    if (chosen->id == 0 || chosen->hash != hash || chosen->shadow != shadow || !sameText(chosen->html, html)) {
        chosen->shadow = shadow;
        chosen->align = align;
        if (!draw(*chosen, spans, spanCount)) {
            return false;
        }
        chosen->id = nextId++;
        chosen->hash = hash;
        TextWriter(chosen->html).append(html);
    }
    chosen->used = tick;
    out = {.id = chosen->id, .width = chosen->shownWidth, .height = chosen->shownHeight, .align = chosen->align};
    return true;
}

Picture arabicPictureAt(const char *url) {
    constexpr const char *start = "img://0/186938";
    if (!url || !startsWith(url, start)) {
        return {};
    }
    const char *at = url + 14;
    const uint32_t id = static_cast<uint32_t>(readNumber(at));
    if (*at != '\0' || id == 0) {
        return {};
    }
    for (const Rendered &line : lines) {
        if (line.id == id) {
            return {.data = line.pixels, .width = line.width, .height = line.height, .format = Picture::Format::Rgba};
        }
    }
    return {};
}

} // namespace ol
