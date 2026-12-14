#pragma once

// Decompiles dumped game shaders to hlsl with 3DMigoto's "cmd_Decompiler.exe" (from the "Decompiler" shaders folder).
// The decompiler runs in the background, writing the hlsl next to the dumped cso, then the hlsl is moved to the game shaders folder
// and loaded as the replacement of the shader.
// Included by "core.hpp" after "DumpShader()". Only to be used from the UI thread.
namespace Decompiler
{
   struct Job
   {
      uint32_t shader_hash = 0;
      uint64_t pipeline_handle = 0; // The pipeline to load the replacement for, once decompiled
      std::filesystem::path hlsl_path;
      std::future<std::string> result; // The error, empty on success
   };
   std::vector<Job> jobs;

   // Outcome of the last decompilation request, to show in the UI next to its shader
   std::string status;
   uint32_t status_shader_hash = 0;

   bool IsRunning(uint32_t shader_hash)
   {
      return std::any_of(jobs.begin(), jobs.end(), [shader_hash](const Job& job) { return job.shader_hash == shader_hash; });
   }

   // Whether the game shaders folder has a file for this hash (e.g. a hlsl or a pre-built cso), whether it's loaded or not.
   // The folder listing is cached for a second, as this is polled by the UI every frame.
   bool HasShaderFile(uint32_t shader_hash)
   {
      static std::unordered_set<std::string> file_names; // Upper case
      static std::chrono::steady_clock::time_point last_refresh_time;
      const auto now = std::chrono::steady_clock::now();
      if (now - last_refresh_time > std::chrono::seconds(1))
      {
         last_refresh_time = now;
         file_names.clear();
         const auto game_shaders_path = shaders_path / Globals::GAME_NAME;
         std::error_code ec;
         for (const auto& directory : { game_shaders_path, game_shaders_path / "Dev" })
         {
            for (const auto& entry : std::filesystem::directory_iterator(directory, ec))
            {
               const auto extension = entry.path().extension();
               if (entry.is_regular_file(ec) && (extension == ".hlsl" || extension == ".cso"))
               {
                  std::string file_name = entry.path().filename().string();
                  std::transform(file_name.begin(), file_name.end(), file_name.begin(), [](unsigned char c) { return char(std::toupper(c)); });
                  file_names.emplace(std::move(file_name));
               }
            }
         }
      }

      std::string hash_string = Shader::Hash_NumToStr(shader_hash, false);
      std::transform(hash_string.begin(), hash_string.end(), hash_string.begin(), [](unsigned char c) { return char(std::toupper(c)); });
      // Files that list their hashes in c++ (with "0x########")
      for (const auto& redirected_hashes : redirected_shader_hashes)
      {
         for (const auto& redirected_hash : redirected_hashes.second)
         {
            std::string redirected_hash_upper = redirected_hash;
            std::transform(redirected_hash_upper.begin(), redirected_hash_upper.end(), redirected_hash_upper.begin(), [](unsigned char c) { return char(std::toupper(c)); });
            if (redirected_hash_upper == hash_string)
               return true;
         }
      }
      hash_string = "0X" + hash_string;
      return std::any_of(file_names.begin(), file_names.end(), [&hash_string](const std::string& file_name) { return file_name.find(hash_string) != std::string::npos; });
   }

   std::filesystem::path GetExecutablePath()
   {
      std::filesystem::path path = shaders_path / "Decompiler" / "cmd_Decompiler.exe";
#if defined(SOLUTION_DIR) && (!defined(REMOTE_BUILD) || !REMOTE_BUILD)
      // The shaders folder of the game might not include the decompiler
      if (!std::filesystem::is_regular_file(path))
      {
         path = std::filesystem::path(SOLUTION_DIR) / "Shaders" / "Decompiler" / "cmd_Decompiler.exe";
      }
#endif
      return path;
   }

   // Names the hlsl after the pipeline custom name (if any), followed by the hash and shader model, as expected by the shaders loading
   std::string MakeHLSLFileName(const std::string& custom_name, uint32_t shader_hash, const std::string& type_and_version)
   {
      std::string name;
      for (const char c : custom_name)
      {
         if (c == '\0')
            break;
         if (std::isalnum(static_cast<unsigned char>(c)))
            name += c;
         else if ((c == ' ' || c == '_' || c == '-') && !name.empty() && !name.ends_with('_'))
            name += '_';
      }
      while (name.ends_with('_'))
         name.pop_back();
      if (name.empty())
         name = "Decompiled";
      return name + "_" + Shader::Hash_NumToStr(shader_hash, true) + "." + type_and_version + ".hlsl";
   }

   // Runs on a background thread
   std::string Decompile(const std::filesystem::path& executable_path, const std::filesystem::path& cso_path, const std::filesystem::path& hlsl_path)
   {
      // The decompiler writes the hlsl next to the cso
      std::filesystem::path decompiled_path = cso_path;
      decompiled_path.replace_extension(".hlsl");
      std::error_code ec;
      if (std::filesystem::exists(decompiled_path, ec) || ec)
         return "Cannot safely write the decompiler output at \"" + decompiled_path.string() + "\"";

      std::wstring command_line = L"\"" + executable_path.wstring() + L"\" -D \"" + cso_path.wstring() + L"\"";
      STARTUPINFOW startup_info = {};
      startup_info.cb = sizeof(startup_info);
      PROCESS_INFORMATION process_info = {};
      // Run it from its directory, so it uses the "d3dcompiler" dlls next to it
      if (!CreateProcessW(executable_path.c_str(), command_line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, executable_path.parent_path().c_str(), &startup_info, &process_info))
      {
         const DWORD error = GetLastError();
         return "Failed to start \"" + executable_path.string() + "\" (Windows error " + std::to_string(error) + ")";
      }
      DWORD exit_code = 1;
      constexpr DWORD timeout_ms = 60000;
      const DWORD wait = WaitForSingleObject(process_info.hProcess, timeout_ms);
      if (wait == WAIT_OBJECT_0)
      {
         GetExitCodeProcess(process_info.hProcess, &exit_code);
      }
      else
      {
         TerminateProcess(process_info.hProcess, 1);
      }
      CloseHandle(process_info.hThread);
      CloseHandle(process_info.hProcess);

      if (wait == WAIT_TIMEOUT)
         return "Shader decompilation timed out after 60 seconds";
      if (exit_code == 0xC0000135 || exit_code == 0xC000007B)
         return "Missing or incompatible decompiler DLL. Restore the x64 DLLs in the Decompiler folder.";
      if (exit_code != 0 || !std::filesystem::is_regular_file(decompiled_path, ec))
      {
         return "The decompiler failed on \"" + cso_path.filename().string() + "\"";
      }
      // A replacement may have appeared while the process was running. Never overwrite it.
      if (!MoveFileW(decompiled_path.c_str(), hlsl_path.c_str()))
      {
         ec = std::error_code(GetLastError(), std::system_category());
         return "Failed to move the hlsl to \"" + hlsl_path.string() + "\" (" + ec.message() + ")";
      }
      return {};
   }

   // Dumps the shader (if it wasn't already) and decompiles it in the background, "Update()" then loads it once done.
   // Supports being called with "s_mutex_generic" locked.
   void Start(uint64_t pipeline_handle, uint32_t shader_hash, const std::string& custom_name)
   {
      if (IsRunning(shader_hash))
         return;
      status_shader_hash = shader_hash;

      const auto executable_path = GetExecutablePath();
      if (!std::filesystem::is_regular_file(executable_path))
      {
         status = "Decompiler not found at \"" + executable_path.string() + "\"";
         return;
      }

      // The bundled build uses the shader compiler next to it. Other builds can use the system one.
      const auto compiler_path = executable_path.parent_path() / "d3dcompiler_47.dll";
      if (std::filesystem::is_regular_file(executable_path.parent_path() / "Decompiler-NOTICE.txt") && !std::filesystem::is_regular_file(compiler_path))
      {
         status = "Missing decompiler DLL \"" + compiler_path.string() + "\"";
         return;
      }

      std::filesystem::path cso_path;
      std::string type_and_version;
      {
         const std::lock_guard<std::recursive_mutex> lock_dumping(s_mutex_dumping);
         const auto cached_shader = shader_cache.find(shader_hash);
         if (cached_shader == shader_cache.end() || cached_shader->second == nullptr)
         {
            status = "The original shader binary is not available";
            return;
         }
         type_and_version = cached_shader->second->type_and_version;
         if (type_and_version.empty())
         {
            status = "The shader type and model are unknown, the hlsl couldn't be named";
            return;
         }
         cso_path = shaders_dump_path / (Shader::Hash_NumToStr(shader_hash, true) + "." + type_and_version + ".cso");
         if (!std::filesystem::is_regular_file(cso_path))
         {
            DumpShader(shader_hash);
         }
      }
      if (!std::filesystem::is_regular_file(cso_path))
      {
         status = "Failed to dump the shader to \"" + cso_path.string() + "\"";
         return;
      }

      const auto hlsl_path = shaders_path / Globals::GAME_NAME / MakeHLSLFileName(custom_name, shader_hash, type_and_version);
      std::error_code ec;
      if (std::filesystem::exists(hlsl_path, ec))
      {
         status = "\"" + hlsl_path.filename().string() + "\" already exists";
         return;
      }
      std::filesystem::create_directories(hlsl_path.parent_path(), ec);

      if (ec)
      {
         status = "Cannot create the shader folder (" + ec.message() + ")";
         return;
      }

      status = "Decompiling...";
      jobs.push_back({ shader_hash, pipeline_handle, hlsl_path, std::async(std::launch::async, Decompile, executable_path, cso_path, hlsl_path) });
   }

   // Loads the shaders that finished decompiling. Needs to be called without "s_mutex_generic" locked.
   void Update(DeviceData& device_data)
   {
      for (auto it = jobs.begin(); it != jobs.end();)
      {
         if (it->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
         {
            ++it;
            continue;
         }

         std::string error = it->result.get();
         status_shader_hash = it->shader_hash;
         if (error.empty())
         {
            status = "Decompiled to \"" + it->hlsl_path.filename().string() + "\"";
            {
               const std::unique_lock lock(s_mutex_generic);
               const auto pipeline_pair = device_data.pipeline_cache_by_pipeline_handle.find(it->pipeline_handle);
               if (pipeline_pair != device_data.pipeline_cache_by_pipeline_handle.end() && pipeline_pair->second != nullptr)
               {
                  pipeline_pair->second->manually_unloaded = false;
               }
            }
            LoadCustomShaders(device_data, { it->pipeline_handle }, true);
         }
         else
         {
            status = std::move(error);
         }
         it = jobs.erase(it);
      }
   }
}
