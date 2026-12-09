#include <cstddef>
#include <cstdint>
#include <cstdio>

#ifdef _WIN32
#define EE_TEST_EXPORT extern "C" __declspec(dllexport)
#else
#define EE_TEST_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace
{
    int normal_session = 0;
    int training_session = 1;
}

EE_TEST_EXPORT void* ee_orc_create(unsigned, const void*, std::size_t, char*, std::size_t)
{
    return &normal_session;
}

EE_TEST_EXPORT void* ee_orc_create_training(unsigned, const void*, std::size_t, char*, std::size_t)
{
    return &training_session;
}

EE_TEST_EXPORT std::uintptr_t ee_orc_compile(void*, std::uint32_t, const char*, const char*,
    std::size_t, char*, std::size_t)
{
    return 0;
}

EE_TEST_EXPORT void ee_orc_destroy(void*) {}

EE_TEST_EXPORT int ee_orc_write_training_profile(void* session, const char* path, char*, std::size_t)
{
    if (session != &training_session)
    {
        return 0;
    }
    auto* file = std::fopen(path, "wbx");
    if (file == nullptr)
    {
        return 0;
    }
    const bool written = std::fputs("mock stopped profile", file) >= 0;
    const bool closed = std::fclose(file) == 0;
    return written && closed ? 1 : 0;
}
