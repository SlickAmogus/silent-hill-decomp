# Textures and Materials

How to replace a texture in the Silent Hill PC port and give it material maps (normal,
roughness, metal, height), from picking the surface in game to seeing the result.

Everything here uses loose files: plain `.png` images in a folder. Nothing is rebuilt and
the disc image is never changed.

Contents:

1. [Setup](#1-setup)
2. [Quick start: one object, start to finish](#2-quick-start-one-object-start-to-finish)
3. [Where a replacement goes](#3-where-a-replacement-goes)
4. [Pieces: one object of a texture page](#4-pieces-one-object-of-a-texture-page)
5. [Material maps](#5-material-maps)
6. [The texture tool](#6-the-texture-tool)
7. [Extracting the whole disc with the launcher](#7-extracting-the-whole-disc-with-the-launcher)
8. [What you see, and on which settings](#8-what-you-see-and-on-which-settings)
9. [Ray-traced reflections](#9-ray-traced-reflections)
10. [What wins when several things replace the same surface](#10-what-wins-when-several-things-replace-the-same-surface)
11. [Limits](#11-limits)
12. [Troubleshooting](#12-troubleshooting)

---

## 1. Setup

Loose files are read only when this is set in `config.cfg`:

```
allow_loose_files = 1
```

The launcher's Mod Manager sets it for you when it installs a loose-file mod. If your
files are ignored, check this line first.

Replacements live under `gamedata/load/`, in folders named like the disc's own
(`BG`, `CHARA`, `ITEM`, `TIM`, `1ST`, ...).

## 2. Quick start: one object, start to finish

The example is the hospital's double door.

1. Start the game and walk to the object.
2. Open the console (the `~` key), type `texturetool` and press Enter. The camera
   becomes a free camera with a pointer.
3. Click the object. A panel shows the whole texture it is in, as the game draws it,
   with the object you clicked framed in yellow.
4. Press **U**. The texture is saved as its composite:
   `gamedata/texturetool/BG/HP1F012_reference.png`.
5. Edit or upscale that file in any image editor, at any size. Keep the file name.
6. Make its maps if you want them, named after it:
   `HP1F012_reference_n.png`, `HP1F012_reference_r.png`, `HP1F012_reference_m.png`,
   `HP1F012_reference_h.png`.
7. Copy them to the same folder under `gamedata/load/`:

   ```
   gamedata/load/BG/HP1F012_reference.png
   gamedata/load/BG/HP1F012_reference_n.png
   gamedata/load/BG/HP1F012_reference_r.png
   gamedata/load/BG/HP1F012_reference_m.png
   gamedata/load/BG/HP1F012_reference_h.png
   ```

8. Leave the room and come back (or reload the save). The files are read when the room's
   textures load.

## 3. Where a replacement goes

A disc texture is a `.TIM` file. **The composite is the form to use**: one image per
texture, showing every object on it in the colours the game draws it with. It is what
the texture tool saves and what the launcher's extraction writes.

| Form | File | Replaces |
|---|---|---|
| Composite | `BG/HP1F012_reference.png` | The whole texture. The one image to edit. |
| Piece | `BG/HP1F012/0_160_47_255.png` | One object of the page alone. See section 4. |
| Palette row | `BG/HP1F012.TIM.p03.png` | The whole page as drawn through one palette. |

The disc stores a texture as one picture and up to 16 palettes, and draws each object
through one of them. A composite already has each object in its own palette's colours.
Where the game draws the same object through a second palette (the same wall in another
colour in the next room), it works the second colour out itself: for each texel it adds
the difference between the two palettes to your image. You never paint an object twice.
A composite whose colours no longer resemble the disc's at all (a repaint) is drawn as it
is, in one colour for every palette.

The piece and palette row forms still load and come before the composite, for the rare
case that needs them. None of the tools write them unless asked.

A replacement may be any size. The game scales it over the original's area, so a 4x
image is simply four times the detail.

## 4. Pieces: one object of a texture page

One hospital page holds a door, floor tiles, a clock, posters and the reception counter.
A piece replaces one of them alone.

A piece is a file in a folder named after the texture, named by the rectangle it covers
on the original page, in the original's texels (left, top, right, bottom, inclusive):

```
gamedata/load/BG/HP1F012/0_160_47_255.png      the double door
gamedata/load/BG/HP1F012/64_16_95_79.png       the clock
```

You do not work the rectangles out by hand. The texture tool (section 6) shows the
rectangle of the object you click, and the launcher's extraction (section 7) writes the
files already named when its box to cut pieces is ticked.

**How the tools decide what one object is.** The game keeps each door, cabinet or sign
as a mesh of its own inside a room. A piece is everything one such mesh draws from the
page: the whole door, not one of its panels. Walls and floors share a mesh, and there
each run of touching tiles is a piece.

**Objects that draw from separate places.** An object can use places of the page that do
not touch (a cabinet and its edge strip). Its piece is then the rectangle around all of
them, and whatever lies between is included as it is on the page. Leave that in-between
art alone unless you mean to change it.

**Pieces inside pieces.** For the reason above one piece can lie inside another. A
polygon always takes the smallest piece that holds it, so a small object inside a larger
piece keeps its own file.

**Your own rectangles.** A piece is whatever rectangle the file names. A polygon takes
it when all of its texture coordinates fall inside. You may split what the tools kept
whole, or cover several pictures with one file.

A piece is loaded the first time it is drawn. A texture with no piece folder loads
exactly as it always did.

## 5. Material maps

Maps are extra images beside a replacement, named after it with a suffix before `.png`.
They work for every form in section 3:

```
BG/HP1F012/0_160_47_255.png        colour (the replacement itself)
BG/HP1F012/0_160_47_255_n.png      normal
BG/HP1F012/0_160_47_255_r.png      roughness
BG/HP1F012/0_160_47_255_m.png      metal
BG/HP1F012/0_160_47_255_h.png      height
BG/HP1F012/0_160_47_255_orm.png    occlusion + roughness + metal in one file

BG/SC1FZ1.TIM.png                  a whole texture ...
BG/SC1FZ1.TIM_n.png                ... and its normal map
BG/SC1FZ1.TIM.p02.png              one palette row ...
BG/SC1FZ1.TIM.p02_r.png            ... and its roughness map
```

A map always belongs to a colour file. A map with no colour file beside it is not read.
Any map can ship without the others, and none has to match the colour image's size.

### Normal (`_n`)

Tangent space, OpenGL convention (green points up the image). This is what most tools
export by default. If relief looks pressed in where it should stand out, the green
channel is flipped: export as OpenGL, not DirectX.

### Roughness (`_r`)

Greyscale. White is rough (no highlight, no reflection), black is mirror-smooth.

- A missing roughness map means fully rough.
- Roughness sets how sharp the flashlight's highlight is, and with ray tracing how sharp
  and how strong the reflection is. Nothing reflects above about 0.8 (light grey).

### Metal (`_m`)

Greyscale. White is metal, black is not.

- A missing metal map means no metal.
- A metal surface's highlight and reflection take the colour of the surface. A non-metal
  surface reflects faintly head-on and strongly at a glancing angle.
- For glass and polished wood use black or near-black metal with low roughness. Keep
  metal for actual metal.

### Height (`_h`)

Greyscale. White is the surface, black is the deepest point below it.

It gives real-looking depth (parallax): grout sinks between tiles, panels sit back in a
door, and nearer relief hides what is behind it as the camera moves.

- `pbr_parallax_depth` in `config.cfg` sets how deep black lies, in centimetres. The
  default is about 2.3, 0 turns the effect off, 20 is the most.
- The outline of the surface stays flat, and the relief casts no shadow of its own.
- Use it on a piece or on a single-picture texture. On a page of many pictures the
  shifted view would slide into the neighbouring picture; a piece keeps it inside.

### Packed map (`_orm`)

One file in place of `_r` and `_m`, for tools that export it:

| Channel | Holds |
|---|---|
| Red | Ambient occlusion (darkens the surface) |
| Green | Roughness |
| Blue | Metal |

When an `_orm` file exists, `_r` and `_m` are ignored. Occlusion is only available this
way.

### Starting values

| Surface | Roughness | Metal |
|---|---|---|
| Plaster, concrete, cloth | 200 to 255 | 0 |
| Painted or varnished wood | 110 to 170 | 0 |
| Dull glass | about 30 to 50 | about 50 |
| Clean glass, polished floor | 10 to 40 | 0 |
| Brushed metal | 90 to 140 | 255 |
| Chrome | 10 to 40 | 255 |

These are grey levels from 0 to 255. A small grey value in the metal map on glass makes
it mirror a little more evenly, which reads as a dull pane.

## 6. The texture tool

`texturetool` in the console (the `~` key). The same command closes it.

- **Click** a surface to select it. The panel shows the whole texture as the game draws
  it (the composite), with the object you clicked framed in yellow, and the texture name.
- **U** saves it under `gamedata/texturetool/`, laid out like `gamedata/load/`:
  - `<FOLDER>/<NAME>_reference.png`: the composite. This is the file to edit, and the
    only image the tool writes.
  - `<FOLDER>/<NAME>.txt`: a note listing the objects you clicked, as rectangles.
- **I** copies the picture, **P** pastes the copied picture over the selected one, to
  try a look without leaving the game. **O** shows the original again.
- **Backspace** undoes every paste.
- **L** writes the selection to the log.

The composite holds what the loaded rooms draw. A texel nothing nearby draws is shown in
the first palette. The launcher's extraction reads every model on the disc instead, so
its composite of the same texture can differ in such corners.

A texture whose original art is still in memory is saved as that original, even with a
replacement showing, so the saved piece is a clean starting point. One loaded before the
tool was first opened is saved as it is drawn, replacement included.

## 7. Extracting the whole disc with the launcher

The launcher's Mod Manager can extract every texture at once. In the extract dialog,
tick the reference images option and **Also cut each texture into its separate
pictures**. Beside each texture's reference image it writes a folder of pieces, cut by
the same rule as the texture tool and named the same way, ready to copy into
`gamedata/load/`.

Use this to work through a whole area, and the texture tool to find which file a
surface in front of you belongs to.

## 8. What you see, and on which settings

- **Colour replacements** show everywhere, on every setting.
- **Normal, roughness, metal and occlusion** shape the light of the flashlight and the
  match. The game's own room lighting is baked into the geometry and has no direction
  to bump against, so a surface lit only by the room looks flat. They work with every
  flashlight mode and show most with *Modern*.
- **Height** shows on any lit surface as you move the camera.
- **Reflections of the surroundings** need ray tracing (section 9).

Materials are part of every build of the port (Windows, Linux, macOS, Android, iOS and
the browser). Ray tracing is Windows only.

## 9. Ray-traced reflections

With ray-traced reflections on (the RTX presets in the launcher, or `rt_reflections = 1`),
a surface with a roughness map mirrors its surroundings by it:

- sharper and stronger the lower its roughness, and nothing above about 0.8;
- faint head-on and strong at a glancing angle where it is not metal;
- strong and tinted by its own colour where it is metal;
- bent by its normal map.

No entry in `gamedata/rt_materials.txt` is needed for a surface that has maps. That file
is for making an untouched disc texture reflective.

## 10. What wins when several things replace the same surface

From first to last:

1. A piece of yours in `gamedata/load/`.
2. A whole-texture or palette-row replacement of yours.
3. The port's own included texture, when **Load included HiRes textures** is set to
   *After Tex. Pack*.
4. An installed texture pack.
5. The port's own included texture, on the default *Before Tex. Pack* setting.
6. The disc's art.

So a file of yours in `gamedata/load/` over the same texture always shows, whatever the
port ships or a pack holds. The included textures are in `gamedata/hires.dat` and can be turned off with
the same setting (quick menu, second Graphics page).

## 11. Limits

- Maps on `.dds` colour replacements are ignored. Use `.png` for anything with maps.
- Texture packs (the DuckStation-style packs in `gamedata/texturemods/`) cannot carry
  maps. Ship maps as loose files.
- Pieces apply to map and character textures. Fonts, menus and other 2D screens take
  whole-texture replacements only.
- The far-off buildings of full town rendering show a page without its pieces.
- Height gives depth, not an outline: the silhouette of the surface stays flat.

## 12. Troubleshooting

| Symptom | Cause |
|---|---|
| Nothing changes at all | `allow_loose_files = 1` is missing, or the folder or file name differs from the disc's. |
| The colour shows but the maps do nothing | The map names do not match the colour file exactly, the surface is lit only by room light (use the flashlight), or the colour file is a `.dds`. |
| Only part of an object changed | The file's rectangle is smaller than the object. Click the object with the texture tool and use the `piece` it shows. |
| A neighbouring picture changed too | The file's rectangle covers it. Cut that picture as its own, smaller piece and it takes over. |
| Relief looks inverted | The normal map is DirectX style. Flip its green channel. |
| No reflection | Ray-traced reflections are off, or roughness is above about 0.8. |
| The change does not appear until later | Files are read when a room's textures load. Leave the room and return. |

The log (`SilentHill_*.log` beside the game) lists every piece and map as it loads:
`[PIECES] loaded ...` and `[PBR] ...`. A file that is not listed was not found.
