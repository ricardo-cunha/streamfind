#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace streamfind::service::scheduler_detail {

/** Return a bounded, deterministic batch starting after the prior project. */
template <typename Request, typename SessionIdOf>
std::vector<Request> fair_dispatch_batch(std::vector<Request> requests,
                                         const std::string &last_project,
                                         std::size_t limit,
                                         SessionIdOf session_id_of) {
    std::stable_sort(requests.begin(), requests.end(), [&](const Request &left, const Request &right) {
        return session_id_of(left) < session_id_of(right);
    });
    if (requests.empty() || limit == 0) return {};

    const auto start = std::upper_bound(requests.begin(), requests.end(), last_project,
        [&](const std::string &session_id, const Request &request) {
            return session_id < session_id_of(request);
        });
    std::rotate(requests.begin(), start == requests.end() ? requests.begin() : start, requests.end());
    if (requests.size() > limit) requests.resize(limit);
    return requests;
}

}  // namespace streamfind::service::scheduler_detail
