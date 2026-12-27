#pragma once
#include "rawdev/raw.hpp"
namespace rawdev {
// Prepared, unclipped camera RGB planes. Caller applies the common border/color pipeline.
void classical_demosaic(const RawFrame &frame, std::string_view algorithm,
                        std::array<std::vector<float>, 3> &planes);
}
