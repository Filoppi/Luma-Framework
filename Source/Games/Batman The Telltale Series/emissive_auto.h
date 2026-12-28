#pragma once

#include <algorithm>
#include <cmath>

// Emissive Boost "Auto": scales the boost to the display's peak brightness, so glowing materials keep the same relative brightness on any display.
// Same idea as the highlight boosts of the System Shock 2 mod ("UpdateAppliedHighlightBoosts()"): a reference highlight on a reference display is moved to the
// same perceptual (PQ) position between paper white and the peak on this display, after the display rolloff.
// "DisplayRolloff()" mirrors the Batman display rolloff of "Luma_Batman_DisplayComposition.hlsl" (Tonemap::CInfinityRollOff::Apply, one channel).
namespace BatmanEmissiveAuto
{
   constexpr double reference_peak_nits = 1000.0;
   constexpr double reference_white_nits = 203.0;
   constexpr double reference_neon_scale = 1.5; // Neon brightness in paper whites, at the boost 1
   constexpr double reference_boost = 2.0;      // The default Emissive Boost, tuned on the reference display
   constexpr double min_boost = 1.0;
   constexpr double max_boost = 4.0;
   constexpr double min_rolloff_strength = 0.7; // Above ln(2) ~= 0.693 so CInfinityRollOff stays strictly monotonic

   // The display rolloff of "Luma_Batman_DisplayComposition.hlsl" (in paper whites, max channel). Identity below the anchor, asymptotic to the peak above it.
   inline double DisplayRolloff(double x, double peak, double strength)
   {
      if (peak <= 0.0)
         return x;
      strength = (std::max)(strength, min_rolloff_strength);
      const double anchor = (std::min)(1.0, 0.8 * peak);
      const double distance = x - anchor;
      if (distance <= 0.0)
         return x;
      const double shoulder = peak - anchor;
      const double inverse_position = shoulder / (strength * distance);
      const double flat_weight = std::exp2(-inverse_position);
      const double response_denominator = strength * inverse_position + flat_weight;
      return shoulder / response_denominator + anchor;
   }
   // The input that "DisplayRolloff()" maps to "y" (which must be below the peak), by bisection
   inline double InverseDisplayRolloff(double y, double peak, double strength)
   {
      if (peak <= 0.0)
         return y;
      strength = (std::max)(strength, min_rolloff_strength);
      const double anchor = (std::min)(1.0, 0.8 * peak);
      if (y <= anchor)
         return y;
      double low = anchor, high = 2.0;
      while (DisplayRolloff(high, peak, strength) < y && high < 1e6)
         high *= 2.0;
      for (int i = 0; i < 64; i++)
      {
         const double middle = 0.5 * (low + high);
         (DisplayRolloff(middle, peak, strength) < y ? low : high) = middle;
      }
      return 0.5 * (low + high);
   }
   inline double NitsToPQ(double nits)
   {
      constexpr double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0, c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
      const double y = std::pow((std::max)(nits, 0.0) / 10000.0, m1);
      return std::pow((c1 + c2 * y) / (1.0 + c3 * y), m2);
   }
   inline double PQToNits(double pq)
   {
      constexpr double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0, c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
      const double p = std::pow((std::max)(pq, 0.0), 1.0 / m2);
      return 10000.0 * std::pow((std::max)(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1);
   }
   // A highlight at "reference_scale" paper whites (before the rolloff) on the reference display, to the scale that lands at the same perceptual position
   // between paper white and the peak on this display. 1 stays 1, and a display with no headroom gets no boost.
   inline double ScaleHighlightToDisplay(double reference_scale, double peak_nits, double white_nits, double strength)
   {
      if (reference_scale <= 1.0 || white_nits <= 0.0)
         return reference_scale;
      const double peak = peak_nits / white_nits;
      if (peak <= 1.001)
         return 1.0;
      constexpr double reference_peak = reference_peak_nits / reference_white_nits;
      const double reference_nits = DisplayRolloff(reference_scale, reference_peak, strength) * reference_white_nits;
      const double reference_white_pq = NitsToPQ(reference_white_nits);
      const double position = (NitsToPQ(reference_nits) - reference_white_pq) / (NitsToPQ(reference_peak_nits) - reference_white_pq);
      const double white_pq = NitsToPQ(white_nits);
      const double target_nits = PQToNits(white_pq + position * (NitsToPQ(peak_nits) - white_pq));
      return InverseDisplayRolloff(target_nits / white_nits, peak, strength);
   }
   // The Emissive Boost for a display with "peak_nits" peak and "white_nits" paper white (the brighter of the scene and UI whites), with the display rolloff "strength"
   inline float AutoEmissiveBoost(double peak_nits, double white_nits, double strength)
   {
      if (peak_nits <= white_nits * 1.001)
         return 1.f;
      const double reference_scale = reference_neon_scale * reference_boost;
      const double boost = ScaleHighlightToDisplay(reference_scale, peak_nits, white_nits, strength) / reference_neon_scale;
      return float(std::clamp(boost, min_boost, max_boost));
   }
   // The Moon & Sky Highlights for a display with "peak_nits" peak and "white_nits" paper white: the reference 4 paper whites (on the reference display) scaled to this display
   inline float AutoSkyHighlightBoost(double peak_nits, double white_nits, double strength)
   {
      const double boost = ScaleHighlightToDisplay(4.0, peak_nits, white_nits, strength);
      return float(std::clamp(boost, 1.0, 8.0));
   }
   // The FX Highlights for a display with "peak_nits" peak and "white_nits" paper white: the reference 3 paper whites (on the reference display) scaled to this display
   inline float AutoFXHighlightBoost(double peak_nits, double white_nits, double strength)
   {
      const double boost = ScaleHighlightToDisplay(3.0, peak_nits, white_nits, strength);
      return float(std::clamp(boost, 1.0, 8.0));
   }
} // namespace BatmanEmissiveAuto
