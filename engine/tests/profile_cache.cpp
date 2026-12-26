// Use only a scratch copy. The engine must still notice changes and errors
// in previously selected materials even if the stock name and size match.
#include "profile.hpp"
#include "file_path.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace fs = std::filesystem;

static void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

int main(int argc, char** argv) try {
    check(argc == 2, "expected resources directory");
    std::ifstream in(spk::file_path(std::string(argv[1]) + "/profiles/kodak_portra_400.json"),
                     std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in), {}};
    const auto pos = text.find("Kodak Portra 400");
    check(pos != std::string::npos, "missing fixture");
    const auto dir = "profile-test-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    check(fs::create_directory(dir), "scratch directory exists");
    const auto profiles = fs::path(dir) / "profiles";
    fs::create_directory(profiles);
    const auto file = profiles / "sample.json";
    const auto alias = profiles / "alias.json";
    auto write = [](const fs::path& path, const std::string& data) {
        std::ofstream out(path, std::ios::binary);
        out << data;
        out.close();
        check(bool(out), "cannot write scratch fixture");
    };
    spk::ProfileCache cache;
    spk::Profile p;
    std::string error;
    auto load = [&](const char* stock) {
        return spk::load_profile(dir, stock, p, error, &cache);
    };
    write(file, text);
    check(load("sample"), "initial load failed");
    p.info.name.clear();
    p.data.wavelengths.clear();
    check(cache.find(text, p) && p.info.name == "Kodak Portra 400" &&
          p.data.wavelengths.size() == 81, "cache shared mutable data");
    write(alias, R"({"derived_from":"sample","info":{}})");
    check(load("alias") && p.info.name == "Kodak Portra 400", "alias load failed");
    for (char c : std::string("ABCDE")) {
        auto changed = text;
        changed[pos] = c;
        write(file, changed);
        check(load("sample") && p.info.name.at(0) == c, "stale profile");
        check(load("alias") && p.info.name.at(0) == c, "stale alias base");
    }
    check(!cache.find(text, p), "cache did not evict old contents");
    // Valid JSON with padding exercises the retention limit independently
    // of parsing. Larger profiles remain usable without entering the cache.
    auto padded = text;
    padded.resize(256 * 1024, ' ');
    write(file, padded);
    check(load("sample") && cache.find(padded, p), "profile at size limit was not cached");
    padded.push_back(' ');
    write(file, padded);
    check(load("sample") && !cache.find(padded, p), "oversized profile rejected or retained");
    write(file, "{");
    check(!load("sample") && !load("alias"), "invalid profile reused cached data");
    fs::remove(file);
    check(!load("sample") && !load("alias"), "missing profile reused cached data");
    fs::remove(alias);
    fs::remove(profiles);
    fs::remove(dir);
    std::cout << "Profile cache checks passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
