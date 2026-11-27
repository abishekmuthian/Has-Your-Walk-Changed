// A video file (Matroska, MP4, ...) decoded frame by frame to 8-bit RGB. Moved out of
// tests/pose_clip so that apps/analyse (gait-analyse) reads segments the same way, which keeps
// its landmarks identical to pose_clip's on the same file.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct AVFormatContext;
struct AVPacket;
struct AVFrame;

namespace video {

class Decoder;
class RgbConverter;

class FileReader {
public:
    // Throws std::runtime_error if the file cannot be opened or has no video this build decodes.
    explicit FileReader(const std::string& path);
    ~FileReader();
    FileReader(const FileReader&) = delete;
    FileReader& operator=(const FileReader&) = delete;

    // The next frame as width * height * 3 bytes of RGB; false at the end of the file (or on a
    // decoding error, which ends the file early). Throws std::runtime_error if the picture size
    // changes inside the file.
    bool next(std::vector<std::uint8_t>& rgb);

    int width() const { return width_; }
    int height() const { return height_; }
    double fps() const { return fps_; }  // the stream's average frame rate; 0 if unknown

private:
    AVFormatContext* format_ = nullptr;
    std::unique_ptr<Decoder> decoder_;
    std::unique_ptr<RgbConverter> converter_;
    AVPacket* packet_ = nullptr;
    AVFrame* frame_ = nullptr;
    int stream_ = -1;
    int width_ = 0, height_ = 0;
    double fps_ = 0;
    bool draining_ = false;
};

}  // namespace video
