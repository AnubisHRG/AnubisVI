#include "core/html.hpp"

#include "core/arabic.hpp"

namespace ol {

namespace {

const char *nameOf(Align align) {
    switch (align) {
    case Align::Center:
        return "center";
    case Align::Right:
        return "right";
    default:
        return "left";
    }
}

/* Some fonts of the game have Chinese, Japanese and Korean letters while it runs in that language. These never do. */
constexpr bool isEuropeanOnly(TextFont font) {
    return font == TextFont::Condensed || font == TextFont::Headline || font == TextFont::Handwriting;
}

/* The game knows its fonts by number. */
int32_t numberOf(TextFont font, const char *text) {
    constexpr int32_t numbers[] = {30, 12, 13, 15, 14, 21, 22, 19, 26};
    constexpr int32_t asianNumber = 11;
    static_assert(count(numbers) == static_cast<int32_t>(TextFont::Handwriting) + 1, "every font needs its number");
    if (text && hasArabicLetters(text)) {
        return asianNumber;
    }
    return isEuropeanOnly(font) && text && hasAsianLetters(text) ? asianNumber : numbers[static_cast<int32_t>(font)];
}

void writeEscaped(TextWriter &out, const char *text) {
    for (; text && *text; text++) {
        switch (*text) {
        case '&':
            out.append("&amp;");
            break;
        case '<':
            out.append("&lt;");
            break;
        case '>':
            out.append("&gt;");
            break;
        default:
            out.append(*text);
            break;
        }
    }
}

} // namespace

void writeHtmlFont(TextWriter &out, const TextSpan &span) {
    const char *text = span.text;
    /* Arabic goes to the game as it is written: its font has the plain letters and joins and
     * reorders them itself, as in its own Arabic screens. The presentation forms the menu used
     * to shape into are not in that font and showed as boxes. */
#if defined(OL_ARABIC)
    char translated[768];
    if (!text || !hasArabicLetters(text)) {
        TextWriter display(translated, sizeof translated);
        writeArabicForDisplay(display, text);
        text = translated;
    }
#endif
    out.append(R"(<font face="$font)", numberOf(span.font, text), R"(" size=")", span.size, R"(" color=")");
    out.append(HexColor{span.color}).append("\">");
    writeEscaped(out, text);
    out.append("</font>");
}

void writeHtmlLine(TextWriter &out, Align align, List<const TextSpan> spans) {
    out.append("<p align=\"", nameOf(align), "\">");
    for (const TextSpan &span : spans) {
        writeHtmlFont(out, span);
    }
    out.append("</p>");
}

void writeHtmlChoice(TextWriter &out, const TextSpan &name, uint32_t slashColor, int32_t position, int32_t count) {
    char chosen[128];
    char total[16];
    TextWriter(chosen).append(name.text, "   ", position);
    TextWriter(total).append(count);
    const TextSpan spans[] = {
        {.text = chosen, .size = name.size, .color = name.color, .font = name.font},
        {.text = " / ", .size = name.size, .color = slashColor, .font = name.font},
        {.text = total, .size = name.size, .color = name.color, .font = name.font},
    };
    writeHtmlLine(out, Align::Right, spans);
}

} // namespace ol
