#include "ol_loader/song.hpp"

/*
 * M4A songs (AAC or Apple Lossless in an MP4 box) for the radio, through the same FFmpeg the
 * television movie player links. Without those libraries built in there is no decoder and an
 * .m4a answers as a song that cannot be played, honestly, like a movie answers e=1.
 */

#if defined(OL_TV_FFMPEG)

#include <algorithm>
#include <deque>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
}

namespace ol::loader {

namespace {

class M4aDecoder final : public SongDecoder {
  public:
    static std::unique_ptr<SongDecoder> open(const std::string &path) {
        auto decoder = std::unique_ptr<M4aDecoder>(new M4aDecoder());
        return decoder->openFile(path) ? std::move(decoder) : nullptr;
    }

    ~M4aDecoder() override {
        swr_free(&resampler_);
        avcodec_free_context(&codec_);
        if (format_) {
            avformat_close_input(&format_);
        }
    }

    size_t read(std::span<Sample> out) override {
        size_t count = 0;
        while (count < out.size()) {
            if (ready_.empty() && !fill()) {
                break;
            }
            const size_t take = std::min(out.size() - count, ready_.size());
            for (size_t i = 0; i < take; i++) {
                out[count++] = ready_.front();
                ready_.pop_front();
            }
        }
        return count;
    }

    [[nodiscard]] uint32_t rate() const override { return rate_; }
    [[nodiscard]] uint64_t size() const override { return size_; }

  private:
    bool openFile(const std::string &path) {
        if (avformat_open_input(&format_, path.c_str(), nullptr, nullptr) < 0 ||
            avformat_find_stream_info(format_, nullptr) < 0) {
            return false;
        }
        for (uint32_t at = 0; at < format_->nb_streams && stream_ < 0; at++) {
            AVStream *stream = format_->streams[at];
            if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO &&
                avcodec_find_decoder(stream->codecpar->codec_id) != nullptr) {
                stream_ = static_cast<int32_t>(at);
            }
        }
        if (stream_ < 0) {
            return false;
        }
        AVStream *stream = format_->streams[stream_];
        const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
        codec_ = codec ? avcodec_alloc_context3(codec) : nullptr;
        if (!codec_ || avcodec_parameters_to_context(codec_, stream->codecpar) < 0 ||
            avcodec_open2(codec_, codec, nullptr) < 0 || codec_->sample_rate <= 0) {
            return false;
        }
        rate_ = static_cast<uint32_t>(codec_->sample_rate);
        if (format_->duration > 0) {
            size_ = static_cast<uint64_t>(format_->duration) * rate_ / AV_TIME_BASE;
        } else if (stream->duration > 0) {
            size_ = static_cast<uint64_t>(av_rescale_q(stream->duration, stream->time_base, AVRational{1, static_cast<int>(rate_)}));
        }
        return true;
    }

    /* Decodes packets until some samples are ready. False at the end of the song. */
    bool fill() {
        while (ready_.empty() && !ended_) {
            AVPacket *packet = av_packet_alloc();
            AVFrame *decoded = av_frame_alloc();
            if (!packet || !decoded || av_read_frame(format_, packet) < 0) {
                ended_ = true;
                decode(nullptr, decoded);
            } else if (packet->stream_index == stream_) {
                decode(packet, decoded);
            }
            av_packet_free(&packet);
            av_frame_free(&decoded);
        }
        return !ready_.empty();
    }

    void decode(AVPacket *packet, AVFrame *decoded) {
        if (avcodec_send_packet(codec_, packet) < 0 && packet != nullptr) {
            return;
        }
        while (avcodec_receive_frame(codec_, decoded) >= 0) {
            resample(decoded);
            av_frame_unref(decoded);
        }
    }

    /* To stereo float at the file's own rate; Song turns it into the game's rate. */
    void resample(AVFrame *decoded) {
        if (decoded->sample_rate <= 0 || decoded->ch_layout.nb_channels <= 0) {
            return;
        }
        if (!resampler_) {
            AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
            AVChannelLayout given = decoded->ch_layout;
            const bool defaulted = given.order == AV_CHANNEL_ORDER_UNSPEC;
            if (defaulted) {
                av_channel_layout_default(&given, given.nb_channels);
            }
            const int made = swr_alloc_set_opts2(&resampler_, &stereo, AV_SAMPLE_FMT_FLT, decoded->sample_rate,
                                                 &given, static_cast<AVSampleFormat>(decoded->format),
                                                 decoded->sample_rate, 0, nullptr);
            if (defaulted) {
                av_channel_layout_uninit(&given);
            }
            if (made < 0 || swr_init(resampler_) < 0) {
                return;
            }
        }
        const int most = static_cast<int>(av_rescale_rnd(swr_get_delay(resampler_, decoded->sample_rate) +
                                                             decoded->nb_samples,
                                                         decoded->sample_rate, decoded->sample_rate, AV_ROUND_UP));
        std::vector<float> samples(static_cast<size_t>(std::max(most, 0)) * 2);
        auto *out = reinterpret_cast<uint8_t *>(samples.data());
        const int got = swr_convert(resampler_, &out, most, decoded->extended_data, decoded->nb_samples);
        for (int i = 0; i < got; i++) {
            ready_.push_back({.left = samples[static_cast<size_t>(i) * 2],
                              .right = samples[static_cast<size_t>(i) * 2 + 1]});
        }
    }

    AVFormatContext *format_ = nullptr;
    AVCodecContext *codec_ = nullptr;
    SwrContext *resampler_ = nullptr;
    std::deque<Sample> ready_;
    int32_t stream_ = -1;
    uint32_t rate_ = 0;
    uint64_t size_ = 0;
    bool ended_ = false;
};

} // namespace

std::unique_ptr<SongDecoder> openM4a(const std::string &path) {
    return M4aDecoder::open(path);
}

} // namespace ol::loader

#else

namespace ol::loader {

std::unique_ptr<SongDecoder> openM4a(const std::string & /*path*/) {
    return nullptr; /* no FFmpeg built in; see base/third_party/ffmpeg/README.md */
}

} // namespace ol::loader

#endif
