#include "ee_live_jit.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
    void require(bool value, const char* message)
    {
        if (!value)
        {
            throw std::runtime_error(message);
        }
    }

    void test(const char* bridge, const std::filesystem::path& root)
    {
        std::string error;
        const auto profile = (root / "training.profdata").string();
        ee::c_ee_live_jit ordinary;
        require(ordinary.open(bridge, error), "ordinary mock session refused");
        require(!ordinary.write_training_profile(profile.c_str(), error), "ordinary export allowed");

        ee::c_ee_live_jit training;
        require(training.open(bridge, error, true), "training mock session refused");
        require(!training.write_training_profile("relative.profdata", error), "relative output allowed");
        const auto existing = (root / "existing.profdata").string();
        {
            std::ofstream stream(existing);
            stream << "retain";
        }
        require(!training.write_training_profile(existing.c_str(), error), "overwrite allowed");
        require(training.write_training_profile(profile.c_str(), error), "training export refused");
        require(std::filesystem::file_size(profile) == 20u, "mock export bytes differ");
        const auto second = (root / "second.profdata").string();
        require(!training.write_training_profile(second.c_str(), error), "repeated export allowed");
        require(!std::filesystem::exists(second), "repeated output created");
    }
}

int main(int argc, char** argv)
{
    namespace fs = std::filesystem;
    if (argc != 2)
    {
        return 1;
    }
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::temp_directory_path() / ("ee-orc-export-" + std::to_string(nonce));
    bool created = false;
    int result = 1;
    try
    {
        created = fs::create_directory(root);
        require(created, "test root already exists");
        test(argv[1], root);
        result = 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
    }
    if (created)
    {
        std::error_code error;
        fs::remove_all(root, error);
        if (error)
        {
            result = 1;
        }
    }
    return result;
}
