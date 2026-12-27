// Adapted from Colour Demosaicing v0.2.6, Copyright 2015 Colour Developers.
// BSD-3-Clause; full notice in licenses/colour-demosaicing.txt.
// Menon 2007 (including refinement) and Malvar/He/Cutler 2004.
#include "classical_demosaic.hpp"
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

namespace rawdev {
namespace {
template <class F> void pixels(int w, int h, F fn) {
    cv::parallel_for_(cv::Range(0, h), [&](const cv::Range &r) {
        for (int y = r.start; y < r.end; ++y)
            for (int x = 0; x < w; ++x)
                fn(y, x);
    });
}
int mirror(int p, int length) {
    return cv::borderInterpolate(p, length, cv::BORDER_REFLECT_101);
}
float at(const cv::Mat &m, int y, int x) {
    return m.at<float>(mirror(y, m.rows), mirror(x, m.cols));
}
float neighbors(const cv::Mat &m, int y, int x, bool horizontal) {
    return .5f * (at(m, y - !horizontal, x - horizontal) + at(m, y + !horizontal, x + horizontal));
}
float average(const cv::Mat &m, int y, int x, bool horizontal) {
    return (2 * neighbors(m, y, x, horizontal) + m.at<float>(y, x)) / 3;
}
cv::Mat convolution(const cv::Mat &m, const cv::Mat &kernel, int border) {
    cv::Mat flipped, out;
    cv::flip(kernel, flipped, -1); // OpenCV filter2D is correlation; SciPy reference is convolution.
    cv::filter2D(m, out, -1, flipped, {-1, -1}, 0, border);
    return out;
}
void mhc(const RawFrame &frame, const cv::Mat &m, std::array<cv::Mat, 3> &rgb) {
    const cv::Mat green = (cv::Mat_<float>(5, 5) << 0, 0, -1, 0, 0, 0, 0, 2, 0, 0, -1, 2, 4, 2, -1, 0, 0, 2,
                           0, 0, 0, 0, -1, 0, 0) /
                          8;
    const cv::Mat horizontal = (cv::Mat_<float>(5, 5) << 0, 0, .5, 0, 0, 0, -1, 0, -1, 0, -1, 4, 5, 4, -1, 0,
                                -1, 0, -1, 0, 0, 0, .5, 0, 0) /
                               8;
    const cv::Mat diagonal = (cv::Mat_<float>(5, 5) << 0, 0, -1.5, 0, 0, 0, 2, 0, 2, 0, -1.5, 0, 6, 0, -1.5,
                              0, 2, 0, 2, 0, 0, 0, -1.5, 0, 0) /
                             8;
    auto g = convolution(m, green, cv::BORDER_REFLECT);
    auto h = convolution(m, horizontal, cv::BORDER_REFLECT);
    auto v = convolution(m, horizontal.t(), cv::BORDER_REFLECT);
    auto d = convolution(m, diagonal, cv::BORDER_REFLECT);
    pixels(m.cols, m.rows, [&](int y, int x) {
        const auto c = frame.cfa[y & 1][x & 1];
        for (int k = 0; k < 3; ++k) {
            float value = m.at<float>(y, x);
            if (k != int(c))
                value = k == 1                                         ? g.at<float>(y, x)
                        : c != 1                                       ? d.at<float>(y, x)
                        : frame.cfa[y & 1][(x + 1) & 1] == unsigned(k) ? h.at<float>(y, x)
                                                                       : v.at<float>(y, x);
            rgb[k].at<float>(y, x) = value;
        }
    });
}
void menon(const RawFrame &frame, const cv::Mat &m, std::array<cv::Mat, 3> &rgb) {
    const int w = m.cols, h = m.rows;
    auto &r = rgb[0], &g = rgb[1], &b = rgb[2];
    cv::Mat gh(h, w, CV_32F), gv(h, w, CV_32F), ch(h, w, CV_32F), cv(h, w, CV_32F);
    pixels(w, h, [&](int y, int x) {
        const auto c = frame.cfa[y & 1][x & 1];
        const float p = m.at<float>(y, x);
        r.at<float>(y, x) = c == 0 ? p : 0;
        b.at<float>(y, x) = c == 2 ? p : 0;
        gh.at<float>(y, x) =
            c == 1 ? p : neighbors(m, y, x, true) + .5f * p - .25f * (at(m, y, x - 2) + at(m, y, x + 2));
        gv.at<float>(y, x) =
            c == 1 ? p : neighbors(m, y, x, false) + .5f * p - .25f * (at(m, y - 2, x) + at(m, y + 2, x));
        ch.at<float>(y, x) = c == 1 ? 0 : p - gh.at<float>(y, x);
        cv.at<float>(y, x) = c == 1 ? 0 : p - gv.at<float>(y, x);
    });
    cv::Mat dh(h, w, CV_32F), dv(h, w, CV_32F);
    pixels(w, h, [&](int y, int x) {
        dh.at<float>(y, x) = std::abs(ch.at<float>(y, x) - at(ch, y, x + 2));
        dv.at<float>(y, x) = std::abs(cv.at<float>(y, x) - at(cv, y + 2, x));
    });
    ch.release();
    cv.release();
    const cv::Mat kernel =
        (cv::Mat_<float>(5, 5) << 0, 0, 1, 0, 1, 0, 0, 0, 1, 0, 0, 0, 3, 0, 3, 0, 0, 0, 1, 0, 0, 0, 1, 0, 1);
    dh = convolution(dh, kernel, cv::BORDER_CONSTANT);
    dv = convolution(dv, kernel.t(), cv::BORDER_CONSTANT);
    cv::Mat direction(h, w, CV_8U);
    pixels(w, h, [&](int y, int x) {
        const bool horizontal = dv.at<float>(y, x) >= dh.at<float>(y, x);
        direction.at<unsigned char>(y, x) = horizontal;
        g.at<float>(y, x) = horizontal ? gh.at<float>(y, x) : gv.at<float>(y, x);
    });
    gh.release();
    gv.release();
    dh.release();
    dv.release();
    // Missing R/B at green sites only read measured same-color neighbors.
    pixels(w, h, [&](int y, int x) {
        if (frame.cfa[y & 1][x & 1] != 1)
            return;
        const bool red_horizontal = frame.cfa[y & 1][(x + 1) & 1] == 0;
        r.at<float>(y, x) =
            g.at<float>(y, x) + neighbors(r, y, x, red_horizontal) - neighbors(g, y, x, red_horizontal);
        b.at<float>(y, x) =
            g.at<float>(y, x) + neighbors(b, y, x, !red_horizontal) - neighbors(g, y, x, !red_horizontal);
    });
    pixels(w, h, [&](int y, int x) {
        const auto c = frame.cfa[y & 1][x & 1];
        const bool horizontal = direction.at<unsigned char>(y, x) != 0;
        if (c == 2)
            r.at<float>(y, x) =
                b.at<float>(y, x) + neighbors(r, y, x, horizontal) - neighbors(b, y, x, horizontal);
        if (c == 0)
            b.at<float>(y, x) =
                r.at<float>(y, x) + neighbors(b, y, x, horizontal) - neighbors(r, y, x, horizontal);
    });
    // Posterior refinement: each stage reads a frozen color-difference plane.
    cv::Mat rg = r - g, bg = b - g;
    pixels(w, h, [&](int y, int x) {
        const auto c = frame.cfa[y & 1][x & 1];
        const bool horizontal = direction.at<unsigned char>(y, x) != 0;
        if (c == 0)
            g.at<float>(y, x) = r.at<float>(y, x) - average(rg, y, x, horizontal);
        if (c == 2)
            g.at<float>(y, x) = b.at<float>(y, x) - average(bg, y, x, horizontal);
    });
    rg = r - g;
    bg = b - g;
    pixels(w, h, [&](int y, int x) {
        if (frame.cfa[y & 1][x & 1] != 1)
            return;
        const bool red_horizontal = frame.cfa[y & 1][(x + 1) & 1] == 0;
        r.at<float>(y, x) = g.at<float>(y, x) + neighbors(rg, y, x, red_horizontal);
        b.at<float>(y, x) = g.at<float>(y, x) + neighbors(bg, y, x, !red_horizontal);
    });
    rg.release();
    bg.release();
    cv::Mat rb = r - b;
    pixels(w, h, [&](int y, int x) {
        const auto c = frame.cfa[y & 1][x & 1];
        const bool horizontal = direction.at<unsigned char>(y, x) != 0;
        if (c == 2)
            r.at<float>(y, x) = b.at<float>(y, x) + average(rb, y, x, horizontal);
        if (c == 0)
            b.at<float>(y, x) = r.at<float>(y, x) - average(rb, y, x, horizontal);
    });
}
}
void classical_demosaic(const RawFrame &frame, std::string_view algorithm,
                        std::array<std::vector<float>, 3> &planes) {
    cv::Mat mosaic(frame.height, frame.width, CV_32F, const_cast<float *>(frame.mosaic.data()));
    std::array<cv::Mat, 3> rgb;
    for (int c = 0; c < 3; ++c)
        rgb[c] = cv::Mat(frame.height, frame.width, CV_32F, planes[c].data());
    if (algorithm == "ddfapd")
        menon(frame, mosaic, rgb);
    else if (algorithm == "mhc")
        mhc(frame, mosaic, rgb);
    else
        throw std::invalid_argument("Unknown classical demosaicer");
}
}
