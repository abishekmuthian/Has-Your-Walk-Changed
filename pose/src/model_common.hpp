// Pieces shared by the person detector and the pose tracker: the TFLite model wrapper, the
// crop of a picture region into a model's input tensor, and the region from two alignment
// points. Internal to the pose library.
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>

#include "pose/types.hpp"
#include "tensorflow/lite/delegates/xnnpack/xnnpack_delegate.h"
#include "tensorflow/lite/interpreter.h"
#include "tensorflow/lite/kernels/register.h"
#include "tensorflow/lite/model.h"

namespace pose {
namespace detail {

const float kPi = 3.14159265358979323846f;
const float kRoiScale = 1.25f;     // RectTransformationCalculator: scale_x, scale_y

using Clock = std::chrono::steady_clock;
inline double msSince(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }

inline float sigmoid(float v) { return 1.0f / (1.0f + std::exp(-v)); }

enum class Border { Zero, Replicate };

// ImageToTensorCalculator on its OpenCV path: the region is resampled into the tensor with
// cv::warpPerspective, INTER_LINEAR. For 8-bit pictures OpenCV rounds the source position to
// 1/32 pixel, interpolates with exact integer weights and rounds the result to 8 bits; only
// then is it scaled to the model's range. Tensor corner (0,0) maps to the region's corner.
inline void warpToTensor(const ImageView& im, const Roi& roi, int tw, int th, float lo, float hi, Border border, float* out) {
    const double c = std::cos(static_cast<double>(roi.rotation)), s = std::sin(static_cast<double>(roi.rotation));
    const float scale = (hi - lo) / 255.0f;
    const auto pixel = [&](long x, long y) -> const std::uint8_t* {
        static const std::uint8_t black[3] = {0, 0, 0};
        if (border == Border::Replicate) {
            x = std::clamp<long>(x, 0, im.width - 1);
            y = std::clamp<long>(y, 0, im.height - 1);
        } else if (x < 0 || y < 0 || x >= im.width || y >= im.height) {
            return black;
        }
        return im.rgb + static_cast<std::size_t>(y) * im.stride + static_cast<std::size_t>(x) * 3;
    };
    for (int j = 0; j < th; ++j) {
        const double dy = (static_cast<double>(j) / th - 0.5) * roi.height;
        for (int i = 0; i < tw; ++i) {
            const double dx = (static_cast<double>(i) / tw - 0.5) * roi.width;
            const long X = std::lrint((roi.cx + c * dx - s * dy) * 32.0);
            const long Y = std::lrint((roi.cy + s * dx + c * dy) * 32.0);
            const long x0 = X >> 5, y0 = Y >> 5;
            const int fx = static_cast<int>(X & 31), fy = static_cast<int>(Y & 31);
            const std::uint8_t* p00 = pixel(x0, y0);
            const std::uint8_t* p01 = pixel(x0 + 1, y0);
            const std::uint8_t* p10 = pixel(x0, y0 + 1);
            const std::uint8_t* p11 = pixel(x0 + 1, y0 + 1);
            const int w00 = (32 - fx) * (32 - fy), w01 = fx * (32 - fy), w10 = (32 - fx) * fy, w11 = fx * fy;
            for (int ch = 0; ch < 3; ++ch) {
                const int v = (p00[ch] * w00 + p01[ch] * w01 + p10[ch] * w10 + p11[ch] * w11 + 512) >> 10;
                *out++ = static_cast<float>(v) * scale + lo;
            }
        }
    }
}

// AlignmentPointsRectsCalculator, then RectTransformationCalculator (square, scale 1.25):
// the region is centred on the first point, its half side is the distance to the second,
// and it is turned so that the line from the first to the second point is upright.
// Used for the detector's keypoints and for the landmark model's two alignment landmarks.
inline Roi roiFromAlignmentPoints(float x0, float y0, float x1, float y1) {
    const float size = std::sqrt((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0)) * 2.0f;
    float rotation = kPi * 90.0f / 180.0f - std::atan2(-(y1 - y0), x1 - x0);
    rotation -= 2 * kPi * std::floor((rotation + kPi) / (2 * kPi));
    Roi roi;
    roi.cx = x0; roi.cy = y0;
    roi.width = roi.height = size * kRoiScale;
    roi.rotation = rotation;
    return roi;
}

struct Model {
    std::unique_ptr<tflite::FlatBufferModel> model;
    std::unique_ptr<tflite::Interpreter> interpreter;
    TfLiteDelegate* xnnpack = nullptr;

    void load(const std::string& path, int threads) {
        model = tflite::FlatBufferModel::BuildFromFile(path.c_str());
        if (!model) throw std::runtime_error("cannot read model " + path);
        tflite::ops::builtin::BuiltinOpResolverWithoutDefaultDelegates resolver;
        if (tflite::InterpreterBuilder(*model, resolver)(&interpreter) != kTfLiteOk || !interpreter)
            throw std::runtime_error("cannot build an interpreter for " + path);
        TfLiteXNNPackDelegateOptions options = TfLiteXNNPackDelegateOptionsDefault();
        options.num_threads = threads;
        xnnpack = TfLiteXNNPackDelegateCreate(&options);
        if (!xnnpack || interpreter->ModifyGraphWithDelegate(xnnpack) != kTfLiteOk)
            throw std::runtime_error("cannot apply the XNNPACK delegate to " + path);
        if (interpreter->AllocateTensors() != kTfLiteOk) throw std::runtime_error("cannot allocate tensors for " + path);
    }
    float* input(std::size_t elements, const std::string& what) {
        const TfLiteTensor* t = interpreter->input_tensor(0);
        if (!t || t->type != kTfLiteFloat32 || t->bytes != elements * sizeof(float))
            throw std::runtime_error("unexpected input tensor of the " + what + " model");
        return interpreter->typed_input_tensor<float>(0);
    }
    // The output tensor with this many elements; the models' output order is not relied on.
    const float* output(std::size_t elements) const {
        for (int index : interpreter->outputs()) {
            const TfLiteTensor* t = interpreter->tensor(index);
            if (t->type == kTfLiteFloat32 && t->bytes == elements * sizeof(float)) return t->data.f;
        }
        return nullptr;
    }
    ~Model() {
        interpreter.reset();  // before the delegate it uses
        if (xnnpack) TfLiteXNNPackDelegateDelete(xnnpack);
    }
};

}  // namespace detail
}  // namespace pose
