// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/image.hpp"
#include <ImfChannelList.h>
#include <ImfChromaticities.h>
#include <ImfFrameBuffer.h>
#include <ImfHeader.h>
#include <ImfInputFile.h>
#include <ImfOutputFile.h>
#include <ImfStandardAttributes.h>
#include <ImfStringAttribute.h>
#include <stdexcept>

namespace rawdev {
namespace {
std::string filename(const std::filesystem::path& path) {
    auto value = path.u8string(); return {value.begin(), value.end()};
}
Imf::FrameBuffer framebuffer(Image& image) {
    static_assert(sizeof(Rgb) == 3 * sizeof(float));
    Imf::FrameBuffer fb;
    for (int c = 0; c < 3; ++c) {
        const char* name = c == 0 ? "R" : c == 1 ? "G" : "B";
        fb.insert(name, Imf::Slice(Imf::FLOAT,
            reinterpret_cast<char*>(image.pixels.data()) + c * sizeof(float),
            sizeof(Rgb), sizeof(Rgb) * image.width));
    }
    return fb;
}
Imf::Chromaticities working_chromaticities() {
    return {{0.708f, 0.292f}, {0.170f, 0.797f}, {0.131f, 0.046f}, {0.3127f, 0.3290f}};
}
}
void write_exr(const std::filesystem::path& path, const Image& image, const nlohmann::json& provenance) {
    statistics(image); // Do not serialize non-finite processing results.
    Imf::Header header(image.width, image.height);
    for (const char* name : {"R", "G", "B"}) header.channels().insert(name, Imf::Channel(Imf::FLOAT));
    header.compression() = Imf::ZIP_COMPRESSION;
    Imf::addChromaticities(header, working_chromaticities());
    header.insert("rawdev:workingSpace", Imf::StringAttribute("Linear Rec.2020 / D65"));
    header.insert("rawdev:transferFunction", Imf::StringAttribute("linear"));
    header.insert("rawdev:provenance", Imf::StringAttribute(provenance.dump()));
    Imf::OutputFile file(filename(path).c_str(), header);
    // OpenEXR's frame-buffer API takes mutable addresses but writing only reads them.
    file.setFrameBuffer(framebuffer(const_cast<Image&>(image)));
    file.writePixels(image.height);
}
Image read_exr(const std::filesystem::path& path) {
    Imf::InputFile file(filename(path).c_str());
    const auto& header = file.header();
    const auto dw = header.dataWindow();
    if (dw.min.x != 0 || dw.min.y != 0) throw std::runtime_error("Only origin-zero EXR data windows are supported");
    if (dw.max.x < 0 || dw.max.x >= 30000 || dw.max.y < 0 || dw.max.y >= 30000)
        throw std::runtime_error("Unsupported EXR dimensions");
    const auto* transfer = header.findTypedAttribute<Imf::StringAttribute>("rawdev:transferFunction");
    if (!Imf::hasChromaticities(header) || Imf::chromaticities(header) != working_chromaticities() ||
        !transfer || transfer->value() != "linear")
        throw std::runtime_error("EXR is not explicitly tagged linear Rec.2020 / D65");
    for (const char* name : {"R", "G", "B"}) {
        const auto* channel = header.channels().findChannel(name);
        if (!channel || channel->type != Imf::FLOAT || channel->xSampling != 1 || channel->ySampling != 1)
            throw std::runtime_error("EXR must contain full-resolution 32-bit float RGB");
    }
    Image image(dw.max.x + 1, dw.max.y + 1);
    file.setFrameBuffer(framebuffer(image));
    file.readPixels(0, image.height - 1);
    statistics(image);
    return image;
}
}
