# -*- coding: utf-8 -*-
"""为 COLOR-SCIENCE-PRIMER.zh-CN.md 生成教学插图。
数据出处：CIE 1931 CMF 采用 Wyman 2013 解析拟合；
Portra 400 曲线与灵敏度来自 engine/resources/profiles/kodak_portra_400.json。
"""
import json
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import Polygon, FancyBboxPatch, FancyArrowPatch

plt.rcParams["font.sans-serif"] = ["Microsoft YaHei", "Noto Sans SC"]
plt.rcParams["axes.unicode_minus"] = False
plt.rcParams["figure.dpi"] = 170
plt.rcParams["savefig.dpi"] = 170
plt.rcParams["axes.edgecolor"] = "#999999"
plt.rcParams["axes.linewidth"] = 0.8

OUT = r"D:\project\SpektraLab-main\docs\color-primer-figures"
C_R, C_G, C_B, C_ACC, C_GRAY = "#c23b3b", "#2f9e44", "#3465d9", "#e8a13d", "#8a8a8a"
GRID = dict(color="#dddddd", linewidth=0.7)


def save(fig, name):
    fig.savefig(OUT + "\\" + name, bbox_inches="tight", facecolor="white")
    plt.close(fig)
    print("saved", name)


# ---------- 公共数据：CIE 1931 CMF（Wyman 2013 解析拟合） ----------
def _g(x, mu, s1, s2):
    s = np.where(x < mu, s1, s2)
    return np.exp(-0.5 * ((x - mu) / s) ** 2)


lam = np.arange(380, 781, 1.0)
xbar = 1.056 * _g(lam, 599.8, 37.9, 31.0) + 0.362 * _g(lam, 442.0, 16.0, 26.7) - 0.065 * _g(lam, 501.1, 20.4, 26.2)
ybar = 0.821 * _g(lam, 568.8, 46.9, 40.5) + 0.286 * _g(lam, 530.9, 16.3, 31.1)
zbar = 1.217 * _g(lam, 437.0, 11.8, 36.0) + 0.681 * _g(lam, 459.0, 26.0, 13.8)
_s = xbar + ybar + zbar
lx, ly = xbar / _s, ybar / _s

# LMS（Hunt–Pointer–Estevez 逆变换，仅作形状示意）
M_HPE = np.array([[1.91020, -1.11212, 0.20191], [0.37095, 0.62905, 0.0], [0.0, 0.0, 1.0]])
LMS = np.linalg.inv(M_HPE) @ np.vstack([xbar, ybar, zbar])
LMS = LMS / LMS.max(axis=1, keepdims=True)


def srgb_enc(v):
    v = np.asarray(v, float)
    return np.where(v <= 0.0031308, 12.92 * v, 1.055 * np.power(v, 1 / 2.4) - 0.055)


def pro_enc(v):
    v = np.asarray(v, float)
    return np.where(v < 1 / 512, 16 * v, np.power(v, 1 / 1.8))


# ============================================================
# fig00：两次成像总览（第零章 0.4）
# ============================================================
fig, ax = plt.subplots(figsize=(6.9, 1.9))
ax.axis("off"); ax.set_xlim(0, 10); ax.set_ylim(0, 3)
steps = [
    ("场景光", "照片文件\n（线性 RGB）", "#f2f2f2"),
    ("第一次成像", "虚拟胶片\n曝光 + 显影", "#dbe7f7"),
    ("负片", "染料密度\n（越亮越黑）", "#f2f2f2"),
    ("第二次成像", "放大机 + 相纸\n曝光 + 显影", "#dbe7f7"),
    ("扫描", "染料 → XYZ\n→ 编码 RGB", "#f2f2f2"),
]
x = 0.2
for i, (t, s, fc) in enumerate(steps):
    ax.add_patch(FancyBboxPatch((x, 0.7), 1.62, 1.5, boxstyle="round,pad=0.06",
                                fc=fc, ec="#999999"))
    ax.text(x + 0.81, 1.83, t, ha="center", fontsize=10.5, weight="bold")
    ax.text(x + 0.81, 1.25, s, ha="center", fontsize=8.5, color="#555555")
    if i < len(steps) - 1:
        ax.add_patch(FancyArrowPatch((x + 1.70, 1.45), (x + 1.98, 1.45),
                                     arrowstyle="-|>", mutation_scale=13, color="#666666"))
    x += 1.98
save(fig, "fig00-two-imaging.png")


# ============================================================
# fig01：三种光源的光谱（§1.2）
# ============================================================
def planck(l, T):
    return 1.0 / (l ** 5 * (np.exp(1.4388e7 / (l * T)) - 1))


fig, ax = plt.subplots(figsize=(6.8, 3.0))
spd_d65 = planck(lam, 6500); spd_d65 /= spd_d65.max()
spd_tun = planck(lam, 2800); spd_tun /= spd_tun.max()
spd_led = 0.95 * np.exp(-((lam - 450) / 17) ** 2) + 0.55 * np.exp(-((lam - 580) / 65) ** 2)
spd_led /= spd_led.max()
ax.plot(lam, spd_d65, color=C_GRAY, lw=2, label="黑体 6500 K（近似 D65）")
ax.plot(lam, spd_tun, color=C_ACC, lw=2, label="黑体 2800 K（钨丝灯）")
ax.plot(lam, spd_led, color=C_B, lw=2, ls="--", label="白光 LED（示意：蓝峰 + 黄色荧光）")
ax.set_xlabel("波长 λ（nm）"); ax.set_ylabel("相对能量（各自峰值 = 1）")
ax.set_xlim(380, 780); ax.set_ylim(0, 1.05)
ax.grid(**GRID); ax.legend(fontsize=8.5, loc="upper right")
ax.annotate("钨丝灯短波少 → 偏橙", xy=(430, spd_tun[lam == 430][0]), xytext=(505, 0.60),
            fontsize=8.5, color=C_ACC,
            arrowprops=dict(arrowstyle="->", color=C_ACC, lw=1))
save(fig, "fig01-source-spectra.png")


# ============================================================
# fig02：三种锥细胞的响应曲线（§2.2）
# ============================================================
fig, ax = plt.subplots(figsize=(6.8, 3.0))
ax.plot(lam, LMS[0], color=C_R, lw=2, label="L 锥（长波，峰值 ≈560 nm）")
ax.plot(lam, LMS[1], color=C_G, lw=2, label="M 锥（中波，峰值 ≈530 nm）")
ax.plot(lam, LMS[2], color=C_B, lw=2, label="S 锥（短波，峰值 ≈420 nm）")
ax.set_xlabel("波长 λ（nm）"); ax.set_ylabel("相对灵敏度")
ax.set_xlim(380, 780); ax.set_ylim(0, 1.05)
ax.grid(**GRID); ax.legend(fontsize=8.5)
ax.text(0.98, 0.30, "眼睛的三个输出：\nL = ∫ 光(λ)·响应L(λ) dλ\nM = ∫ 光(λ)·响应M(λ) dλ\nS = ∫ 光(λ)·响应S(λ) dλ",
        transform=ax.transAxes, ha="right", fontsize=8.5,
        bbox=dict(boxstyle="round,pad=0.4", fc="#f7f7f7", ec="#cccccc"))
save(fig, "fig02-cones.png")


def gauss(c, w):
    return np.exp(-((lam - c) / w) ** 2)


# ============================================================
# fig03：同色异谱（§2.3）——构造两条光谱使 LMS 相同
# 原理：取一条高频振荡 v，把它在 L̄/M̄/S̄ 三个方向上的投影减掉，
# 剩下的部分对三个积分都无贡献；B = A + v 即与 A 严格同色异谱。
# ============================================================
# 方案：用三条窄带高斯（三原色混合）精确匹配 A 的三个积分。
# 三个未知数、三个方程，可以精确求解；搜索一组全正解。
specA = gauss(577, 20)
rows = LMS                                        # 3 × N
best = None
import itertools
for cmb in itertools.combinations([480, 500, 520, 540, 560, 580, 600, 620, 640, 660], 3):
    basis = np.vstack([gauss(c, 13) for c in cmb])
    Mmat = LMS @ basis.T
    if np.linalg.cond(Mmat) > 1e4:
        continue
    w = np.linalg.solve(Mmat, LMS @ specA)
    if np.all(w > 0):
        score = w.max() / w.min()
        if best is None or score < best[0]:
            best = (score, cmb, w)
assert best is not None, "no positive metamer mixture found"
_, centers, w = best
specB = w @ np.vstack([gauss(c, 13) for c in centers])
specA_n = specA / specA.max()
specB_n = specB / specA.max()          # 与 A 同一尺度：整体亮度差异不属于"颜色"差异

fig, axes = plt.subplots(1, 2, figsize=(6.9, 2.9), gridspec_kw={"width_ratios": [1.45, 1]})
ax = axes[0]
ax.plot(lam, specA_n, color=C_ACC, lw=2, label="光谱 A：577 nm 附近的窄峰（像黄色 LED）")
ax.plot(lam, specB_n, color=C_B, lw=1.8, ls="--",
        label="光谱 B：三条窄带光按权重混合（像显示器调色）")
for i, (c, wi) in enumerate(zip(centers, w)):
    h = wi / specA.max()
    ax.annotate(f"{c} nm ×{wi:.2f}", xy=(c, h), xytext=(c + 12, h + 0.08 + 0.28 * (i == 2)),
                fontsize=8, color=C_B, arrowprops=dict(arrowstyle="->", color=C_B, lw=0.8))
ax.set_xlabel("波长 λ（nm）"); ax.set_ylabel("相对能量（同一尺度）")
ax.set_xlim(380, 780); ax.set_ylim(0, 1.75); ax.grid(**GRID); ax.legend(fontsize=8, loc="upper left")
ax = axes[1]
xpos = np.arange(3)
la = LMS @ specA_n; lb = LMS @ specB_n
scale = la.max()
ax.bar(xpos - 0.18, la / scale, 0.34, color=C_ACC, label="A 的三刺激")
ax.bar(xpos + 0.18, lb / scale, 0.34, color=C_B, label="B 的三刺激")
for i in range(3):
    ax.text(i, max(la[i], lb[i]) / scale + 0.05, f"Δ={abs(la[i]-lb[i])/scale:.2%}",
            ha="center", fontsize=8, color="#666666")
ax.set_xticks(xpos); ax.set_xticklabels(["L", "M", "S"])
ax.set_ylabel("三刺激值（同一尺度归一化）"); ax.set_ylim(0, 1.25); ax.legend(fontsize=8)
fig.suptitle("两条完全不同的光谱，三个积分结果几乎一样 —— 同色异谱（本图按公式构造）", fontsize=10, y=1.02)
save(fig, "fig03-metamerism.png")


# ============================================================
# fig04：xy 色度图 + 色域三角形（§3.3 / §3.5）
# ============================================================
fig, ax = plt.subplots(figsize=(6.6, 5.6))
horseshoe = np.column_stack([np.r_[lx, 0.0], np.r_[ly, 0.0]])
ax.add_patch(Polygon(np.column_stack([lx, ly]), closed=True, fc="#f4f4f4", ec="none"))
ax.plot(np.r_[lx, lx[0]], np.r_[ly, ly[0]], color="#333333", lw=1.4)
ax.plot([lx[0], lx[-1]], [ly[0], ly[-1]], color="#333333", lw=1.4)
ax.annotate("光谱轨迹\n（单色光）", xy=(lx[160], ly[160]), xytext=(0.40, 0.78),
            fontsize=9, arrowprops=dict(arrowstyle="->", color="#666666", lw=1))
ax.annotate("紫线\n（红+蓝混合）", xy=((lx[0] + lx[-1]) / 2, ly[-1] - 0.015), xytext=(0.14, 0.03),
            fontsize=9, arrowprops=dict(arrowstyle="->", color="#666666", lw=1))
for wl_nm in (480, 520, 560, 600, 650):
    i = wl_nm - 380
    ax.plot(lx[i], ly[i], "o", ms=3.5, color="#333333")
    ax.text(lx[i] + 0.008, ly[i] + 0.012, f"{wl_nm}", fontsize=8, color="#333333")
triangles = [
    ("sRGB", [(0.640, 0.330), (0.300, 0.600), (0.150, 0.060)], C_B, (0.225, 0.155)),
    ("Display P3", [(0.680, 0.320), (0.265, 0.690), (0.150, 0.060)], C_G, (0.46, 0.66)),
    ("ProPhoto", [(0.7347, 0.2653), (0.1596, 0.8404), (0.0366, 0.0001)], C_R, (0.05, 0.72)),
]
for name, pts, col, labpos in triangles:
    pts = pts + [pts[0]]
    xs, ys = zip(*pts)
    ax.plot(xs, ys, color=col, lw=1.8)
    ax.fill(xs, ys, color=col, alpha=0.05)
    ax.text(*labpos, name, color=col, fontsize=10, weight="bold")
for name, (wx, wy), col, tx, ty in [("D65", (0.31271, 0.32902), C_GRAY, 0.238, 0.278),
                                     ("D50", (0.34567, 0.35850), C_ACC, 0.358, 0.372)]:
    ax.plot(wx, wy, "*", ms=13, color=col, mec="white", mew=0.6)
    ax.text(tx, ty, name, fontsize=9, color=col)
ax.text(0.350, 0.318, "E (1/3, 1/3)", fontsize=7, color="#999999", ha="left")
ax.plot(1 / 3, 1 / 3, "+", ms=8, color="#999999")
ax.set_xlabel("x"); ax.set_ylabel("y")
ax.set_xlim(0, 0.85); ax.set_ylim(0, 0.9)
ax.set_aspect("equal"); ax.grid(**GRID)
save(fig, "fig04-chromaticity.png")


# ============================================================
# fig05：传递函数与 8 bit 码值分配（§4.4–4.6）
# ============================================================
fig, axes = plt.subplots(1, 2, figsize=(6.9, 2.9))
v = np.linspace(0, 1, 500)
ax = axes[0]
ax.plot(v, v, color="#aaaaaa", lw=1.5, ls=":", label="线性（不编码）")
ax.plot(v, srgb_enc(v), color=C_B, lw=2, label="sRGB 编码")
ax.plot(v, pro_enc(v), color=C_R, lw=2, ls="--", label="ProPhoto 编码（γ1.8 + 线性 toe）")
ax.set_xlabel("线性光值"); ax.set_ylabel("文件里的编码值")
ax.set_xlim(0, 1); ax.set_ylim(0, 1.02); ax.grid(**GRID); ax.legend(fontsize=8, loc="upper left")
ax = axes[1]
ev = np.arange(-8, 0.01, 0.05)
L = 2 ** ev
ax.plot(ev, 255 * L, color="#aaaaaa", lw=1.8, ls=":", label="线性编码")
ax.plot(ev, 255 * srgb_enc(L), color=C_B, lw=2, label="sRGB 编码")
ax.axhline(1, color="#cccccc", lw=0.8)
ax.annotate("线性编码在 −4 EV 以下\n几乎分不出台阶（banding）", xy=(-5.2, 8), xytext=(-7.6, 95),
            fontsize=8.5, arrowprops=dict(arrowstyle="->", color="#666666", lw=1),
            color="#444444")
ax.set_xlabel("相对白点的曝光档（EV）"); ax.set_ylabel("8-bit 码值（0–255）")
ax.set_xlim(-8, 0); ax.set_ylim(0, 260); ax.grid(**GRID); ax.legend(fontsize=8, loc="upper left")
save(fig, "fig05-transfer.png")


# ============================================================
# fig06：色域裁剪 vs 压缩（§5.5）
# ============================================================
fig, ax = plt.subplots(figsize=(6.6, 3.2))
J = np.linspace(0, 1, 300)
cmax = 0.42 * np.sin(np.pi * np.clip(J, 0, 1)) ** 0.8 + 0.04
ax.plot(J, cmax, color="#333333", lw=2)
ax.fill_between(J, 0, cmax, color="#f0f0f0")
ax.text(0.5, 0.19, "目标色域内", ha="center", fontsize=10, color="#888888")
ax.text(0.5, 0.50, "目标色域外（印不出来 / 显示不了）", ha="center", fontsize=10, color="#aaaaaa")
j0 = 0.72
c0 = np.interp(j0, J, cmax)
c_orig = c0 * 1.55
ax.plot([j0, j0], [c0 * 0.25, c_orig], color=C_B, lw=1, ls=":", alpha=0.6)
ax.plot(j0, c_orig, "o", color=C_B, ms=8)
ax.text(j0 + 0.015, c_orig, "原始颜色（超色域）", color=C_B, fontsize=9, va="center")
ax.plot(j0, c0, "s", color=C_R, ms=8)
ax.text(j0 + 0.015, c0 + 0.012, "裁剪 clip：直接切到边界\n（丢细节、相邻色被拉平）", color=C_R, fontsize=8.5, va="center")
c_comp = c0 * 0.86
ax.plot(j0, c_comp, "^", color=C_G, ms=9)
ax.text(j0 - 0.015, c_comp - 0.055, "压缩 compress：\n按 knee 曲线平滑挤回\n（保色相，CAM16-UCS）", color=C_G, fontsize=8.5, ha="right", va="center")
ax.set_xlabel("明度 J′"); ax.set_ylabel("彩度 C")
ax.set_xlim(0, 1); ax.set_ylim(0, 0.62)
ax.set_xticks([]); ax.set_yticks([]); ax.grid(**GRID)
save(fig, "fig06-gamut-map.png")


# ============================================================
# fig07：密度与透射率 + 风格化 H&D 曲线（§6.2–6.4）
# ============================================================
fig, axes = plt.subplots(1, 2, figsize=(6.9, 3.0))
ax = axes[0]
D = np.linspace(0, 3, 300)
ax.plot(D, 100 * 10 ** (-D), color=C_B, lw=2.2)
ann = [(1, "D=1 → 透过 10%", (0.42, 52)), (2, "D=2 → 透过 1%", (1.28, 20)), (3, "D=3 → 透过 0.1%", (2.12, 8))]
for d, lab, tp in ann:
    ax.plot(d, 100 * 10 ** (-d), "o", color=C_ACC, ms=6)
    ax.annotate(lab, xy=(d, 100 * 10 ** (-d)), xytext=tp,
                fontsize=8.5, arrowprops=dict(arrowstyle="->", color="#888888", lw=0.9))
ax.set_xlabel("密度 D"); ax.set_ylabel("透光率 T（%）")
ax.set_xlim(0, 3); ax.set_ylim(0, 105); ax.grid(**GRID)
ax = axes[1]
def hd_curve(x):
    return 0.12 + 1.18 / (1 + np.exp(-(x + 0.45) * 2.6))
x = np.linspace(-3, 1.4, 400)
y = hd_curve(x)
ax.plot(x, y, color=C_B, lw=2.4)
ax.fill_between(x, 0, y, color=C_B, alpha=0.05)
ax.axvline(0, color="#cccccc", lw=0.9, ls="--")
ax.plot(0, hd_curve(0), "o", color=C_ACC, ms=7)
ax.annotate("18% 灰的约定位置\nlogE = 0", xy=(0, hd_curve(0)), xytext=(-2.75, 1.02),
            fontsize=8.5, arrowprops=dict(arrowstyle="->", color="#888888", lw=0.9))
xm = np.linspace(-1.1, 0.3, 10)
ym = hd_curve(-0.4) + 0.83 * (xm + 0.4)
ax.plot(xm, ym, color=C_R, lw=1.4, ls="--")
ax.text(-0.75, 0.58, "直线段斜率 = γ\n（对比度）", color=C_R, fontsize=8.5)
ax.text(-2.55, 0.30, "toe·趾部\n（暗部被压缩）", fontsize=8.5, color="#555555")
ax.text(0.42, 1.05, "shoulder·肩部\n（高光饱和）", fontsize=8.5, color="#555555")
ax.set_xlabel("log$_{10}$ 曝光（logE）"); ax.set_ylabel("密度 D")
ax.set_xlim(-3, 1.4); ax.set_ylim(0, 1.35); ax.grid(**GRID)
save(fig, "fig07-density-curve.png")


# ============================================================
# fig08：Portra 400 实测特性曲线（§6.4「曲线是测出来的」）
# ============================================================
prof = json.load(open(r"D:\project\SpektraLab-main\engine\resources\profiles\kodak_portra_400.json", encoding="utf-8"))
le = np.array(prof["data"]["log_exposure"], float)
dc = np.array(prof["data"]["density_curves"], float)
fig, ax = plt.subplots(figsize=(6.6, 3.2))
cols = [C_R, C_G, C_B]
labs = ["R 层（青染料）", "G 层（品红染料）", "B 层（黄染料）"]
for c in range(3):
    ax.plot(le, dc[:, c], color=cols[c], lw=1.8, label=labs[c])
ax.axvline(0, color="#bbbbbb", lw=0.9, ls="--")
ax.plot(0, np.interp(0, le, dc[:, 0]), "o", color=cols[0], ms=6)
ax.plot(0, np.interp(0, le, dc[:, 1]), "o", color=cols[1], ms=6)
ax.plot(0, np.interp(0, le, dc[:, 2]), "o", color=cols[2], ms=6)
ax.text(0.06, 0.30, "logE = 0（18% 灰约定）\nD ≈ 0.69 / 0.70 / 0.86", fontsize=8.5, color="#444444")
ax.set_xlabel("log$_{10}$ 曝光（profile 自带采样，256 点）"); ax.set_ylabel("染料密度 D")
ax.set_xlim(-3, 4); ax.grid(**GRID); ax.legend(fontsize=8.5, loc="lower right")
ax.set_title("Kodak Portra 400 的实测 D-logE 曲线（数据源：engine/resources/profiles/kodak_portra_400.json）", fontsize=9)
save(fig, "fig08-portra-curve.png")


# ============================================================
# fig09：Portra 400 三层光谱灵敏度（§7.2–7.4，真实数据）
# ============================================================
lsens = np.array(prof["data"]["log_sensitivity"], float)
S = 10 ** lsens
S = S / S.max(axis=0, keepdims=True)
wls = np.array(prof["data"]["wavelengths"], float)
fig, ax = plt.subplots(figsize=(6.8, 3.1))
for c in range(3):
    ax.plot(wls, S[:, c], color=cols[c], lw=2, label=labs[c])
    ax.fill_between(wls, 0, S[:, c], color=cols[c], alpha=0.10)
ax.set_xlabel("波长 λ（nm）"); ax.set_ylabel("相对灵敏度（各层峰值 = 1）")
ax.set_xlim(380, 780); ax.set_ylim(0, 1.05); ax.grid(**GRID); ax.legend(fontsize=9)
ax.set_title("三层乳剂的响应曲线大量重叠 —— 这就是为什么不能只用三个数（Portra 400 实测）", fontsize=9.5)
save(fig, "fig09-film-sensitivity.png")


# ============================================================
# fig10：主链路节点图（§8.0）
# ============================================================
fig, ax = plt.subplots(figsize=(7.2, 3.6))
ax.axis("off"); ax.set_xlim(0, 12); ax.set_ylim(0, 6.4)
row1 = ["解码", "测光/置位", "光谱上采样", "log$_{10}$", "胶片曲线", "DIR", "颗粒·光晕"]
row2 = ["放大机", "相纸曝光", "相纸曲线", "扫描→XYZ", "XYZ→RGB", "色域压缩", "CCTF→Layer 2"]
notes1 = ["RAW→线性光", "锚定 0.184", "RGB→三层曝光", "", "曝光→密度", "层间抑制", "负片质感"]
notes2 = ["光源+滤色片", "光谱积分", "第二次显影", "CMF 积分", "CAT02", "CAM16-UCS", "ProPhoto γ1.8"]
def draw_row(items, notes, y, fc, reverse=False):
    n = len(items)
    for i, (t, nt) in enumerate(zip(items, notes)):
        xi = 0.25 + ((n - 1 - i) if reverse else i) * 1.72
        ax.add_patch(FancyBboxPatch((xi, y), 1.42, 1.15, boxstyle="round,pad=0.05", fc=fc, ec="#999999"))
        ax.text(xi + 0.71, y + 0.80, t, ha="center", fontsize=8.3, weight="bold")
        if nt:
            ax.text(xi + 0.71, y + 0.38, nt, ha="center", fontsize=6.8, color="#555555")
    for i in range(n - 1):  # 箭头统一在所有盒子之后画，避免被盖住
        xi = 0.25 + ((n - 1 - i) if reverse else i) * 1.72
        xj = 0.25 + ((n - 2 - i) if reverse else (i + 1)) * 1.72
        if reverse:
            start, end = (xi - 0.03, y + 0.58), (xj + 1.45, y + 0.58)
        else:
            start, end = (xi + 1.45, y + 0.58), (xj - 0.03, y + 0.58)
        ax.add_patch(FancyArrowPatch(start, end, arrowstyle="-|>", mutation_scale=10, color="#777777"))
draw_row(row1, notes1, 4.6, "#eef3fb")
draw_row(row2, notes2, 1.2, "#eaf6ee", reverse=True)
ax.add_patch(FancyArrowPatch((0.25 + 6 * 1.72 + 0.71, 4.55), (0.25 + 6 * 1.72 + 0.71, 2.42),
                             arrowstyle="-|>", mutation_scale=12, color="#777777",
                             connectionstyle="arc3,rad=0"))
ax.text(6, 0.55, "上排：第一次成像（胶片）　→　下排：第二次成像（相纸）与扫描输出", ha="center", fontsize=9, color="#666666")
ax.text(6, 6.15, "「负片」是两排之间的交接物：染料密度", ha="center", fontsize=9.5, color="#444444", weight="bold")
save(fig, "fig10-pipeline.png")


# ============================================================
# fig11：18% 灰走一遍链路（§8.13）
# ============================================================
fig, ax = plt.subplots(figsize=(7.2, 1.9))
ax.axis("off"); ax.set_xlim(0, 12); ax.set_ylim(0, 3)
boxes = [
    ("输入", "线性光\n0.184"),
    ("上采样后", "三层曝光 raw ≈ 1\nlogE = 0"),
    ("负片密度", "R 0.687\nG 0.704 · B 0.864"),
    ("印相 + 扫描", "取决于放大机、\n相纸与光源参数"),
    ("编码输出", "若线性 ≈ 0.18\n0.18^(1/1.8) ≈ 0.386"),
]
x = 0.2
for i, (t, s) in enumerate(boxes):
    ax.add_patch(FancyBboxPatch((x, 0.55), 2.0, 1.7, boxstyle="round,pad=0.06", fc="#f5f5f5", ec="#999999"))
    ax.text(x + 1.0, 1.95, t, ha="center", fontsize=9.5, weight="bold")
    ax.text(x + 1.0, 1.18, s, ha="center", fontsize=8, color="#444444")
    if i < len(boxes) - 1:
        ax.add_patch(FancyArrowPatch((x + 2.06, 1.4), (x + 2.40, 1.4),
                                     arrowstyle="-|>", mutation_scale=13, color="#666666"))
    x += 2.42
ax.text(6, 0.18, "同一个「中灰」，每一站的数字都属于不同的坐标系，不能直接互相比较", ha="center", fontsize=9, color="#666666")
save(fig, "fig11-grey-chain.png")


# ============================================================
# fig12：triangle→square 与 tc_lut 查表（§7.5 / §8.3，示意）
# ============================================================
def tc_to_xy(t1, t2):
    sx = np.sqrt(np.clip(t1, 1e-9, 1))
    return 1 - sx, t2 * sx
t1g = np.linspace(0.004, 1, 9)
t2g = np.linspace(0, 1, 9)
fig, axes = plt.subplots(1, 2, figsize=(6.9, 3.3))
ax = axes[0]
horse = Polygon(np.column_stack([lx, ly]), closed=True, fc="#f4f4f4", ec="#333333", lw=1)
ax.add_patch(horse)
grid_lines = []
for t1 in t1g:
    xs, ys = tc_to_xy(np.full_like(t2g, t1), t2g)
    grid_lines += ax.plot(xs, ys, color="#999999", lw=0.7)
for t2 in t2g:
    xs, ys = tc_to_xy(t1g, np.full_like(t1g, t2))
    grid_lines += ax.plot(xs, ys, color="#999999", lw=0.7)
for ln in grid_lines:
    ln.set_clip_path(horse)
ax.plot(0.31271, 0.32902, "*", ms=11, color=C_ACC)
ax.text(0.322, 0.313, "D65", fontsize=9, color=C_ACC)
ax.set_xlim(0.0, 0.75); ax.set_ylim(0.0, 0.85); ax.set_aspect("equal")
ax.set_xlabel("x"); ax.set_ylabel("y"); ax.grid(**GRID)
ax.set_title("色度平面上的查表网格（被映射扭弯）", fontsize=9.5)
ax = axes[1]
locus_tc = (1 - lx) ** 2
for t1 in t1g:
    ax.axvline(t1, color="#cccccc", lw=0.7)
for t2 in t2g:
    ax.axhline(t2, color="#cccccc", lw=0.7)
tri = np.column_stack([locus_tc, ly / np.maximum(1e-9, 1 - lx)])
ax.add_patch(Polygon(tri, closed=True, fc="#dbe7f7", ec=C_B, lw=1.4))
ax.plot(1 / 3, 1 / 3, "*", ms=11, color=C_ACC)
ax.text(0.35, 0.32, "参考白", fontsize=9, color=C_ACC)
ax.set_xlim(0, 1); ax.set_ylim(0, 1); ax.set_aspect("equal")
ax.set_xlabel("tc 坐标 u = (1−x)²"); ax.set_ylabel("tc 坐标 v = y/(1−x)")
ax.set_title("tc_lut：192×192 的方形查表（示意 8×8）", fontsize=9.5)
save(fig, "fig12-tc-lut.png")

print("ALL DONE")
