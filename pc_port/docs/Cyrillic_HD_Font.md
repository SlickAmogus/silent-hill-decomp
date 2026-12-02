# Making an HD Cyrillic font

Russian replaces every cell of the game font with Cyrillic, so the EU HD font
(`FONT16.png`) can't be used for it. Russian loads its own HD file instead:

    gamedata/load/1ST/FONT16_RU.png

It can also ship as a mod, at the same path inside the mod folder, just like the
EU HD font.

## The image

- It uses the same grid as the EU HD font: 21 columns by 6 rows of 12x16 cells,
  so 256x96 at native size. Any whole multiple works (2560x960 is 10x, the same
  size as the EU HD font). An image that isn't a whole multiple of 256x96 is
  ignored, and the log says so.
- Each cell holds the letter the Russian font has in that cell, NOT the EU
  font's letter. Use these as your starting points:
  - `fonts/FONT16_RU_guide.png`: every cell numbered and labelled with its
    letter. The red line marks how wide the game spaces that letter.
  - `fonts/FONT16_RU_10x_template.png`: the native Russian font blown up to
    2560x960, ready to draw over.
  - `fonts/FONT16_RU_native.png`: the native font at 1x.
- Letter spacing comes from the native font, not from the image. Keep each
  letter's ink inside its red line, or it will run into the next letter.
- Keep the background transparent, as in the EU HD font.

## Which cells matter

Russian text uses:

- the Cyrillic capitals (cells 26-51 and 84-89)
- the lowercase run (cells 91-125)
- the Latin lowercase in cells 58-83: `e`, `o` and `c` stand in for е, о and
  с, and the rest draw any Latin words in the text
- the digits and punctuation

Cells 108, 111 and 117 are drawn by other cells instead, so leave them as they
are.

## Using a TrueType font instead

Put a font at:

    gamedata/font/russian.ttf

and the game draws the Russian letters from it, with no image to paint. It is
read once at start-up. If `FONT16_RU.png` is also installed, the image wins and
the font file is ignored.

With neither file installed, Russian is drawn from the port's built-in font
(`default_font` in `config.cfg`, Tinos Regular as shipped) on every graphics
preset except Original, under the same rules as below.

- **Format**: a plain TrueType font (`.ttf`, quadratic outlines). An OpenType
  font with TrueType outlines works under the same name. Fonts with CFF
  outlines (most `.otf` files) and variable fonts are not the target: export a
  static `.ttf`.
- **Characters it needs**: the Russian alphabet in both cases, including Ё, ё,
  Й and й as their own characters (U+0401, U+0451, U+0410 to U+044F); the Latin
  lowercase a to z; the digits; and `' ( ) = + , - . / : ; < > ? ! &`, plus the
  curly quotes and the long dash if the font has them (U+201C, U+201D, U+2019,
  U+2014). The font must have the capital Н (U+041D), which sets the size. A
  character the font lacks keeps the game's own pixel letter.
- **Size**: each letter sits in a cell 12 wide by 16 tall. The capital Н is
  scaled to 12 of those 16 rows, and descenders get the next 3 and a half.
  Design the capitals at one height and keep descenders (р, у, ф, щ, ц, д)
  shorter than about 30% of the capital height, and nothing is distorted.
- **What gets pressed to fit**: a letter taller than a capital (Ё and Й with
  their marks) is squeezed down to capital height, and a letter wider than 11
  of the 12 columns (often Ж, Ш, Щ, Ю, Ы, М) is squeezed narrower. To avoid
  both, draw the marks of Ё and Й low and keep the widest letters within about
  92% of the capital height in width.
- **Spacing** comes from the font's own advance widths, not from the native
  font. Kerning pairs are not used.
- **Look**: the game adds its own top-to-bottom shading and the one-pixel drop
  shadow, as on the native letters, so the font itself should be plain
  outlines with no effects.
- **Ё and ё** are drawn as real letters with a font installed. Without one the
  game writes them as Е and е, because the native font has no cells for them.
- It applies to the Russian language pack on every version of the game. A disc
  that is itself a Russian fan translation keeps its own font.

## Notes

- With an HD Cyrillic font installed, the Menus filter smooths Russian text the
  same way it smooths the EU HD font. Without one, Russian text stays sharp,
  because smoothing the small native letters blurs them together.
- It works on every version of the game (USA, PAL and Japanese).
