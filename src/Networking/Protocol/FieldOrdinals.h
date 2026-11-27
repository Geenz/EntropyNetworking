/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace Volary::Networking {

// Slots are record-local. Reserve every explicit pin before assigning fields in declaration order.
[[nodiscard]] inline std::string_view assignFieldOrdinals(std::span<std::optional<unsigned>> ordinals) {
    if (ordinals.size() > 65536) {
        return "more than 65536 wire fields in one record";
    }

    std::vector<bool> reserved(ordinals.size());
    for (const auto& ordinal : ordinals) {
        if (!ordinal.has_value()) {
            continue;
        }

        if (*ordinal >= ordinals.size()) {
            return "expected contiguous wire ordinals starting at zero";
        }

        if (reserved[*ordinal]) {
            return "duplicate wire ordinal";
        }

        reserved[*ordinal] = true;
    }

    unsigned next = 0;
    for (auto& ordinal : ordinals) {
        if (!ordinal.has_value()) {
            while (reserved[next]) {
                ++next;
            }

            ordinal = next++;
        }
    }

    return {};
}

}  // namespace Volary::Networking
