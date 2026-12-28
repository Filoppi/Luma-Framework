#pragma once
#include <array>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <string_view>

namespace UE
{
   // Note: these are serialized in settings ("GameID") so avoid reordering unless necessary.
   // Their names are also set as shader defines (to 1) for the detected game, so shaders can branch on them with "#if GAME_...".
   constexpr uint32_t GAME_UNREAL_ENGINE_GENERIC = 0;
   constexpr uint32_t GAME_SHADOWS_OF_THE_DAMNED = 1;
   constexpr uint32_t GAME_ABZU = 2;
   constexpr uint32_t GAME_STATE_OF_DECAY_2 = 3;
   constexpr uint32_t GAME_VAMPYR = 4;
   constexpr uint32_t GAME_ETHAN_CARTER_REDUX = 5;
   constexpr uint32_t GAME_BORDERLANDS_3 = 6;
   constexpr uint32_t GAME_TINY_TINAS_WONDERLANDS = 7;
   constexpr uint32_t GAME_GET_EVEN = 8;
   constexpr uint32_t GAME_GROUNDED = 9;
   constexpr uint32_t GAME_LITTLE_NIGHTMARES_ENHANCED = 10;
   constexpr uint32_t GAME_BULLETSTORM = 11;
   constexpr uint32_t GAME_SIFU = 12;
   constexpr uint32_t GAME_WHAT_REMAINS_OF_EDITH_FINCH = 13;
   constexpr uint32_t GAME_GTA_TRILOGY = 14;

   struct GameInfo
   {
      const char* title;
      uint32_t id = GAME_UNREAL_ENGINE_GENERIC;
      const char* shader_define;
      // Engine version the post process shaders match (major * 100 + minor, e.g. 407), for engines that mixed post process code from another version. The rest of the code keeps the detected version.
      uint16_t post_process_engine_version_override = 0;
      // The game modified the combined LUT parameters and we have a custom branch for them, so don't check them against the stock layout.
      bool custom_combined_lut_layout = false;
   };

   // Expands to the id and its variable name, which is used as shader define too (to avoid defining them twice)
#define UE_GAME_ID(id) id, #id

   struct GameEntry
   {
      // Executable names (case insensitive), unused ones are left empty. Prefix one with its parent folder ("Folder\\Game.exe") if the name alone isn't distinctive.
      std::array<std::wstring_view, 4> executables;
      GameInfo info;
   };

   // List of all the games with special handling. Other games are treated as generic (stock engine behaviour).
   inline constexpr GameEntry games_database[] = {
      {{L"ShadowsOfTheDamned\\game.exe"}, GameInfo{"Shadows of the Damned", UE_GAME_ID(GAME_SHADOWS_OF_THE_DAMNED)}},
      {{L"AbzuGame-Win64-Shipping.exe", L"AbzuGame.exe"}, GameInfo{"Abzu", UE_GAME_ID(GAME_ABZU)}},
      {{L"StateOfDecay2-Win64-Shipping.exe"}, GameInfo{"State of Decay 2", UE_GAME_ID(GAME_STATE_OF_DECAY_2), 0, true}},
      {{L"Vampyr-Win64-Shipping.exe", L"Vampyr.exe"}, GameInfo{"Vampyr", UE_GAME_ID(GAME_VAMPYR)}},
      // 4.8 (e.g. the camera code), but its post process shaders are 4.7's, with a few changes picked from later versions.
      {{L"EthanCarter-Win64-Shipping.exe"}, GameInfo{"The Vanishing of Ethan Carter Redux", UE_GAME_ID(GAME_ETHAN_CARTER_REDUX), 407}},
      // Both Oak games use a modified UE 4.20 post-process shader layout.
      {{L"Borderlands3.exe"}, GameInfo{"Borderlands 3", UE_GAME_ID(GAME_BORDERLANDS_3), 420}},
      {{L"Wonderlands.exe"}, GameInfo{"Tiny Tina's Wonderlands", UE_GAME_ID(GAME_TINY_TINAS_WONDERLANDS), 420}},
      {{L"GetEven.exe"}, GameInfo{"Get Even", UE_GAME_ID(GAME_GET_EVEN)}},
      {{L"Maine-Win64-Shipping.exe"}, GameInfo{"Grounded", UE_GAME_ID(GAME_GROUNDED)}},
      {{L"Atlas-Win64-Shipping.exe", L"Little_Nightmares_Enhanced.exe"}, GameInfo{"Little Nightmares Enhanced Edition", UE_GAME_ID(GAME_LITTLE_NIGHTMARES_ENHANCED)}},
      {{L"StormGame-Win64-Shipping.exe"}, GameInfo{"Bulletstorm: Full Clip Edition", UE_GAME_ID(GAME_BULLETSTORM), 300}},
      {{L"Sifu-Win64-Shipping.exe", L"Sifu-WinGDK-Shipping.exe", L"Sifu.exe"}, GameInfo{"Sifu", UE_GAME_ID(GAME_SIFU)}},
      {{L"FinchGame-Win64-Shipping.exe", L"FinchGame.exe"}, GameInfo{"What Remains of Edith Finch", UE_GAME_ID(GAME_WHAT_REMAINS_OF_EDITH_FINCH)}},
      {{L"LibertyCity.exe", L"ViceCity.exe", L"SanAndreas.exe"}, GameInfo{"Grand Theft Auto: The Trilogy - The Definitive Edition", UE_GAME_ID(GAME_GTA_TRILOGY), 426, true}},
   };

   inline constexpr GameInfo generic_game_info = GameInfo{"Generic Unreal Engine Game", UE_GAME_ID(GAME_UNREAL_ENGINE_GENERIC)};

   inline const GameInfo& GetGameInfoFromID(uint32_t id)
   {
      for (const auto& game : games_database)
         if (game.info.id == id)
            return game.info;
      return generic_game_info;
   }

   // A non generic "forced_id" (e.g. from the user settings) takes priority over the executable detection
   inline const GameInfo& DetectGame(const std::filesystem::path& executable_path, uint32_t forced_id = GAME_UNREAL_ENGINE_GENERIC)
   {
      if (forced_id != GAME_UNREAL_ENGINE_GENERIC)
         return GetGameInfoFromID(forced_id);

      const auto equal_name = [](std::wstring_view a, std::wstring_view b)
      {
         if (a.size() != b.size()) return false;
         for (size_t i = 0; i < a.size(); ++i)
            if (std::towlower(a[i]) != std::towlower(b[i])) return false;
         return true;
      };
      // Match whole path components.
      const auto path = std::filesystem::path(executable_path).make_preferred().native();
      for (const auto& game : games_database)
      {
         for (std::wstring_view executable : game.executables)
         {
            if (executable.empty() || path.size() < executable.size()) continue;
            const size_t start = path.size() - executable.size();
            if ((!start || path[start - 1] == L'\\') && equal_name(std::wstring_view(path).substr(start), executable))
               return game.info;
         }
      }
      return generic_game_info;
   }
}
