#pragma once

#include "ol/types.hpp"

namespace ol {

/*
 * The picture for the game's television, from the folder `files::tv` on the console. The loader
 * reads the PNGs there; with none it makes a test pattern, so there is always a picture:
 *
 *     Tv::ask();
 *     if (Tv::state() == Tv::State::Ready) {
 *         show(Tv::pixels()); // 640 by 360, blue, green, red, opacity
 *     }
 *
 * When the game's own clip picture cannot be written (it is large and swizzled on the console),
 * the menu instead registers a clip of its own, pointing at a picture it owns. That picture is
 * made the way the menu's header is: a hidden GFx loader asks for it by a URL of ours, and the
 * image hook creates it with the game's image factory, in the context that factory is known to
 * work in. Once made it is kept for the rest of the game session; the pixels are rewritten
 * in place. It is never freed: one 640 by 360 picture, left behind on purpose, is safer than
 * freeing what the game may still be showing.
 */
class Tv {
  public:
    enum class State : uint8_t { Idle, Loading, Ready };

    /*
     * Making the picture of our own. Wanted: the hidden loader has been asked, the image hook has
     * not answered yet. Extracting: the factory made an image, but the picture inside it is not
     * as expected yet; it is looked at again every render for a while, as Leonida re-checks its
     * own every frame, because the game may still be filling it in. Failed: giving up for now;
     * turning Custom TV on again asks again, up to a few factory attempts a session.
     */
    enum class OwnState : uint8_t { Idle, Wanted, Extracting, Ready, Failed };

    /*
     * Where making the picture of our own stopped, for the Status rows: one build must either
     * work or say exactly which check it failed. The numbers are what the rows show as st=.
     */
    enum class OwnStage : uint8_t {
        None = 0,        /* nothing has failed (yet) */
        FactoryNull = 1, /* the image factory gave nothing back */
        DescNull = 2,    /* the image has no descriptor at +56 */
        DescTuple = 3,   /* descriptor size, pitch or pixels not as Leonida requires */
        ChainWrapper = 4, /* image + 16 is not a wrapper that can be read */
        ChainHolder = 5,  /* wrapper + 96 does not hold a readable holder */
        ChainTexture = 6, /* the holder does not point at a readable picture */
        Dims = 7,         /* the picture is not 640 by 360 */
        Format = 8,       /* its format is neither 28 nor 29 */
        Mips = 9,         /* its mip count is not 1 */
        SizePitch = 10,   /* its size does not divide into a pitch of whole rows */
        Pixels = 11,      /* its pixels cannot be read where it says they are */
        MenuVtable = 12,  /* the picture does not begin with the television picture vtable */
        ViewNull = 13,    /* the view factory gave nothing back */
        ViewVtable = 14,  /* what it gave does not begin with the view vtable */
        ViewBackptr = 15, /* the view is not a view of our picture (view + 8) */
        WaitTimeout = 16, /* asked for, but the image hook never answered */
    };

    /*
     * What was last seen while making the picture of our own, kept after a failure so the Status
     * rows can show it. Depth and tiling are only recorded, never required: Leonida does not
     * check them, and the game's own television picture has tiling 255.
     */
    struct OwnDiag {
        OwnStage stage = OwnStage::None;
        int32_t attempts = 0; /* times the image factory has been called for this, this session */
        bool wrapperOk = false;
        bool holderOk = false;
        bool textureOk = false;
        uint16_t width = 0;
        uint16_t height = 0;
        uint16_t depth = 0;  /* picture + 60, recorded only */
        uint8_t format = 0;  /* picture + 63 */
        uint16_t tiling = 0; /* picture + 64, recorded only */
        uint8_t mips = 0;    /* picture + 66 */
        uint32_t size = 0;   /* picture + 84 */
        uint16_t descWidth = 0;
        uint16_t descHeight = 0;
        uint64_t descPitch = 0; /* descriptor + 8 */
        uint64_t descSize = 0;  /* descriptor + 16, recorded only on this path */
    };

    /* The picture of our own, as the game keeps it. Good while ownState() is Ready. */
    struct OwnTexture {
        uintptr_t image = 0;   /* the GFx image it was made as; its count of uses was raised */
        uintptr_t wrapper = 0; /* image + 16, the wrapper on the way to the picture */
        uintptr_t texture = 0; /* the picture object a clip record points at */
        uintptr_t pixels = 0;  /* where its pixels are written, pitch bytes a row */
        uint32_t pitch = 0;
        uint32_t size = 0;   /* bytes of pixels there are in all */
        uint8_t format = 0;  /* 28 or 29; the view is asked for in this format */
    };

    static constexpr int32_t width = 640;
    static constexpr int32_t height = 360;
    static constexpr int32_t pixelSize = 4; /* blue, green, red, opacity */

    /* Reads the folder again and gives the same picture as last time, or the first. Takes a moment. */
    static void ask();

    /* The next picture in the folder, after the last one again the first. */
    static void next();

    [[nodiscard]] static State state();

    /* The file the picture came from, or what the test pattern stands in for. Empty until Ready. */
    [[nodiscard]] static const char *pictureName();

    /* How many pictures the folder has, and which one this is from 0. 0 and 0 for the test pattern. */
    [[nodiscard]] static int32_t pictureCount();
    [[nodiscard]] static int32_t pictureIndex();

    /* Changes whenever a new picture is ready, so a writer can tell it has not written this one. */
    [[nodiscard]] static uint32_t pictureSerial();

    /*
     * width * height * pixelSize bytes: the still picture while state() is Ready, or the newest
     * movie frame while one is playing. Copy it, then ackFrame(frameSerial()) so the loader may
     * use that buffer again.
     */
    [[nodiscard]] static const uint8_t *pixels();

    /* --- Channels and movies ------------------------------------------------------------------
     *
     * The loader reads playlists (.m3u/.m3u8) from the tv folder and movies and sound
     * files (.mp4/.mkv/.mov/.m4v/.wav/.flac/.mp3/.m4a/.ogg/.opus) from tv/movies, and
     * lists them here: channels with their group, then movies. Playing a movie puts its
     * frames where pixels() points and its sound where a song's goes, so it stops the
     * music, and playing a song stops it; a sound-only file leaves the still picture up.
     * What cannot be played answers Unsupported, honestly, and nothing pretends to play.
     */
    enum class EntryKind : uint8_t { Channel, Movie };
    enum class PlayState : uint8_t { Idle, Opening, Playing, Paused, Ended, Unsupported, Error, Buffering };

    struct PlayInfo {
        PlayState state = PlayState::Idle;
        int32_t error = 0; /* why Unsupported or Error, as e= in the Status rows; 0 for none */
        int32_t entry = -1;
        const char *title = "";
        int32_t width = 0;  /* the movie's own size */
        int32_t height = 0;
        int32_t positionMs = 0;
        int32_t durationMs = 0;
        bool repeat = false;
        /* Where playing has got to, for the Status rows: pictures decoded, published and
         * acknowledged, sound samples queued and taken, the pacing clock, and whether that
         * clock is the wall clock because the game is not taking sound. */
        uint32_t framesDecoded = 0;
        uint32_t framesPresented = 0;
        uint32_t framesAcked = 0;
        uint32_t audioQueued = 0;
        uint32_t audioRead = 0;
        int32_t clockMs = 0;
        bool audioFallback = false;
        uint32_t segmentsFetched = 0;  /* a channel's segments taken; 0 for a movie */
        uint32_t kilobytesFetched = 0; /* a channel's bytes taken, in kilobytes */
        int32_t bufferMs = 0;          /* picture buffered ahead of the clock */
        uint32_t netStage = 0;         /* TvBox::NetStage: where a channel fetch is */
        uint32_t netAttempt = 0;
        uint32_t netRedirect = 0;
        uint32_t netStageSeconds = 0;  /* how long in that stage */
        int32_t netError = 0;          /* last socket/BearSSL error, 0 for none */
        uint32_t netBytes = 0;         /* bytes of the fetch in hand */
        uint32_t fetchCount = 0;       /* fetches started this session */
        uint32_t retiring = 0;         /* parked workers not yet done */
        bool live = false;             /* a channel, not a movie: no duration, no seeking */
    };

    /* Reads the playlists and the movies folder again. Takes a moment. */
    static void reloadList();
    [[nodiscard]] static bool isReadingList();
    [[nodiscard]] static int32_t entryCount();
    [[nodiscard]] static const char *entryName(int32_t entry);
    [[nodiscard]] static const char *entryGroup(int32_t entry);
    [[nodiscard]] static EntryKind entryKind(int32_t entry);

    /* Plays a list entry: a movie file, or a channel streamed over HTTPS. Sound takes the
     * radio station's place, like a song's, until the television's own sound is hooked. */
    static void playEntry(int32_t entry);
    static void pausePlay(bool paused);
    static void stopPlay();
    static void seekBy(int32_t seconds);
    static void setRepeat(bool repeat);
    [[nodiscard]] static PlayInfo playInfo();
    [[nodiscard]] static bool isPlaying(); /* opening, buffering, playing or paused */

    /*
     * The television's own sound, replaced in place. The menu passes the sound rings of
     * every taken television's channel (several screens can show the same clip, and one
     * clip can have several movie entries, each with a ring of its own), or an empty list
     * to give them all back; the core then points every movie sound whose ring is one of
     * those at a copy of its table whose fill routine overwrites the samples the game made
     * with the movie's, so the original channels go silent and the movie is heard at the
     * televisions themselves, radio or no radio. The first fill to ask in a sound-clock
     * tick takes the movie's next block and the rest are silent, so the sound is taken
     * exactly once however many televisions are hooked. Called every frame while playing;
     * with an empty list it restores every hooked sound and frees the radio route at once.
     * Says whether a television sound is hooked now: when it is, the radio station route
     * must not also take the sound.
     */
    struct AudioDiag {
        bool tableOk = false; /* the movie sound table held what was expected */
        int32_t tableStage = 0; /* 0 ok, 1 table unreadable, 2 fill slot, 3 next slot */
        uint32_t fillSlot = 0;  /* low bits of what the fill slot held */
        uint32_t nextSlot = 0;  /* low bits of what the next slot held */
        int32_t rings = 0;    /* distinct sound rings the menu asked to replace */
        int32_t sources = 0;  /* television movie sounds in the pool */
        int32_t hooked = 0;   /* of those, pointed at our copy of the table */
        int32_t foreign = 0;  /* pointed at another copy like ours; left alone */
        uint32_t fillCalls = 0;
        uint32_t fillSamples = 0; /* fills where the game made samples to replace */
        uint32_t guardFails = 0;  /* fills left as the game's: wrong ring or no buffers */
        uint32_t underruns = 0;   /* fills silenced: paused, or no movie sound ready */
    };
    static bool setMovieAudioRings(List<const uintptr_t> rings);
    [[nodiscard]] static AudioDiag movieAudioDiag();

    /* Changes with every movie frame published; 0 while no frame has been. */
    [[nodiscard]] static uint32_t frameSerial();
    static void ackFrame(uint32_t serial);

    /* Asks for the picture of our own to be made. Later calls do nothing while it is being made
     * or once it is Ready; after Failed, retryOwn is the way back. */
    static void wantOwn();

    /*
     * Asks again after a failure, or asks the hidden loader again while still waiting: a fresh
     * attempt, unless the session's few factory attempts are used up. Says whether an attempt
     * is running or can still be made. Turning Custom TV on again calls this.
     */
    static bool retryOwn();

    [[nodiscard]] static OwnState ownState();
    [[nodiscard]] static OwnTexture ownTexture();
    [[nodiscard]] static OwnDiag ownDiag();

    /* On the render thread: keeps the hidden loader that asks for the picture. */
    static void renderOwn();

    /* On the render thread: the HUD movie went, and the loader with it. The picture stays. */
    static void forgetOwnHud();

    /* On the render thread, while the movie lives: takes the hidden loader out of it. */
    static void leaveOwnHud();
};

} // namespace ol
