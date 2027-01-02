#include "core/images.hpp"
#include "core/image_abi.hpp"

#include "core/arabic_text.hpp"
#include "core/host.hpp"
#include "core/own_pictures.hpp"
#include "core/themes.hpp"
#include "core/tv.hpp"
#include "core/gear.hpp"
#include "core/host.hpp"
#include "core/own_pictures.hpp"
#include "core/themes.hpp"
#include "ol/icons.hpp"
#include "ol/log.hpp"
#include "ol/memory.hpp"
#include "ol/text.hpp"

namespace ol {

namespace {

/* The game passes it by value as two packed floats in one register. */
using Vec2 = detail::ImageVec2;

using detail::ImageSize;

using CreateImage = void *(uint64_t, uint64_t, ImageSize *size, uint64_t, uint64_t, uint64_t);

/* Wraps a texture the game already has, named by hash, as a GFx image. */
using WrapTexture = void *(uint64_t manager, uint64_t dictionary, uint32_t texture, uint32_t flags, uint32_t, uint32_t,
                           Vec2 origin, Vec2 size);

uint64_t field(const void *object, ValueId place) {
    return *reinterpret_cast<const uint64_t *>(static_cast<const uint8_t *>(object) + place.get());
}

void releaseImage(void *image) {
    using Release = void(void *image);
    Release *const *functions = *static_cast<Release *const *const *>(image);
    functions[values::imageReleaseSlot.get()](image);
}

void write(const Picture &picture, uint8_t *data, uint64_t pitch) {
    constexpr uint64_t colorSize = 3;
    const bool hasPalette = picture.format == Picture::Format::Palette;
    const bool isSeeThrough = picture.format == Picture::Format::Rgba;
    const uint64_t size = hasPalette ? 1 : colorSize + (isSeeThrough ? 1 : 0);
    const uint8_t *next = picture.data + (hasPalette ? Picture::colors * colorSize : 0);
    for (int32_t y = 0; y < picture.height; y++) {
        uint8_t *pixel = data + (static_cast<uint64_t>(y) * pitch);
        for (int32_t x = 0; x < picture.width; x++, pixel += 4, next += size) {
            __builtin_memcpy(pixel, hasPalette ? picture.data + (*next * colorSize) : next, colorSize);
            pixel[3] = isSeeThrough ? next[3] : 255;
        }
    }
}

bool isUsable(const Picture &picture) {
    return picture.data && picture.width > 0 && picture.height > 0;
}

void *blurredScene(const void *creator, const void *args) {
    constexpr int32_t largest = 0x2000;
    const uint64_t manager = field(creator, values::creatorTextures);
    const auto *size = reinterpret_cast<const volatile int32_t *>(addresses::blurSize.get());
    const int32_t width = size[0];
    const int32_t height = size[1];
    if (!manager || width <= 0 || height <= 0 || width > largest || height > largest) {
        return nullptr;
    }
    auto *const wrap = addresses::gfxTextureImage.function<WrapTexture>();
    return wrap(manager, 0, static_cast<uint32_t>(values::blurTexture.get()),
                static_cast<uint32_t>(field(args, values::createArgsFlags)), 0x3fffff, 0, {.x = 0.0F, .y = 0.0F},
                {.x = static_cast<float>(width), .y = static_cast<float>(height)});
}

/* Whether we hold one of the game's blur requests. */
bool blurWanted;

/* What the factory made: the image, and where its pixels are written. */
struct MadeImage {
    void *image = nullptr;
    uint8_t *data = nullptr;
    uint64_t pitch = 0;
    uint64_t size = 0; /* the descriptor's own size, when there is one */
};

/* Whether a pointer could be one of the game's objects at all. */
bool plausible(uintptr_t pointer) {
    return pointer >= 0x10000 && (pointer & 7U) == 0 && memory::isReadable(pointer, 1);
}

/*
 * The game's image factory, as Leonida and the menu's own pictures call it. The descriptor at
 * image + 56 must say the size that was asked for, with a pitch of at least a tight row and
 * pixels to write: that is all Leonida checks before it keeps one of these for a television.
 *
 * For the menu's own pictures the descriptor's size must also cover pitch by height, because
 * they are filled through the descriptor at once. For the television picture (diag given) that
 * size is only recorded, never required and never trusted: Leonida never reads it, the black
 * fill below stays inside it when it is smaller, and nothing is written through the descriptor
 * again — the picture inside is checked on its own (size, pitch and readable pixels) before
 * any television is pointed at it. Requiring it here may have been refusing a good picture.
 */
MadeImage makeImage(int32_t width, int32_t height, Tv::OwnDiag *diag = nullptr) {
    ImageSize size = {
        .width = static_cast<uint32_t>(width),
        .height = static_cast<uint32_t>(height),
    };
    void *image = addresses::gfxCreateImage.function<CreateImage>()(1, 1, &size, 0, 0, 0);
    if (!image) {
        if (diag) {
            diag->stage = Tv::OwnStage::FactoryNull;
        }
        return {};
    }
    const uintptr_t at = reinterpret_cast<uintptr_t>(image);
    const uintptr_t descriptor = plausible(at) && memory::isReadable(at, 64)
                                     ? static_cast<uintptr_t>(field(image, values::imageTexture))
                                     : 0;
    if (!plausible(descriptor) || !memory::isReadable(descriptor, 32)) {
        if (diag) {
            diag->stage = Tv::OwnStage::DescNull;
        }
        releaseImage(image);
        return {};
    }
    const auto *texture = reinterpret_cast<const void *>(descriptor);
    const uint64_t pitch = field(texture, values::texturePitch);
    const uint64_t descSize = field(texture, values::textureSize);
    auto *data = reinterpret_cast<uint8_t *>(field(texture, values::textureData));
    if (diag) {
        __builtin_memcpy(&diag->descWidth, texture, sizeof diag->descWidth);
        __builtin_memcpy(&diag->descHeight, static_cast<const uint8_t *>(texture) + 4, sizeof diag->descHeight);
        diag->descPitch = pitch;
        diag->descSize = descSize;
    }
    const bool tuple = __builtin_memcmp(texture, &size, sizeof size) == 0 && data &&
                       pitch >= uint64_t{size.width} * 4 && (diag || descSize >= pitch * size.height);
    if (!tuple) {
        if (diag) {
            diag->stage = Tv::OwnStage::DescTuple;
        }
        log("[ol] gfx image texture unexpected");
        releaseImage(image);
        return {};
    }
    return {.image = image, .data = data, .pitch = pitch, .size = descSize};
}

} // namespace

void *newImage(const Picture &picture) {
    const MadeImage made = makeImage(picture.width, picture.height);
    if (!made.image) {
        return nullptr;
    }
    write(picture, made.data, made.pitch);
    return made.image;
}

NumberedUrl::NumberedUrl(const char *whole) {
    TextWriter(text_).append(whole);
}

NumberedUrl::NumberedUrl(const char *start, int32_t number) {
    TextWriter(text_).append(start, number);
}

NumberedUrl accentUrl(int32_t accent) {
    return {"img://0/186937550", accent};
}

/* The dictionary of the game's map icons, and in it a texture as a signed 32-bit number. */
NumberedUrl iconUrl(uint32_t icon) {
    if (icon == icons::gear) {
        return NumberedUrl(urls::gear);
    }
    return {"img://7862371198674901435/", static_cast<int32_t>(icon)};
}

void *createImage(const void *creator, const void *args, const void *url) {
    if (!url) {
        return nullptr;
    }
    /* The game's string: a tagged pointer to a header and then the text. */
    const uintptr_t string = *static_cast<const uintptr_t *>(url) & ~uintptr_t{3};
    if (!string) {
        return nullptr;
    }
    const auto *text = reinterpret_cast<const char *>(string + values::stringText.get());
    if (sameText(text, urls::blur)) {
        return blurredScene(creator, args);
    }
    if (sameText(text, urls::tv)) {
        return createTvImage();
    }
    if (sameText(text, urls::gear)) {
        return newImage(gearPicture());
    }
    const Picture header = headerAt(text);
    const Picture arabic = isUsable(header) ? Picture{} : arabicPictureAt(text);
    const Picture picture = isUsable(header) ? header : isUsable(arabic) ? arabic : ownPictureAt(text);
    return isUsable(picture) ? newImage(picture) : nullptr;
}

void *newBlankImage(int32_t width, int32_t height, Tv::OwnDiag *diag) {
    const MadeImage made = makeImage(width, height, diag);
    if (!made.image) {
        return nullptr;
    }
    /*
     * Black, fully opaque, whatever order the colours are in. Only as far as the descriptor's
     * size allows when it says less than pitch by height, and only where the pixels can be
     * read back: the picture is checked properly, and written in full, before it is shown, so
     * a short fill here costs nothing and a long one could write outside the picture.
     */
    uint64_t fill = made.pitch * static_cast<uint64_t>(height);
    if (made.size != 0 && made.size < fill) {
        fill = made.size;
    }
    if (!memory::isReadable(reinterpret_cast<uintptr_t>(made.data), static_cast<size_t>(fill))) {
        fill = 0;
    }
    for (int32_t y = 0; y < height; y++) {
        uint8_t *pixel = made.data + (static_cast<uint64_t>(y) * made.pitch);
        const uint64_t rowAt = static_cast<uint64_t>(y) * made.pitch;
        const uint64_t rowBytes = fill > rowAt ? fill - rowAt : 0;
        const int32_t rowPixels = static_cast<int32_t>(rowBytes / 4 < static_cast<uint64_t>(width)
                                                           ? rowBytes / 4
                                                           : static_cast<uint64_t>(width));
        for (int32_t x = 0; x < rowPixels; x++, pixel += 4) {
            pixel[0] = 0;
            pixel[1] = 0;
            pixel[2] = 0;
            pixel[3] = 255;
        }
    }
    return made.image;
}

void resetSceneBlur() {
    blurWanted = false;
}

void setSceneBlur(bool wanted) {
    if (wanted == blurWanted) {
        return;
    }
    __atomic_fetch_add(reinterpret_cast<int32_t *>(addresses::blurRequests.get()), wanted ? 1 : -1, __ATOMIC_ACQ_REL);
    blurWanted = wanted;
}

} // namespace ol
