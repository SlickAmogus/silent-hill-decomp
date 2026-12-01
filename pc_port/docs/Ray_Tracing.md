# Ray tracing

The port can use hardware ray tracing for two things: the flashlight's shadows,
in place of the shadow map, and reflections on water and other surfaces you
name. Both are off by default and independent of each other.

## Turning it on

| Where | How |
|---|---|
| Preset | **Enhanced: RTX Normal**, **RTX High** or **RTX Ultra** in the launcher's simple view, PC Options or the quick menu. Windows desktop build only |
| `config.cfg` | `rt_shadows = 1`, `rt_reflections = 1`, `rt_ao = 1` |
| Console | `rtshadows 1`, `rtreflections 1`, `rtao 1` (saved to the config) |

The three presets are Normal, High Quality and Ultra Quality with ray-traced
shadows, reflections and ambient occlusion on:

| Preset | Traced at | Shadow rays | Occlusion rays | Bounce rays |
|---|---|---|---|---|
| RTX Normal | half size | 2 | 3 | off |
| RTX High | full size | 4 | 4 | 2 |
| RTX Ultra | full size | 8 | 8 | 4 |

A preset leaves the bounce light's strength (`rt_gi_strength`) as it is.

A preset also sets `renderer = gl`, which takes effect at the next start.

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
| `rt_ao` | `rtao` | 0 | 1 = ray-traced ambient occlusion |
| `rt_ao_samples` | `rtao <strength> <rays>` | 4 | occlusion rays per pixel, 1 to 16 |
| `rt_ao_strength` | `rtao <strength>` | 0.8 | how dark a fully closed-in corner gets, 0 to 1 |
| `rt_ao_radius` | `rtao <strength> <rays> <radius>` | 256 | how far a surface looks for what closes it in, in units of 1/256 m |
| `rt_half_resolution` | `rthalf` | 0 | 1 = everything is traced at half the picture's size each way, about a quarter of the work |
| `rt_shadow_softness` | `rtsoft` | 10 | radius of the flashlight lens the rays sample, in view units. 0 = hard shadows. Larger values widen the soft edge with distance from the object casting it |
| `rt_denoise` | `rtdenoise` | 1 | 1 = shadows and occlusion are blended with the frames before, so few rays look clean |
| `rt_gi` | `rtgi 0` / `rtgi 1` | 0 | 1 = the flashlight's (or the match's) light bounces off what it lights |
| `rt_gi_strength` | `rtgi <strength> [rays]`, `rtgi +` / `rtgi -` | 5.0 | how bright the bounce is, 0 to 10; `+` and `-` step it by 0.5 and can be bound to a key (`bind F8 rtgi +`) |
| `rt_gi_samples` | `rtgi <strength> <rays>` | 2 | bounce rays per pixel, 1 to 8 |

The existing `shadowstrength` setting applies to both kinds of shadow.

## Ambient occlusion

The light the game baked into the world is dimmed where a surface is closed in
by what is near it: corners, the foot of a wall, under furniture, the ground a
character stands on. It works with the flashlight on or off and in daylight,
and needs no textures marked. The flashlight's own light is not dimmed by it.

Surfaces that show a reflection go without it, and so do add-on characters
drawn from their own models.

## Blending frames

With `rt_denoise = 1` each pixel's shadow and occlusion are blended with what
the same surface showed over the last frames (up to 12). The camera's motion
carries each pixel back to where it was in the frame before, and the history
there counts only where the same surface was stored: anything that moved or
was just uncovered starts over instead of smearing. A shadow edge that has
moved on leaves at once, since history is kept within the spread of the
current frame round the pixel. Reflections are not blended, as what a mirror
shows moves differently from the mirror.

## Bounce light

With `rt_gi = 1` the light of the flashlight or the match bounces: where the
beam lands, that surface lights what is around it, tinted by its own colour.
A beam on a wooden floor warms the walls beside it and the corner past the
edge of the beam. Only the light Harry carries bounces. The rest of the
game's light is painted into the world and already looks bounced; bouncing it
again would wash the rooms out.

Each pixel sends a few rays (`rt_gi_samples`) over the side its surface faces.
Where one lands on a surface the light reaches, with its own shadow ray, that
surface's colour and light come back. A few rays a pixel are grainy, so the
bounce is always blended over frames (as with `rt_denoise`) and then spread
along the surface it lands on. Mirrors and characters take none.

It is strongest in small rooms. In open places, or over a grating, little
comes back.

## What changes on screen

- A shadow starts at the foot of the object that casts it. The shadow map leaves
  a gap there.
- The edge is sharp near the object and softens with distance.
- The result does not depend on `shadow_resolution`.

## The match in the alley

When Harry lights the match in the opening alley, any per-pixel flashlight mode
makes the flame itself the light: a small warm source in his right hand that
wavers as a flame does, shining every way. This needs no ray tracing. With
`rt_shadows = 1` the flame also casts ray-traced shadows, soft ones that move
with it. A flame shines in all directions, which the flashlight's shadow map
cannot hold, so without ray tracing the flame lights but casts no shadows.

The same match can be taken out anywhere the flashlight works: with the
flashlight off and no weapon equipped, press the flashlight button twice
quickly. Harry holds it up in his right hand as he does in the alley. Pressing
the flashlight button again, or equipping a weapon, puts it out and turns the
flashlight on in its place. It works without ray tracing and without per-pixel
lighting too, as a weaker, warmer version of the room's flashlight lighting.
The striking animation belongs to the alley map and does not play elsewhere.
On PAL discs it is not available in maps with water (the sewers, the resort),
where the flame's texture would overwrite the water's.

## Reflections

A surface reflects when its texture is listed in `gamedata/rt_materials.txt`,
one texture per line: its name, a strength from 0 to 1, and optionally a
roughness from 0 to 1.

```
DWAVE 0.9
ER_BUS4F 1.0
DR02F 0.3 0.8
```

- 0.2 to 0.4 is a sheen (a wet floor, painted metal).
- 0.5 to 0.7 suits water, polished metal and window glass.
- 1.0 is a mirror: it reflects fully at every angle. Lower strengths reflect
  weakly head-on and strongly at a glancing angle.
- Roughness blurs the reflection: 0 is sharp, 1 the widest. Left out, a mirror
  is sharp and anything weaker is slightly soft.

A texture file is a whole page that can hold several pictures, each with its own
palette row, and the name alone covers all of them. In the sewers, `DRU05F` is
both the symbol on the floor (row 0) and the grating round it. To narrow a line
to one picture, add the row after a slash, and a texel rectangle after an `@` to
narrow it further. The texture tool shows the exact line for what you click:

```
DRU05F 0.4                     every picture in the file
DRU05F/0 0.4                   palette row 0 only
DRU05F/0@63,64,126,127 0.4     that row, and only that rectangle of it
```

`DWAVE` is the sewer water, the only surface the game itself treats as water. Its
reflection ripples: the picture is read a few pixels aside by waves that ride the
surface, so it looks like water and not like glass.
It ships in the file. `rtmaterials` in the console re-reads the file while the
game runs and lists the textures of the current map in the log.

What a reflection shows:

- Everything drawn that frame, the player included.
- The loaded map cells and world objects (doors, props) outside the picture,
  behind and beside the camera. These carry no lighting of their own, so they
  take the light level of the surfaces on screen.
- The flashlight's light and shadow on what is reflected, and fog.
- Glowing effects the game adds over the picture, such as the flame of the
  match, as light over what lies behind them.

### Finding a texture's name: the texture tool

`texturetool` in the console (or Quick Options, Debug page, "Texture tool")
switches to the free camera with a mouse pointer. It used to be called the
location marker, and `locationmarker` still works.

- Left click a surface to select the texture it is drawn from. A panel in the
  corner shows the picture, its name and the `rt_materials.txt` line for it.
- Hold the right mouse button to look around; WASD to fly.
- Run the command again to leave.

With a texture selected, these keys act on it. Anything else bound to them is
ignored while the tool is up.

| Key | What it does |
|-----|--------------|
| U | Saves the texture under `gamedata/texturetool/`, in the folder the disc keeps it in. The file to edit is the composite, `BG/HP1F012_reference.png`: the whole page with every picture in the palette the game draws it with. Put an edited copy in `gamedata/load/` under the same name. The single palette row (`HP1F012.TIM.p00.png`) is saved too, and a `.txt` listing the rectangle of each picture you saved from that file. If a replacement is being drawn it is saved as `.replacement.png`. |
| I | Copies the selected picture. |
| P | Pastes the copied picture over the selected one. |
| O | Shows the original in place of a replacement. Press again to put it back. |
| L | Writes the surface to the log. |
| Backspace | Undoes every swap made with P and O. |

A swap stays after you leave the tool, until you undo it or quit the game.
The original can only be shown or saved for a texture loaded after the tool
was first opened in that session, unless a texture pack is installed: if the
tool says the original is not kept, leave the room and come back.

L writes a block like this to the log (logging is switched on for you):

```
[TEXTOOL] ==================== MARK #1 ====================
[TEXTOOL] #1 map      : map5_s00 (index 29), room 1
[TEXTOOL] #1 texture  : DRG02   <-- the name rt_materials.txt takes
[TEXTOOL] #1             palette row 0 of it; this picture alone:  DRG02/0@0,128,63,191 0.6
[TEXTOOL] #1 page     : x=512 y=0 4-bit, clut word 0x00C0 (x=0 y=3), uv (0,128)-(63,191)
[TEXTOOL] #1 surface  : opaque, vertex colour (56,60,64), reflective now: no
[TEXTOOL] #1 position : world (5888, -905, 13410) = 23.00, -3.54, 52.38 m; q12 (94208, -14487, 214563); 3.05 m from the camera
[TEXTOOL] ================== END MARK #1 ==================
```

Only textures of the map itself have a name. For anything else with a palette
(a prop or object with its own texture) the texture tool shows a ready-made line to
paste into the file instead, which names it by map and palette:

```
clut map5_s00 0x1234 0.6
```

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

- Resident pool textures are not in the PSX video memory the tracer reads, so
  the renderer copies each one it meets into a 4096x4096 atlas (256 cells of
  256x256) shared with the tracer. They then reflect with their detail and
  their cut-outs cast as holes. Past 256 such textures at once, the rest show
  untextured. The atlas is only created when a ray-traced frame needs it.
- A replacement (HD) texture of a texture that is in video memory reflects as
  the original art it replaces.
- A reflective surface seen in another shows unreflective (one bounce).
- The graphics driver compiles the ray tracing shaders when the tracer starts,
  which takes several seconds the first time after the game or the driver is
  updated (about 10 on an RTX 5060) and a fraction of a second after that. With
  a ray tracing setting on, the game starts the tracer at boot under a
  "Preparing ray tracing..." message. Turned on from the console or the menus
  while playing, the wait falls on the first frame that uses it instead.
- High-poly replacement level models are not in the static world.
- A character lit per pixel is not shadowed by its own polygons within a
  quarter of a metre, which would show every flat face of the model.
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
