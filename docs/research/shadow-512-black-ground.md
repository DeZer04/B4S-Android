# Shadow 512: black ground on a flooded story stage (2026-12-02, offline)

**Symptom (phone A/B, 2026-12-02).** With `patches-540p-shadow512.bin`, the ground of a flooded story stage
renders near black and the characters stay lit. The scene is Hanbei's dialogue, with the message
残り水位わずか ("water level almost gone"). With `patches-540p.bin` (2048² shadows) the same scene is
correct. Osaka in Free Battle looks fine at 512.

**Sources.** The v1.02 eboot (MtDTI property lists, vtables from `build/out/boot.bin` relocations,
capstone) and the game's `nativePS4/rom` archives, read in memory only. Also the phone logs
`build/phone-logs/20261202-{A,B,C,new1}` (A/B: 512; C: 2048) and the 2026-12-02 battle profile
(`20261202-gpuprof`). Nothing here has run on the phone.

## Result

- **No CPU-side size mismatch.** Hypotheses 1 and 2 are ruled out on the CPU side:
  - Every map, cache map, temp/blur texture, viewport and texel-derived constant comes from `mMapSize` (+0xac).
  - Some values come from the texture's own size instead.
  - The eboot's read-only data has no 2048.0f or 1/2048 constant at all.
  - The shadow map cache is off by default. Only spot and point shadows use it, and its copy uses the same
    size as the map.
- **Leading hypothesis (3): bias tuned for 2048 texels.**
  - The bias is never scaled with the map. The shadow casters get `mShadowDepthBias` and
    `mShadowSlopeScaledDepthBias` exactly as the data sets them.
  - In story *events* (dialogue scenes: `demo/evm`, `demo/evf`, `demo/evp` scheduler files), the event's key
    light overwrites the scene's light-space shadow every cut. It sets the view distance (default 500
    instead of 8192, a tight frustum), the depth bias, the slope bias, the back distance and the alpha
    threshold.
  - With a ~500-unit frustum, the event's default bias of 0.5 is about one texel at 2048. At 512 it is a
    quarter of a texel.
  - The maps are R32F filtered maps: the receiver gets `mVarianceEpsilon` and `mPmaxPower`. On these maps,
    too little bias darkens the whole surface instead of drawing acne stripes.
  - Free Battle has no story events, which matches "Osaka fine".
- **Candidate fix (`--shadow-bias-scale both`).** It multiplies both caster biases by 2048/size as the
  constant block is written. It is not confirmed: test it first (below).
- **`--no-shadow-cache`.** Built as asked, but it should not change this bug. The cache is off by default
  and only spot and point shadows use it.

**Files (build/out), 540p, no scene views:**

| File | Contents | Test |
|---|---|---|
| `patches-540p-shadow512-biasfix.bin` | 512² shadows + caster bias x4 | **first** |
| `patches-540p-shadow1024-biasfix.bin` | 1024² shadows + caster bias x2 | second |
| `patches-540p-shadow1024.bin` (existing) | 1024² shadows, no bias change | does 1024 alone show it? |
| `patches-540p-shadow512-nocache.bin` | 512² + ShadowMapCacheEnable forced off | only if the above do not help |
| `patches-540p-shadow1024-nocache.bin` | 1024² + cache off | same |

Existing outputs are unchanged. `patches-540p`, `-shadow512`, `-shadow1024` and `-shadow512-mobile` were
regenerated with the new script and compared byte for byte.

## The shadow classes (v1.02 image offsets)

| Class (DTI, static init 0xb5fa43) | vtable | create maps (+0xb8) | draw (+0xc8) | receiver params (+0x108) |
|---|---|---|---|---|
| uShadow (base, abstract) | 0x13d6ab0 | pure | — | — |
| uLightSpaceShadow (0x151bee0) | 0x13d6bd0 | 0xb52500 | 0xb502d0 | 0xb50b20 |
| uStableShadow (0x151bf18) | 0x13d6cf0 | 0xb570b0 | 0xb53260 | 0xb53800 |
| uUniformShadow (0x151bf50) | 0x13d6e10 | 0xb587c0 | 0xb57840 | 0xb580a0 |
| uSpotShadow (0x151bf88) | 0x13d6f30 | 0xb5abc0 | 0xb59860 | 0xb59db0 |
| uPointShadow (0x151bfc0) | 0x13d7050 | 0xb5f0d0 | 0xb5c1c0 | 0xb5c500 |

**uShadow property list (0xb48ee0).** Each property is shown as offset (default from the constructor
0xb487f0).
- Accessors (getter/setter): mShadowMapType +0x98 (0, 0xb4a060/0xb4a070); mMapSize +0xac (2048,
  0xfed720/0xb4a140); mShadowSlopeScaledDepthBias +0xf0 (0, setter 0xb4a520); mShadowSlopeDepthBias +0xf4
  (0); mStandBy +0xb0; ShadowMapCacheEnable +0x17c (0, 0xfed740/0xb4a670); mManagedType +0x160 (0,
  setter 0xb4a740); mVSMBlurType +0x108 (0, setter 0xb4a880); mDispersion +0xe4 (1.0, setter 0xb4abb0);
  mPCFType.
- Direct fields: mShadowGroup +0xe8; mShadowViewDistance +0x70 (8192); mShadowDepthBias +0xec (0);
  mShadowDistanceScaledDepthBias +0xf4 (0); mAlphaThreshold +0xfc (0.125); mBackforwardViewDistance +0x90
  (4000); mDeferredShadow +0x17a; mPriorityBias +0x164; mDrawEnable +0xb3; mShadowAttn +0xb4;
  mVarianceEpsilon +0x110 (1e-4); mPmaxPower +0x10c (4.0); mBorderGradation +0x100 (0.35);
  mpDepthMap +0x40.
- The maps live at +0x40 (render target), +0x48 (TempTexture, the blur), +0x58 (DepthStencil) and
  +0x60/+0x68 (cache color/depth). Every size setter releases them and calls +0xc0, then +0xb8.

## Hypotheses checked

**1. Cache map or copy sized from another constant: no.**
- ShadowMapCacheEnable (+0x17c) is 0 in the constructor (0xb48ad6). Its setter 0xb4a670 is the only other
  writer, and no code calls the setter directly: it is reached only through the property list.
- The cache state machine is 0xb4f4d0. It snapshots group, biases, view distance and gradation, and drops
  the cache when any of them changes.
- Only uSpotShadow (draw 0xb59870: `cmp byte [rbx+0x17c]` at 0xb599f2) and uPointShadow (0xb5c1d0, 0xb5c1ef)
  read the flag.
- Spot cache maps: 0xb5ac5e–0xb5ad54, `size x size`, the map's own format.
- Point cache maps: 0xb5f19d → 0xb5f210 with `3*size x 2*size`, the same as the point atlas.
- CopyShadowMapCache:
  - spot 0xb5a3d0: viewport `[0,0,size,size]` at 0xb5a451, reading cache +0x60 into map +0x40;
  - point 0xb5cf20: `[0,0,3*size,2*size]` at 0xb5cf9e.
- Nothing mismatches.

**2. Texel constants fixed for 2048: none in the eboot.**
- No 4-aligned 2048.0f (0x45000000) or 1/2048 (0x3a000000) exists anywhere in the read-only data.
- Everything texel-related is computed from `mMapSize` or from the texture:
  - the blur offsets: 0xb4bc90, called with +0xac at 0xb4b7ac;
  - the stable-shadow texel world size `2*min(w,h)/size`: 0xb57a96, 0xb582d8;
  - snapping `size*0.5/extent`: 0xb5562d;
  - point-shadow margins `8/(3*size)`, `(size-16)/(3*size)`: 0xb5c5aa;
  - the type-0 receiver texel size from the map's own width and height: 0xb4ccd3;
  - mips for type-1 non-cascaded maps (log2 down to 8): 0xb57116, 0xb5addb;
  - cascades stacked as `size x size*count`: 0xb52572, 0xb5717b; cascade viewports `(0, i*size, size, (i+1)*size)`
    at 0xb506fa and 0xb5340c.
- The receiver block does hold one fixed constant: `[+0x154] = 1024.0` (0xb4cd51). It is written for every
  size, 2048 included, so it does not explain a change at 512.
- Shaders were not inspected. A hard-coded texel offset in a stage shader would blur shadows, not turn them
  black.

**3. Bias not scaled with texel size: likely.**
- **Casters.** The constant block is written in 0xb4b0d0, the "ShadowCast" setup (vtable +0xf0, 0xb4b740)
  that every class runs before drawing casters. At 0xb4b21a it holds
  `[mShadowDepthBias, mShadowSlopeScaledDepthBias, mAlphaThreshold]`, unscaled. 0xb4b256 picks a different
  raster state when the depth bias is above 0.
- **Receivers.** uLightSpaceShadow writes `mShadowDistanceScaledDepthBias / depth range` to `[+0x158]`
  (0xb50ca0–0xb50cac). No term depends on the map size.
- **Events drive the bias.** The event light class (property list 0x210520) has these fields, with
  defaults from 0x20fb66:

  | Field | Offset | Default |
  |---|---|---|
  | mShadowViewDistance | +0x45c | 500 |
  | mBackforwardViewDistance | +0x460 | 400 |
  | mShadowDepthBias | +0x450 | 0.5 |
  | mShadowSlopeScaledDepthBias | +0x454 | 0.5 |
  | mAlphaThreshold | +0x458 | 0.125 |

  At 0x21001e–0x21009c the light finds the scene's uLightSpaceShadow (0x154ee0 walks the shadow list for DTI
  0x151bee0) and stores into it: view distance through 0xb4eef0 (+0x70), depth bias through 0xb4eec0 (+0xec),
  slope bias through 0xb4a520 (+0xf0), then +0x90 and +0xfc.
- **Where events set it.** A scan of every archive in `nativePS4` for these property names finds them only
  in scheduler (SDL) files: 159 `demo/evm` (in-mission events), 102 `demo/evf` and 182 `demo/evp`. The key
  lights there are named `obj_keyLight_PL` and `obj_keyLight_EM`. No stage archive names mMapSize or
  ShadowMapCacheEnable.
- **Why only that scene.** A tight event frustum with a bias tuned for 2048 is exactly where a 4x larger
  texel makes surfaces shadow themselves. A flat ground under a low key light is the worst case. The
  vertical characters are the least affected.
- **Why black, not stripes.** The battle maps are R32F color + D32S8 (profile: `pass 2048x2048 [R32Sfloat]
  depth D32SfloatS8Uint`). For type-1 maps the receivers get `mVarianceEpsilon` and `mPmaxPower` (0xb4cca8),
  and a TempTexture blur pass exists (0xb4b780). On such filtered exponential or variance maps, missing bias
  gives a uniform dark result.
- **Not checked.** The actual bias values the evm files use (the SDL key format is not decoded), and whether
  the dark ground also shows outside the dialogue. **Question for the user:** does the ground stay black
  after the dialogue closes? If it does, the receiver-side bias at 0xb50ca0 (+0xf4) is the next suspect.

**4. Emulator side: not differentiating so far.**
- Both runs log a pair of `format Undefined, WxWx1` fallback textures the size of the shadow maps:
  `0x40000` bytes in the 512 run and `0x400000` in the 2048 run. That is 1 byte per pixel, likely the S8
  plane of the D32S8 bound as a null texture. It appears with both sizes, so it does not explain the
  difference.
- No other new warnings appear at 512.

**Side effects of `--shadow-size` worth knowing:**
- uPointShadow's own constructor sets 512 (0xb5b5ab). With 1024 the setter therefore makes point shadows
  *larger* than on PS4.
- The bias patch also scales the bias of point shadows, whose size did not shrink at 512. The cost is
  slight peter-panning on torch or point-light shadows.

## Patch bytes (v1.02 image offsets, checked with capstone after applying each file)

**`--no-shadow-cache`** (ShadowMapCacheEnable setter 0xb4a670; pattern
`55 48 89 e5 41 56 53 41 89 f6 48 89 fb 0f b6 83 7c 01 00 00 41 0f b6 ce 39 c8`, unique):

```
0xb4a677: 41 89 f6  mov r14d, esi   ->  45 31 f6  xor r14d, r14d
```
The setter compares 0 with the stored 0 and returns, so the cache never turns on.

**`--shadow-bias-scale both|depth`** (needs `--shadow-size 1024|512`). It replaces 41 bytes at 0xb4b21a.
The only branch into the range is `je 0xb4b243` at 0xb4b218, which targets its end.

```
was: vmovss xmm0,[r14+0xec]; vmovss [rax],xmm0; vmovss xmm0,[r14+0xf0]; vmovss [rax+4],xmm0;
     vmovss xmm0,[r14+0xfc]; vmovss [rax+8],xmm0
now: c4 c1 7b 10 86 ec 00 00 00   vmovsd xmm0, qword [r14+0xec]       ; depth bias, slope bias
     c5 f8 59 05 <rel32>          vmulps xmm0, xmm0, [rip+K]          ; K = (k, k) or (k, 1)
     c5 fb 11 00                  vmovsd qword [rax], xmm0
     c4 c1 7a 10 86 fc 00 00 00   vmovss xmm0, [r14+0xfc]              ; alpha threshold as before
     c5 fa 11 40 08               vmovss [rax+8], xmm0
     66 0f 1f 44 00 00            nop
```

- k = 2048/size. K is the first 4-aligned float pair `(k, k)` (or `(k, 1)` for `depth`) found in read-only
  data after the site. 512: 0x109702c `(4,4,0,0)`. 1024: 0x1066130 `(2,2,0,0)`.
- vmulps reads 16 bytes; the upper lanes are not stored. Only xmm0 is used, which the original code also
  clobbered.
- The values in the objects stay as set, so nothing compounds.

## Phone test order

Run the flooded story stage, with Hanbei's dialogue (残り水位わずか), and Osaka in Free Battle. For each
file, take a screenshot during and after the dialogue.

Each file goes through `tools/phone/app_test.sh start build/out/<file>`, which pushes it over the
`patches-540p-views.bin` slot, so the launcher must be on "540p + scene views (experiment)". Running
`app_test.sh setup` first pushes the new files to `/sdcard/B4S/boot`.

1. **`patches-540p-shadow512-biasfix.bin`.**
   - Ground lit in the dialogue means the bias hypothesis is confirmed.
   - Also check Osaka for detached or floating shadows at the characters' feet (too much bias).
   - If the shadows float visibly, try `--shadow-bias-scale depth` (depth bias only).
2. **`patches-540p-shadow1024.bin`, then `-shadow1024-biasfix.bin`.**
   - Check whether 1024 shows the bug at all.
   - 1024 alone is a 4x cut in shadow pixels (see `adreno-tbr-audit.md`).
3. **If 1 does not help: `patches-540p-shadow512-nocache.bin`.**
   - Expected: no change.
   - Then report whether the ground is also dark outside the dialogue. That points to the receiver bias at
     0xb50ca0, or to the emulator.
4. **With `BB_GPU_PROFILE=1`:** the shadow passes should read `pass 512x512 [R32Sfloat]` (or 1024).
