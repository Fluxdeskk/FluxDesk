#pragma once
// Reads Google's hand landmarker, a ZIP file with two TensorFlow Lite models,
// as the steps that net.h runs. Everything these models do is one of a few
// simple steps. A file with anything else is refused.
//
// The models are Apache-2.0. FluxDesk does not contain them. They come from
// https://storage.googleapis.com/mediapipe-models/hand_landmarker/hand_landmarker/float16/1/hand_landmarker.task
#include <cstdint>
#include <span>
#include <vector>

namespace hand {
struct Model {
    enum class Kind : std::uint8_t { Conv, Depthwise, Add, Prelu, Pool, Pad, Resize, Mean };
    enum class Act : std::uint8_t { None, Relu6, Sigmoid };
    struct Shape {int height=0,width=0,channels=0;};
    // Weights as they are in the file, as half or as full floats.
    struct Numbers {
        std::span<const std::uint8_t> data;
        bool half=true;
        size_t size() const {return data.size()/(half?2:4);}
        float at(size_t i) const;
    };
    struct Step {
        Kind kind{};
        Act act{};
        int kernel=1,stride=1,top=0,left=0;
        int a=0,b=0,out=0;   // The values it takes and makes. Value 0 is the picture.
        Numbers weights,bias;
    };
    std::vector<Shape> values;
    std::vector<Step> steps;
    std::vector<int> results;
    // Both throw std::runtime_error for a file they do not know. What they
    // return points into the file.
    static std::vector<std::span<const std::uint8_t>> parts(std::span<const std::uint8_t> archive); // The palm finder and the hand reader.
    static Model read(std::span<const std::uint8_t> file);
};
}
