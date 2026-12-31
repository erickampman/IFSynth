// pm_final_test — the output stage (FinalModule) never keeps a NaN or infinity (STABILITY.md).
//   - A non-finite sample becomes silence, and the sound then comes back.
//   - Reset empties the DC blocker.

#include "FinalModule.hpp"
#include "ModuleInitSpecs.hpp"
#include "pm_addresses.h"
#include "pm_param_data.h"
#include "pm_params.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

static int g_fails = 0;
#define CHECK(cond, ...)                                                                           \
   do {                                                                                            \
      if (!(cond)) {                                                                               \
         std::printf("FAIL: " __VA_ARGS__);                                                        \
         std::printf("\n");                                                                        \
         ++g_fails;                                                                                \
      }                                                                                            \
   } while (0)

// --- FinalModule ----------------------------------------------------------------------------------

static const KPBuffPair* passThrough(uint64_t, uint32_t, Module* m) { return &m->output; }

// The output stage, fed by a buffer the test writes.
struct FinalRig {
   static constexpr uint32_t kN = 512;
   Module src{ level1Address, 48000.0, kN, nullptr, nullptr, nullptr, passThrough };
   Module fin{ finalAddress, 48000.0, kN, &finalConstantsGroup, InitFinalModule, DeinitFinalModule,
               ProcessFinalModule, MIDIFinalModule, nullptr, ResetFinalModule, SampleRateFinalModule };
   uint64_t call = 0;
   FinalRig() {
      fin.addParams(&finalConstantsGroup);
      fin.params[FinalOutputParamItemFilterDC - 1] = 1.0f;
      fin.inputs[FinalOutputParamItemInput].buffer   = &src.output;
      fin.inputs[FinalOutputParamItemInput].upstream = &src;
   }
   float* inL() { return src.output.first->data; }
   float* inR() { return src.output.second->data; }
   float* outL() { return fin.output.first->data; }
   float* outR() { return fin.output.second->data; }
   void fill(float v) { std::fill_n(inL(), kN, v); std::fill_n(inR(), kN, v); }
   void sine(int block) {
      for (uint32_t i = 0; i < kN; ++i)
         inL()[i] = inR()[i] = 0.25f * (float)std::sin(2.0 * M_PI * 440.0 * (block * (int)kN + (int)i) / 48000.0);
   }
   void run() { ProcessFinalModule(++call, kN, &fin); }
   bool finite() {
      for (uint32_t i = 0; i < kN; ++i)
         if (!std::isfinite(outL()[i]) || !std::isfinite(outR()[i])) return false;
      return true;
   }
};

static void testFinal() {
   const float inf = std::numeric_limits<float>::infinity();
   const float big = std::numeric_limits<float>::max();
   struct { const char* name; float a, b; } cases[] = {
      { "NaN", std::numeric_limits<float>::quiet_NaN(), 0.0f },
      { "infinity", inf, 0.0f }, { "minus infinity", -inf, 0.0f }, { "both infinities", inf, -inf },
      { "an overflow in the DC blocker", big, -big },
   };
   for (const auto& c : cases) {
      FinalRig hit, clean;
      bool finite = true;
      double worst = 0.0, peak = 0.0;
      for (int k = 0; k < 100; ++k) {
         hit.sine(k);
         clean.sine(k);
         if (k == 1) { hit.inL()[100] = c.a; hit.inL()[101] = c.b; }   // one channel is enough
         hit.run();
         clean.run();
         finite = finite && hit.finite();
         if (k < 90) continue;                  // the DC blocker's restart has settled by then
         for (uint32_t i = 0; i < FinalRig::kN; ++i) {
            worst = std::max(worst, (double)std::fabs(hit.outL()[i] - clean.outL()[i]));
            peak  = std::max(peak, (double)std::fabs(hit.outR()[i]));
         }
      }
      CHECK(finite, "after %s the output stage stays finite", c.name);
      CHECK(worst < 1e-4 && peak > 0.05, "after %s the sound comes back (off by %g, peak %g)", c.name, worst, peak);
   }

   // Reset empties the DC blocker (silence in, exact silence out), and the voices use it.
   FinalRig r;
   r.fill(0.5f);
   r.run();
   r.fin.reset();
   r.fill(0.0f);
   r.run();
   float left = 0.0f;
   for (uint32_t i = 0; i < FinalRig::kN; ++i) left = std::fmax(left, std::fabs(r.outL()[i]));
   CHECK(left == 0.0f, "reset empties the output stage (%g left)", left);
   bool wired = false;
   for (const auto& spec : getModuleInitSpecs())
      if (MODULE_KIND_FROM_ADDRESS(spec.id) == ModuleParamKindFinalOutput)
         wired = spec.resetProc == ResetFinalModule;
   CHECK(wired, "the voices' output stage has the reset");
}

int main() {
   testFinal();

   if (g_fails) {
      std::printf("%d FAILED\n", g_fails);
      return 1;
   }
   std::printf("ALL PASS\n");
   return 0;
}
