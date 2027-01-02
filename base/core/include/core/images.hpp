#pragma once

#include "ol/tv.hpp"
#include "ol/types.hpp"

/* The images the menu shows. GFx movies ask for them by URL, and the game passes every such request
 * through the ImageCreator hook, where createImage answers the menu's own ones. */

namespace ol {

namespace urls {

inline constexpr char blur[] = "img://0/1869375491"; /* the blurred scene */
inline constexpr char tv[] = "img://0/1869375493";   /* the television picture of our own, never shown */
inline constexpr char gear[] = "img://0/1869375492"; /* icons::gear */

} // namespace urls

/* A URL that ends with a number. */
class NumberedUrl {
  public:
    explicit NumberedUrl(const char *whole);
    NumberedUrl(const char *start, int32_t number);

    [[nodiscard]] const char *text() const { return text_; }

  private:
    char text_[48];
};

/* One of the game's own icons, or one that the menu draws. */
NumberedUrl iconUrl(uint32_t icon);

struct Picture;

/* A GFx image with a copy of this picture, or nullptr. */
void *newImage(const Picture &picture);

/* A GFx image for one of the menu's own URLs, or nullptr. */
void *createImage(const void *creator, const void *args, const void *url);

/*
 * A GFx image of this size, black, made with the game's image factory as the menu's pictures are.
 * For the television picture of our own, which is then kept and rewritten; the caller owns the
 * keeping. nullptr when the game did not make it as expected, with where it stopped in diag.
 * Only in the image hook's context.
 */
void *newBlankImage(int32_t width, int32_t height, Tv::OwnDiag *diag);

/* Asks the game to keep a blurred copy of the scene, or stops asking. */
void resetSceneBlur();
void setSceneBlur(bool wanted);

} // namespace ol
