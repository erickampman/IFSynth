// test/pm_lpf_test.cpp — the low-pass filter (ButterLow4): its sound, and that it stays stable while its
// cutoff moves (see STABILITY.md).
//
//   1. stable at any requested cutoff, zero and NaN included, and never below 20 Hz
//   2. at a fixed cutoff, the same response as the textbook bilinear biquads
//   3. closing the cutoff fast, through the whole voice, never bursts out louder than the note
//   4. a fast, deep sweep of the cutoff never runs away
//   5. a reset empties the filter, and All Sound Off the filter and the output stage
//   6. a NaN or infinity costs the filter a moment, not the voice, and never leaves it
//
// Parts 3 and 4 move the engine's cutoff parameter itself; they don't route a modulation source.
// Prints "ALL PASS" on success; ctest looks for exactly that.

#include "ButterLow4.hpp"
#include "LPFilterModule.hpp"
#include "ModuleInitSpecs.hpp"
#include "PitchConverter.hpp"
#include "VoiceManager.hpp"
#include "pm_addresses.h"
#include "pm_midi.h"
#include "pm_param_data.h"
#include "pm_params.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

static int g_fails = 0;

static constexpr double kPi = 3.14159265358979323846;
static constexpr double kMaxTail = 0.2;    // loudest allowed 1 s after closing, same scale
static constexpr int kBlock = 16;   // the filter's own control block

// ---- 1: fixed-setting stability and the floor ---------------------------------------------------

static ButterCoeff coeff(double sr, double hz, double k, double q) {
   ButterCoeff c{};
   ButterLow4(sr).recalc(sr, hz, k, q, &c);
   return c;
}

// With no input a stage maps (band, low) to (m00 band + m01 low, m10 band + m11 low). Both poles are
// inside the unit circle exactly when |det| < 1 and |trace| < 1 + det. A NaN fails.
static bool stable(const ButterCoeff& c) {
   const double m00 = 2.0 * c.a1 - 1.0, m01 = -2.0 * c.a2;
   const double m10 = 2.0 * c.a2, m11 = 1.0 - 2.0 * c.a3;
   const double det = m00 * m11 - m01 * m10, trace = m00 + m11;
   return std::fabs(det) < 1.0 && std::fabs(trace) < 1.0 + det;
}

static void testPoles() {
   const double nan = std::numeric_limits<double>::quiet_NaN();
   const double inf = std::numeric_limits<double>::infinity();
   for (double sr : {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0})
      for (double q : {1.0, 2.0, 5.0, 20.0})
         for (double k : {ButterLow4::K_STAGE_1, ButterLow4::K_STAGE_2}) {
            int bad = 0;
            for (double pitch = -40.0; pitch <= 12.0; pitch += 0.01)
               bad += !stable(coeff(sr, 440.0 * std::exp2(pitch), k, q));
            for (double hz : {0.0, -1.0, nan, inf, -inf}) bad += !stable(coeff(sr, hz, k, q));
            const ButterCoeff at20 = coeff(sr, 20.0, k, q);
            for (double hz : {19.9, 6.9, 0.03, 0.0, nan}) {
               const ButterCoeff c = coeff(sr, hz, k, q);
               bad += !(c.a1 == at20.a1 && c.a2 == at20.a2 && c.a3 == at20.a3);
            }
            if (bad) {
               std::printf("FAIL: %d cutoffs unstable or below the floor (sr %.0f, q %.0f, k %.2f)\n", bad, sr, q, k);
               ++g_fails;
            }
         }
}

// ---- 2: the sound at a fixed cutoff -------------------------------------------------------------

// The reference: one bilinear-transform biquad, direct form 1.
struct Biquad {
   double b0, a1, a2, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
   Biquad(double sr, double hz, double damping) {
      const double w = std::tan(kPi * hz / sr), n = 1.0 / (1.0 + damping * w + w * w);
      b0 = w * w * n;
      a1 = 2.0 * (w * w - 1.0) * n;
      a2 = (1.0 - damping * w + w * w) * n;
   }
   double run(double x) {
      const double y = b0 * (x + 2.0 * x1 + x2) - a1 * y1 - a2 * y2;
      x2 = x1; x1 = x; y2 = y1; y1 = y;
      return y;
   }
};

static void testResponse() {
   for (double sr : {44100.0, 192000.0})
      for (double hz : {20.0, 100.0, 1000.0, 15000.0})
         for (double q : {1.0, 5.0, 20.0}) {
            const ButterCoeff c1 = coeff(sr, hz, ButterLow4::K_STAGE_1, q);
            const ButterCoeff c2 = coeff(sr, hz, ButterLow4::K_STAGE_2, 1.0);
            Biquad r1(sr, hz, ButterLow4::K_STAGE_1 / q), r2(sr, hz, ButterLow4::K_STAGE_2);
            ButterLow4State st;
            double peak = 0.0, worst = 0.0;
            for (int i = 0; i < 100000; ++i) {
               const double in = i == 0 ? 1.0 : 0.0;
               const double want = r2.run(r1.run(in));
               worst = std::max(worst, std::fabs(ButterLow4::processWithCoeff(in, c1, c2, st) - want));
               peak = std::max(peak, std::fabs(want));
            }
            if (!(worst <= 1e-5 * peak)) {
               std::printf("FAIL: response differs from the reference by %g of its peak (sr %.0f, %.0f Hz, q %.0f)\n",
                           worst / peak, sr, hz, q);
               ++g_fails;
            }
         }
}

// ---- 3 and 4: the cutoff in motion, through the whole voice --------------------------------------

static std::unique_ptr<VoiceManager> makeVoice(double sr, float q) {
   auto vm = std::make_unique<VoiceManager>(sr, kBlock);
   const auto set = [&](MIDIParamItem item, float v) {
      vm->setVoiceManagerParameter(MODULE_PARAM_ADDRESS(ModuleParamKindMIDI, ModuleInstance1, item), v);
   };
   set(MIDIParamItemVoiceCount, 8);
   set(MIDIParamItemChannelFilterValue, 0);
   set(MIDIParamItemGroupFilterValue, 0);
   set(MIDIParamItemVoiceStealAlgorithm, 0);
   set(MIDIParamItemFreeRun, 0);
   set(MIDIParamItemLegato, 0);
   vm->setParameter(MODULE_PARAM_ADDRESS(ModuleParamKindButterworthLowPassFilter, ModuleInstance1, LPFParamItemQ), q);
   // Quiet oscillators: at the engine's defaults the note itself clips, which would hide a burst.
   vm->setParameter(MODULE_PARAM_ADDRESS(ModuleParamKindLevel, ModuleInstance1, LevelParamItemLevel), 0.1f);
   vm->setParameter(MODULE_PARAM_ADDRESS(ModuleParamKindIFSOsc, ModuleInstance1, IFSOscParamItemLevel), 0.1f);
   return vm;
}

static void setCutoff(VoiceManager& vm, float pitch) {
   vm.setParameter(MODULE_PARAM_ADDRESS(ModuleParamKindButterworthLowPassFilter, ModuleInstance1, LPFParamItemPitch),
                   pitch);
}

// The block's loudest sample, or infinity if any sample isn't finite.
static double renderBlock(VoiceManager& vm) {
   float L[kBlock] = {}, R[kBlock] = {};
   vm.process(kBlock, L, R);
   double peak = 0.0;
   for (int i = 0; i < kBlock; ++i) {
      if (!std::isfinite(L[i]) || !std::isfinite(R[i])) return std::numeric_limits<double>::infinity();
      peak = std::max({peak, double(std::fabs(L[i])), double(std::fabs(R[i]))});
   }
   return peak;
}

struct Closing {
   const char* name;
   float from, to;   // octaves from 440 Hz
   double ms;        // 0 = one step
   double maxBurst;  // loudest allowed once closed, as a multiple of the open note
};

static void testClosing(double sr, float q, const Closing& c) {
   double worstBurst = 0.0, worstTail = 0.0, quietest = 1.0;
   for (int note : {36, 57, 60})
      for (int moment = 0; moment < 6; ++moment) {   // the burst depends on where in the wave it closes
         auto vm = makeVoice(sr, q);
         setCutoff(*vm, c.from);
         vm->handleMIDIMessage(pm::makeNoteOn(note, 0xFFFF));
         const long closeAt = long(sr * (0.3 + 0.0011 * moment) / kBlock);
         const long closed  = closeAt + long(sr * c.ms * 0.001 / kBlock);
         const long tailAt  = closed + long(sr * 1.0 / kBlock);
         const long end     = tailAt + long(sr * 0.2 / kBlock);
         const float step   = c.ms > 0.0 ? float((c.from - c.to) * kBlock / (sr * c.ms * 0.001)) : c.from - c.to;
         float pitch = c.from;
         double open = 0.0, burst = 0.0, tail = 0.0;
         for (long b = 0; b < end; ++b) {
            if (b >= closeAt && pitch > c.to) {
               pitch = std::max(c.to, pitch - step);
               setCutoff(*vm, pitch);
            }
            const double v = renderBlock(*vm);
            if (b < closeAt) open = std::max(open, v);
            if (b > closed) burst = std::max(burst, v);
            if (b >= tailAt) tail = std::max(tail, v);
         }
         quietest = std::min(quietest, open);
         worstBurst = std::max(worstBurst, burst / std::max(open, 1e-9));
         worstTail = std::max(worstTail, tail / std::max(open, 1e-9));
      }
   const bool ok = quietest > 0.01 && worstBurst <= c.maxBurst && worstTail <= kMaxTail;
   std::printf("%s%s, %.0f Hz, q %.0f: burst %.2f of the note, %.3f left after 1 s\n", ok ? "ok: " : "FAIL: ", c.name,
               sr, q, worstBurst, worstTail);
   if (!ok) ++g_fails;
}

static void testFastSweep(double sr) {
   int runaway = 0, clipped = 0, silent = 0, total = 0;
   double loudest = 0.0;
   for (float q : {2.0f, 5.0f, 20.0f})
      for (double rate : {16.0, 32.0, 64.0, 128.0})
         for (float depth : {4.0f, 8.0f})
            for (float centre : {-2.0f, 0.0f, 2.0f}) {
               auto vm = makeVoice(sr, q);
               setCutoff(*vm, centre);
               vm->handleMIDIMessage(pm::makeNoteOn(57, 0xFFFF));
               const long blocks = long(sr * 1.0 / kBlock);
               double peak = 0.0;
               for (long b = 0; b < blocks; ++b) {
                  setCutoff(*vm, centre + depth * float(std::sin(2.0 * kPi * rate * double(b) * kBlock / sr)));
                  peak = std::max(peak, renderBlock(*vm));
               }
               ++total;
               if (!std::isfinite(peak)) ++runaway;
               else {
                  loudest = std::max(loudest, peak);
                  if (peak >= 0.999) ++clipped;
                  if (peak < 1e-4) ++silent;
               }
            }
   const bool ok = runaway == 0 && clipped == 0 && silent == 0;
   std::printf("%sfast sweeps, %.0f Hz: %d of %d ran away, %d reached full scale, %d silent, loudest %.2f\n",
               ok ? "ok: " : "FAIL: ", sr, runaway, total, clipped, silent, loudest);
   if (!ok) ++g_fails;
}

// ---- 5, 6: reset and non-finite values --------------------------------------------------------------

static void check(bool ok, const char* what) {
   std::printf("%s%s\n", ok ? "ok: " : "FAIL: ", what);
   if (!ok) ++g_fails;
}

static const KPBuffPair* passThrough(uint64_t, uint32_t, Module* m) { return &m->output; }

// The filter on its own, with the reset the voices give it.
struct FilterRig {
   static constexpr uint32_t kN = 512;
   static ModuleResetProc resetProc() {
      for (const auto& spec : getModuleInitSpecs())
         if (MODULE_KIND_FROM_ADDRESS(spec.id) == ModuleParamKindButterworthLowPassFilter) return spec.resetProc;
      return nullptr;
   }
   PitchConverter pc{440.0};
   Module src{lpf1Address, 48000.0, kN, nullptr, nullptr, nullptr, passThrough};
   Module m{lpf1Address, 48000.0, kN, &lpfConstantsGroup, InitLPFilterModule, DeinitLPFilterModule, ProcessLPFilterModule,
            nullptr, nullptr, resetProc(), SampleRateLPFilterModule};
   uint64_t call = 0;
   FilterRig() {
      m.addParams(&lpfConstantsGroup);
      m.setPitchConverter(&pc);
      m.inputs[LPFParamItemInput].buffer   = &src.output;
      m.inputs[LPFParamItemInput].upstream = &src;
   }
   float* inL() { return src.output.first->data; }
   float* inR() { return src.output.second->data; }
   const float* outL() { return m.output.first->data; }
   const float* outR() { return m.output.second->data; }
   void fill(float v) { std::fill_n(inL(), kN, v); std::fill_n(inR(), kN, v); }
   void run() { ProcessLPFilterModule(++call, kN, &m); }
   float peak() {   // infinity if anything isn't finite
      float p = 0.0f;
      for (uint32_t i = 0; i < kN; ++i) {
         if (!std::isfinite(outL()[i]) || !std::isfinite(outR()[i])) return INFINITY;
         p = std::fmax(p, std::fmax(std::fabs(outL()[i]), std::fabs(outR()[i])));
      }
      return p;
   }
};

// Silence in, exact silence out.
static void testReset() {
   FilterRig r;
   r.fill(0.5f);
   r.run();
   const float before = r.peak();
   r.m.reset();
   r.fill(0.0f);
   r.run();
   check(before > 0.1f && r.peak() == 0.0f, "after a reset the filter gives silence for silence");
}

// Bad samples in one channel: the output stays finite, and soon matches a filter that never met them.
static void testBadSamples() {
   const float inf = std::numeric_limits<float>::infinity(), big = std::numeric_limits<float>::max();
   const struct { const char* name; float a, b; } bads[] = {
      {"a NaN", std::numeric_limits<float>::quiet_NaN(), 0.0f}, {"infinity", inf, 0.0f},
      {"both infinities", inf, -inf}, {"huge samples", big, big}};
   for (const auto& bad : bads) {
      FilterRig hit, clean;
      bool finite = true;
      float worst = 0.0f, loudest = 0.0f;
      for (int k = 0; k < 200; ++k) {
         for (FilterRig* r : {&hit, &clean})
            for (uint32_t i = 0; i < FilterRig::kN; ++i)
               r->inL()[i] = r->inR()[i] = 0.25f * (float)std::sin(2.0 * kPi * 110.0 * (k * (int)FilterRig::kN + (int)i) / 48000.0);
         if (k == 5) { hit.inL()[100] = bad.a; hit.inL()[101] = bad.b; }
         hit.run();
         clean.run();
         finite = finite && std::isfinite(hit.peak());
         if (k == 199)
            for (uint32_t i = 0; i < FilterRig::kN; ++i) {
               worst   = std::fmax(worst, std::fabs(hit.outL()[i] - clean.outL()[i]));
               loudest = std::fmax(loudest, std::fabs(clean.outL()[i]));
            }
      }
      std::printf("   %s: %s, then off by %g of %g\n", bad.name, finite ? "finite" : "not finite", worst, loudest);
      check(finite && loudest > 0.05f && worst < 1e-4f, "bad samples leave the filter working");
   }
}

struct Instrument {
   std::unique_ptr<VoiceManager> vm = std::make_unique<VoiceManager>(48000.0, 512);
   Instrument() {
      const std::pair<MIDIParamItem, int> settings[] = {
         {MIDIParamItemVoiceCount, 1}, {MIDIParamItemChannelFilterValue, 0}, {MIDIParamItemGroupFilterValue, 0}};
      for (const auto& [item, v] : settings)
         vm->setVoiceManagerParameter(MODULE_PARAM_ADDRESS(ModuleParamKindMIDI, ModuleInstance1, item), (float)v);
      // No glide: it would slide one note's pitch into the next.
      for (const SlewParamItem item : {SlewParamItemRise, SlewParamItemFall})
         vm->setParameter(MODULE_PARAM_FROM_BASE_AND_ITEM(slew1Address, item), 0.0f);
   }
   void set(LPFParamItem item, float v) { vm->setParameter(MODULE_PARAM_FROM_BASE_AND_ITEM(lpf1Address, item), v); }
   void midi(uint8_t status, uint8_t a, uint8_t b) { vm->handleMIDIMessage(pm::fromMidi1Bytes(status, a, b)); }
   float play(int blocks) {
      float L[512], R[512], p = 0.0f;
      for (int k = 0; k < blocks; ++k) {
         std::fill_n(L, 512, 0.0f);
         std::fill_n(R, 512, 0.0f);
         vm->process(512, L, R);
         for (int i = 0; i < 512; ++i) p = std::isfinite(L[i]) && std::isfinite(R[i]) ? std::fmax(p, std::fabs(L[i])) : INFINITY;
      }
      return p;
   }
};

// A low note rings the nearly closed filter; after CC 120 a high note, which the filter all but
// removes, must sound as it does on a fresh instrument, without the rest of the low one.
static void testSoundOff() {
   auto highNote = [](bool lowFirst) {
      Instrument in;
      in.set(LPFParamItemPitch, -3.0f);
      in.set(LPFParamItemQ, 20.0f);
      if (lowFirst) {
         in.midi(0x90, 33, 127);
         in.play(40);
         in.midi(0xB0, 120, 0);
         in.play(1);   // past its 5 ms fade
      }
      in.midi(0x90, 108, 100);
      return in.play(12);
   };
   const float fresh = highNote(false), after = highNote(true);
   std::printf("   high note: fresh %.5f, after a low note and CC 120 %.5f\n", fresh, after);
   check(after < 1.5f * fresh + 1e-4f, "All Sound Off empties the filter and the output stage");
}

// Through the instrument: a NaN Q puts NaN in the filter. The held note must come back by itself, as
// loud as one that never met it.
static void testNaNNote() {
   Instrument hit, clean;
   for (Instrument* in : {&hit, &clean}) {
      in->midi(0x90, 60, 100);
      in->play(40);
   }
   hit.set(LPFParamItemQ, std::numeric_limits<float>::quiet_NaN());
   hit.play(1);
   const float during = hit.play(1);
   hit.set(LPFParamItemQ, 1.0f);
   clean.set(LPFParamItemQ, 1.0f);
   clean.play(2);
   const float loud = clean.play(1);
   hit.play(20);
   clean.play(20);
   const float again = hit.play(20), want = clean.play(20);
   std::printf("   held note: with a NaN Q %.3f of %.3f, after it %.3f of %.3f\n", during, loud, again, want);
   check(loud > 0.01f && during < 0.5f * loud, "the test does put a NaN in the filter");
   check(std::fabs(again - want) < 0.05f * want, "the held note comes back after a NaN");
}

int main() {
   testPoles();
   testResponse();
   const Closing closings[] = {
      {"knob, one step", 5.0f, -6.0f, 0.0, 1.3},
      {"knob, 100 ms", 5.0f, -6.0f, 100.0, 1.8},
      {"modulated to -14, 10 ms", 2.0f, -14.0f, 10.0, 1.3},
   };
   for (double sr : {48000.0, 192000.0}) {
      for (float q : {1.0f, 20.0f})
         for (const Closing& c : closings) testClosing(sr, q, c);
      testFastSweep(sr);
   }

   testReset();
   testSoundOff();
   testBadSamples();
   testNaNNote();

   if (g_fails == 0) {
      std::printf("ALL PASS\n");
      return 0;
   }
   std::printf("%d FAILURE(S)\n", g_fails);
   return 1;
}
