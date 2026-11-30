#include "../dlss_status.h"
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

namespace SR
{
   enum class UserType
   {
      None,
      Auto,
      DLSS,
      FSR_3,
      FSR_4,
      XeSS
   };
} // namespace SR

static constexpr const char* NAME = "Mafia DE";
static bool has_saved_type = false;
static SR::UserType saved_type = SR::UserType::Auto;
static SR::UserType sr_user_type = SR::UserType::None;
namespace reshade
{
   static void get_config_value(std::nullptr_t, const char*, const char* key, int& value)
   {
      if (std::strcmp(key, "SRUserType") != 0) std::abort();
      if (has_saved_type) value = static_cast<int>(saved_type);
   }
} // namespace reshade

#include "production-status-request.inc"

static unsigned checks;
static void Expect(const char* name, const MafiaDE::DlssStatusInput& state, const char* text)
{
   ++checks;
   const char* actual = MafiaDE::GetDlssStatus(state);
   if (!std::strstr(actual, text) || std::strstr(actual, "refused"))
   {
      std::printf("FAIL %s: %s\n", name, actual);
      std::exit(1);
   }
   std::printf("PASS %s: %s\n", name, actual);
}

int main()
{
   MafiaDE::DlssStatusInput state;
   // Core's failed initialization clears the live selection but leaves saved configuration intact.
   sr_user_type = SR::UserType::None;
   state.requested = DlssRequestedByUser();
   Expect("fresh_auto_after_core_fallback", state, "unavailable");
   has_saved_type = true;
   for (auto request : {SR::UserType::Auto, SR::UserType::DLSS})
   {
      saved_type = request;
      sr_user_type = SR::UserType::None;
      state.requested = DlssRequestedByUser();
      Expect("saved_request_after_core_fallback", state, "unavailable");
   }
   for (auto request : {SR::UserType::None, SR::UserType::FSR_3, SR::UserType::FSR_4, SR::UserType::XeSS})
   {
      saved_type = request;
      state.requested = DlssRequestedByUser();
      Expect("explicit_none_or_other_method", state, "not selected");
   }
   saved_type = SR::UserType::Auto;
   state.requested = DlssRequestedByUser();
   Expect("request_restored_at_runtime", state, "unavailable");
   saved_type = SR::UserType::None;
   state.requested = DlssRequestedByUser();
   Expect("explicit_none_after_failed_auto", state, "not selected");

   state = {};
   Expect("unselected_and_unavailable", state, "not selected");
   state.requested = true;
   Expect("auto_without_usable_instance", state, "unavailable");
   state.selected = true;
   Expect("selected_without_successful_startup", state, "unavailable");
   state.available = true;
   state.selected = false;
   state.drew_recently = true;
   Expect("other_sr_success_is_not_dlss", state, "not selected");
   state.selected = true;
   state.resolve_running = true;
   Expect("resolve_hooks_do_not_prove_a_draw_call", state, "no DLSS draw call yet");
   Expect("input_or_settings_rejection_before_draw", state, "no DLSS draw call yet");
   state.suppressed = true;
   Expect("suppressed", state, "suppressed");
   state.suppressed = false;
   state.aa_setting_wrong = true;
   Expect("wrong_game_aa", state, "Anti-Aliasing is not Low");
   state.aa_setting_wrong = false;
   state.resolve_running = false;
   Expect("video_or_idle", state, "idle");
   state.resolve_running = true;
   state.frame = 10;
   state.draw = {true, false, 10};
   Expect("actual_failed_call_overrides_previous_success", state, "last DLSS draw call failed");
   state.draw = {true, true, 10};
   Expect("recent_success", state, "active");
   state.frame = 11;
   Expect("previous_frame_success", state, "active");
   state.frame = 12;
   Expect("stale_success_is_not_active", state, "waiting for the next");
   state.draw = {true, false, 10};
   Expect("stale_failure_is_not_a_current_failure", state, "waiting for the next");
   state.frame = 0;
   Expect("frame_reset", state, "waiting for the next");
   state.native_taa = true;
   Expect("native_comparison", state, "native TAA comparison");
   std::printf("PASS status_checks=%u GPU_calls=0\n", checks);
}
