#pragma once

#include <cstdio>

namespace ee::runner_detail
{
// Host-only CRT adapter: preserve the existing platform-specific open policy.
inline FILE* open_host_file(const char* path, const char* mode)
{
    FILE* result = nullptr;
#if defined(_WIN32)
    if (path != nullptr && mode != nullptr)
    {
        (void)::fopen_s(&result, path, mode);
    }
#else
    if (path != nullptr && mode != nullptr)
    {
        result = std::fopen(path, mode);
    }
#endif
    return result;
}

}
