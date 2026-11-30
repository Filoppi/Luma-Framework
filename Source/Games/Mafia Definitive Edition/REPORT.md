# Mafia: Definitive Edition — Luma mod report

This is the engineering report for the Luma game mod in this folder. It is also the user facing
document: read §1–§3 to install and configure it, and §4 onward for the reverse engineering it is
built on and for the measurements behind its defaults.

The historical measurements below used this setup:

- Windows 11, RTX 5090, 3840x2160, DLAA at native resolution
- ReShade 6.8.0.2155, loaded from `d3d11.dll`
- `nvngx_dlss.dll` **310.9.1.0**
- Keeps the game's output format, colour pipeline and fullscreen choice (see §3.6)

---

## 1. What this is

The game's only anti-aliasing is a temporal resolve that is always on and cannot be turned off, and
it is soft and ghosty. This mod replaces that resolve with **DLAA** (DLSS at native resolution)
using Luma-Framework's super resolution abstraction, the same way Luma's Mafia III mod does it.

It does **not** upscale. It swaps one temporal AA for a better one, and then fixes the handful of
things the game does around that resolve which are wrong for anything but its own TAA.

What it specifically fixes, beyond running DLAA at all:

| Problem in the game | What the mod does |
| --- | --- |
| The resolve runs **twice per frame**; the second call re-resolves the character/skin/transparency layer on top of DLSS's output, so faces and hands got no DLAA at all | Cancels the second resolve (`cancel_second_taa`, on by default) |
| Motion vectors are in **UV space** but read as pixel space | Scales them by the render resolution |
| The main depth is not bound to the resolve | Captures it from the position-buffer fill pass instead |
| Depth is **reversed-Z** | Sets the matching DLSS flag (verified, not assumed) |
| RenoDX can change the resolve colour format | Reads the resolve's colour and motion by their shader slots and validates both (§4.6) |

It keeps the game's tonemapper and output colour pipeline.

---

## 2. Requirements and installation

**Required**

- The game, plus **ReShade 6.8 or newer** — put ReShade's DLL (`d3d11.dll` in this configuration)
  next to `mafiadefinitiveedition.exe` and install ReShade's standard shaders as usual.
- **`nvngx_dlss.dll`** in the game folder (any recent version; 310.9.1.0 is what was developed
  against). Without it DLSS cannot initialise and the mod silently falls back to the game's own AA -
  the panel tells you which of the two is running.
- An RTX GPU.

**Install**

1. Copy `Luma-Mafia Definitive Edition.addon` next to `mafiadefinitiveedition.exe`.
2. Copy the `Luma` **shader** folder (from Luma-Framework's `Shaders/`) next to the executable too.
   This mod uses Luma's global shaders (`Luma/Luma_Scale_VS/PS`,
   `Luma/Luma_Copy_PS`, ...) as well as its own `Luma_MafiaDE_Sharpen`.
3. Start the game and press **Home** to open the Luma panel.
4. **Set the game's Anti-Aliasing setting to Low**, then check the DLSS status in Settings (§3.5).

The `Publishing-Release` build includes the player diagnostics described in §3.8.
Development tools require a development build.

---

## 3. Settings that matter

Player controls are set in the panel and saved to `ReShade.ini`.

### 3.1 Super Resolution

Luma's own **Super Resolution** combo picks the type (DLSS/DLAA here). There is no second on/off
control in this mod, on purpose: the combo already owns that state, and a duplicate control that
writes to a variable nothing reads is exactly the kind of thing that makes a panel look functional
while doing nothing.

### 3.2 DLSS render preset — K by default

Use Luma Core's existing **DLSS Preset** dropdown. **Default** selects **K**, the recommended
preset for a sharper image and lower GPU cost, with some small lights appearing dimmer. **M**
preserves more small bright lights at a higher GPU cost (§6.1, §6.7).

The selected preset also sets the lighting mode. Older configurations with a saved M are migrated
to K once. Select M again to use mode C.

| DLSS preset | Mode | Reflection history |
| --- | --- | --- |
| **Default** or explicit **K** | **B** | The game's original reflection history |
| Explicit **M** | **C** | Raises one reflection-history cap from `0.875` to `1`, keeping the original rejection rules and final `0.96875` clamp (§4.7) |

Both modes use the original HDR resolve input with DLSS automatic exposure enabled and the
game's original diffuse history. Both builds skip proxy encoding and decoding and load no
HDR proxy shaders.

Development builds can temporarily select **A** (native TAA and original reflections),
**B** (DLAA and original reflections), or **C** (DLAA with the raised reflection cap).
Changing the preset restores its default mode.

The **(?)** tooltip beside the preset recommendation explains that the NVIDIA driver can override
Luma's requested preset. To use Luma's selection, set **DLSS Override - Model Presets → Super
Resolution** to **Use the 3D application setting** in the NVIDIA App's Mafia DE program settings.
The mod currently cannot read the preset the driver actually applies or warn automatically when
the driver overrides it. [NVIDIA App instructions](https://www.nvidia.com/en-sg/geforce/news/nvidia-app-update-dlss-overrides-and-more/).

### 3.3 Motion-vector jitter compensation — Off in the player build

DLAA always receives the game's motion vectors, their scale, and the frame's jitter offsets.
**Off** leaves the vectors as supplied. **On** declares that they already include jitter and
asks NGX to subtract it. The checked opaque geometry path had near-zero vectors with a fixed
camera; that observation does not cover every moving or transparent object.

Older M comparisons sometimes showed more high-contrast edge aliasing with Off. Publishing
uses Off even if an older configuration saved On. Development keeps the comparison switch
and its saved value, with Off as the default.

### 3.4 RCAS sharpen — off, available

Off by default. Positive values enable RCAS sharpening; zero and negative values skip the pass.
Use **Reset** to return to zero. See §4.5 for the two sharpening controls that *look* available
and are not.

### 3.5 AA quality must be **Low** — the other two levels cannot use DLAA

The game's anti-aliasing setting has Low/Medium/High, and **only Low runs the temporal resolve this
mod replaces**. At Medium and High the game does not run a temporal anti-aliasing pass at all, so
there is nothing for DLSS to stand in for. §6.5 has the measurements.

Settings reports `DLSS: active` when a recent successful DLSS draw supplied the resolve output
(§4.6). If the required resolve is missing during gameplay, Settings warns you to set the game's
AA to **Low**.

### 3.6 Fullscreen

The mod leaves fullscreen selection to the game and disables Luma's forced flip-model upgrade.
The earlier fullscreen and HDR experiments changed the output path; they do not establish how
exclusive fullscreen behaves with the DLAA-only configuration.

---

### 3.7 Diffuse lighting

K and M both use the game's diffuse indirect-light history. The FP16 history and extended
diffuse-history cap experiments are retired (§4.7).

### 3.8 Diagnostics

Expand **Diagnostics** at the bottom of the player controls in **Settings** to see whether the
resolve is running, its shader hash, and the **Hooked** and **SR draws** counts. The probe log
listed here, `LumaMafiaDE-probe.log`, is written beside the game executable. Diagnostics starts
collapsed.

## 4. How it works

Passes are identified by **disassembly fingerprint × live binding**, not by hash alone.

| Pass | Hash | Role |
| --- | --- | --- |
| Temporal resolve | `0x37B05605` / `0x7B9B914F` | **Replaced by DLSS.** 3 textures: t0 = jittered HDR colour (R11G11B10_FLOAT), t1 = TAA history, t2 = UV space motion vectors (R16G16B16A16_FLOAT). 3x3 Karis variance clamp. Runs only at AA Low. |
| FXAA on R32 | `0x2B974E48` | **Deliberately not hooked.** All four of its FXAA taps read t0, which is a *single channel* R32_FLOAT auxiliary buffer, not the colour. Feeding it to DLSS as the colour source is what produced the original "heavy noise" report. |
| Position fill | `0x121A4A96` | Geometry pass, depth test and write enabled → the main depth is captured from here, because the resolve itself runs with depth testing disabled and has no DSV bound. |
| Tonemapper | `0x916B1D65` | Reference point, **not** replaced. Same hash as RenoDX's, so independently confirmed. See §6.3. |
| Depth of field | `0xA6CCD59B` | Reference point. |
| Bloom bright | `0x5C8BCE6A` | 5-tap mean + `max(., 0)`. Left alone. |
| Post-tonemap sharpen | `0x747C6210` | **Never runs during gameplay** in practice - see §4.5. Never cancel this draw. |

### 4.1 Motion vectors

This game has **no standalone raw motion vector buffer**. The resolve's own t2 is the motion vector,
confirmed by sniffing ~5.1M draws for any full-resolution two-channel float texture that a pixel
shader binds. It is stored in **UV space**, so it must be scaled by the render resolution before it
is handed to DLSS (Mafia III's mod does the same).

### 4.2 Jitter

Read from the resolve's pixel shader constant buffer slot 0, floats 32 and 33. They are already in
pixel space (-0.5..0.5, quantised to an 8 phase Halton sequence), and are handed to DLSS as-is: no
NDC conversion and no sign flip. They were located by diffing constant buffer dumps across frames -
they are the only values that change every frame and sit in that range.

Measured: changing this value (one frame late, sign flipped, or both) makes **no visible difference**
with DLSS 310.9.1.0, so it is not worth chasing if something looks wrong. See §6.2.

### 4.3 Depth

Reversed-Z, and **verified rather than assumed**: the main geometry pass runs with
`DepthFunc = D3D11_COMPARISON_GREATER_EQUAL`, i.e. far plane at 0. An in-game A/B of the DLSS flag
shows no visible difference at all, which is exactly why it needed a hard judge like that probe -
getting it wrong only shows up as wrong disocclusion at occluded edges.

The trap this guards against: the position-buffer fill pass is a bare `mov o0.xyzw, v0.xyzw` with
zero resources, so the engine also reuses it for depth-only draws whose DSV is a **shadow cascade
atlas** (2048x2048 R16_TYPELESS, two array slices). Taking whatever the last matching draw bound
made the main depth flip-flop between the real one and that atlas within a single session. The
discriminator is size and slice count: the main depth is at least (almost) the render resolution and
a single slice, and the format is deliberately not whitelisted.

### 4.4 The second resolve

The resolve runs **twice per frame** for different parts of the image (same shader hash both times;
Mafia III's mod documents the same thing with "this happens 3 times"). The second call covers the
character / skin / transparency layer. If it is allowed to run, the game's own TAA re-resolves that
layer on top of the DLSS output, which is why faces and hands showed no DLAA and no noise reduction
effect while the rest of the frame did. `cancel_second_taa` cancels it. DLSS writes the whole frame.

### 4.5 Sharpening: two controls that look real and are not

- **The game's own post-tonemap sharpener (`0x747C6210`) never runs during gameplay.** The probe log
  contains zero `[sharpen]` lines across long sessions, and that pass is instrumented to print on its
  first four draws. RenoDX labels the very same hash "loading screen". So scaling its `cb0[0].z` - 
  which the mod can do - does nothing, and the slider for it was removed from the shipping panel.
  **Never cancel that draw either**: its `mul r0, r0, v1` sits *outside* its own
  `if (strength > 0)` block, so cancelling removes a per-pixel multiply and turns the screen black.
- **DLSS's own sharpness parameter is not reachable through Luma.** `DLSS.cpp` declares
  `float sharpness = 0.f; // Unused` and only ever passes it out of `NGX_DLSS_GET_OPTIMAL_SETTINGS`;
  it never reaches the eval parameters. Only FSR honours `draw_data.user_sharpness`.

That leaves the mod's own RCAS pass (§3.4) as the only real sharpening control.

---

### 4.6 RenoDX resource upgrades and SR continuity

The two temporal resolves use **t0=current colour, t1=history, t2=motion**, as confirmed by both
disassemblies. RenoDX can hot-swap R11G11B10 colour targets to RGBA16F during effects/video
processing. Selecting the first R11 texture as colour and the first RGBA16F texture as motion
then selects history as colour, or colour/history as motion. The automatic path now uses the
resolve's semantic t0/t2 bindings and validates the live views with `taa_inputs.h`.

Colour accepts typed R11G11B10_FLOAT or R16G16B16A16_FLOAT; motion accepts typed
R16G16B16A16_FLOAT. Inputs must be full render size, single mip/slice/sample and expose mip 0.
R32, missing motion and unsupported subresources leave the game's AA in charge. The output is
validated separately, and all acquired SRV/RTV references use `com_ptr`, including early returns.
Typeless colour/MV resources are not part of this verified contract; the existing depth path is
unchanged. No cross-format copy or RenoDX-specific private API is needed.

The input-role fix alone was confirmed in game to remove the reported shake while keeping DLAA
active with RenoDX in both scRGB and HDR10. The root-cause validation used that input-only build.

SR history also becomes discontinuous when a resolve runs but SR rejects its inputs or fails.
`OnPresent` requests a reset after any frame without a successful SR draw. Only a successful
evaluation consumes that request; failed `UpdateSettings` is not followed by `Draw`. This
lets DLAA restart history after a failed frame or a video. Alternating ping-pong resources
during continuous successful frames preserves history.

The probe records colour formats and changes in draw and reset outcomes. The panel reports
`DLSS: active` only when a recent successful draw supplied the output. The status distinguishes
DLSS selection from active rendering, an idle resolve and a fallback to the game's AA. If the
world is rendering without a resolve, it prompts the player to set AA to Low.

Startup status uses the saved SR selection. Core can clear its live selection when initialization
is unavailable without saving that fallback; a saved or default Auto/DLSS request still reports
`unavailable`, while an explicit None or another SR method reports `not selected`.

The D3D11 WARP input tests cover four colour/history format combinations and seven invalid-input
cases. The earlier RenoDX game validation covered input roles and recovery. The new K and M
combinations have yet to be verified in game.

### 4.7 Reflection and diffuse history

Reflection compute shader `0xE967D545` reads history at **t8** and motion/metadata at **t11**.
Mode B uses the original shader. Mode C raises the upper bound in
`min(z * (.666 + .333 * w), cap)` from `0.875` to `1`. The roughness, luminance and
spatial/motion rejection rules and the final `0.96875` clamp are retained. Samples at or below
the original upper bound get the same weight. The patch requires the matching instruction and
validated live bindings. Lighting runs before the resolve, so the raised cap requires a
successful DLAA draw on the previous frame.

Diffuse indirect lighting uses compute shader `0x2991B691`, with history at **t6** and
motion/metadata at **t7**. Its output feeds the diffuse composite (`0xEF07B6AB`,
`albedo * indirect + direct`). The longer-cap and private FP16 history experiments are archived.

### 4.8 Development-only current-input exposure experiment

The external exposure, exposure-scale and capture experiments are archived. Both product
modes use DLSS AutoExposure with the original HDR colour input. The game's exposure texture
is produced after the resolve in the inspected frame (§6.3).

### 4.9 Standalone NGX content-retention reproduction

Controlled NGX tests reproduced preset K's small-light loss from known HDR inputs outside
the game's lighting chain. The tests established sensitivity to the colour/exposure
configuration. The model-internal cause remains unknown.

### 4.10 Bounded HDR proxy

The retired K proxy converted the resolve colour to bounded UNORM for NGX and decoded the
result back to HDR. During recovery from video, alternating R11 and FP16 bindings could
switch the old proxy between LDR and HDR every frame, repeatedly resetting DLAA history.
The proxy and its shaders are archived. Its neon and three-cutscene acceptance applies
to that historical configuration only.

The investigation into dark-room ghosting with K, proxy and NR, and into banding around the
SR step, has ended. Same-frame captures attributed the observed band in the single-pass
Upscaled sample to NR Auto black-level restoration's hard threshold. The ghosting cause was
unresolved. This release changes the DLAA path and leaves NR unchanged.

## 5. Facts that took the longest to establish

Do not re-litigate these; each cost a session.

1. **There is no raw MV buffer** (§4.1) and the resolve's t2 is the motion vector.
2. **The MVs must be scaled by the render resolution**, not read as pixel space. Reading UV space
   vectors as pixel space shrinks the perceived motion by a factor of 3840, which makes DLSS see
   essentially random motion - that was the original "heavy noise".
3. **The frame jitter is a separate DLAA input.** The MV jitter flag only controls compensation
   of the supplied vectors (§3.3).
4. **Depth is reversed-Z, and it must be captured from the position fill pass**, with the shadow
   atlas trap handled (§4.3).
5. **Jitter and depth flags show no visible difference in an A/B**, so they need a hard judge
   (constant buffer diffing, a depth function probe) rather than eyeballing.
6. **The game has no user-facing image quality controls at all** (§6.3): the tonemapper's curve
   parameters are hardcoded engine constants, and no post-process pass owns a "sharpen" or
   "quality" value. Graphics presets change nothing in the post chain - an early measurement that
   looked like they did was actually the film grain's rotation matrix animating, plus texel sizes
   changing with resolution.
7. **Only AA=Low runs a temporal resolve, and cutscenes run no 3D at all** (§6.5, §6.6). Both looked
   like mod bugs for a while - "DLSS silently stops working at AA=Medium/High" and "the cutscene has
   no anti-aliasing". Neither is something this mod can fix, and what settled both was recording the
   set of pixel shaders drawn on every frame and diffing it across the transitions, rather than
   reasoning about which pass ought to own which setting.

---

## 6. Measurements

### 6.1 DLSS render presets

Earlier native-resolution comparisons used the original HDR colour path in a rainy night
scene (neon behind a wet window, puddles, dark bar floor and sofa) and on sunlit ground at
noon. K produced sharper results with less observed flicker, while M retained neon brightness
and glow closer to native TAA. M drew more power in those comparisons. The observations
cover those scenes and configurations. They predate the current K/B and M/C mapping.

### 6.2 `mvs_jittered` and jitter timing

These earlier comparisons used the original colour path. See §3.3 for the current choice.

| configuration | result |
| --- | --- |
| `ON` | softer, more noise on bright sky / sunlit ground |
| `OFF` | sharper, less noise, more aliasing on high contrast edges; reflections unaffected |
| jitter one frame late / sign flipped / both | **no visible difference** at all |
| `hdr` input off with unchanged HDR source | breaks contrast |
| MV scale set to 1.0 (wrong) | dramatically worse - and the fastest way to see what real ghosting looks like here |

### 6.3 The tonemapper (`0x916B1D65`)

Reverse engineered to settle whether it owns any usable control. These findings came from SM5
disassemblies of `0x916B1D65` and `0xDFE68AFF` (a deferred lighting pass rather than a post process).
The raw disassembly dumps are not needed to build or run the mod. The essentials:

- It is a full post chain in one shader: chromatic aberration, bloom, an additive detail layer, a
  hue-preserving contrast curve, a **3D colour grading LUT** (16³, bound at t9, blended at 0.8), a
  saturation trim, a rotating film-grain overlay, a vignette, and a dithered 8-bit output.
- **It contains no sharpening at all** - no neighbourhood filter, no unsharp mask, no CAS/RCAS. The
  frame tail's other six shaders are a deferred lighting pass, three single-sample blits and two
  zero-sample ROP passes. **So there is no game-side sharpening constant to expose anywhere in this
  title.** That is what closed the original "find the sharpening" investigation.
- Its operator is a single enum in `cb0[3].x`: `0` and `1` clamp to 1 (SDR, what the game uses),
  while **`-2` is literally `max(exposure * colour, 0)` with no curve and no clamp**, i.e. linear
  unclamped HDR, and `-1`, `-3`, `-4` are also unclamped.
- **Exposure and white point are not in a constant buffer.** They live in a **1x1 texture** (t4,
  R16G16B16A16_FLOAT). The producer `0x54D0E242` writes adapted luminance to `.x`, exposure `E`
  to `.y`, `1/E` to `.z`, and the white point to `.w`. The tonemapper's
  `ld r0.yz, ..., t4.xywz` reads **`.y` and `.w`**, then multiplies colour by `E`.
  Earlier readings labelled `.x/.y` as exposure/white point; those labels were incorrect.
  One later sample was approximately `[.004684, 63.969, .015625, .088379]`.
  This exposure is produced **after** the temporal resolve in the inspected frame; neither its
  `.x` nor an unverified previous-frame `.y` is a valid drop-in DLSS exposure. It also does not
  establish that the SR input uses that value as pre-exposure.
- The Uncharted2 parameters (`cb1[4]` = 0.22/0.30/0.10, `cb1[5]` = 0.20/0.01/0.30) are hardcoded
  engine constants and never change.

### 6.4 HDR output

**Verdict: this mod ships without a native HDR container, but this is *not* a limitation of the
game, and it is an open problem rather than a closed one.**

What happens with Luma's own swapchain upgrade (`swapchain_format_upgrade_type = AllowedEnabled`),
in all three configurations tried:

| container | format | present model | result |
| --- | --- | --- | --- |
| scRGB | `R16G16B16A16_FLOAT` | flip forced | 8 draws/frame, black screen |
| HDR10 | `R10G10B10A2_UNORM` | flip forced | 8 draws/frame, black screen |
| scRGB | `R16G16B16A16_FLOAT` | `DISABLE_SWAPCHAIN_FLIP_MODEL 1` | 8 draws/frame, black screen |

In every case the upgraded swapchain really is created and Luma logs no error at all, but the TAA
resolve never runs and DLSS never draws: the renderer goes idle while frames keep being presented.

**The same game runs fine at those formats through RenoDX.** RenoDX's mafiade add-on drives it at
`r10g10b10a2_unorm` (HDR10, `hdr10_st2084`) and at `r16g16b16a16_float` (scRGB) with clean gradients
and zero errors over 30-60 s runs. The difference is the mechanism: RenoDX **proxies** the swapchain
(its own proxy vertex/pixel shaders plus resource cloning, via `renodx::mods::swapchain`), while Luma
changes the game's own swapchain **in place** and additionally forces `DXGI_SWAP_EFFECT_FLIP_DISCARD`
and, when `prevent_fullscreen_state` is set, `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT`.
One of those is what this game rejects. That is the open question, and it is a tractable one because
a working reference exists.

The current mod only replaces AA. It sets `swapchain_upgrade_type` to `None` and disables Luma's
display composition, following the existing DLSS-only mods. It does not force SDR, rewrite the
DisplayMode setting, or convert the game's final image. The shared `SDR_OUTPUT_TRANSFORM` changes
are unnecessary and have been removed. Native HDR integration would need separate implementation
and testing.

**One caveat on those three measurements.** They were taken with RenoDX's HDR10 channel and
OptiScaler's XeFG/NR both live on the same swapchain: `ReShade.log` from that session shows both
add-ons loading and RenoDX upgrading resources `b8g8r8a8 -> r16g16b16a16`. So "this game rejects
Luma's in-place upgrade" was never fully separated from "three tools reached for one swapchain at
once". A single-variable retest with RenoDX and OptiScaler disabled is still needed before
attributing the failure to the game or any one swapchain mechanism. The DLAA-only mod does not
expose or read a `NativeHDRContainer` setting.

### 6.5 AA quality: only Low runs the resolve

The animation setting has three levels and **only Low runs a temporal resolve**. This was measured
with a per-frame pixel shader set diagnostic over one session that walked Low -> Medium -> High ->
Low and then watched a cutscene.

| segment | frames | distinct pixel shaders | contains `37B05605` / `7B9B914F` (the resolves) |
| --- | --- | --- | --- |
| AA = Low (step 1) | 4676-11900 | 109-110 | **yes** |
| AA = Medium | 11943-13743 | 147-176 | **no**, in none of 15 snapshots |
| AA = High | 14629-16253 | 147-177 | **no**, in none of 15 snapshots |
| AA = Low again | 17085-18902 | 101-150 | **yes** |
| back at the same spot | 53484-53664 | 107-110 | **yes**, identical to step 1 hash for hash |

Supporting evidence:

- The `resolve hooked` counter is completely static across both non-Low segments.
- Medium and High differ by exactly one hash - they are the same render path.
- All 67 shaders that appear at Medium/High but not at Low were disassembled: every one of them has
  vertex input, MRT output and a light array (`CB1[254]`), i.e. they are geometry passes, not
  post-processing.
- Screening all 147 shaders of the Medium/High set for neighbourhood sampling (`sample >= 9`) found
  no temporal resolve either.

**So at Medium and High the game is not doing temporal anti-aliasing at all.** That is why replacing
the resolve with DLAA does nothing there - there is no draw to replace. It also means the AA slider
stops describing anti-aliasing quality once DLAA is in play, which is why §3.5 says to leave it on
Low.

### 6.6 Cutscenes: what actually runs on screen

Cutscenes (and the main menu and the loading screens) are **pre-rendered video**, not a 3D render
with anti-aliasing turned off. The same per-frame shader set shows it directly:

```
[set] frame 23001: 7 pixel shaders: 00D96EAE 48A2BAAB 61A36F70 6B824D1B A7799306 BBFBB5A1 D870A196
[set] frame 49615: 6 pixel shaders: 00D96EAE 48A2BAAB 61A36F70 6B824D1B A7799306 BBFBB5A1
```

- 6-8 shaders against 100-190 while the world is being drawn, with **no resolve and no tonemapper**.
- Every 3D-to-flat transition in the session was clean: 17 of them, with no intermediate state.
- `0x00D96EAE` is the video/letterbox pass, and the mod already counts its draws for exactly this
  reason - see `video_pass_draws`, which exists so a cutscene can be told apart from a menu by the
  log rather than by asking.

Consequences, none of which are fixable from this side:

- **There is nothing to anti-alias.** A video has no geometry edges; the content is already fully
  resolved pixels, so "turn AA on during cutscenes" is not a meaningful goal.
- **DLSS SR, RR and NR all need guides** (depth, motion vectors, and for RR the G-buffer). A video
  frame has none of them, so running them there means synthesising them: estimated optical flow plus
  a constant depth. That is what Magpie's colour-only path does and it works, but it is a different
  pipeline rather than a flag in this mod.
- **Frame generation over video** is subject to the same missing-guide problem.

The mod's own contribution to that problem is the detection signal, and it is reliable: a frame with
no tonemapper is a frame that is not rendering the world. The transition is a single frame wide, so
the signal is available at the exact frame the cutscene starts.

---

### 6.7 Preset K exposure trade-off

In an earlier original-HDR comparison with AutoExposure enabled, a rainy-window sign at
the K resolve output measured about 47% of native TAA's mean linear brightness. A desk lamp
stayed within about 1% and the sofa within 5%. The loss occurred before bloom and tonemapping
and varied by feature.

Disabling AutoExposure brightened the sign but produced severe character-edge ghosting on
fast camera turns in dark scenes. The product keeps AutoExposure enabled and accepts the
small-light loss with K.

## 7. Known limitations

1. **K can dim small lights** on the original HDR path (§6.7). A driver model override can take
   precedence over the requested preset (§3.2).
2. The mod uses the game's diffuse history, including its original temporal behaviour (§4.7).
3. **No native HDR output through this mod** (§6.4). Not a game limitation; the mechanism is unsolved.
4. **No game-side sharpness control exists to expose** (§6.3).
5. DLAA runs at native resolution and costs more than the game's TAA.
6. **The game's AA must be set to Low.** Medium and High run no temporal resolve, so DLAA cannot
   engage there (§6.5). Nothing on this side can change that.
7. **Cutscenes are pre-rendered video.** They cannot be anti-aliased, and they cannot be fed to
   DLSS SR/RR/NR or to frame generation by this mod, because a video frame carries none of the
   guides those features need (§6.6).
8. **The probe log is a single file** (`LumaMafiaDE-probe.log`, overwritten each run), with a
   50000-line cap that writes "[line cap reached, further output suppressed]" into the file when it
   is hit. Nothing is ever renamed or deleted. A release build emits roughly one line per five
   seconds plus a few one-off events, so the cap is many hours away; it exists because the older
   behaviour of returning silently from the logger is what made a session's tail disappear without
   anyone noticing.

---

## 8. Credits and licence

**About** identifies the **Mafia: Definitive Edition Luma mod** and describes native-resolution
DLAA with optional RCAS sharpening. It credits **williamstosh** for the mod and **Pumbo (Filoppi)**
for Luma-Framework. Luma Core adds **Version** and **Development State** automatically.
[Mod source](https://github.com/Filoppi/Luma-Framework/tree/main/Source/Games/Mafia%20Definitive%20Edition) · [Luma-Framework](https://github.com/Filoppi/Luma-Framework/)

- Luma-Framework provides the super resolution abstraction, the display composition, the resource
  upgrade machinery and the add-on loader. The Custom MIT licence is in the repository root.
- The DLSS preset measurements, the tonemapper anatomy and the HDR container verdict were measured
  on this machine and are recorded with their raw logs; they are not theory.
- The tonemapper findings above were obtained with `D3DDisassemble` on Luma shader dumps.
