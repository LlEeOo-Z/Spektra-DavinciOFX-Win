#pragma once
#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <string>
#ifdef _WIN32
#include <windows.h>
#endif
namespace spektralab { namespace ofx { namespace ui {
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
        {"working_color_space", "Working Color Space", u8"工作色彩空间", "This sets the primaries of the Linear input and output. Decode the actual source gamma in the upstream CST, including encoded Rec.709 or sRGB.", u8"指定线性输入和输出的色域。请在前置 CST 按素材实际伽马解码，包括已编码的 Rec.709 或 sRGB。"},
        {"scan_gamut", "Scan Target Gamut", u8"扫描目标色域", "Choose the gamut for the print scan and CAM16 mapping. The plug-in still receives and returns the selected linear working space.", u8"指定印相扫描和 CAM16 压缩的目标色域。插件仍按所选工作空间接收和输出线性像素。"},
        {"output_precision", "Output Precision", u8"输出精度", "Float32 preserves negative/superwhite values and fine differences. Film, paper and CAM16 compression stay unchanged. Legacy 16-bit preserves existing projects.", u8"浮点 32 位保留负值、超白及细微差异；胶片、相纸和 CAM16 压缩保持原有设置。传统 16 位兼容已有工程。"},
        {"color_wiring_guide", "CST / Color Management Guide", u8"CST／色彩管理接线说明", "Read before connecting transforms.", u8"连接色彩变换前请阅读。"},
        {"check_color_wiring", "Check Input / CST Guide", u8"检查输入／CST 接线", "Checks format and 81 finite samples; cannot detect the actual CST or gamma from pixels.", u8"检查输入格式与 81 个采样点的有限值；无法从像素判定真实色域、伽马或 CST 设置。"},
        {"shoot_group", "Shoot / Negative", u8"拍摄／负片", "Changes here require a new negative.", u8"此组修改需要重新生成负片。"},
        {"film_stock", "Film Stock", u8"胶片型号", "Measured negative profile; changing it re-renders the negative.", u8"测量型负片配置；切换后重新生成负片。"},
        {"resolved_print_stock", "Actual Print Material", u8"实际印相材料", "The paper or print film currently used by this effect. Change it under Print.", u8"当前实际使用的相纸或印相正片。可在「印相」组中选择。"},
        {"auto_exposure", "Auto Exposure", u8"逐帧自动曝光", "Meters every frame. Disable for manual exposure; Camera EV still applies. Locked exposure overrides this setting.", u8"每帧重新测光。关闭后使用手动曝光，相机 EV 仍有效；曝光锁定开启时优先使用锁定值。"},
        {"meter_and_lock", "Meter Current Frame and Lock", u8"以当前帧测光并锁定", "Stop on a representative frame. Stores metered EV; Camera EV remains an additive trim. Re-meter after changing input/CST. Use separate effects for separate shots.", u8"停在代表性画面后点击。保存测光 EV，相机 EV 可继续微调。输入或 CST 改变后请重新测光；不同镜头使用独立效果实例。"},
        {"exposure_locked", "Use Locked Exposure", u8"使用锁定曝光", "Uses stored EV plus Camera EV instead of per-frame metering. Saved in the project and supports Undo.", u8"使用锁定 EV 加相机 EV，替代逐帧测光。随工程保存，支持撤销。"},
        {"locked_exposure_ev", "Locked Meter EV", u8"锁定测光 EV", "Constant shot reference EV; independent of the additional Camera EV trim.", u8"镜头固定测光值，与额外的相机 EV 微调相互独立。"},
        {"exposure_compensation_ev", "Camera Exposure Compensation (EV)", u8"相机曝光补偿（EV）", "Scene placement on the film curve; requires a new negative.", u8"调整场景在胶片曲线上的曝光位置，需要重新生成负片。"},
        {"halation_active", "Halation", u8"光晕（Halation）", "Film halation and emulsion scatter; requires a new negative.", u8"胶片背反射光晕与乳剂散射；修改后重新生成负片。"},
        {"halation_amount", "Halo Area / Range (x)", u8"光晕面积／范围（倍）", "Back-reflection area: 1 is stock default. Radius follows sqrt(value); energy changes with area. Zero removes back-reflection, not emulsion scatter.", u8"背反射面积倍率：1 为胶片默认。半径按倍率平方根变化，能量随面积变化。0 移除背反射光晕，乳剂散射仍保留。"},
        {"halation_boost_ev", "Highlight Boost (EV)", u8"高光增强（EV）", "Boost before halation also changes highlight cores. Zero preserves the existing render; this is not halo opacity.", u8"光晕前的高光增强，也会改变高光核心。0 保留原有表现；此项并非独立光晕透明度。"},
        {"halation_scatter_amount", "Emulsion Scatter Amount", u8"乳剂散射强度", "1 preserves the model; 0 removes scatter. Separate from halo area. Halation switch disables both.", u8"1 保留原有模型，0 移除散射。与光晕面积独立；光晕总开关同时控制两者。"},
        {"print_group", "Print", u8"印相", "Changes reuse the cached negative.", u8"此组修改复用缓存负片，仅重新印相。"},
        {"print_stock", "Print Stock", u8"相纸／正片型号", "Match Film Profile follows the film's reference print material. Choose a named material to keep that print when changing film.", u8"「匹配胶片的印相材料」跟随胶片的数据配置。选定具体材料后，切换胶片时会继续使用该材料。"},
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
    return zh ? u8"匹配桌面版 sRGB" : "Match Desktop sRGB";
}
inline const char* guide(bool zh) {
    return zh ? u8"手动 DaVinci YRGB：在前置 CST 指定素材实际色域与伽马，输出 Rec.2020／Linear，再接 SpektraLab。后置 CST 从 Rec.2020／Linear 转到交付空间。\nRCM／ACES：从节点实际工作空间转到所选线性空间，出插件后转回节点工作空间，再由项目执行输出变换。\n传统模式前后使用 Rec.709 色域与 Linear 伽马。相机 Log、已编码的 Rec.709 和 sRGB 都需要先解码。格式检查只验证浮点数据。\n浮点输出保留印相后超出 0～1 的值，CAM16 色域与亮度压缩仍生效。" :
        "Manual DaVinci YRGB: set the source's actual gamut and gamma in the upstream CST and output Rec.2020 / Linear into SpektraLab. Use a downstream CST from Rec.2020 / Linear to the delivery space.\nRCM / ACES: convert the actual node working space to the selected linear space, then back so the project can handle the output transform.\nLegacy uses Rec.709 primaries with Linear gamma at both ends. Decode camera log and encoded Rec.709 or sRGB before the plugin. The format check only verifies float data.\nFloat32 retains print output outside 0-1. CAM16 gamut and lightness compression still apply.";
}
}}}
