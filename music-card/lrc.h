#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lyrics {

struct Line {
    double seconds;
    std::wstring text;
};

namespace detail {

inline constexpr auto maxMillis = (std::numeric_limits<std::int64_t>::max)();

inline std::wstring_view trim(std::wstring_view value) {
    const auto first = value.find_first_not_of(L" \t");
    if (first == value.npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(L" \t") - first + 1);
}

inline std::optional<std::int64_t> unsignedDecimal(std::wstring_view value) {
    if (value.empty()) {
        return std::nullopt;
    }
    std::int64_t number = 0;
    for (const auto ch : value) {
        if (ch < L'0' || ch > L'9' || number > (maxMillis - (ch - L'0')) / 10) {
            return std::nullopt;
        }
        number = number * 10 + (ch - L'0');
    }
    return number;
}

inline std::optional<std::int64_t> timestampMillis(std::wstring_view tag) {
    const auto colon = tag.find(L':');
    if (colon == tag.npos) {
        return std::nullopt;
    }
    const auto minutes = unsignedDecimal(tag.substr(0, colon));
    tag.remove_prefix(colon + 1);
    const auto separator = tag.find_first_of(L".:");
    const auto whole = tag.substr(0, separator);
    const auto seconds = unsignedDecimal(whole);
    if (!minutes || !seconds || whole.size() > 2 || *seconds >= 60) {
        return std::nullopt;
    }
    auto millis = *seconds * 1000;
    if (separator != tag.npos) {
        const auto fraction = tag.substr(separator + 1);
        const auto digits = unsignedDecimal(fraction);
        if (!digits || fraction.size() > 3) {
            return std::nullopt;
        }
        millis += *digits * (fraction.size() == 1 ? 100 : fraction.size() == 2 ? 10 : 1);
    }
    if (*minutes > (maxMillis - millis) / 60000) {
        return std::nullopt;
    }
    return *minutes * 60000 + millis;
}

inline std::optional<std::int64_t> offsetMillis(std::wstring_view row) {
    constexpr std::wstring_view prefix = L"[offset:";
    row = trim(row);
    if (row.size() <= prefix.size() || row.back() != L']') {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        const auto ch = row[i];
        if ((ch >= L'A' && ch <= L'Z' ? ch + (L'a' - L'A') : ch) != prefix[i]) {
            return std::nullopt;
        }
    }
    auto value = trim(row.substr(prefix.size(), row.size() - prefix.size() - 1));
    const bool negative = value.starts_with(L'-');
    if (negative || value.starts_with(L'+')) {
        value.remove_prefix(1);
    }
    const auto number = unsignedDecimal(value);
    if (!number) {
        return std::nullopt;
    }
    return negative ? -*number : *number;
}

}  // namespace detail

// Parse already-decoded LRC text. The last valid offset shifts all timestamps
// by its signed millisecond value. Equal timestamps stay in source order.
inline std::vector<Line> parse(std::wstring_view input) {
    if (input.starts_with(L'\uFEFF')) {
        input.remove_prefix(1);
    }
    std::vector<Line> lines;
    std::vector<std::int64_t> times;
    std::int64_t offset = 0;
    while (!input.empty()) {
        const auto end = input.find_first_of(L"\r\n");
        auto row = input.substr(0, end);
        if (end == input.npos) {
            input = {};
        } else {
            const bool crlf = input[end] == L'\r' && input.substr(end + 1).starts_with(L'\n');
            input.remove_prefix(end + (crlf ? 2 : 1));
        }
        if (const auto value = detail::offsetMillis(row)) {
            offset = *value;
            continue;
        }
        const auto start = row.find_first_not_of(L" \t");
        if (start == row.npos) {
            continue;
        }
        row.remove_prefix(start);
        const auto firstTime = times.size();
        while (row.starts_with(L'[')) {
            const auto close = row.find(L']', 1);
            if (close == row.npos) {
                break;
            }
            const auto time = detail::timestampMillis(row.substr(1, close - 1));
            if (!time) {
                break;
            }
            times.push_back(*time);
            row.remove_prefix(close + 1);
        }
        if (detail::trim(row).empty()) {
            row = {};
        }
        for (auto i = firstTime; i < times.size(); ++i) {
            lines.push_back({0, std::wstring(row)});
        }
    }
    for (std::size_t i = 0; i < lines.size(); ++i) {
        // Add as milliseconds before conversion to avoid common boundary
        // rounding errors and handle extreme offsets without signed overflow.
        const auto shifted = static_cast<long double>(times[i]) + offset;
        lines[i].seconds = static_cast<double>(shifted / 1000.0L);
    }
    std::stable_sort(lines.begin(), lines.end(), [](const Line& left, const Line& right) {
        return left.seconds < right.seconds;
    });
    return lines;
}

// Takes the sorted timeline returned by parse. An empty timed row clears it.
inline std::wstring current(const std::vector<Line>& lines, double seconds) {
    if (!std::isfinite(seconds)) {
        return {};
    }
    const auto next = std::upper_bound(lines.begin(), lines.end(), seconds,
                                       [](double time, const Line& line) { return time < line.seconds; });
    return next == lines.begin() ? std::wstring{} : (next - 1)->text;
}

}  // namespace lyrics
