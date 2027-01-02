#include "check.hpp"

#include "core/arabic_text.hpp"
#include "ol/text.hpp"

using namespace ol;

namespace {

int32_t solidPixels(const Picture &picture) {
    int32_t solid = 0;
    for (int32_t i = 0; i < picture.width * picture.height; i++) {
        solid += picture.data[(i * 4) + 3] > 40 ? 1 : 0;
    }
    return solid;
}

} // namespace

TEST(arabicLinesAreDrawnByTheMenuItself) {
    ArabicLine line;
    CHECK(!renderArabicHtml(R"(<p align="left"><font face="$font30" size="32" color="#FFFFFF">Settings</font></p>)",
                            false, line));

    const char *html = R"(<p align="left"><font face="$font11" size="32" color="#FFFFFF">الإعدادات</font></p>)";
    CHECK(renderArabicHtml(html, false, line));
    CHECK(line.id != 0);
    CHECK(line.width > 40.0F);
    CHECK(line.height > 32.0F);
    char url[32];
    TextWriter(url).append("img://0/186938", line.id);
    const Picture picture = arabicPictureAt(url);
    CHECK(picture.data != nullptr);
    CHECK(picture.format == Picture::Format::Rgba);
    CHECK(solidPixels(picture) > 200);
    /* Transparent around the letters, so the row shows through. */
    CHECK_EQUAL(picture.data[3], 0);

    /* The same line again is the same picture. */
    ArabicLine again;
    CHECK(renderArabicHtml(html, false, again));
    CHECK_EQUAL(again.id, line.id);
}

TEST(arabicLinesKeepDigitsAndLatinInPlace) {
    ArabicLine line;
    CHECK(renderArabicHtml(
        R"(<p align="right"><font face="$font11" size="32" color="#FFCC66">العربية المصرية 12 Anubis</font></p>)",
        false, line));
    CHECK_EQUAL(line.align, 2);
    char url[32];
    TextWriter(url).append("img://0/186938", line.id);
    CHECK(solidPixels(arabicPictureAt(url)) > 400);
}
