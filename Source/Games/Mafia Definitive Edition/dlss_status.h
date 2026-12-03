#pragma once

#include <cstdint>

namespace MafiaDE
{
   // A resolve hook is not a DLSS call. Record the result of the actual Draw invocation.
   struct DlssDrawObservation
   {
      bool attempted = false;
      bool call_succeeded = false;
      uint64_t frame = 0;
   };

   struct DlssStatusInput
   {
      bool requested = false;
      bool selected = false;
      bool available = false;
      bool suppressed = false;
      bool native_taa = false;
      bool aa_setting_wrong = false;
      bool resolve_running = false;
      bool drew_recently = false;
      uint64_t frame = 0;
      DlssDrawObservation draw;
   };

   inline const char* GetDlssStatus(const DlssStatusInput& state)
   {
      if (state.native_taa)
         return "inactive - native TAA comparison selected";
      if (!state.requested && !state.selected)
         return "not selected - the game runs its own AA or another SR method";
      if (!state.available)
         return "unavailable - initialization or support check did not make DLSS available";
      if (!state.selected)
         return "not selected - the game runs its own AA or another SR method";
      if (state.suppressed)
         return "selected, but temporarily suppressed - the game's own AA is in use";
      if (state.aa_setting_wrong)
         return "selected, but NOT running - Anti-Aliasing is not Low (see below)";
      if (!state.resolve_running)
         return "selected, idle right now - no temporal resolve to replace";
      if (!state.draw.attempted)
         return "selected, no DLSS draw call yet - waiting for usable inputs and settings";

      const bool recent = state.frame >= state.draw.frame && state.frame - state.draw.frame <= 1;
      if (recent && !state.draw.call_succeeded)
         return "last DLSS draw call failed - the game's own AA is in use";
      if (recent && state.drew_recently)
         return "active";
      return "selected, waiting for the next successful DLSS draw";
   }
} // namespace MafiaDE
