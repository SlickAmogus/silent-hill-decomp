# Ray tracing

The port can trace the flashlight's shadows with hardware ray tracing in place
of the shadow map. It is off by default.

## Turning it on

| Where | How |
|---|---|
| `config.cfg` | `rt_shadows = 1` |
| Console | `rtshadows 1` (saved to the config) |

It needs all of these:

- `renderer = gl`, the native OpenGL renderer.
- A flashlight mode with shadows (`flashlight_mode = 1` or `3`).
- A GPU and driver with Vulkan 1.2, `VK_KHR_acceleration_structure` and
  `VK_KHR_ray_query` (NVIDIA RTX, AMD RX 6000 and later, Intel Arc).
- An OpenGL driver that can share images with Vulkan
  (`GL_EXT_memory_object_win32`, `GL_EXT_semaphore_win32`).
- Windows.

When any of them is missing the shadow map is used, and the log says why in one
`[RT]` line. The console command `rtshadows` prints the same reason.

## Settings

| Key | Console | Default | Meaning |
|---|---|---|---|
| `rt_shadows` | `rtshadows` | 0 | 1 = ray-traced flashlight shadows |
| `rt_shadow_samples` | `rtsamples` | 4 | shadow rays per pixel, 1 to 16 |
| `rt_shadow_softness` | `rtsoft` | 10 | radius of the flashlight lens the rays sample, in view units. 0 = hard shadows. Larger values widen the soft edge with distance from the object casting it |

The existing `shadowstrength` setting applies to both kinds of shadow.

## What changes on screen

- A shadow starts at the foot of the object that casts it. The shadow map leaves
  a gap there.
- The edge is sharp near the object and softens with distance.
- The result does not depend on `shadow_resolution`.

## How it works

OpenGL has no ray tracing, and the translated backends (`d3d11`, `vulkan`) hide
their device, so the tracer owns a small Vulkan device of its own on the same
GPU as the OpenGL context (`PsyCross/src/render/PsyX_rt.cpp`). It uses only the
standard KHR extensions.

Each frame with the flashlight on:

1. **Casters.** The triangles the shadow map would draw are copied in view space
   into one acceleration structure, rebuilt every frame. A PSX frame is a few
   thousand triangles.
2. **Receivers.** The opaque scene is drawn once more through the normal draw
   path into a floating point target, with the lit shaders writing each pixel's
   view-space position instead of its colour (`u_shadowOn = 3`). Because it is
   the same path, it records exactly the surface the colour pass shows.
3. **Trace.** A compute shader sends rays from each receiver inside the beam to
   points on the flashlight's lens. A caster's texel is read from a copy of VRAM
   so cut-out art (fences, grates) lets light through. A second shader filters
   the result along surfaces.
4. **Shade.** The lit shaders read the result as the shadow term
   (`u_shadowOn = 2`) where they would have sampled the shadow map.

The two images that cross between OpenGL and Vulkan are shared memory
(`GL_EXT_memory_object`), handed back and forth with shared semaphores, so
nothing is copied through the CPU and neither side waits on it.

## Limits

- Triangles drawn with a replacement (HD) texture cast as solid: their texels
  are not in VRAM, so their cut-outs are not read.
- Semi-transparent surfaces take the shadow of the opaque surface behind them.
- Only geometry the game draws that frame can cast, as with the shadow map.

## Rebuilding the shaders

The compute shaders are `PsyCross/src/render/rt/*.comp`. Their SPIR-V is
committed as `PsyX_rt_spv.inc`, so a normal build needs no shader compiler.
After editing a shader, run `sh build_shaders.sh` in that folder from MSYS2
(needs `glslc`).

The component is compiled in when the Vulkan headers are present
(`mingw-w64-x86_64-vulkan-headers`). Without them, and on other platforms, it
builds as stubs and `rt_shadows` has no effect.
