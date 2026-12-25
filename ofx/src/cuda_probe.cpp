// Standalone OFX transport probe. Logs metadata only, never pixel values or addresses.
#include <ofxsImageEffect.h>
#include <cuda.h>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>

namespace {
class Probe final : public OFX::ImageEffect {
    OFX::Clip *src_, *dst_;
public:
    explicit Probe(OfxImageEffectHandle h) : OFX::ImageEffect(h),
        src_(fetchClip(kOfxImageEffectSimpleSourceClipName)), dst_(fetchClip(kOfxImageEffectOutputClipName)) {}
    void render(const OFX::RenderArguments& args) override {
        std::unique_ptr<OFX::Image> a(src_->fetchImage(args.time)), b(dst_->fetchImage(args.time));
        if (!a || !b) OFX::throwSuiteStatusException(kOfxStatFailed);
        const auto area = args.renderWindow;
        const int w = area.x2 - area.x1, h = area.y2 - area.y1;
        if (w <= 0 || h <= 0) return;
        const size_t row = size_t(w)*4*sizeof(float);
        for (const auto* im : {a.get(), b.get()}) {
            const auto rect = im->getBounds();
            if (im->getPixelDepth() != OFX::eBitDepthFloat || im->getPixelComponents() != OFX::ePixelComponentRGBA ||
                rect.x1 > area.x1 || rect.x2 < area.x2 || rect.y1 > area.y1 || rect.y2 < area.y2 ||
                !im->getPixelData() || std::abs(int64_t(im->getRowBytes())) < int64_t(row))
                OFX::throwSuiteStatusException(kOfxStatErrFormat);
        }
        CUresult status = CUDA_SUCCESS;
        CUdevice device = -1;
        unsigned int src_type = 0, dst_type = 0;
        if (args.cudaEnabled) {
            const auto stream = static_cast<CUstream>(args.cudaStream);
            status = cuCtxGetDevice(&device);
            if (!status) status = cuPointerGetAttribute(&src_type, CU_POINTER_ATTRIBUTE_MEMORY_TYPE,
                                                        reinterpret_cast<CUdeviceptr>(a->getPixelData()));
            if (!status) status = cuPointerGetAttribute(&dst_type, CU_POINTER_ATTRIBUTE_MEMORY_TYPE,
                                                        reinterpret_cast<CUdeviceptr>(b->getPixelData()));
            CUDA_MEMCPY2D copy{};
            copy.srcMemoryType = copy.dstMemoryType = CU_MEMORYTYPE_DEVICE;
            copy.srcPitch = size_t(std::abs(int64_t(a->getRowBytes())));
            copy.dstPitch = size_t(std::abs(int64_t(b->getRowBytes())));
            copy.WidthInBytes = row;
            const bool same_order = (a->getRowBytes() < 0) == (b->getRowBytes() < 0);
            copy.Height = same_order ? h : 1;
            for (int i = 0; !status && i < h; i += int(copy.Height)) {
                const int y = same_order && a->getRowBytes() < 0 ? area.y2 - 1 : area.y1 + i;
                copy.srcDevice = reinterpret_cast<CUdeviceptr>(a->getPixelAddress(area.x1, y));
                copy.dstDevice = reinterpret_cast<CUdeviceptr>(b->getPixelAddress(area.x1, y));
                if (copy.srcDevice != copy.dstDevice) status = cuMemcpy2DAsync(&copy, stream);
            }
            if (!status && !stream) status = cuStreamSynchronize(stream);
        } else {
            for (int y = area.y1; y < area.y2; ++y)
                std::memmove(b->getPixelAddress(area.x1,y), a->getPixelAddress(area.x1,y), row);
        }
        if (auto log = std::getenv("SPEKTRALAB_CUDA_PROBE_LOG")) {
            static std::mutex mutex;
            std::lock_guard<std::mutex> lock(mutex);
            std::ofstream(log, std::ios::app) << args.time << ',' << w << ',' << h << ','
                << args.cudaEnabled << ',' << (args.cudaStream != nullptr) << ',' << device << ','
                << src_type << ',' << dst_type << ',' << a->getRowBytes() << ',' << b->getRowBytes()
                << ',' << int(status) << '\n';
        }
        if (status) OFX::throwSuiteStatusException(kOfxStatFailed);
    }
};
mDeclarePluginFactory(ProbeFactory, {}, {});
void ProbeFactory::describe(OFX::ImageEffectDescriptor& d) {
    d.setLabels("Spektra CUDA Probe","Spektra CUDA Probe","Spektra CUDA Probe");
    d.setPluginGrouping("SpektraLab Tests");
    d.addSupportedContext(OFX::eContextFilter);
    d.addSupportedBitDepth(OFX::eBitDepthFloat);
    d.setSupportsTiles(false);
    d.setSupportsMultiResolution(false);
    d.setRenderThreadSafety(OFX::eRenderFullySafe);
    d.getPropertySet().propSetString("OfxImageEffectPropCudaRenderSupported", "true", false);
    d.getPropertySet().propSetString("OfxImageEffectPropCudaStreamSupported", "true", false);
}
void ProbeFactory::describeInContext(OFX::ImageEffectDescriptor& d, OFX::ContextEnum) {
    for (const char* name : {kOfxImageEffectSimpleSourceClipName, kOfxImageEffectOutputClipName}) {
        auto clip = d.defineClip(name);
        clip->addSupportedComponent(OFX::ePixelComponentRGBA);
        clip->setSupportsTiles(false);
    }
}
OFX::ImageEffect* ProbeFactory::createInstance(OfxImageEffectHandle h, OFX::ContextEnum) { return new Probe(h); }
}
namespace OFX { namespace Plugin {
void getPluginIDs(OFX::PluginFactoryArray& ids) {
    static ProbeFactory factory("com.spektralab.probe.cuda", 1, 0);
    ids.push_back(&factory);
}
}}
