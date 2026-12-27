#include "rawdev/raw.hpp"
#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class F> void rejects(F function, const char* message) {
    try { function(); } catch (const std::exception&) { return; }
    throw std::runtime_error(message);
}
void run() {
    for (auto color : {rawdev::Rgb{1,1,1}, rawdev::Rgb{-0.2f,0.5f,4}, rawdev::Rgb{1,0,0}}) {
        auto roundtrip = rawdev::rec2020_to_srgb(rawdev::srgb_to_rec2020(color));
        for (int c = 0; c < 3; ++c) require(std::abs(color[c]-roundtrip[c]) < 2e-6f, "Color transform roundtrip");
    }
    rawdev::Image a(4,1), b(4,1);
    for (auto& p : a.pixels) p = {-0.25f,0.125f,2.0f};
    for (auto& p : b.pixels) p = {4,0.5f,-0.5f};
    std::vector<float> mask{0,0.25f,1,0};
    auto zero = rawdev::blend(a,b,mask,0), full = rawdev::blend(a,b,mask,1);
    require(zero.pixels == a.pixels, "Zero blend must be bit-identical to base");
    require(full.pixels[2] == b.pixels[2], "Full mask must equal alternative");
    require(full.pixels[0] == a.pixels[0] && full.pixels[3] == a.pixels[3], "Outside mask must be unchanged");
    require(full.pixels[1][0] == 0.8125f, "Fractional blend incorrect");
    rawdev::apply_exposure(a,1);
    require(a.pixels[0][2] == 4 && a.pixels[0][0] == -0.5f, "Exposure clipped linear data");
    rejects([&]{ rawdev::apply_exposure(a,std::numeric_limits<float>::quiet_NaN()); }, "NaN exposure accepted");
    mask[1] = -1;
    rejects([&]{ rawdev::blend(a,b,mask,1); }, "Invalid mask accepted");
    rejects([]{ rawdev::Image invalid(-1,10); }, "Invalid dimensions accepted");
    rejects([]{ rawdev::Image invalid(30000,30000); }, "Oversized buffer accepted");
    const auto path = std::filesystem::current_path() / "float-roundtrip-test.exr";
    rawdev::write_exr(path,a,{{"test",true}});
    auto reopened = rawdev::read_exr(path);
    require(reopened.pixels == a.pixels, "FLOAT EXR roundtrip changed signed/HDR values");
    std::filesystem::remove(path);

    // Both green phases see identical unbalanced samples but different WB gains.
    rawdev::RawFrame calibration;
    calibration.width = calibration.height = 96;
    calibration.cfa[0][0] = 0; calibration.cfa[0][1] = calibration.cfa[1][0] = 1; calibration.cfa[1][1] = 2;
    calibration.sensor_clip = {2000, 1000, 1700};
    require(rawdev::prepared_phase_whites(calibration) == std::array<float, 4>{2000,1000,1000,1700},
            "Missing phase metadata must use channel white levels");
    calibration.metadata["sensor_white_by_phase"] = {2000, 1000, 1900, 1700};
    const auto white = rawdev::prepared_phase_whites(calibration);
    calibration.mosaic.resize(96 * 96);
    for (int y=0; y<96; ++y) for (int x=0; x<96; ++x) {
        const float value = .48f + .012f * (((x/2 + y/2) % 2) ? 1.f : -1.f);
        calibration.mosaic[y*96+x] = white[2*(y%2)+x%2] * value;
    }
    const auto variance = rawdev::estimate_cfa_variance(calibration);
    require(variance[0][1] > 0 && std::abs(variance[1][0]/white[2] - variance[0][1]/white[1]) < 1e-8f,
            "Bayer noise calibration depends on white-balance gain");

    // Bright lamps can exhaust all four phases at unequal white-balanced values.
    auto light=calibration;
    light.reconstruction_scale=2;
    light.sensor_clip={65535,32767.5f,60000};
    light.metadata.erase("sensor_white_by_phase");
    light.camera_to_srgb={{{1,0,0},{0,1,0},{0,0,1}}};
    for(int y=0;y<96;++y) for(int x=0;x<96;++x) {
        const int c=light.cfa[y&1][x&1];
        light.mosaic[y*96+x]= (x>24 && x<72 && y>24 && y<72) ? light.sensor_clip[c] : 3500.f;
    }
    for(auto alg:{"rcd","amaze","lmmse"}) {
        const auto before=rawdev::reconstruct(light,alg,rawdev::HighlightMode::None);
        const auto white=rawdev::reconstruct(light,alg,rawdev::HighlightMode::WhiteCeiling);
        const auto rgb=white.pixels[48*96+48];
        require(rgb[0]==2 && rgb[1]==2 && rgb[2]==2,"White ceiling did not preserve a neutral HDR core");
        require(white.pixels[12*96+12]==before.pixels[12*96+12],"Unclipped background changed");
        const auto paint=rawdev::reconstruct(light,alg,rawdev::HighlightMode::Inpaint);
        const auto tint=paint.pixels[48*96+48];
        require(tint[1]>.85f*tint[0] && tint[1]>.85f*tint[2],"Inpaint left a magenta core");
    }
    // Exercise all four Bayer phases and the actual upstream routines. A neutral
    // flat field must stay neutral, including image borders, in every algorithm.
    for (unsigned phase = 0; phase < 4; ++phase) {
        rawdev::RawFrame frame;
        frame.width = 128; frame.height = 96;
        frame.reconstruction_scale = 2;
        frame.camera_to_srgb = {{{1,0,0},{0,1,0},{0,0,1}}};
        constexpr unsigned rggb[2][2] = {{0,1},{1,2}};
        for (int y=0; y<2; ++y) for (int x=0; x<2; ++x)
            frame.cfa[y][x] = rggb[(y+(phase/2))%2][(x+(phase%2))%2];
        for (float expected : {0.0f, 0.5f, 2.0f}) {
          frame.mosaic.assign(128*96, expected * 65535.0f / frame.reconstruction_scale);
          for (auto algorithm : {"amaze","rcd","lmmse"}) {
            auto image = rawdev::reconstruct(frame, algorithm);
            for (std::size_t i=0; i<image.pixels.size(); ++i) for (float c : image.pixels[i])
                if (!std::isfinite(c) || std::abs(c-expected) >= 3e-4f)
                    throw std::runtime_error(std::string("Demosaic flat-field mismatch: ")+algorithm+
                        " phase="+std::to_string(phase)+" x="+std::to_string(i%frame.width)+
                        " y="+std::to_string(i/frame.width)+" value="+std::to_string(c));
            if (expected < 1) {
                auto inpaint = rawdev::reconstruct(frame, algorithm, rawdev::HighlightMode::Inpaint);
                require(inpaint.pixels == image.pixels, "Unclipped flat field changed under highlight inpainting");
            }
          }
        }
    }
}
}
int main() {
    try { run(); std::cout << "All numerical, mask, demosaic and EXR checks passed\n"; return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
