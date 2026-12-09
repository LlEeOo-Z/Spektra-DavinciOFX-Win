// Device-local transfer and lifetime gates. These compare bytes and independent
// expected ranges, including untouched guards and retained buffers.
#include "gpu/gpu.hpp"
#include "gpu_vulkan_read.hpp"
#include "file_path.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {
using spk::gpu::Arg;
using spk::gpu::BufferRef;
using spk::gpu::Gpu;

bool require(bool condition, const char* message, std::string& error) {
    if (!condition) error = message;
    return condition;
}

bool batching_enabled() {
    const char* batch = std::getenv("SPEKTRAFILM_VULKAN_BATCH");
    const char* reuse = std::getenv("SPEKTRAFILM_VULKAN_REUSE_DISPATCH");
    return (!batch || std::strcmp(batch, "0") != 0) &&
           (!reuse || std::strcmp(reuse, "0") != 0);
}

bool check_ranges(Gpu* gpu, std::string& error) {
    // Include NaN, infinity and signed zero bit patterns: copies must preserve
    // bits, without treating the transfer as a floating-point calculation.
    const std::vector<uint32_t> input = {0, 0x80000000u, 0x7fc12345u, 0x7f800000u,
        0xff800000u, 0xffffffffu, 0x01234567u, 0x89abcdefu, 0xdeadbeefu, 23, 41, 67};
    constexpr uint32_t sentinel = 0xa55aa55au;
    std::vector<uint32_t> host_input = input, expected(17, sentinel), got;
    const size_t src_bytes = input.size() * sizeof(uint32_t);
    const size_t dst_bytes = expected.size() * sizeof(uint32_t);
    auto src = gpu->upload_persistent(host_input.data(), src_bytes, error);
    auto dst = gpu->upload_persistent(expected.data(), dst_bytes, error);
    if (!src || !dst) return false;
    std::fill(host_input.begin(), host_input.end(), sentinel);
    if (!read_test_buffer(gpu, src, got, error) ||
        !require(got == input, "upload retained or changed the caller's memory", error)) return false;

    if (!gpu->copy(dst.get(), 3 * 4, src.get(), 2 * 4, 5 * 4, error)) return false;
    std::copy_n(input.begin() + 2, 5, expected.begin() + 3);
    // Both source and destination end exactly on the last valid byte.
    if (!gpu->copy(dst.get(), dst_bytes - 4, src.get(), src_bytes - 4, 4, error)) return false;
    expected.back() = input.back();
    if (!read_test_buffer(gpu, dst, got, error) ||
        !require(got == expected, "offset copy changed its payload or surrounding guards", error)) return false;

    std::array<uint32_t, 7> slice;
    slice.fill(sentinel);
    if (!gpu->read(dst.get(), 3 * 4, slice.data() + 1, 5 * 4, error) ||
        !require(slice.front() == sentinel && slice.back() == sentinel &&
                 std::equal(slice.begin() + 1, slice.end() - 1, input.begin() + 2),
                 "offset read changed the host guards or returned the wrong range", error)) return false;

    // Disjoint ranges of one buffer are valid, in both address directions.
    if (!gpu->copy(dst.get(), 10 * 4, dst.get(), 3 * 4, 3 * 4, error)) return false;
    std::copy_n(expected.begin() + 3, 3, expected.begin() + 10);
    if (!gpu->copy(dst.get(), 0, dst.get(), 10 * 4, 3 * 4, error)) return false;
    std::copy_n(expected.begin() + 10, 3, expected.begin());
    if (!gpu->copy(dst.get(), 4, dst.get(), 4, dst_bytes - 4, error) ||
        !gpu->copy(dst.get(), dst_bytes, src.get(), src_bytes, 0, error) ||
        !gpu->read(dst.get(), dst_bytes, nullptr, 0, error) ||
        !read_test_buffer(gpu, dst, got, error) ||
        !require(got == expected, "disjoint, identical, or zero-length copy is incorrect", error)) return false;

    const auto slice_before_rejections = slice;
    size_t rejected = 0;
    auto reject = [&](const char* label, auto operation) {
        std::string diagnostic;
        if (operation(diagnostic) || diagnostic.empty()) {
            error = std::string("invalid transfer accepted or missing diagnostic: ") + label;
            return false;
        }
        ++rejected;
        return true;
    };
    const size_t huge_aligned = std::numeric_limits<size_t>::max() & ~size_t(3);
    if (!reject("null copy destination", [&](auto& e) { return gpu->copy(nullptr, 0, src.get(), 0, 4, e); }) ||
        !reject("null copy source", [&](auto& e) { return gpu->copy(dst.get(), 0, nullptr, 0, 4, e); }) ||
        !reject("destination offset alignment", [&](auto& e) { return gpu->copy(dst.get(), 2, src.get(), 0, 4, e); }) ||
        !reject("source offset alignment", [&](auto& e) { return gpu->copy(dst.get(), 0, src.get(), 2, 4, e); }) ||
        !reject("copy length alignment", [&](auto& e) { return gpu->copy(dst.get(), 0, src.get(), 0, 2, e); }) ||
        !reject("destination overrun", [&](auto& e) { return gpu->copy(dst.get(), dst_bytes, src.get(), 0, 4, e); }) ||
        !reject("source overrun", [&](auto& e) { return gpu->copy(dst.get(), 0, src.get(), src_bytes, 4, e); }) ||
        !reject("overflowing offset", [&](auto& e) { return gpu->copy(dst.get(), huge_aligned, src.get(), 0, 4, e); }) ||
        !reject("overflowing length", [&](auto& e) { return gpu->copy(dst.get(), 4, src.get(), 4, huge_aligned, e); }) ||
        !reject("forward overlap", [&](auto& e) { return gpu->copy(dst.get(), 4, dst.get(), 0, 8, e); }) ||
        !reject("backward overlap", [&](auto& e) { return gpu->copy(dst.get(), 0, dst.get(), 4, 8, e); }) ||
        !reject("zero copy null source", [&](auto& e) { return gpu->copy(dst.get(), 0, nullptr, 0, 0, e); }) ||
        !reject("zero copy invalid range", [&](auto& e) { return gpu->copy(dst.get(), dst_bytes + 4, src.get(), 0, 0, e); }) ||
        !reject("zero copy invalid alignment", [&](auto& e) { return gpu->copy(dst.get(), 2, src.get(), 0, 0, e); }) ||
        !reject("null read source", [&](auto& e) { return gpu->read(nullptr, 0, slice.data(), 4, e); }) ||
        !reject("null read destination", [&](auto& e) { return gpu->read(src.get(), 0, nullptr, 4, e); }) ||
        !reject("read offset alignment", [&](auto& e) { return gpu->read(src.get(), 2, slice.data(), 4, e); }) ||
        !reject("read length alignment", [&](auto& e) { return gpu->read(src.get(), 0, slice.data(), 2, e); }) ||
        !reject("read overrun", [&](auto& e) { return gpu->read(src.get(), src_bytes, slice.data(), 4, e); }) ||
        !reject("read overflowing offset", [&](auto& e) { return gpu->read(src.get(), huge_aligned, slice.data(), 4, e); }) ||
        !reject("read overflowing length", [&](auto& e) { return gpu->read(src.get(), 4, slice.data(), huge_aligned, e); }) ||
        !reject("zero read invalid range", [&](auto& e) { return gpu->read(src.get(), src_bytes + 4, nullptr, 0, e); }) ||
        !reject("zero read null source", [&](auto& e) { return gpu->read(nullptr, 0, nullptr, 0, e); })) return false;
    if (!require(slice == slice_before_rejections, "rejected read modified the host destination", error) ||
        !read_test_buffer(gpu, dst, got, error) ||
        !require(got == expected, "rejected copy modified the destination", error) ||
        !read_test_buffer(gpu, src, got, error) ||
        !require(got == input, "copy or rejected read modified the source", error)) return false;
    std::printf("transfer ranges: upload/read, guards, aliases, zero length, %zu rejected invalid requests\n", rejected);
    return true;
}

bool check_compute_transfers(Gpu* gpu, std::string& error) {
    constexpr uint32_t count = 257;
    std::vector<float> input(count), factor(count, 2), got;
    for (uint32_t i = 0; i < count; ++i) input[i] = float(int(i) - 128) / 8;
    const size_t bytes = input.size() * sizeof(float);
    auto source = gpu->upload(input.data(), bytes, error);
    auto weights = gpu->upload(factor.data(), bytes, error);
    auto calculated = gpu->alloc(bytes, error);
    auto copied = gpu->alloc(bytes, error);
    if (!source || !weights || !calculated || !copied) return false;
    const uint32_t n[1] = {count};
    if (!gpu->dispatch("spk_mul", {Arg::buf(source), Arg::buf(weights), Arg::inline_bytes(n, 1),
                                   Arg::buf(calculated)}, count, error) ||
        !gpu->copy(copied.get(), 0, calculated.get(), 0, bytes, error) ||
        !gpu->dispatch("spk_mul", {Arg::buf(copied), Arg::buf(weights), Arg::inline_bytes(n, 1),
                                   Arg::buf(calculated)}, count, error)) return false;
    const auto before_read = gpu->pool_stats();
    if (!read_test_buffer(gpu, calculated, got, error)) return false;
    const auto after_read = gpu->pool_stats();
    if (!require(!batching_enabled() || before_read.vulkan_batch_pending_ops > 0,
                 "readback test had no pending producers", error) ||
        !require(after_read.vulkan_submissions == before_read.vulkan_submissions + 1 &&
                     after_read.vulkan_batch_pending_ops == 0,
                 "readback did not complete the producers and transfer in one submission", error)) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (!require(got[i] == input[i] * 4, "compute/copy/compute/read dependency failed", error)) return false;
    std::puts("transfer dependencies: upload -> compute -> copy -> compute -> read passed");
    return true;
}

bool check_pool_lifetimes(Gpu* gpu, std::string& error) {
    if (!gpu->flush(error)) return false;
    gpu->trim_pool(0);
    if (!require(gpu->pool_stats().total_bytes == 0, "initial trim left idle pooled buffers", error)) return false;
    constexpr size_t count = 263;
    const size_t bytes = count * sizeof(uint32_t);
    std::vector<uint32_t> expected(count), got;
    for (size_t i = 0; i < count; ++i) expected[i] = 0x9e3779b9u * uint32_t(i + 1);
    auto original = gpu->upload(expected.data(), bytes, error);
    if (!original) return false;
    BufferRef retained = original;
    original.reset();
    auto temporary = gpu->alloc_zeroed(bytes, error);
    if (!temporary || !require(temporary.get() != retained.get(), "pool reused a retained buffer", error) ||
        !read_test_buffer(gpu, temporary, got, error) ||
        !require(std::all_of(got.begin(), got.end(), [](uint32_t v) { return v == 0; }),
                 "alloc_zeroed did not clear the device allocation", error)) return false;
    auto* reusable = temporary.get();
    temporary.reset();
    const auto before_reuse = gpu->pool_stats();
    temporary = gpu->alloc_zeroed(bytes, error);
    const auto after_reuse = gpu->pool_stats();
    if (!temporary || !require(temporary.get() == reusable &&
        after_reuse.audit.reuses == before_reuse.audit.reuses + 1 &&
        after_reuse.audit.allocations == before_reuse.audit.allocations,
        "pool did not reuse an idle compatible buffer", error)) return false;
    if (!gpu->copy(temporary.get(), 0, retained.get(), 0, bytes, error)) return false;
    temporary.reset();
    temporary = gpu->alloc_zeroed(bytes, error);
    if (!temporary || !read_test_buffer(gpu, temporary, got, error) ||
        !require(std::all_of(got.begin(), got.end(), [](uint32_t v) { return v == 0; }),
                 "reused alloc_zeroed exposed the previous contents", error)) return false;
    temporary.reset();
    auto persistent = gpu->upload_persistent(expected.data(), bytes, error);
    if (!persistent || !require(gpu->trim_pool(0) > 0, "trim did not free the idle buffer", error) ||
        !require(gpu->pool_stats().total_bytes == gpu->size_bytes(retained.get()),
                 "trim removed a retained buffer or kept idle buffers", error) ||
        !read_test_buffer(gpu, retained, got, error) ||
        !require(got == expected, "retained buffer changed during reuse or trim", error) ||
        !read_test_buffer(gpu, persistent, got, error) ||
        !require(got == expected, "trim changed a persistent buffer", error)) return false;
    retained.reset();
    if (!require(gpu->trim_pool(0) > 0 && gpu->pool_stats().total_bytes == 0,
                 "final release and trim failed", error)) return false;
    const auto persistent_before = gpu->pool_stats();
    persistent.reset();
    const auto final = gpu->pool_stats();
    if (!require(final.persistent_buffers + 1 == persistent_before.persistent_buffers &&
                 final.persistent_bytes + bytes == persistent_before.persistent_bytes,
                 "persistent allocation did not release independently of the pool", error)) return false;

    auto plane = gpu->upload(expected.data(), bytes, error);
    if (!plane || !require(!gpu->retain_cached_plane(plane.get(), bytes - 4),
                          "session retained an oversized plane", error) ||
        !require(gpu->retain_cached_plane(plane.get(), bytes),
                 "session could not retain an exact-size pooled plane", error)) return false;
    const auto cached = gpu->pool_stats();
    if (!require(cached.persistent_bytes == final.persistent_bytes + bytes &&
                     cached.total_bytes == 0,
                 "cached plane was counted as scratch", error)) return false;
    gpu->trim_pool(0);
    if (!read_test_buffer(gpu, plane, got, error) ||
        !require(got == expected, "trim changed the cached plane", error)) return false;
    auto* cached_buffer = plane.get();
    plane.reset();
    const auto released = gpu->pool_stats();
    plane = gpu->alloc(bytes, error);
    if (!require(plane && plane.get() == cached_buffer && released.free_bytes == bytes &&
                     released.persistent_bytes == final.persistent_bytes,
                 "released cache storage did not return to the pool", error)) return false;
    std::puts("transfer lifetimes: zero fill, pool reuse, retained stability, trim, persistent release passed");
    return true;
}
}  // namespace

bool check_result_ownership(Gpu* gpu, const std::string& resources, std::string& error) {
    // Pooled device scratch may exceed the logical result. Copy only 2x2
    // pixels, never the spare capacity or stale trailing bytes.
    std::vector<uint16_t> pixels(64, 0xbeef);
    for (size_t i = 0; i < 16; ++i) pixels[i] = uint16_t(i * 101);
    auto device = gpu->upload(pixels.data(), pixels.size() * sizeof(uint16_t), error);
    if (!device) return false;
    void* first = gpu->texture(device.get(), 2, 2, 2, error);
    if (!first) return false;
    void* second = gpu->texture(device.get(), 2, 2, 2, error);
    if (!second) { Gpu::release_texture_static(first); return false; }
    bool ok = first != second && std::memcmp(first, pixels.data(), 32) == 0;
    void* reusable = first;
    Gpu::release_texture_static(first);
    void* third = gpu->texture(device.get(), 2, 2, 2, error);
    const char* setting = std::getenv("SPEKTRAFILM_VULKAN_HOST_RESULT_POOL");
    if (!setting || std::strcmp(setting, "0") != 0) ok = ok && third == reusable;
    ok = ok && third && std::memcmp(second, pixels.data(), 32) == 0 && std::memcmp(third, pixels.data(), 32) == 0;
    Gpu::release_texture_static(second);
    Gpu::release_texture_static(third);
    if (!require(ok, "result buffers aliased, copied spare capacity, or failed released-slot reuse", error)) return false;

    void* survivor = nullptr;
    {
        std::unique_ptr<Gpu> temporary(Gpu::create_vulkan(resources + "/vulkan", error));
        if (!temporary) return false;
        auto src = temporary->upload(pixels.data(), pixels.size() * sizeof(uint16_t), error);
        if (!src) return false;
        survivor = temporary->texture(src.get(), 2, 2, 2, error);
        if (!survivor) return false;
        src.reset();
    }
    ok = std::memcmp(survivor, pixels.data(), 32) == 0;
    Gpu::release_texture_static(survivor); // Pool owner can outlive VkDevice.
    if (!require(ok, "CPU result did not survive engine destruction", error)) return false;
    std::puts("result ownership: oversized scratch, independent live handles, released-slot reuse, engine destruction passed");
    return true;
}

bool check_batched_lifetimes(Gpu* gpu, std::string& error) {
    std::string math;
    if (!gpu->check_math_mode(math) || !gpu->flush(error)) return false;
    const auto before = gpu->pool_stats();
    constexpr uint32_t count = 257;
    constexpr size_t bytes = count * sizeof(float);
    std::vector<float> values(count);
    for (uint32_t i = 0; i < count; ++i) values[i] = float(i + 1);
    auto source = gpu->upload_persistent(values.data(), bytes, error);
    std::fill(values.begin(), values.end(), 2.f);
    auto twice = gpu->upload_persistent(values.data(), bytes, error);
    std::fill(values.begin(), values.end(), 3.f);
    auto thrice = gpu->upload_persistent(values.data(), bytes, error);
    std::fill(values.begin(), values.end(), -99.f); // Caller storage is gone.
    if (!source || !twice || !thrice) return false;
    std::array<BufferRef, 3> results;
    const uint32_t sizes[] = {17, count, 31};
    for (size_t i = 0; i < results.size(); ++i) {
        results[i] = gpu->alloc_zeroed(bytes, error);
        if (!results[i] || !gpu->dispatch("spk_mul", {Arg::buf(source),
            Arg::buf(i == 1 ? thrice : twice), Arg::inline_bytes(&sizes[i], 1),
            Arg::buf(results[i])}, count, error)) return false;
    }
    source.reset(); twice.reset(); thrice.reset(); // Pending persistent uses.
    auto saved = gpu->alloc(bytes, error);
    auto scratch = gpu->alloc(bytes, error);
    if (!saved || !scratch || !gpu->copy(scratch.get(), 0, results[0].get(), 0, bytes, error) ||
        !gpu->copy(saved.get(), 0, scratch.get(), 0, bytes, error)) return false;
    auto* scratch_address = scratch.get();
    scratch.reset();
    scratch = gpu->alloc_zeroed(bytes, error);
    if (!scratch || !require(scratch.get() == scratch_address,
        "batch retained every temporary instead of reusing ordered scratch", error)) return false;
    // Cross a host staging page while previous upload bytes are still pending.
    std::vector<BufferRef> pages;
    for (int i = 0; i < 35; ++i) {
        std::vector<uint32_t> payload(2048, uint32_t(i + 100));
        pages.push_back(gpu->upload(payload.data(), payload.size()*4, error));
        if (!pages.back()) return false;
    }
    const bool batching = batching_enabled();
    const auto queued = gpu->pool_stats();
    if (batching && !require(queued.vulkan_batch_pending_ops > 10 &&
        queued.vulkan_submissions == before.vulkan_submissions,
        "operations did not form a deferred batch", error)) return false;
    std::vector<float> got;
    for (size_t j = 0; j < results.size(); ++j) {
        if (!read_test_buffer(gpu, results[j], got, error)) return false;
        for (uint32_t i = 0; i < count; ++i)
            if (!require(got[i] == (i < sizes[j] ? float(i+1)*(j==1 ? 3.f : 2.f) : 0.f),
                "batch changed descriptors, inline counts, or staged upload data", error)) return false;
    }
    if (!read_test_buffer(gpu, saved, got, error)) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (!require(got[i] == (i < 17 ? float(i+1)*2.f : 0.f),
            "ordered scratch reuse overwrote an earlier copy", error)) return false;
    std::vector<uint32_t> words;
    for (size_t i = 0; i < pages.size(); ++i) {
        if (!read_test_buffer(gpu, pages[i], words, error) ||
            !require(std::all_of(words.begin(),words.end(),[i](uint32_t v){return v==i+100;}),
                "batch staging rollover corrupted an upload", error)) return false;
    }
    // Trimming is a completion boundary, even if the last public handles die.
    if (!gpu->copy(saved.get(),0,results[1].get(),0,bytes,error)) return false;
    results = {}; pages.clear(); scratch.reset();
    gpu->trim_pool(0);
    if (!read_test_buffer(gpu,saved,got,error) ||
        !require(got.back()==float(count)*3.f,"trim freed pending command resources",error)) return false;
    if (!require(gpu->pool_stats().vulkan_batch_pending_ops == 0,
        "read left a pending batch",error)) return false;
    std::vector<float> base(count), factors(count,2.f), expected(count,0.f);
    for (uint32_t i=0;i<count;++i) base[i]=float(i+1);
    auto a=gpu->upload(base.data(),bytes,error);
    auto b=gpu->upload(factors.data(),bytes,error);
    auto repeated=gpu->alloc_zeroed(bytes,error);
    if (!a || !b || !repeated || !gpu->flush(error)) return false;
    const auto rollover_before=gpu->pool_stats();
    for (uint32_t step=0;step<300;++step) {
        const uint32_t n=(step*17)%(count+1);
        if (!gpu->dispatch("spk_mul",{Arg::buf(a),Arg::buf(b),Arg::inline_bytes(&n,1),
            Arg::buf(repeated)},count,error)) return false;
        for (uint32_t i=0;i<n;++i) expected[i]=base[i]*2.f;
    }
    if (batching && !require(gpu->pool_stats().vulkan_submissions >= rollover_before.vulkan_submissions+2 &&
        gpu->pool_stats().vulkan_batch_pending_ops < 128,"batch rollover was unbounded",error)) return false;
    std::string rejected;
    if (!require(!gpu->dispatch("not_a_kernel",{},1,rejected) && !rejected.empty(),
        "invalid dispatch did not fail",error) || !read_test_buffer(gpu,repeated,got,error) ||
        !require(got==expected,"automatic rollover or rejected dispatch damaged pending work",error)) return false;
    std::puts("batch lifetimes: staging rollover, inline/descriptor isolation, persistent release, ordered scratch, trim passed");
    return true;
}

bool check_profile_header(std::string& error) {
    const char* path = std::getenv("SPEKTRAFILM_VULKAN_PROFILE_LOG");
    if (!path || !*path) return true;
    std::ifstream input(spk::file_path(path));
    if (!require(bool(input), "cannot read requested profiling CSV", error)) return false;
    size_t headers = 0, rows = 0;
    std::string line;
    while (std::getline(input, line)) {
        if (line.rfind("engine,sequence,frame,", 0) == 0) ++headers;
        else if (!line.empty()) ++rows;
    }
    if (!require(headers == 1 && rows > 0,
                 "multi-engine profiling repeated or omitted the CSV header", error)) return false;
    std::puts("profiling: multiple engines appended one shared CSV header");
    return true;
}

bool check_failed_encoding_cleanup(const std::string& resources, std::string& error) {
    std::unique_ptr<Gpu> gpu(Gpu::create_vulkan(resources+"/vulkan/missing-test-directory",error));
    if (!gpu) return false;
    const float one=1;
    auto input=gpu->upload(&one,4,error);
    auto out=gpu->alloc(4,error);
    if (!input || !out || !gpu->flush(error)) return false;
    std::array<uint32_t,1024> metadata{}; metadata[0]=1;
    auto reject=[&]() {
        std::string expected_error;
        return !gpu->dispatch("spk_mul",{Arg::buf(input),Arg::buf(input),
            Arg::inline_bytes(metadata.data(),metadata.size()),Arg::buf(out)},1,expected_error) &&
            !expected_error.empty() && gpu->flush(error);
    };
    if (!reject()) return false;
    const auto warm=gpu->pool_stats().vulkan_host_scratch_bytes;
    for (int i=0;i<128;++i) if (!reject()) return false;
    if (!require(gpu->pool_stats().vulkan_host_scratch_bytes==warm,
        "failed encoding plus empty flush leaked host parameter pages",error)) return false;
    std::puts("batch errors: missing shader plus repeated empty flush reclaims parameter slices");
    return true;
}

bool check_local_budget(Gpu* gpu, std::string& error) {
    constexpr size_t mib = 1024 * 1024;
    const auto initial = gpu->pool_stats();
    if (!require(initial.vulkan_local_capacity_bytes > 0 &&
                     initial.vulkan_local_budget_bytes <= initial.vulkan_local_capacity_bytes &&
                     initial.vulkan_local_limit_bytes == 16 * mib,
                 "expected a local heap and SPEKTRALAB_VULKAN_VRAM_LIMIT_MIB=16", error)) return false;
    auto retained = gpu->alloc_persistent(3 * mib, error);
    auto idle = gpu->alloc(4 * mib, error);
    if (!retained || !idle) return false;
    idle.reset();
    auto large = gpu->alloc(12 * mib, error);
    if (!large) return false;
    auto after = gpu->pool_stats();
    if (!require(after.vulkan_budget_reclaims == initial.vulkan_budget_reclaims + 1 &&
                     after.vulkan_local_allocated_bytes <= 16 * mib,
                 "budget did not reclaim idle storage before the new allocation", error)) return false;
    std::string rejected;
    if (!require(!gpu->alloc(2 * mib, rejected) && rejected.find("memory budget exceeded") != std::string::npos,
                 "allocation exceeded the explicit cap while two buffers were live", error)) return false;
    large.reset();
    auto recovered = gpu->alloc(2 * mib, error);
    if (!recovered) return false;
    std::printf("device-local budget: capacity=%llu budget=%llu usage=%llu driver=%d; "
                "16 MiB cap, idle reclaim, rejection and recovery passed\n",
                static_cast<unsigned long long>(initial.vulkan_local_capacity_bytes),
                static_cast<unsigned long long>(initial.vulkan_local_budget_bytes),
                static_cast<unsigned long long>(initial.vulkan_local_usage_bytes),
                int(initial.vulkan_driver_budget));
    return true;
}

int main(int argc, char** argv) {
    const bool budget = argc == 3 && std::strcmp(argv[2], "--budget") == 0;
    if (argc != 2 && !budget) { std::fprintf(stderr, "usage: spk_vulkan_transfer <resources> [--budget]\n"); return 2; }
    std::string error;
    std::unique_ptr<Gpu> gpu(Gpu::create_vulkan(std::string(argv[1]) + "/vulkan", error));
    if (!gpu) { std::fprintf(stderr, "Vulkan device: %s\n", error.c_str()); return 1; }
    std::printf("Vulkan device: %s\n", gpu->device_name().c_str());
    if (budget) {
        if (check_local_budget(gpu.get(), error)) return 0;
        std::fprintf(stderr, "memory budget: %s\n", error.c_str());
        return 1;
    }
    if (!check_batched_lifetimes(gpu.get(), error) || !check_result_ownership(gpu.get(), argv[1], error) ||
        !check_ranges(gpu.get(), error) || !check_compute_transfers(gpu.get(), error) ||
        !check_pool_lifetimes(gpu.get(), error) ||
        !check_failed_encoding_cleanup(argv[1], error) || !check_profile_header(error)) {
        std::fprintf(stderr, "transfer: %s\n", error.c_str());
        return 1;
    }
    return 0;
}
