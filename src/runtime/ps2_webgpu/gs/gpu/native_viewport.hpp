#pragma once

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <initializer_list>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <new>
#include <vector>

namespace ps2::gs::gpu
{
struct s_native_viewport
{
    int x = 0;
    int y = 0;
    int width = 1;
    int height = 1;
};

// The session file contains exactly one supported ASCII aspect token.
// Return stable string literals, and keep the previous mode on invalid
// or incomplete input (including transient failures during replacement).
inline const char* parse_display_aspect(const char* value, std::size_t count, const char* fallback)
{
    for (const char* aspect : {"4:3", "16:9", "21:9", "32:9", "native", "1:1"})
    {
        if (count == std::strlen(aspect) && std::memcmp(value, aspect, count) == 0)
        {
            return aspect;
        }
    }
    return fallback;
}

inline const char* read_display_aspect(FILE* input, const char* fallback)
{
    char value[7]{};
    if (input != nullptr)
    {
        const std::size_t count = std::fread(value, 1u, sizeof(value), input);
        if (!std::ferror(input))
        {
            fallback = parse_display_aspect(value, count, fallback);
        }
    }
    return fallback;
}

inline const char* read_display_aspect(const char* path, const char* fallback)
{
    if (path != nullptr && path[0] != '\0')
    {
        if (FILE* input = std::fopen(path, "rb"))
        {
            fallback = read_display_aspect(input, fallback);
            std::fclose(input);
        }
    }
    return fallback;
}

// Shared host-only aspect state. All callers run on the presentation owner
// thread. A capture forces a final poll; invalid session contents retain
// the last valid token.
inline const char* current_display_aspect(bool force_poll = false)
{
    static const char* aspect = []()
    {
        const char* fallback = std::getenv("EE_WEBGPU_FORCE_SQUARE") != nullptr ? "1:1" : "4:3";
        const char* value = std::getenv("EE_WEBGPU_ASPECT");
        return value != nullptr ? parse_display_aspect(value, std::strlen(value), fallback) : fallback;
    }();
    static const char* path = std::getenv("EE_WEBGPU_ASPECT_FILE");
    static auto next_poll = std::chrono::steady_clock::time_point::min();
    const auto now = std::chrono::steady_clock::now();
    if (path != nullptr && (force_poll || now >= next_poll))
    {
        aspect = read_display_aspect(path, aspect);
        next_poll = now + std::chrono::milliseconds(100);
    }
    return aspect;
}

struct s_display_ratio
{
    int width;
    int height;
};

inline s_display_ratio display_ratio(int source_width, int source_height, const char* aspect)
{
    int ratio_width = 4;
    int ratio_height = 3;
    if (aspect != nullptr && std::strcmp(aspect, "native") == 0)
    {
        if (source_width > 0 && source_height > 0)
        {
            ratio_width = source_width;
            ratio_height = source_height;
        }
    }
    else if (aspect != nullptr && std::strcmp(aspect, "16:9") == 0)
    {
        ratio_width = 16;
        ratio_height = 9;
    }
    else if (aspect != nullptr && std::strcmp(aspect, "21:9") == 0)
    {
        ratio_width = 21;
        ratio_height = 9;
    }
    else if (aspect != nullptr && std::strcmp(aspect, "32:9") == 0)
    {
        ratio_width = 32;
        ratio_height = 9;
    }
    else if (aspect != nullptr && std::strcmp(aspect, "1:1") == 0)
    {
        ratio_width = 1;
        ratio_height = 1;
    }

    return {ratio_width, ratio_height};
}

inline int aspect_width(int height, s_display_ratio ratio)
{
    if (ratio.width <= 0 || ratio.height <= 0)
    {
        ratio = {4, 3};
    }
    const int64_t width = (int64_t{std::max(height, 1)} * ratio.width + ratio.height / 2) / ratio.height;
    return static_cast<int>(std::clamp<int64_t>(width, 1, std::numeric_limits<int>::max()));
}

// Keep source height and resample horizontally into the selected display
// aspect. The original pixel vector is never modified.
inline bool aspect_correct_pixels(const std::vector<uint32_t>& source,
    int width, int height, const char* aspect, std::vector<uint32_t>& output,
    int& output_width)
{
    if (width <= 0 || height <= 0 ||
        static_cast<uint64_t>(width) * static_cast<uint64_t>(height) != source.size() ||
        &source == &output)
    {
        return false;
    }
    const int corrected = aspect_width(height, display_ratio(width, height, aspect));
    const uint64_t count = static_cast<uint64_t>(corrected) * static_cast<uint64_t>(height);
    // Bound diagnostic allocation independently of user-supplied dimensions.
    if (count > 64ull * 1024u * 1024u || count > output.max_size())
    {
        return false;
    }
    try
    {
        output.resize(static_cast<std::size_t>(count));
    }
    catch (const std::bad_alloc&)
    {
        return false;
    }
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < corrected; ++x)
        {
            const auto sample = static_cast<std::size_t>(
                ((int64_t{x} * 2 + 1) * width) / (int64_t{corrected} * 2));
            output[static_cast<std::size_t>(y) * corrected + x] =
                source[static_cast<std::size_t>(y) * width + sample];
        }
    }
    output_width = corrected;
    return true;
}

// GS scanout samples do not necessarily have square pixels. Fit the
// selected display aspect, not the framebuffer dimensions.
inline s_native_viewport window_viewport(int window_width, int window_height,
    int source_width, int source_height, const char* aspect = nullptr)
{
    window_width = std::max(window_width, 1);
    window_height = std::max(window_height, 1);
    const auto [ratio_width, ratio_height] = display_ratio(source_width, source_height, aspect);

    int width = window_width;
    int height = window_height;
    if (int64_t{window_width} * ratio_height > int64_t{window_height} * ratio_width)
    {
        width = std::max(1, static_cast<int>(
            (int64_t{window_height} * ratio_width + ratio_height / 2) / ratio_height));
    }
    else
    {
        height = std::max(1, static_cast<int>(
            (int64_t{window_width} * ratio_height + ratio_width / 2) / ratio_width));
    }
    return {(window_width - width) / 2, (window_height - height) / 2, width, height};
}
}
