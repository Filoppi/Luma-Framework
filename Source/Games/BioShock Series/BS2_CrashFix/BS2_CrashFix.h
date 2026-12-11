#pragma once

// Called from the patching thread, once per patch that could not be applied and once at the end
using CrashFixLogFunction = void (*)(bool warning, const char* message);

void ApplyCrashFix(CrashFixLogFunction log_function = nullptr);
void CloseCrashFix();
