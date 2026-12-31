//
//  ButterLow4.hpp — 4th-order (24 dB/oct) Butterworth low-pass as a cascade of two state-variable
//  stages (trapezoidal integration, prewarped with tan()). Self-contained.
//
//  At a fixed cutoff it responds exactly as the two direct-form biquads it replaced. The difference
//  is what the state means: here it is each stage's own band-pass and low-pass value, not past
//  outputs, so changing the cutoff can't turn it into a ramp (a loud burst when the cutoff closed)
//  or pump it up (NaN under a fast LFO). See STABILITY.md.
//
//  Coefficients are computed once per control block (recalc, which calls tan()); the inner loop is
//  pure arithmetic.
//

#ifndef IFSYNTH_BUTTERLOW4_HPP
#define IFSYNTH_BUTTERLOW4_HPP

#include <algorithm>
#include <cmath>
#include <numbers>

// One stage's coefficients.
struct ButterCoeff {
    double a1, a2, a3;
};

// One channel's state: two integrators per stage.
struct ButterLow4State {
    double band1 = 0, low1 = 0;   // stage 1
    double band2 = 0, low2 = 0;   // stage 2

    void clear() { band1 = low1 = band2 = low2 = 0.0; }
};

class ButterLow4 {
public:
    explicit ButterLow4(double sampleRate)
        : sampleRate_(sampleRate)
    {}

    void setSampleRate(double sr) { sampleRate_ = sr; }
    void reset()                  { state_.clear(); }
    ButterLow4State& getState()   { return state_; }

    // Compute one stage's coefficients. `k` is the stage's Butterworth pole-pair damping
    // (0.765367 / 1.847759); `q` scales it for resonance. Call once per block per stage.
    void recalc(double sampleRate, double cutoff, double k, double q, ButterCoeff* blc)
    {
        // Floor: nothing below the audio band is useful here. In this argument order a NaN cutoff
        // becomes the floor too.
        cutoff = std::max(kMinCutoffHz, cutoff);

        // Clamp before tan() to avoid the asymptote at Nyquist.
        if (cutoff > sampleRate * 0.4999) cutoff = sampleRate * 0.4999;

        // Prewarping: tan(pi*fc/sr) puts the cutoff at the right place at high frequencies.
        const double g = std::tan(std::numbers::pi * cutoff / sampleRate);
        blc->a1 = 1.0 / (1.0 + g * (g + k / q));
        blc->a2 = g * blc->a1;
        blc->a3 = g * blc->a2;
    }

    // Process one sample with pre-computed stage coefficients.
    static inline float processWithCoeff(double in,
                                         const ButterCoeff& blc1,
                                         const ButterCoeff& blc2,
                                         ButterLow4State& st)
    {
        const double mid = stage(in, blc1, st.band1, st.low1);
        return (float)stage(mid, blc2, st.band2, st.low2);
    }

    // Call after each control block, with the block it wrote. A NaN or infinity would stay in the
    // state for good, so then the filter starts again from empty and those samples become silence.
    static inline void clearIfNotFinite(float* out, int n, ButterLow4State& st)
    {
        bool ok = std::isfinite(st.band1) && std::isfinite(st.low1) && std::isfinite(st.band2) && std::isfinite(st.low2);
        for (int i = 0; i < n; ++i) ok &= std::isfinite(out[i]);
        if (ok) return;
        st.clear();
        for (int i = 0; i < n; ++i)
            if (!std::isfinite(out[i])) out[i] = 0.0f;
    }

    static constexpr double kMinCutoffHz = 20.0;   // lowest cutoff the filter will run at

    static constexpr double K_STAGE_1 = 0.765367;
    static constexpr double K_STAGE_2 = 1.847759;

private:
    static inline double stage(double in, const ButterCoeff& c, double& band, double& low)
    {
        const double v3 = in - low;
        const double v1 = c.a1 * band + c.a2 * v3;         // band-pass
        const double v2 = low + c.a2 * band + c.a3 * v3;   // low-pass
        band = 2.0 * v1 - band;
        low  = 2.0 * v2 - low;
        return v2;
    }

    ButterLow4State state_;
    double          sampleRate_;
};

#endif // IFSYNTH_BUTTERLOW4_HPP
