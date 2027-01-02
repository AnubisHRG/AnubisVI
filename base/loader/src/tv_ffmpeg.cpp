#include "ol_loader/tv_engine.hpp"

/*
 * The movie decoder: FFmpeg, minimal and LGPL, when it was built in (see
 * base/third_party/ffmpeg/README.md). Without it this file still builds, and a movie answers
 * Unsupported with e=1 instead of pretending — so the payload builds and runs exactly as
 * before until the FFmpeg libraries are built in WSL and the payload is rebuilt.
 *
 * Only H.264 pictures are decoded; sound may be AAC, FLAC, MP3, AC-3/E-AC-3, Vorbis,
 * Opus or PCM, from an MP4/MKV movie, a WAV/FLAC/MP3/M4A/Ogg sound file, or an HTTPS
 * HLS channel, all read through a custom AVIO: plain file calls for a file, fetched
 * segments for a channel. A sound-only file leaves the still picture on the TV. The
 * channel's clock starts where its stream does; timestamps are made to start at zero
 * here, and a discontinuity moves the epoch instead of jumping the picture.
 */

#ifdef OL_TV_FFMPEG

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavformat/avio.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/mem.h>
#include <libavutil/rational.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <unistd.h>

#include "ol_loader/log.hpp"
#include "ol_loader/tv_hls.hpp"
#include "ol_loader/tv_http.hpp"

namespace ol::loader {

namespace {

/* The game shows a TV picture brighter than the numbers in it, as with the still pictures. */
uint8_t lifted(uint8_t value) {
    static const std::array<uint8_t, 256> lift = [] {
        std::array<uint8_t, 256> table = {};
        for (int32_t at = 0; at < 256; at++) {
            const double x = at / 255.0;
            const double y = x * (x * (x * 0.30530602 + 0.68217111) + 0.012522878);
            table[static_cast<size_t>(at)] = static_cast<uint8_t>(std::lround(std::clamp(y, 0.0, 1.0) * 255.0));
        }
        return table;
    }();
    return lift[value];
}

int32_t ptsMsOf(int64_t pts, AVRational timeBase) {
    if (pts == AV_NOPTS_VALUE) {
        return -1;
    }
    return static_cast<int32_t>(av_rescale_q(pts, timeBase, AVRational{1, 1000}));
}

/*
 * A channel's segments, fetched ahead and fed to the demuxer as one stream. The playlist is
 * read again as a live channel goes on; segments are taken in sequence, decrypted when the
 * playlist says AES-128, and kept a few ahead so a slow fetch is buffering, not a freeze.
 * Failures retry a few times, then say Offline: a channel that stopped answering is not a
 * decoder failure. Everything is bounded: playlist, segment and queue sizes all have caps.
 */
class HlsSource {
  public:
    void setNetControl(TvNetControl *control) { control_ = control; }
    void setBuffering(std::function<void(bool)> buffering) { buffering_ = std::move(buffering); }
    [[nodiscard]] uint32_t segmentsFetched() const { return segments_.load(); }
    [[nodiscard]] uint32_t kilobytesFetched() const {
        return static_cast<uint32_t>(bytes_.load() / 1024);
    }
    [[nodiscard]] int32_t bufferMs() const {
        int32_t total = 0;
        for (const Held &held : fetched_) {
            total += held.durationMs;
        }
        return total;
    }
    [[nodiscard]] TvBox::PlayError lastError() const { return error_; }

    bool open(const std::string &url, TvBox::PlayError &error) {
        if (control_ != nullptr) {
            control_->setStage(TvBox::NetStage::Playlist);
        }
        TvFetch answer = fetchTvUrl(url, mostPlaylistBytes, control_, 20000, &bytes_);
        if (!answer.ok) {
            error = answer.error != TvBox::PlayError::None ? answer.error : TvBox::PlayError::HttpFailed;
            return false;
        }
        const std::string text(answer.body.begin(), answer.body.end());
        if (text.find("#EXT-X-MAP") != std::string::npos) {
            error = TvBox::PlayError::UnsupportedStream; /* fMP4 channels are not played yet */
            return false;
        }
        std::string mediaUrl = answer.finalUrl;
        std::string mediaText = text;
        if (isTvHlsMaster(text)) {
            std::vector<TvHlsVariant> variants;
            if (!parseTvHlsMaster(text, answer.finalUrl, variants)) {
                error = TvBox::PlayError::HlsFailed;
                return false;
            }
            const TvHlsVariant *chosen = chooseTvHlsVariant(variants, 720);
            if (chosen == nullptr) {
                error = TvBox::PlayError::UnsupportedStream;
                return false;
            }
            log("tv: channel variant ", chosen->width, "x", chosen->height, " at ", chosen->bandwidth / 1000,
                " kbps");
            mediaUrl = chosen->uri;
            TvFetch media = fetchTvUrl(mediaUrl, mostPlaylistBytes, control_, 20000, &bytes_);
            if (!media.ok) {
                error = media.error != TvBox::PlayError::None ? media.error : TvBox::PlayError::HttpFailed;
                return false;
            }
            mediaUrl = media.finalUrl;
            mediaText.assign(media.body.begin(), media.body.end());
            if (mediaText.find("#EXT-X-MAP") != std::string::npos) {
                error = TvBox::PlayError::UnsupportedStream;
                return false;
            }
        }
        playlistUrl_ = mediaUrl;
        if (!takePlaylist(mediaText, true)) {
            error = TvBox::PlayError::HlsFailed;
            return false;
        }
        fillAhead(1); /* one segment proves the channel; the rest buffer while Playing */
        if (fetched_.empty()) {
            error = error_ != TvBox::PlayError::None ? error_ : TvBox::PlayError::Offline;
            return false;
        }
        return true;
    }

    /* The demuxer's read: the next bytes of the stream, fetching as it goes. 0 at the end
     * of a finished channel, -1 when the channel went offline or playing stopped. */
    int read(uint8_t *data, int size) {
        while (true) {
            if (!fetched_.empty()) {
                Held &held = fetched_.front();
                if (held.at < held.bytes.size()) {
                    const size_t take = std::min<size_t>(static_cast<size_t>(size), held.bytes.size() - held.at);
                    std::memcpy(data, held.bytes.data() + held.at, take);
                    held.at += take;
                    if (held.at >= held.bytes.size()) {
                        fetched_.pop_front();
                        fillAhead();
                    }
                    return static_cast<int>(take);
                }
                fetched_.pop_front();
                continue;
            }
            if (ended_) {
                return 0;
            }
            if (!fillAhead()) {
                return ended_ ? 0 : -1;
            }
        }
    }

  private:
    struct Held {
        std::vector<uint8_t> bytes;
        size_t at = 0;
        int32_t durationMs = 0;
    };

    static constexpr size_t mostPlaylistBytes = 2 * 1024 * 1024;
    static constexpr size_t mostSegmentBytes = 32 * 1024 * 1024;
    static constexpr size_t mostQueuedBytes = 24 * 1024 * 1024;
    static constexpr size_t segmentsAhead = 3;

    bool stopped() const { return control_ != nullptr && control_->stopped(); }

    void sayBuffering(bool buffering) {
        if (buffering_ && buffering != bufferingSaid_) {
            bufferingSaid_ = buffering;
            buffering_(buffering);
        }
    }

    bool sleepBriefly(int ms) {
        for (int waited = 0; waited < ms && !stopped(); waited += 100) {
            usleep(100 * 1000);
        }
        return !stopped();
    }

    /* Takes a media playlist's segments into the queue of what to fetch. At the start of a
     * live channel only the last few are taken, so playing begins near the live edge. */
    bool takePlaylist(const std::string &text, bool first) {
        TvHlsMedia media;
        if (!parseTvHlsMedia(text, playlistUrl_, media) || media.segments.empty()) {
            return false;
        }
        live_ = media.live;
        targetMs_ = std::max(1000, static_cast<int32_t>(media.targetDuration * 1000));
        size_t from = 0;
        if (first && live_ && media.segments.size() > segmentsAhead) {
            from = media.segments.size() - segmentsAhead;
        }
        for (size_t at = from; at < media.segments.size(); at++) {
            const TvHlsSegment &segment = media.segments[at];
            if (segment.sequence > lastQueued_) {
                pending_.push_back(segment);
                lastQueued_ = segment.sequence;
            }
        }
        if (media.endList) {
            endList_ = true;
        }
        return true;
    }

    bool reload() {
        TvFetch answer = fetchTvUrl(playlistUrl_, mostPlaylistBytes, control_, 20000, &bytes_);
        if (!answer.ok) {
            return false;
        }
        playlistUrl_ = answer.finalUrl;
        return takePlaylist(std::string(answer.body.begin(), answer.body.end()), false);
    }

    std::optional<std::array<uint8_t, 16>> keyFor(const std::string &uri) {
        if (const auto found = keys_.find(uri); found != keys_.end()) {
            return found->second;
        }
        TvFetch answer = fetchTvUrl(uri, 1024, control_, 10000, &bytes_);
        if (!answer.ok || answer.body.size() < 16) {
            return std::nullopt;
        }
        std::array<uint8_t, 16> key = {};
        std::memcpy(key.data(), answer.body.data(), key.size());
        keys_[uri] = key;
        return key;
    }

    /* Fetches the next segment into the held queue. False when there is none to fetch yet
     * (live, waiting) or fetching failed for good (error_ says why). */
    bool fetchNext() {
        if (pending_.empty()) {
            return false;
        }
        const TvHlsSegment segment = pending_.front();
        for (int attempt = 0; attempt < 3 && !stopped(); attempt++) {
            if (control_ != nullptr) {
                control_->attempt.store(static_cast<uint32_t>(attempt));
                control_->setStage(segment.encrypted ? TvBox::NetStage::Key : TvBox::NetStage::Segment);
            }
            if (attempt > 0 && !sleepBriefly(1000)) {
                break;
            }
            TvFetch answer = fetchTvUrl(segment.uri, mostSegmentBytes, control_, 30000, &bytes_);
            if (!answer.ok) {
                error_ = answer.error;
                continue;
            }
            if (segment.encrypted) {
                const std::optional<std::array<uint8_t, 16>> key = keyFor(segment.keyUri);
                if (!key || !tvAes128CbcDecrypt(*key, segment.iv, answer.body)) {
                    error_ = TvBox::PlayError::HlsFailed;
                    return false;
                }
            }
            pending_.pop_front();
            segments_.fetch_add(1);
            if (control_ != nullptr) {
                control_->segmentsFetched.fetch_add(1);
            }
            fetched_.push_back({.bytes = std::move(answer.body),
                                .durationMs = static_cast<int32_t>(segment.duration * 1000)});
            error_ = TvBox::PlayError::None;
            return true;
        }
        if (!stopped()) {
            error_ = TvBox::PlayError::Offline;
        }
        return false;
    }

    size_t queuedBytes() const {
        size_t total = 0;
        for (const Held &held : fetched_) {
            total += held.bytes.size() - held.at;
        }
        return total;
    }

    /* Keeps a few segments held. Says Buffering while fetching with nothing held. False
     * when the channel ended or went offline. */
    bool fillAhead(size_t want = segmentsAhead) {
        int reloadFailures = 0;
        int staleReloads = 0;
        while (fetched_.size() < want && queuedBytes() < mostQueuedBytes && !stopped()) {
            if (!pending_.empty()) {
                sayBuffering(fetched_.empty());
                if (!fetchNext()) {
                    sayBuffering(false);
                    return !fetched_.empty();
                }
                continue;
            }
            if (endList_) {
                if (fetched_.empty()) {
                    ended_ = true;
                }
                break;
            }
            if (!live_) {
                break;
            }
            /* Live and caught up: wait half a target duration, then read the playlist again.
             * A playlist that reloads but never advances is Offline, not an endless Opening. */
            if (control_ != nullptr) {
                control_->setStage(TvBox::NetStage::ReloadWait);
            }
            sayBuffering(fetched_.empty());
            if (!sleepBriefly(std::max(500, targetMs_ / 2))) {
                break;
            }
            const int64_t queuedBefore = lastQueued_;
            if (reload()) {
                reloadFailures = 0;
                if (lastQueued_ == queuedBefore && ++staleReloads >= 4) {
                    error_ = TvBox::PlayError::Offline;
                    sayBuffering(false);
                    return !fetched_.empty();
                }
                if (lastQueued_ != queuedBefore) {
                    staleReloads = 0;
                }
            } else if (++reloadFailures >= 6) {
                error_ = TvBox::PlayError::Offline;
                sayBuffering(false);
                return !fetched_.empty();
            }
        }
        sayBuffering(false);
        return !fetched_.empty() || ended_;
    }

    TvNetControl *control_ = nullptr;
    std::function<void(bool)> buffering_;
    bool bufferingSaid_ = false;
    std::string playlistUrl_;
    bool live_ = false;
    bool endList_ = false;
    bool ended_ = false;
    int32_t targetMs_ = 6000;
    int64_t lastQueued_ = -1;
    std::deque<TvHlsSegment> pending_;
    std::deque<Held> fetched_;
    std::map<std::string, std::array<uint8_t, 16>> keys_;
    std::atomic<uint32_t> segments_{0};
    std::atomic<uint64_t> bytes_{0};
    TvBox::PlayError error_ = TvBox::PlayError::None;
};

class FfmpegDecoder final : public TvDecoder {
  public:
    ~FfmpegDecoder() override {
        close();
    }

    bool open(const std::string &path, TvMediaInfo &info, TvBox::PlayError &error) override {
        streaming_ = path.starts_with("http://") || path.starts_with("https://");
        if (streaming_) {
            if (!source_.open(path, error)) {
                return false;
            }
        } else {
            file_ = std::fopen(path.c_str(), "rb");
            if (!file_) {
                error = TvBox::PlayError::OpenFailed;
                return false;
            }
        }
        constexpr int bufferSize = 64 * 1024;
        auto *buffer = static_cast<uint8_t *>(av_malloc(bufferSize));
        io_ = buffer ? avio_alloc_context(buffer, bufferSize, 0, this, &FfmpegDecoder::read, nullptr,
                                          &FfmpegDecoder::seekFile)
                     : nullptr;
        format_ = avformat_alloc_context();
        if (!io_ || !format_) {
            error = TvBox::PlayError::OpenFailed;
            return false;
        }
        format_->pb = io_;
        format_->flags |= AVFMT_FLAG_CUSTOM_IO;
        if (streaming_) {
            format_->probesize = 1024 * 1024;
            format_->max_analyze_duration = 2 * AV_TIME_BASE;
        }
        if (avformat_open_input(&format_, nullptr, nullptr, nullptr) < 0 ||
            avformat_find_stream_info(format_, nullptr) < 0) {
            error = TvBox::PlayError::OpenFailed;
            return false;
        }

        /* The picture, when there is one, must be H.264; cover art attached to a sound
         * file is not a picture. Sound is the first track this build can decode, so an
         * MKV whose first track is DTS still plays its AAC/FLAC/AC-3 track. Subtitle
         * and other streams are ignored, never an error. */
        bool pictureSeen = false;
        for (uint32_t at = 0; at < format_->nb_streams; at++) {
            AVStream *stream = format_->streams[at];
            /* Cover art on a sound file (an .m4a's picture) is a still image stream, marked
             * attached or not depending on who wrote the file; it is never the picture, and
             * must not make the song Unsupported for not being H.264. */
            const bool isCoverArt = stream->codecpar->codec_id == AV_CODEC_ID_MJPEG ||
                                    stream->codecpar->codec_id == AV_CODEC_ID_PNG ||
                                    stream->codecpar->codec_id == AV_CODEC_ID_BMP;
            if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !isCoverArt &&
                (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) == 0) {
                pictureSeen = true;
                if (videoStream_ < 0 && stream->codecpar->codec_id == AV_CODEC_ID_H264) {
                    videoStream_ = static_cast<int32_t>(at);
                }
            } else if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && audioStream_ < 0 &&
                       avcodec_find_decoder(stream->codecpar->codec_id) != nullptr) {
                audioStream_ = static_cast<int32_t>(at);
            }
        }
        if (pictureSeen && videoStream_ < 0) {
            error = TvBox::PlayError::UnsupportedStream; /* HEVC/AV1/VP9 picture, e=3 */
            return false;
        }
        video_ = videoStream_ >= 0 ? openCodec(videoStream_) : nullptr;
        audio_ = audioStream_ >= 0 ? openCodec(audioStream_) : nullptr;
        if (videoStream_ >= 0 && !video_) {
            error = TvBox::PlayError::UnsupportedStream;
            return false;
        }
        if (audioStream_ >= 0 && !audio_) {
            audioStream_ = -1; /* sound that cannot be decoded is left out, the picture plays */
        }
        if (!video_ && !audio_) {
            error = TvBox::PlayError::UnsupportedStream; /* nothing in it this build decodes */
            return false;
        }

        info.hasVideo = video_ != nullptr;
        if (info.hasVideo) {
            AVStream *videoStream = format_->streams[videoStream_];
            info.width = videoStream->codecpar->width;
            info.height = videoStream->codecpar->height;
            if (info.width <= 0 || info.height <= 0 || info.width > 3840 || info.height > 2160) {
                error = TvBox::PlayError::UnsupportedStream;
                return false;
            }
        }
        info.durationMs = format_->duration > 0 ? static_cast<int32_t>(format_->duration / 1000) : 0;
        if (info.durationMs <= 0 && !streaming_) {
            /* WAV/FLAC/MP3 sometimes carry the length only on the stream itself. */
            const int32_t chosen = videoStream_ >= 0 ? videoStream_ : audioStream_;
            AVStream *stream = format_->streams[chosen];
            if (stream->duration > 0) {
                info.durationMs = ptsMsOf(stream->duration, stream->time_base);
            }
        }
        info.hasAudio = audio_ != nullptr;
        info.live = streaming_;
        if (streaming_) {
            info.durationMs = 0;
        }
        return true;
    }

    Next next(TvFrame &frame, TvAudio &audio) override {
        while (frames_.empty() && sounds_.empty() && !ended_) {
            if (!readPacket()) {
                ended_ = true;
                flush();
            }
        }
        if (!sounds_.empty() && (frames_.empty() || sounds_.front().ptsMs <= frames_.front().ptsMs)) {
            audio = std::move(sounds_.front());
            sounds_.pop_front();
            return Next::Audio;
        }
        if (!frames_.empty()) {
            frame = std::move(frames_.front());
            frames_.pop_front();
            return Next::Frame;
        }
        return Next::Ended;
    }

    bool seek(int32_t positionMs) override {
        if (streaming_) {
            return false; /* a live channel has nowhere to seek to */
        }
        const int64_t target = av_rescale_q(positionMs, AVRational{1, 1000}, AV_TIME_BASE_Q);
        if (avformat_seek_file(format_, -1, INT64_MIN, target, target, AVSEEK_FLAG_BACKWARD) < 0 &&
            av_seek_frame(format_, -1, target, AVSEEK_FLAG_BACKWARD) < 0) {
            return false;
        }
        if (video_) {
            avcodec_flush_buffers(video_);
        }
        if (audio_) {
            avcodec_flush_buffers(audio_);
        }
        swr_free(&resampler_); /* made again for the next sound, without the old one's delay */
        frames_.clear();
        sounds_.clear();
        ended_ = false;
        lastFramePtsMs_ = positionMs;
        lastSoundPtsMs_ = positionMs;
        return true;
    }

    void setNetControl(TvNetControl *control) override { source_.setNetControl(control); }
    void setBuffering(std::function<void(bool)> buffering) override {
        source_.setBuffering(std::move(buffering));
    }
    [[nodiscard]] uint32_t segmentsFetched() const override { return source_.segmentsFetched(); }
    [[nodiscard]] uint32_t kilobytesFetched() const override { return source_.kilobytesFetched(); }
    [[nodiscard]] int32_t bufferMs() const override { return source_.bufferMs(); }
    [[nodiscard]] TvBox::PlayError lastError() const override {
        return source_.lastError() != TvBox::PlayError::None ? source_.lastError()
                                                             : TvBox::PlayError::DecodeFailed;
    }

  private:
    static int read(void *given, uint8_t *buffer, int size) {
        auto *self = static_cast<FfmpegDecoder *>(given);
        if (self->streaming_) {
            const int got = self->source_.read(buffer, size);
            return got > 0 ? got : got == 0 ? AVERROR_EOF : AVERROR(EIO);
        }
        const size_t got = std::fread(buffer, 1, static_cast<size_t>(size), self->file_);
        return got > 0 ? static_cast<int>(got) : AVERROR_EOF;
    }

    static int64_t seekFile(void *given, int64_t offset, int whence) {
        auto *self = static_cast<FfmpegDecoder *>(given);
        if (self->streaming_) {
            return AVERROR(ENOSYS); /* a channel only goes forwards */
        }
        if (whence == AVSEEK_SIZE) {
            const long here = std::ftell(self->file_);
            std::fseek(self->file_, 0, SEEK_END);
            const long size = std::ftell(self->file_);
            std::fseek(self->file_, here, SEEK_SET);
            return size;
        }
        const int from = whence == SEEK_SET ? SEEK_SET : whence == SEEK_CUR ? SEEK_CUR : SEEK_END;
        if (std::fseek(self->file_, static_cast<long>(offset), from) != 0) {
            return AVERROR(EIO);
        }
        return std::ftell(self->file_);
    }

    AVCodecContext *openCodec(int32_t stream) {
        AVStream *given = format_->streams[stream];
        const AVCodec *codec = avcodec_find_decoder(given->codecpar->codec_id);
        AVCodecContext *context = codec ? avcodec_alloc_context3(codec) : nullptr;
        if (!context || avcodec_parameters_to_context(context, given->codecpar) < 0) {
            avcodec_free_context(&context);
            return nullptr;
        }
        context->thread_count = stream == videoStream_ ? 2 : 1; /* picture decode is the bottleneck */
        if (avcodec_open2(context, codec, nullptr) < 0) {
            avcodec_free_context(&context);
            return nullptr;
        }
        return context;
    }

    /* Reads and decodes one packet. False at the end of the file. */
    bool readPacket() {
        AVPacket *packet = av_packet_alloc();
        AVFrame *decoded = av_frame_alloc();
        bool more = true;
        if (!packet || !decoded || av_read_frame(format_, packet) < 0) {
            more = false;
        } else if (packet->stream_index == videoStream_) {
            decode(video_, packet, decoded, true);
        } else if (packet->stream_index == audioStream_ && audio_) {
            decode(audio_, packet, decoded, false);
        }
        av_packet_free(&packet);
        av_frame_free(&decoded);
        return more;
    }

    void flush() {
        AVFrame *decoded = av_frame_alloc();
        if (!decoded) {
            return;
        }
        if (video_) {
            decode(video_, nullptr, decoded, true);
        }
        if (audio_) {
            decode(audio_, nullptr, decoded, false);
        }
        av_frame_free(&decoded);
    }

    void decode(AVCodecContext *codec, AVPacket *packet, AVFrame *decoded, bool isVideo) {
        if (avcodec_send_packet(codec, packet) < 0 && packet != nullptr) {
            return;
        }
        while (avcodec_receive_frame(codec, decoded) >= 0) {
            if (isVideo) {
                if (std::optional<TvFrame> frame = convert(decoded)) {
                    frames_.push_back(std::move(*frame));
                }
            } else if (std::optional<TvAudio> sound = resample(decoded)) {
                sounds_.push_back(std::move(*sound));
            }
            av_frame_unref(decoded);
        }
    }

    /* A channel's timestamps start wherever its stream does, and jump at a discontinuity.
     * They are made to start at zero and to keep counting: a jump moves the epoch so this
     * picture follows the last one, instead of the clock leaping or going backwards. */
    int32_t normalizePts(int32_t raw, int32_t last) {
        if (!streaming_ || raw < 0) {
            return raw;
        }
        if (!hasEpoch_) {
            epochMs_ = raw;
            hasEpoch_ = true;
        }
        int32_t pts = raw - epochMs_;
        if (last > 0 && (pts < last - 2000 || pts > last + 15000)) {
            epochMs_ += pts - (last + 40);
            pts = last + 40;
        }
        return std::max(pts, 0);
    }

    /* Scaled to fit 640 by 360 with black bars, as blue, green, red, opacity. */
    std::optional<TvFrame> convert(AVFrame *decoded) {
        const int32_t width = decoded->width;
        const int32_t height = decoded->height;
        if (width <= 0 || height <= 0) {
            return std::nullopt;
        }
        const double scale = std::min(static_cast<double>(TvBox::width) / width,
                                      static_cast<double>(TvBox::height) / height);
        const int32_t outWidth = std::max(2, static_cast<int32_t>(width * scale) & ~1);
        const int32_t outHeight = std::max(2, static_cast<int32_t>(height * scale) & ~1);
        scaler_ = sws_getCachedContext(scaler_, width, height, static_cast<AVPixelFormat>(decoded->format),
                                       outWidth, outHeight, AV_PIX_FMT_BGRA, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        if (!scaler_) {
            return std::nullopt;
        }
        /* The stream's own colour space, or skin goes blue: an explicit tag always wins
         * (720p channels are often tagged 601); height only guesses when untagged. */
        const bool bt709 = decoded->colorspace == AVCOL_SPC_BT709 ||
                           (decoded->colorspace == AVCOL_SPC_UNSPECIFIED && height >= 720);
        const bool fullRange = decoded->color_range == AVCOL_RANGE_JPEG;
        const int *coefficients = sws_getCoefficients(bt709 ? SWS_CS_ITU709 : SWS_CS_ITU601);
        sws_setColorspaceDetails(scaler_, coefficients, fullRange ? 1 : 0, coefficients, 1, 0, 1 << 16, 1 << 16);

        TvFrame frame;
        frame.pixels.assign(size_t{TvBox::width} * TvBox::height * TvBox::pixelSize, 0);
        for (size_t at = 3; at < frame.pixels.size(); at += 4) {
            frame.pixels[at] = 255; /* black bars, fully opaque */
        }
        const int32_t left = (TvBox::width - outWidth) / 2;
        const int32_t top = (TvBox::height - outHeight) / 2;
        uint8_t *rows[4] = {frame.pixels.data() + (static_cast<size_t>(top) * TvBox::width + left) * 4, nullptr,
                            nullptr, nullptr};
        int strides[4] = {TvBox::width * TvBox::pixelSize, 0, 0, 0};
        sws_scale(scaler_, decoded->data, decoded->linesize, 0, height, rows, strides);
        for (size_t at = 0; at + 3 < frame.pixels.size(); at += 4) {
            frame.pixels[at] = lifted(frame.pixels[at]);
            frame.pixels[at + 1] = lifted(frame.pixels[at + 1]);
            frame.pixels[at + 2] = lifted(frame.pixels[at + 2]);
            frame.pixels[at + 3] = 255;
        }
        const int32_t raw = ptsMsOf(decoded->best_effort_timestamp, format_->streams[videoStream_]->time_base);
        const int32_t pts = normalizePts(raw, lastFramePtsMs_);
        frame.ptsMs = pts >= 0 ? pts : lastFramePtsMs_;
        lastFramePtsMs_ = frame.ptsMs;
        return frame;
    }

    /* Resampled to stereo at 48 kHz, as the ring takes it. */
    std::optional<TvAudio> resample(AVFrame *decoded) {
        if (decoded->sample_rate <= 0 || decoded->ch_layout.nb_channels <= 0) {
            return std::nullopt;
        }
        if (!resampler_) {
            AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
            AVChannelLayout given = decoded->ch_layout;
            const bool defaulted = given.order == AV_CHANNEL_ORDER_UNSPEC;
            if (defaulted) {
                /* Some PCM/FLAC frames carry a channel count and no layout. */
                av_channel_layout_default(&given, given.nb_channels);
            }
            const int32_t made = swr_alloc_set_opts2(&resampler_, &stereo, AV_SAMPLE_FMT_S16, MusicBox::rate,
                                                     &given, static_cast<AVSampleFormat>(decoded->format),
                                                     decoded->sample_rate, 0, nullptr);
            if (defaulted) {
                av_channel_layout_uninit(&given); /* only ours to free; a copy shares the frame's */
            }
            if (made < 0 || swr_init(resampler_) < 0) {
                return std::nullopt;
            }
        }
        const int32_t most = static_cast<int32_t>(av_rescale_rnd(swr_get_delay(resampler_, decoded->sample_rate) +
                                                                     decoded->nb_samples,
                                                                 MusicBox::rate, decoded->sample_rate, AV_ROUND_UP));
        TvAudio sound;
        sound.frames.resize(static_cast<size_t>(std::max(most, 0)));
        auto *out = reinterpret_cast<uint8_t *>(sound.frames.data());
        const int32_t got = swr_convert(resampler_, &out, most, decoded->extended_data, decoded->nb_samples);
        if (got <= 0) {
            return std::nullopt;
        }
        sound.frames.resize(static_cast<size_t>(got));
        const int32_t raw = ptsMsOf(decoded->best_effort_timestamp, format_->streams[audioStream_]->time_base);
        const int32_t pts = normalizePts(raw, lastSoundPtsMs_);
        sound.ptsMs = pts >= 0 ? pts : lastSoundPtsMs_;
        lastSoundPtsMs_ = sound.ptsMs + static_cast<int32_t>(got * 1000 / MusicBox::rate);
        return sound;
    }

    void close() {
        avcodec_free_context(&video_);
        avcodec_free_context(&audio_);
        sws_freeContext(scaler_);
        scaler_ = nullptr;
        swr_free(&resampler_);
        if (format_) {
            format_->pb = nullptr; /* the custom AVIO below is ours to free */
            avformat_close_input(&format_);
        }
        if (io_) {
            av_freep(&io_->buffer);
            avio_context_free(&io_);
        }
        if (file_) {
            std::fclose(file_);
            file_ = nullptr;
        }
    }

    std::FILE *file_ = nullptr;
    HlsSource source_;
    bool streaming_ = false;
    bool hasEpoch_ = false;
    int32_t epochMs_ = 0;
    AVIOContext *io_ = nullptr;
    AVFormatContext *format_ = nullptr;
    AVCodecContext *video_ = nullptr;
    AVCodecContext *audio_ = nullptr;
    SwsContext *scaler_ = nullptr;
    SwrContext *resampler_ = nullptr;
    int32_t videoStream_ = -1;
    int32_t audioStream_ = -1;
    bool ended_ = false;
    int32_t lastFramePtsMs_ = 0;
    int32_t lastSoundPtsMs_ = 0;
    std::deque<TvFrame> frames_;
    std::deque<TvAudio> sounds_;
};

} // namespace

bool hasTvEngine() {
    return true;
}

std::unique_ptr<TvDecoder> makeTvDecoder() {
    return std::make_unique<FfmpegDecoder>();
}

} // namespace ol::loader

#else /* no FFmpeg built in */

namespace ol::loader {

namespace {

class NoDecoder final : public TvDecoder {
  public:
    bool open(const std::string &, TvMediaInfo &, TvBox::PlayError &error) override {
        error = TvBox::PlayError::NoEngine;
        return false;
    }
    Next next(TvFrame &, TvAudio &) override {
        return Next::Ended;
    }
    bool seek(int32_t) override {
        return false;
    }
};

} // namespace

bool hasTvEngine() {
    return false;
}

std::unique_ptr<TvDecoder> makeTvDecoder() {
    return std::make_unique<NoDecoder>();
}

} // namespace ol::loader

#endif
