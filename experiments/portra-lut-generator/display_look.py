"""Source-anchored SDR display look applied after the material LUT."""
import torch

# Björn Ottosson's linear sRGB (BT.709 primaries) to Oklab matrices.
RGB_TO_LMS = (
    (.4122214708, .5363325363, .0514459929),
    (.2119034982, .6806995451, .1073969566),
    (.0883024619, .2817188376, .6299787005),
)
LMS_TO_LAB = (
    (.2104542553, .7936177850, -.0040720468),
    (1.9779984951, -2.4285922050, .4505937099),
    (.0259040371, .7827717662, -.8086757660),
)


def gamut_709(rgb, knee=.94):
    """Roll off chroma along a constant linear luminance direction at the gamut edge."""
    y = rgb @ rgb.new_tensor([.2126, .7152, .0722])
    y = y.unsqueeze(-1)
    d = rgb - y
    neutral = y.clamp(0, 1)
    positive = d / (1-neutral).clamp_min(1e-7)
    negative = -d / neutral.clamp_min(1e-7)
    ratio = torch.maximum(positive, negative).amax(-1, keepdim=True)
    above = (ratio-knee).clamp_min(0)
    margin = 1-knee
    scale = (knee+margin*above/(margin+above)) / ratio.clamp_min(1e-7)
    return (neutral+d*torch.where(ratio>knee, scale, 1.)).clamp(0, 1)


class NaturalLook:
    def __init__(self, to_709, tone=.68, colour=.45):
        if not 0 <= tone <= 1 or not 0 <= colour <= 1:
            raise ValueError("Look strengths must be between 0 and 1")
        self.to_709 = to_709
        self.tone = tone
        self.colour = colour
        self.rgb_to_lms = to_709.new_tensor(RGB_TO_LMS).T.contiguous()
        self.lms_to_lab = to_709.new_tensor(LMS_TO_LAB).T.contiguous()
        # Invert tiny, constant matrices on host to avoid a GPU solver launch.
        self.lab_to_lms = torch.linalg.inv(self.lms_to_lab.cpu()).to(to_709.device)
        self.lms_to_rgb = torch.linalg.inv(self.rgb_to_lms.cpu()).to(to_709.device)

    def lab(self, linear_rgb):
        lms = linear_rgb @ self.rgb_to_lms
        return (lms.sign()*lms.abs().pow(1/3)) @ self.lms_to_lab

    def blend(self, source_lab, print_rgb):
        print_lab = self.lab(print_rgb)
        lightness = torch.lerp(source_lab[...,0:1], print_lab[...,0:1], self.tone)
        # Softly limit the difference in both opponent channels. This limits
        # casts on neutrals while preserving the direction of the print's hue change.
        delta = self.colour*(print_lab[...,1:] - source_lab[...,1:])
        magnitude = delta.norm(dim=-1, keepdim=True)
        chroma = source_lab[...,1:] + delta * (.025/(.025+magnitude))
        lab = torch.cat((lightness, chroma),dim=-1)
        return gamut_709(((lab @ self.lab_to_lms)**3) @ self.lms_to_rgb)

    def __call__(self, source_709, printed_2020):
        return self.blend(self.lab(gamut_709(source_709)), printed_2020 @ self.to_709)
