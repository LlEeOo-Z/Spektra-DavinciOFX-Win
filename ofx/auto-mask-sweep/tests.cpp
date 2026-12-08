#include "sweep.hpp"
#include <cmath>
#include <cstdlib>
#include <iostream>

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void checkCompositing() {
    using sweep::Alpha;
    const float colour[] = {1.75f, .125f, -.25f};
    for (auto input : {Alpha::opaque, Alpha::straight, Alpha::premultiplied}) {
        for (float storedAlpha : {0.f, .375f, 1.f}) {
            float a = input == Alpha::opaque ? 1.f : storedAlpha;
            float src[4] = {0, 0, 0, storedAlpha};
            for (int c = 0; c < 3; ++c)
                src[c] = colour[c] * (input == Alpha::premultiplied ? a : 1.f);
            for (int i = 0; i <= 64; ++i) {
                float keep = sweep::mask(i / 64., .5, 1., false, false);
                for (bool premult : {false, true}) {
                    float out[4];
                    sweep::pixel(src, out, keep, input, premult);
                    check(out[3] == a * keep, "source alpha");
                    for (float background : {.02f, .85f}) {
                        for (int c = 0; c < 3; ++c) {
                            float composite = out[c] * (premult ? 1.f : out[3]) + background * (1 - out[3]);
                            float reference = background + (colour[c] - background) * a * keep;
                            check(std::abs(composite - reference) < 5e-7f, "fringing or double premultiplication");
                        }
                    }
                }
            }
        }
    }
}

int main() {
    const double origin = -127.5;
    // Start at origin + 6; visit the quarter, half and three-quarter points out of order.
    for (int t : {70, 30, 6, 18, 42, 30, -4, 54}) {
        double p = sweep::progress(origin + t, origin, 6, 48);
        double expected = t <= 6 ? 0 : t >= 54 ? 1 : t == 18 ? 1.0 / 28 : t == 42 ? 27.0 / 28 : .5;
        check(std::abs(p - expected) < 1e-12, "time mapping or eased motion");
        for (double width : {0., .05, 1.}) {
            for (int i = 0; i < 101; ++i) {
                double u = (i + .5) / 101;
                float keep = sweep::mask(u, p, width, false, false);
                if (t <= 6 || t >= 54) check(keep == (t <= 6 ? 1.f : 0.f), "endpoint residue");
                check(std::abs(keep + sweep::mask(u, p, width, false, true) - 1) < 1e-6, "inverse");
                check(keep == sweep::mask(1-u, p, width, true, false), "direction");
            }
        }
    }
    check(sweep::mask(.25,.5,0,false,false)==0 && sweep::mask(.75,.5,0,false,false)==1, "hard edge");
    check(sweep::mask(.5,.5,.5,false,false)==.5f, "soft edge");
    check(std::abs(sweep::mask(.25,.5,1,false,false) - .14644661f) < 1e-6, "cosine feather");
    check(sweep::progress(9.5, 11, -2, 1) == .5, "negative offset and subframe");
    checkCompositing();
}
