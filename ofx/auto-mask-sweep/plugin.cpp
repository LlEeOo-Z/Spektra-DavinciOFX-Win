#include "ofxsImageEffect.h"
#include "sweep.hpp"
#include <memory>
#include <vector>

namespace {
using namespace OFX;
class Sweep : public ImageEffect {
    Clip *src, *dst;
    ChoiceParam *direction;
    IntParam *duration, *offset;
    DoubleParam *feather, *start;
    BooleanParam *invert;
public:
    explicit Sweep(OfxImageEffectHandle h) : ImageEffect(h),
        src(fetchClip(kOfxImageEffectSimpleSourceClipName)),
        dst(fetchClip(kOfxImageEffectOutputClipName)),
        direction(fetchChoiceParam("direction")), duration(fetchIntParam("durationFrames")),
        offset(fetchIntParam("offsetFrames")), feather(fetchDoubleParam("feather")),
        start(fetchDoubleParam("start")), invert(fetchBooleanParam("invert")) {}

    void changedParam(const InstanceChangedArgs& args, const std::string& name) override {
        if (name == "captureStart") start->setValue(args.time);
    }

    void getClipPreferences(ClipPreferencesSetter& prefs) override {
        prefs.setOutputFrameVarying(true); // Still images animate too.
        prefs.setOutputPremultiplication(eImagePreMultiplied);
    }

    void render(const RenderArguments& args) override {
        const double t = args.time;
        std::unique_ptr<Image> input(src->fetchImage(t)), output(dst->fetchImage(t));
        if (!input || !output) throwSuiteStatusException(kOfxStatFailed);
        for (Image* image : {input.get(), output.get()}) {
            if (image->getPixelDepth() != eBitDepthFloat || image->getPixelComponents() != ePixelComponentRGBA)
                throwSuiteStatusException(kOfxStatErrImageFormat);
        }
        const auto rod = output->getRegionOfDefinition(); // Pixel coordinates at render scale, across all tiles.
        const auto bounds = output->getBounds();
        const auto win = args.renderWindow;
        const int left = std::max(bounds.x1, win.x1), right = std::min(bounds.x2, win.x2);
        if (right <= left || rod.x2 <= rod.x1) return;
        const double progress = sweep::progress(t, start->getValue(), offset->getValue(), duration->getValue());
        const auto association = input->getPreMultiplication();
        const auto inputAlpha = association == eImageOpaque ? sweep::Alpha::opaque :
            association == eImagePreMultiplied ? sweep::Alpha::premultiplied : sweep::Alpha::straight;
        const bool premultipliedOutput = output->getPreMultiplication() != eImageUnPreMultiplied;
        int dir = 0;
        direction->getValue(dir);
        const bool reverseMask = invert->getValue();
        const double softness = feather->getValue() / 100.0;
        std::vector<float> weights(right - left);
        for (int x = left; x < right; ++x) {
            double u = (x + 0.5 - rod.x1) / (double(rod.x2) - rod.x1);
            weights[x - left] = sweep::mask(u, progress, softness, dir == 1, reverseMask);
        }
        const auto sourceBounds = input->getBounds();
        for (int y = std::max(win.y1, bounds.y1); y < std::min(win.y2, bounds.y2); ++y) {
            if (abort()) return;
            auto* out = static_cast<float*>(output->getPixelAddress(left, y));
            const int first = std::max(left, sourceBounds.x1);
            auto* in = static_cast<const float*>(input->getPixelAddress(first, y));
            for (int x = left; x < right; ++x, out += 4) {
                if (in && x >= first && x < sourceBounds.x2) {
                    sweep::pixel(in, out, weights[x - left], inputAlpha, premultipliedOutput);
                    in += 4;
                } else std::fill_n(out, 4, 0.0f);
            }
        }
    }
};

mDeclarePluginFactory(SweepFactory, {}, {});
void SweepFactory::describe(ImageEffectDescriptor& d) {
    const char* label = u8"自动扫动蒙版 2 (Auto Mask Sweep)";
    d.setLabels(label, label, label);
    d.setPluginGrouping("SpektraLab");
    d.addSupportedContext(eContextFilter);
    d.addSupportedContext(eContextGeneral);
    d.addSupportedBitDepth(eBitDepthFloat);
    d.setSupportsTiles(true);
    d.setHostFrameThreading(true);
    d.setRenderThreadSafety(eRenderFullySafe);
}

void SweepFactory::describeInContext(ImageEffectDescriptor& d, ContextEnum) {
    for (auto name : {kOfxImageEffectSimpleSourceClipName, kOfxImageEffectOutputClipName}) {
        auto* clip = d.defineClip(name);
        clip->addSupportedComponent(ePixelComponentRGBA);
        clip->setSupportsTiles(true);
    }
    auto* page = d.definePageParam("Controls");
    auto* dir = d.defineChoiceParam("direction");
    dir->setLabel(u8"扫动方向");
    dir->appendOption(u8"左 → 右");
    dir->appendOption(u8"右 → 左");
    dir->setDefault(0);
    dir->setAnimates(false);
    page->addChild(*dir);
    auto number = [&](const char* id, const char* label, double value, double lo, double hi,
                      double displayLo, double displayHi, const char* hint) {
        auto* p = d.defineDoubleParam(id);
        p->setLabel(label);
        p->setHint(hint);
        p->setDefault(value);
        p->setRange(lo, hi);
        p->setDisplayRange(displayLo, displayHi);
        p->setDigits(3);
        p->setAnimates(false);
        page->addChild(*p);
    };
    auto frames = [&](const char* id, const char* label, int initial, int min, int displayMin, const char* hint) {
        auto* p = d.defineIntParam(id);
        p->setLabel(label);
        p->setHint(hint);
        p->setDefault(initial);
        p->setRange(min, 2147483647);
        p->setDisplayRange(displayMin, 240);
        p->setAnimates(false);
        page->addChild(*p);
    };
    frames("durationFrames", u8"扫动时长（帧）", 48, 1, 1, u8"开始后经过这些帧到达结束状态。");
    frames("offsetFrames", u8"起始偏移（帧）", 0, -2147483647, -240, u8"相对开始帧，正值延后，负值提前。");
    number("feather", u8"边缘羽化（画宽 %）", 0, 0, 100, 0, 100, u8"柔和过渡带占画面宽度的百分比。0 为硬边。");
    auto* inv = d.defineBooleanParam("invert");
    inv->setLabel(u8"反转蒙版");
    inv->setDefault(false);
    inv->setAnimates(false);
    page->addChild(*inv);
    number("start", u8"开始时间（OFX 宿主帧号）", 0, -2147483648., 2147483647., -1000, 1000,
           u8"默认从宿主第 0 帧开始。剪辑后可在片段首帧点击下方按钮对齐。");
    auto* capture = d.definePushButtonParam("captureStart");
    capture->setLabel(u8"用当前帧作为开始");
    capture->setHint(u8"记下播放头位置的 OFX 帧号。起始偏移仍然生效。");
    page->addChild(*capture);
}

ImageEffect* SweepFactory::createInstance(OfxImageEffectHandle h, ContextEnum) { return new Sweep(h); }
}
namespace OFX { namespace Plugin {
void getPluginIDs(PluginFactoryArray& ids) {
    static SweepFactory factory("com.spektralab.ofx.autoMaskSweep", 2, 0);
    ids.push_back(&factory);
}
}}
