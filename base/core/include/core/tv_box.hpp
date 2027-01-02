#pragma once

#include "ol/types.hpp"

namespace ol {

/*
 * The television's shared block: a still picture, a list of channels and movies, and a playing
 * movie's frames. Only the loader can read files, so it reads the tv folder: PNG pictures, .m3u
 * playlists, and movies in tv/movies. Each field is written by one side only.
 *
 * Frames are double-buffered. The loader writes a frame into the buffer the core is not copying,
 * then publishes it in `play` with `frameSeq` written last. The core copies the published buffer
 * into the television and answers with `wanted.frameAck`; the loader does not reuse a buffer
 * until the frame that was in it has been acknowledged, so a slow copy drops or delays frames
 * instead of tearing. A still picture always goes in buffer 0 and is only asked for while no
 * movie is playing.
 *
 * Sound is not here: a movie's sound goes through the MusicBox ring, like a song. Only one of
 * the two owns that ring at a time (see `play.state`): playing a movie stops the music, and
 * playing a song stops the movie. The core asks for that; the loader enforces it.
 */
struct TvBox {
    static constexpr int32_t width = 640;
    static constexpr int32_t height = 360;
    static constexpr int32_t pixelSize = 4; /* blue, green, red, opacity */
    static constexpr int32_t nameSize = 64;
    static constexpr int32_t groupSize = 32;
    static constexpr int32_t mostChannels = 512;
    static constexpr int32_t mostMovies = 256;
    static constexpr int32_t mostEntries = mostChannels + mostMovies;
    static constexpr int32_t frameBuffers = 2;

    /* What the loader left in the still picture. */
    enum class Source : uint32_t { None, Picture, TestPattern };

    /* What the core asks for, in the low bits of `wanted.picture`; above them a number that changes. */
    enum class Action : uint32_t { Reload = 0, Next = 1 };
    static constexpr uint32_t actionBits = 2;
    static constexpr uint32_t actionMask = (1U << actionBits) - 1;

    /* A row of the list: a channel from a playlist, or a movie file. */
    enum class Kind : uint32_t { Channel, Movie };

    /* What the core asks the player to do, in the low bits of `wanted.command`. */
    enum class Command : uint32_t {
        None = 0,
        Play = 1,      /* the entry in the command word */
        Pause = 2,     /* `wanted.arg` is 1 to pause, 0 to go on */
        Stop = 3,
        SeekBy = 4,    /* `wanted.arg` seconds, either way */
        SetRepeat = 5, /* `wanted.arg` is 1 to repeat a movie, 0 not to */
    };
    static constexpr uint32_t commandBits = 4;
    static constexpr uint32_t commandMask = (1U << commandBits) - 1;
    static constexpr uint32_t indexBits = 12; /* above the command; mostEntries fits */
    static constexpr uint32_t indexMask = (1U << indexBits) - 1;

    /* The word the core writes for a command, so the loader sees command and entry together. */
    static constexpr uint32_t commandWord(uint32_t sequence, uint32_t index, Command command) {
        return (sequence << (commandBits + indexBits)) | ((index & indexMask) << commandBits) |
               static_cast<uint32_t>(command);
    }
    static constexpr Command commandOf(uint32_t word) {
        return static_cast<Command>(word & commandMask);
    }
    static constexpr uint32_t indexOf(uint32_t word) {
        return (word >> commandBits) & indexMask;
    }

    /* How playing is going. Unsupported is an honest answer, never a pretend Playing: a channel
     * in this build, or a movie when the decoder was not built in. */
    enum class PlayState : uint32_t { Idle, Opening, Playing, Paused, Ended, Unsupported, Error, Buffering };

    /* Why, when it is Unsupported or Error. The numbers are what the Status rows show as e=. */
    enum class PlayError : uint32_t {
        None = 0,
        NoEngine = 1,          /* FFmpeg was not built in; run the build script and rebuild */
        NoThread = 2,          /* the loader could not start its one worker thread */
        UnsupportedStream = 3, /* picture that is not H.264, or no decodable stream at all */
        OpenFailed = 4,        /* the file could not be opened or read as a movie */
        DecodeFailed = 5,      /* decoding stopped part-way */
        NoSuchEntry = 6,       /* the list changed under the command; reload it */
        DnsFailed = 7,         /* a channel's host name could not be resolved */
        TcpFailed = 8,         /* a channel's server could not be connected to */
        TlsFailed = 9,         /* the secure connection failed, certificate included */
        HttpFailed = 10,       /* the server answered with an error, or not HTTP at all */
        HlsFailed = 11,        /* the playlist was not HLS this build can play */
        Offline = 12,          /* a playing channel stopped answering; reconnecting gave up */
        Timeout = 13,          /* opening made no progress; the stage rows say where */
    };

    /* Where a channel's opening/fetch has got to, for the Status rows: a screenshot names
     * the stage instead of a bare Opening. Numbers are stable; append, never renumber. */
    enum class NetStage : uint32_t {
        Idle = 0, Dns = 1, Tcp = 2, Entropy = 3, Tls = 4, HttpWrite = 5, HttpHead = 6,
        HttpBody = 7, Redirect = 8, Playlist = 9, Segment = 10, Key = 11, ReloadWait = 12,
        Demux = 13, Decode = 14, Stopping = 15,
    };

    /* What the core wants. `arg` is written before `command`, which is written last. */
    struct Wanted {
        uint32_t picture;  /* an Action and above it a number that changes */
        uint32_t command;  /* a commandWord; 0 is nothing asked yet */
        int32_t arg;
        uint32_t list;     /* changes when the folder should be read again */
        uint32_t frameAck; /* the last frame the core finished copying */
    };

    /* The still picture, as before. `wanted` comes last and says the rest is there. */
    struct Answer {
        uint32_t source; /* a Source */
        char name[nameSize];
        uint32_t count; /* pictures in the folder, 0 for the test pattern */
        uint32_t index; /* which of them this is, from 0 */
        uint32_t wanted;
    };

    struct Entry {
        char name[nameSize];
        char group[groupSize]; /* a channel's group, or "" for a movie */
        uint32_t kind;         /* a Kind */
        uint32_t flags;        /* reserved; 0 */
    };

    /* How playing is going, by the loader. `frameSeq` comes last: it changes with every frame
     * published, and the rest of this is only read once it has been seen to change (or not). */
    struct Play {
        uint32_t state;   /* a PlayState */
        uint32_t error;   /* a PlayError */
        uint32_t command; /* the last command the loader took, echoed */
        uint32_t entry;   /* which entry, or mostEntries for none */
        char title[nameSize];
        uint32_t width;  /* the movie's own size, 0 until known */
        uint32_t height;
        int32_t positionMs;
        int32_t durationMs; /* 0 when not known */
        int32_t framePtsMs; /* where the published frame belongs */
        uint32_t frameBuffer;
        uint32_t repeat; /* 1 while a movie repeats */
        /* Diagnostics, so a screenshot says where playing stopped: pictures decoded, published
         * and acknowledged, sound samples written to the ring and taken by the game, the clock
         * the pictures are paced by, and 1 while that clock is the wall clock because the game
         * is not taking sound (the hidden station is not being heard). */
        uint32_t framesDecoded;
        uint32_t framesPresented;
        uint32_t framesAcked;
        uint32_t audioQueued;
        uint32_t audioRead;
        int32_t clockMs;
        uint32_t audioFallback;
        /* A channel's fetch, for the rows: segments taken, kilobytes taken, and how much
         * picture is buffered ahead of the clock. Zero for a movie. */
        uint32_t segmentsFetched;
        uint32_t kilobytesFetched;
        int32_t bufferMs;
        /* The fetch stage packed: NetStage low byte, attempt, redirect, seconds in stage;
         * then the last socket/BearSSL error and this fetch's bytes. Live during Opening. */
        uint32_t streamDiag;
        int32_t streamError;
        uint32_t streamBytes;
        uint32_t fetchCount; /* fetches started this session; a stall says which one */
        uint32_t retiring;   /* parked workers not yet done; a wedge says if they pile up */
        uint32_t frameSeq;
    };

    Wanted wanted; /* by the core */
    Answer answer; /* by the loader */
    Play play;     /* by the loader */
    uint32_t listCount; /* by the loader: entries that are there, 0 while it writes them */
    uint32_t listDone;  /* by the loader, last: the `wanted.list` it answered */
    Entry entries[mostEntries];
    uint8_t pixels[frameBuffers][width * height * pixelSize];
};

} // namespace ol
