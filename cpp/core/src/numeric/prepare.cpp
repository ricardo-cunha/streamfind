#include "streamfind/numeric_series.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace streamfind::numeric {

PreparedPair prepare_pair(const Vector &x, const Vector &y, std::size_t minimum, const std::string &duplicates) {
    if (x.size() != y.size() || minimum < 2 || (duplicates != "first" && duplicates != "fail"))
        throw std::invalid_argument("Invalid paired array lengths, minimum or duplicate policy");
    std::vector<std::size_t> indices;
    for (std::size_t i = 0; i < x.size(); ++i)
        if (std::isfinite(x[i]) && std::isfinite(y[i])) indices.push_back(i);
    std::stable_sort(indices.begin(), indices.end(), [&](auto a, auto b) { return x[a] < x[b]; });
    PreparedPair result{};
    for (const auto i : indices) {
        if (!result.x.empty() && result.x.back() == x[i]) {
            if (duplicates == "fail") throw std::invalid_argument("Duplicate x coordinate");
            continue;
        }
        result.x.push_back(x[i]);
        result.y.push_back(y[i]);
        result.source_indices.push_back(i);
    }
    if (result.x.size() < minimum) throw std::invalid_argument("Too few valid distinct pairs");
    result.dropped = x.size() - result.x.size();
    return result;
}

} // namespace streamfind::numeric
