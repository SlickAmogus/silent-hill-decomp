# Ray tracing

The port can use hardware ray tracing for two things: the flashlight's shadows,
in place of the shadow map, and reflections on water and other surfaces you
name. Both are off by default and independent of each other.

## Turning it on

| Where | How |
|---|---|
| `config.cfg` | `rt_shadows = 1`, `rt_reflections = 1` |
| Console | `rtshadows 1`, `rtreflections 1` (saved to the config) |

It needs all of these:

- `renderer = gl`, the native OpenGL renderer.
- For shadows, a flashlight mode with shadows (`flashlight_mode = 1` or `3`).
  Reflections work in every flashlight mode and with the flashlight off.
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
| `rt_reflections` | `rtreflections` | 0 | 1 = ray-traced reflections on the surfaces in `gamedata/rt_materials.txt` |
| `rt_shadow_samples` | `rtsamples` | 4 | shadow rays per pixel, 1 to 16 |
| `rt_shadow_softness` | `rtsoft` | 10 | radius of the flashlight lens the rays sample, in view units. 0 = hard shadows. Larger values widen the soft edge with distance from the object casting it |

The existing `shadowstrength` setting applies to both kinds of shadow.

## What changes on screen

- A shadow starts at the foot of the object that casts it. The shadow map leaves
  a gap there.
- The edge is sharp near the object and softens with distance.
- The result does not depend on `shadow_resolution`.

## Reflections

A surface reflects when its texture is listed in `gamedata/rt_materials.txt`,
one texture per line with a strength from 0 to 1:

```
DWAVE 0.6
```

- 0.2 to 0.4 is a sheen (a wet floor, painted metal).
- 0.5 to 0.7 suits water, polished metal and window glass.
- 1.0 is a mirror: it reflects fully at every angle. Lower strengths reflect
  weakly head-on and strongly at a glancing angle.

`DWAVE` is the sewer water, the only surface the game itself treats as water.
It ships in the file. `rtmaterials` in the console re-reads the file while the
game runs and lists the textures of the current map in the log.

What a reflection shows:

- Everything drawn that frame, the player included.
- The loaded map cells and world objects (doors, props) outside the picture,
  behind and beside the camera. These carry no lighting of their own, so they
  take the light level of the surfaces on screen.
- The flashlight's light and shadow on what is reflected, and fog.

### Finding a texture's name: the location marker

`locationmarker` in the console (or Quick Options, Debug page, "Location
marker") switches to the free camera with a mouse pointer.

- Left click a surface to log it.
- Hold the right mouse button to look around; WASD to fly.
- Run the command again to leave.

Each click writes a block like this to the log (logging is switched on for
you):

```
[LOCMARK] ==================== MARK #1 ====================
[LOCMARK] #1 map      : map5_s00 (index 29), room 1
[LOCMARK] #1 texture  : DRG02   <-- the name rt_materials.txt takes
[LOCMARK] #1 page     : x=512 y=0 4-bit, clut word 0x00C0 (x=0 y=3), uv (0,128)-(63,191)
[LOCMARK] #1 surface  : opaque, vertex colour (56,60,64), reflective now: no
[LOCMARK] #1 position : world (5888, -905, 13410) = 23.00, -3.54, 52.38 m; q12 (94208, -14487, 214563); 3.05 m from the camera
[LOCMARK] ================== END MARK #1 ==================
```

Only textures of the map itself have a name. A character, an item, or a world
object with its own texture is reported as "not a map texture" and cannot be
listed yet.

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

Reflections ride the same pass. The renderer tags the triangles of listed
textures in a spare per-vertex byte, the receiver pass records that tag beside
the position, and for a tagged pixel the trace shader sends the mirror ray,
takes the nearest surface and shades it from its PSX texel, vertex colour,
flashlight and fog. The reflected colour comes back in the same image as the
shadow term. The pass runs when shadows need it, or when a reflective surface
is in the picture; a map with nothing reflective loaded costs nothing.

The static world (`pc_port/src/pc_rt.c`) is a second scene set next to the
frame's own triangles: the loaded cells in world space, rebuilt only when a
cell streams in or out or a door moves, and placed each frame by the camera's
world-to-view matrix. Shadow rays do not see it.

The two images that cross between OpenGL and Vulkan are shared memory
(`GL_EXT_memory_object`), handed back and forth with shared semaphores, so
nothing is copied through the CPU and neither side waits on it.

## Limits

- Triangles drawn with a replacement (HD) or resident pool texture cast as
  solid, and appear in reflections in the texture's average colour, without
  its detail: their texels are not in the PSX video memory the tracer reads.
  A texture that came from a BC7 pack file has no average either and reflects
  in its vertex colour.
- A reflection is one mirror ray per pixel: sharp, with no blur for rough
  surfaces, and a reflective surface seen in another shows unreflective.
- High-poly replacement level models are not in the static world.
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
