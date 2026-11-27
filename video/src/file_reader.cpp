#include "video/file_reader.hpp"

#include <stdexcept>

extern "C" {
#include <libavformat/avformat.h>
}

#include "video/decoder.hpp"
#include "video/ffmpeg_util.hpp"

namespace video {

FileReader::FileReader(const std::string& path) {
    int err = avformat_open_input(&format_, path.c_str(), nullptr, nullptr);
    if (err < 0) throw std::runtime_error("cannot open " + path + ": " + errorText(err));
    try {
        if ((err = avformat_find_stream_info(format_, nullptr)) < 0) throw std::runtime_error("cannot read stream information: " + errorText(err));
        const AVCodec* codec = nullptr;
        stream_ = av_find_best_stream(format_, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
        if (stream_ < 0 || !codec) throw std::runtime_error("no video stream this build can decode");
        for (unsigned i = 0; i < format_->nb_streams; i++)
            if (static_cast<int>(i) != stream_) format_->streams[i]->discard = AVDISCARD_ALL;
        decoder_.reset(new Decoder(format_->streams[stream_]->codecpar, 1));
        converter_.reset(new RgbConverter());
        width_ = decoder_->width();
        height_ = decoder_->height();
        fps_ = av_q2d(format_->streams[stream_]->avg_frame_rate);
        packet_ = av_packet_alloc();
        frame_ = av_frame_alloc();
        if (!packet_ || !frame_) throw std::runtime_error("out of memory");
    } catch (...) {
        av_frame_free(&frame_);
        av_packet_free(&packet_);
        decoder_.reset();
        avformat_close_input(&format_);
        throw;
    }
}

FileReader::~FileReader() {
    av_frame_free(&frame_);
    av_packet_free(&packet_);
    decoder_.reset();
    avformat_close_input(&format_);
}

bool FileReader::next(std::vector<std::uint8_t>& rgb) {
    for (;;) {
        int err = decoder_->receive(frame_);
        if (err >= 0) break;
        if (err != AVERROR(EAGAIN)) return false;  // end of stream, or an error
        if (draining_) return false;
        err = av_read_frame(format_, packet_);
        if (err < 0) {
            draining_ = true;
            decoder_->send(nullptr);  // get the frames still inside the decoder
            continue;
        }
        if (packet_->stream_index == stream_) decoder_->send(packet_);
        av_packet_unref(packet_);
    }
    if (frame_->width != width_ || frame_->height != height_) throw std::runtime_error("the picture size changes inside the clip");
    converter_->convert(frame_, rgb);
    av_frame_unref(frame_);
    return true;
}

}  // namespace video
