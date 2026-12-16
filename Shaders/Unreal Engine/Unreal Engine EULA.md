# Unreal Engine derived code

Some of the Unreal Engine shaders of Luma contain code modified from Unreal Engine source code, Copyright Epic Games, Inc.
That code is Licensed Technology under the Unreal Engine End User License Agreement (EULA), and recipients may only use it under the terms of that agreement.
It's not covered by the Luma license, and it's not an official Epic Games product.

The current agreement is available from [Epic Games](https://www.unrealengine.com/eula/unrealengine).

These files are licensed under the Unreal Engine EULA (each one states it in its header):
- "Luma_CombineLUT.hlsl"
- "Luma_Tonemap_UE4_Legacy.hlsl"
- "Includes/CombineLUTACES.hlsl"
- "Includes/CombineLUTBindings.hlsl"
- "Includes/CombineLUTWhiteBalance.hlsl"
- "Includes/FilmicToneMapper.hlsl"

Every other Luma file, including the ones the files above include or call into, remains under the Luma license (see "LICENSE.md" in the repository root).
In particular, "Includes/LumaHDR.hlsl" (Copyright Gamma Studios) isn't derived from Unreal Engine source code, and the Unreal Engine EULA grants no rights to it.
