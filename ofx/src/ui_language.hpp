#pragma once
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#ifdef _WIN32
#include <windows.h>
#endif
namespace spektralab { namespace ofx { namespace ui {
inline std::string render_info(const char* method, bool zh) {
    const char* text;
    if (!method)
        text = zh ? u8"尚无成功渲染记录" : "No completed render yet";
    else if (!std::strcmp(method, "cuda-vulkan"))
        text = zh ? u8"上次渲染使用 CUDA 与 Vulkan 显存直传" : "Last render used CUDA–Vulkan device transfer";
    else if (!std::strcmp(method, "cuda-staged"))
        text = zh ? u8"上次渲染通过主存中转 CUDA 图像" : "Last render staged CUDA images through host memory";
    else
        text = zh ? u8"上次渲染使用主存图像和 Vulkan 引擎" : "Last render used host images and the Vulkan engine";
    return std::string("FilmWeave OFX " SPK_OFX_VERSION_TEXT "\n") + text + "\n";
}

// Resolve stores its UI choice separately from the Windows UI language.
// Only "auto" follows Windows; every other non-Chinese choice is English.
inline bool chinese_language(std::string value, bool system_chinese) {
    value.erase(std::remove_if(value.begin(), value.end(), [](unsigned char c) { return std::isspace(c); }), value.end());
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (value == "auto") return system_chinese;
    return value == "zh" || value.compare(0, 3, "zh-") == 0 || value.compare(0, 3, "zh_") == 0 ||
        value == "chs" || value == "cht" || value.find("chinese") != std::string::npos ||
        value == u8"中文" || value == u8"简体中文" || value == u8"繁體中文";
}
inline bool chinese_preferences(const std::string& xml, bool system_chinese) {
    const auto begin = xml.find("<Language>");
    if (begin == std::string::npos) return false;
    const auto end = xml.find("</Language>", begin + 10);
    if (end == std::string::npos) return false;
    return chinese_language(xml.substr(begin + 10, end - begin - 10), system_chinese);
}
inline bool resolve_chinese(const std::string& host) {
    if (host.find("Resolve") == std::string::npos) return false;
#ifdef _WIN32
    wchar_t roaming[32768];
    const DWORD n = GetEnvironmentVariableW(L"APPDATA", roaming, DWORD(sizeof roaming / sizeof *roaming));
    if (!n || n >= sizeof roaming / sizeof *roaming) return false;
    const std::wstring path = std::wstring(roaming) + L"\\Blackmagic Design\\DaVinci Resolve\\Preferences\\config.user.xml";
    std::ifstream input(path.c_str(), std::ios::binary);
    if (!input) return false;
    std::stringstream data; data << input.rdbuf();
    return chinese_preferences(data.str(), PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE);
#else
    return false;
#endif
}
struct Text { const char* id; const char* en; const char* zh; const char* hint_en; const char* hint_zh; };
inline const Text* texts(size_t& count) {
    static const Text rows[] = {
        {"working_color_space", "Input / Output Space", u8"输入／输出空间", "Match both the primaries and gamma at this node. DWG uses DaVinci Intermediate. Rec.2020 and Rec.709 use Linear.", u8"与节点的实际色域和伽马一致。DWG 使用 DaVinci Intermediate，Rec.2020 和 Rec.709 使用 Linear。"},
        {"scan_gamut", "Print Scan", u8"印相扫描", "Grading skips CAM16 gamut and lightness compression and forces float32. Follow and Desktop sRGB keep CAM16. All modes keep the film and paper curves.", u8"调色优先跳过 CAM16 色域与亮度压缩，强制浮点输出。跟随工作空间与匹配桌面版 sRGB 保留 CAM16。各模式均保留胶片和相纸曲线。"},
        {"output_precision", "Output Precision", u8"输出精度", "DWG, Grading or Highlight Extension always uses float32. In the other modes Auto retains the legacy 0-1 16-bit conversion. Choose Always Float32 for extended range.", u8"DWG、调色优先或开启高光延展时始终输出浮点 32 位。其他组合在自动模式下沿用传统 16 位转换并限制到 0～1。需要保留负值和超白时选始终浮点。"},
        {"color_wiring_guide", "CST / Color Management Guide", u8"CST／色彩管理接线说明", "Read before connecting transforms.", u8"连接色彩变换前请阅读。"},
        {"check_color_wiring", "Check Input / CST Guide", u8"检查输入／CST 接线", "Shows the last transfer path and checks 81 input samples. Cannot identify a CST or gamma from pixels.", u8"显示上次渲染的传输方式，检查输入格式和 81 个采样点。无法从像素判定真实色域、伽马或 CST 设置。"},
        {"shoot_group", "Shoot / Negative", u8"拍摄／负片", "Changes here require a new negative.", u8"此组修改需要重新生成负片。"},
        {"film_stock", "Film Stock", u8"胶片型号", "Measured negative profile; changing it re-renders the negative.", u8"测量型负片配置；切换后重新生成负片。"},
        {"resolved_print_stock", "Actual Print Material", u8"实际印相材料", "The paper or print film currently used by this effect. Change it under Print.", u8"当前实际使用的相纸或印相正片。可在「印相」组中选择。"},
        {"exposure_compensation_ev", "Film Exposure (EV)", u8"胶片曝光（EV）", "Manual exposure before the film curve. For final brightness and contrast, grade after this effect.", u8"手动改变胶片曲线上的曝光位置，会影响反差。成片亮度和影调请在后置节点调整。"},
        {"halation_active", "Halation", u8"光晕（Halation）", "Film halation and emulsion scatter; requires a new negative.", u8"胶片背反射光晕与乳剂散射；修改后重新生成负片。"},
        {"halation_amount", "Halo Area / Range (x)", u8"光晕面积／范围（倍）", "Back-reflection area: 1 is stock default. Radius follows sqrt(value); energy changes with area. Zero removes back-reflection, not emulsion scatter.", u8"背反射面积倍率：1 为胶片默认。半径按倍率平方根变化，能量随面积变化。0 移除背反射光晕，乳剂散射仍保留。"},
        {"halation_boost_ev", "Highlight Boost (EV)", u8"高光增强（EV）", "Boost before halation also changes highlight cores. Zero preserves the existing render; this is not halo opacity.", u8"光晕前的高光增强，也会改变高光核心。0 保留原有表现；此项并非独立光晕透明度。"},
        {"halation_scatter_amount", "Emulsion Scatter Amount", u8"乳剂散射强度", "1 preserves the model; 0 removes scatter. Separate from halo area. Halation switch disables both.", u8"1 保留原有模型，0 移除散射。与光晕面积独立；光晕总开关同时控制两者。"},
        {"print_group", "Print", u8"印相", "Changes reuse the cached negative.", u8"此组修改复用缓存负片，仅重新印相。"},
        {"print_stock", "Print Stock", u8"相纸／正片型号", "Match Film Profile follows the film's reference print material. Choose a named material to keep that print when changing film.", u8"「匹配胶片的印相材料」跟随胶片的数据配置。选定具体材料后，切换胶片时会继续使用该材料。"},
        {"highlight_extension_ev", "Highlight Extension (EV)", u8"高光延展（档）", "Gradually lifts bright print tones above twice middle grey. Zero preserves the original scan. Positive values force float32. Roll off superwhites downstream.", u8"印相亮度超过中灰两倍后逐渐提亮，数值为最大提亮档数。0 保留原扫描结果。开启时强制浮点 32 位，请在后置节点压回超白。"},
        {"print_exposure", "Print Exposure", u8"印相曝光", "SMALLER values print BRIGHTER; LARGER values print DARKER. Reuses the negative.", u8"数值越小，印相越亮；数值越大，印相越暗。复用负片。"},
        {"y_filter_shift", "Yellow Filter (Blue / Warm)", u8"黄色滤色片（蓝／暖）", "Physical enlarger offset, +/-40 CC. Positive prints bluer/cooler; negative warmer. Neutral 0. Reuses the negative.", u8"物理放大机黄色滤色偏移，范围 ±40 CC。正值偏蓝／冷，负值偏暖；0 为中性，复用负片。"},
        {"m_filter_shift", "Magenta Filter (Green / Magenta)", u8"洋红滤色片（绿／洋红）", "Physical enlarger offset, +/-40 CC. Positive prints greener; negative more magenta. May change brightness. Neutral 0.", u8"物理放大机洋红滤色偏移，范围 ±40 CC。正值偏绿，负值偏洋红；也可能改变亮度，0 为中性。"},
    };
    count = sizeof rows / sizeof *rows; return rows;
}
inline const char* matching_print_label(bool zh) {
    return zh ? u8"匹配胶片的印相材料" : "Match Film Profile";
}
inline const char* scan_gamut_label(int choice, bool zh) {
    if (choice == 0) return zh ? u8"跟随工作空间" : "Follow Working Space";
    if (choice == 1) return zh ? u8"匹配桌面版 sRGB" : "Match Desktop sRGB";
    return zh ? u8"调色优先（浮点，关闭 CAM16）" : "Grading (Float32, CAM16 Off)";
}
inline const char* precision_label(int choice, bool zh) {
    if (choice == 0) return zh ? u8"自动（DWG 或调色优先用浮点）" : "Auto (Float32 for DWG or Grading)";
    return zh ? u8"始终浮点 32 位" : "Always Float32";
}
inline const char* working_label(int choice, bool zh) {
    if (choice == 0) return zh ? u8"Rec.2020（线性）" : "Rec.2020 (Linear)";
    if (choice == 1) return zh ? u8"Rec.709／sRGB（线性，传统）" : "Rec.709 / sRGB (Linear, legacy)";
    return "DaVinci Wide Gamut / DaVinci Intermediate";
}
inline const char* guide(bool zh) {
    return zh ?
        u8"节点已在 DWG／Intermediate 时直接选该空间，无需前后 CST。\n"
        u8"手动 YRGB 可先用 CST 将素材转到所选空间，再接胶片、调色、输出 CST。Rec.2020 与 Rec.709 两种模式都用 Linear。\n"
        u8"RCM／ACES 请以节点实际空间为准，避免重复输出变换。\n"
        u8"胶片曝光会改变反差。选择调色优先可保留未做 CAM16 压缩的印相结果，亮度和影调可在后置节点调整。" :
        "If the node already uses DWG / Intermediate, select that space directly. No extra CST is needed.\n"
        "Manual YRGB: source CST to the selected space, film, grading, then output CST. Rec.2020 and Rec.709 modes both require Linear gamma.\n"
        "In RCM / ACES match the actual node space and avoid duplicate output transforms.\n"
        "Film exposure changes contrast. Select Grading to skip CAM16 compression and adjust brightness and tone downstream.";
}
}}}
