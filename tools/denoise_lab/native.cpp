// Native adapters for the offline denoise laboratory; no editor preferences or sidecars.
#include "rawdev/auto_estimate.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>

namespace fs = std::filesystem;
using namespace rawdev;
using json = nlohmann::json;
static_assert(std::endian::native == std::endian::little && sizeof(float) == 4 && sizeof(Rgb) == 12);

namespace {
template<class T> void transfer(const fs::path &p, std::vector<T> &v, bool write) {
    const auto bytes = static_cast<std::streamsize>(v.size() * sizeof(T));
    if (write) {
        std::ofstream out(p, std::ios::binary);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.write(reinterpret_cast<const char *>(v.data()), bytes);
    } else {
        if (fs::file_size(p) != static_cast<std::uintmax_t>(bytes))
            throw std::runtime_error("Incorrect laboratory buffer length: " + p.string());
        std::ifstream in(p, std::ios::binary);
        in.exceptions(std::ios::badbit | std::ios::failbit);
        in.read(reinterpret_cast<char *>(v.data()), bytes);
    }
}
void extract(const fs::path &path, int width, double cx, double cy, const fs::path &dir) {
    if (width < 128 || width > 4096 || width % 2 || !std::isfinite(cx) || !std::isfinite(cy))
        throw std::invalid_argument("Expected an even crop size from 128 to 4096 and a finite display center");
    const auto f = decode(path, true);
    const auto flip = f.metadata.at("orientation_libraw").get<int>();
    const auto size = oriented_size(f.width, f.height, flip);
    if (cx < 0 || cy < 0 || cx >= size.width || cy >= size.height || width > std::min(f.width,f.height))
        throw std::invalid_argument("Crop outside the sensor");
    const auto center = display_to_sensor({cx,cy}, f.width, f.height, flip);
    const int x0 = std::clamp(int(center.x)-width/2,0,f.width-width) & ~1;
    const int y0 = std::clamp(int(center.y)-width/2,0,f.height-width) & ~1;
    const auto whites = prepared_phase_whites(f);
    std::vector<float> tile(size_t(width)*width);
    for (int y=0; y<width; ++y)
        for (int x=0; x<width; ++x)
            tile[size_t(y)*width+x] = f.mosaic[size_t(y+y0)*f.width+x+x0] / whites[2*(y&1)+(x&1)];
    transfer(dir/"sensor.f32",tile,true);
    // Also reconstruct the editor's original prepared samples. This checks whether
    // normalizing and restoring a mosaic introduces a material difference in RGB.
    RawFrame direct;
    direct.width = direct.height = width;
    direct.sensor_clip = f.sensor_clip;
    direct.camera_to_srgb = f.camera_to_srgb;
    direct.reconstruction_scale = f.reconstruction_scale;
    direct.metadata["sensor_white_by_phase"] = whites;
    for (int k=0; k<4; ++k) direct.cfa[k/2][k%2] = f.cfa[k/2][k%2];
    direct.mosaic.resize(tile.size());
    float maxCodeError = 0;
    for (int y=0; y<width; ++y)
        for (int x=0; x<width; ++x) {
            const size_t i = size_t(y)*width+x;
            const float original = f.mosaic[size_t(y+y0)*f.width+x+x0];
            direct.mosaic[i] = std::max(0.f, original);
            maxCodeError = std::max(maxCodeError, std::abs(original-tile[i]*whites[2*(y&1)+(x&1)]));
        }
    auto nativeRGB = reconstruct(direct, "rcd");
    transfer(dir/"direct-rcd.f32",nativeRGB.pixels,true);
    EstimateOptions options;
    options.reconstruction = options.allow_dual = options.bayer_cleanup = options.denoise = false;
    options.exposure = options.white_balance = false;
    const auto measured = estimate_raw(f, {}, options);
    const json info{{"side",width},{"sensor_origin",{x0,y0}},{"orientation",flip},{"cfa",f.cfa},
        {"phase_whites",whites},{"camera_to_srgb",f.camera_to_srgb},{"reconstruction_scale",f.reconstruction_scale},
        {"camera",f.metadata.at("camera_model")},{"iso",f.metadata.at("iso")},
        {"max_roundtrip_error_prepared_units",maxCodeError},
        {"flat_patch_noise_audit",{{"source",measured.noise_source},{"measured_sigma_at_4pct",measured.measured_sigma},
                                   {"measured_to_rgb_profile_sigma_ratio",measured.profile_ratio}}},
        {"units","signed black-subtracted sensor signal / sensor white, pre-WB"}};
    std::ofstream out(dir/"frame.json");
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out << info.dump(2);
}
void process(const std::string &stage, const fs::path &metadata, const fs::path &input,
             const fs::path &output, const std::string &method) {
    const auto j = json::parse(std::ifstream(metadata));
    const int side = j.at("side");
    if (side < 64 || side > 4096 || side % 2) throw std::invalid_argument("Invalid crop size");
    if (stage == "rgb") {
        Image im(side,side);
        transfer(input, im.pixels, false);
        validate_finite(im);
        NoiseReduction n = NoiseReduction::high_quality(method=="patch-clean");
        if (method=="custom") {
            n = j.at("noise_settings").get<NoiseReduction>();
            validate_adjustments({}, {}, n, {}, {}, {}, {}, {});
        } else if (method=="wavelet") n.method = NoiseMethod::Wavelet;
        else if (method=="bilateral") n.method = NoiseMethod::Bilateral;
        else if (method!="patch" && method!="patch-clean") throw std::invalid_argument("Unknown RGB method");
        auto out = apply_details(im,n,{});
        validate_finite(out);
        transfer(output,out.pixels,true);
        return;
    }
    RawFrame f;
    f.width=f.height=side;
    f.mosaic.resize(size_t(side)*side);
    transfer(input,f.mosaic,false);
    f.camera_to_srgb = j.at("camera_to_srgb").get<Matrix3>();
    f.reconstruction_scale = j.at("reconstruction_scale");
    f.metadata["sensor_white_by_phase"] = j.at("phase_whites");
    for (int p=0; p<4; ++p)
        f.cfa[p/2][p%2] = j.at("cfa").at(p/2).at(p%2).get<unsigned>();
    const auto whites = prepared_phase_whites(f);
    for (int p=0; p<4; ++p)
        f.sensor_clip[f.cfa[p/2][p%2]] = whites[p];
    for (int y=0; y<side; ++y)
        for (int x=0; x<side; ++x) {
            auto &v=f.mosaic[size_t(y)*side+x];
            if (!std::isfinite(v)) throw std::invalid_argument("Nonfinite sensor input");
            // RAW algorithms see signed samples. At the common demosaic boundary use
            // the normal single-photo black floor for every method, including Off.
            v=std::max(0.f,v)*whites[2*(y&1)+(x&1)];
        }
    RawDetail d = j.value("raw_detail", RawDetail{});
    if (method=="cleanup") d.mosaic_strength=.35f;
    else if (method!="off" && !algorithm_valid(method)) throw std::invalid_argument("Unknown native CFA method");
    auto out=reconstruct(f, algorithm_valid(method) ? method : "rcd",
                         j.value("inpaint",false) ? HighlightMode::Inpaint : HighlightMode::None, d);
    validate_finite(out);
    transfer(output,out.pixels,true);
}
}
#ifdef _WIN32
int wmain(int argc, wchar_t **argv) {
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) {
        const auto arg = fs::path(argv[i]).u8string();
        args.emplace_back(arg.begin(),arg.end());
    }
#else
int main(int argc, char **argv) {
    std::vector<std::string> args(argv,argv+argc);
#endif
    try {
        if (argc==7 && args[1]=="extract")
            extract(fs::u8path(args[2]),std::stoi(args[3]),std::stod(args[4]),std::stod(args[5]),fs::u8path(args[6]));
        else if (argc==6 && (args[1]=="rgb" || args[1]=="raw"))
            process(args[1],fs::u8path(args[2]),fs::u8path(args[3]),fs::u8path(args[4]),args[5]);
        else throw std::invalid_argument("extract RAW SIDE CENTER_X CENTER_Y DIRECTORY | raw/rgb FRAME.json INPUT.f32 OUTPUT.f32 METHOD");
        return 0;
    } catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
