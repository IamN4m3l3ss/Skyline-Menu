# Skyline menu themes

A theme changes how the menu looks: colours, the banner (your own picture or the built-in night sky), fonts and
layout. Themes are `.ini` files in the `themes` folder inside Skyline's folder (the one that holds `settings` and
`logs`). Pick one under **Settings → Theme**. **Reload Theme** applies changes you saved to the file.

`themes/Midnight.ini` (colours and layout) and `themes/Sunset.ini` (with a banner picture) in this repository are
examples. Copy one, rename it, and change what you like. The file name is the theme's name.

Everything is optional: whatever a theme leaves out stays as in the default look and the chosen **Colour**.

## Colours

Colours are `#RRGGBB`, or `#RRGGBBAA` with transparency (`00` = invisible, `FF` = solid).

```ini
[Colours]
Accent=#FF408C      ; selection gradient, tab underline, checkboxes, section headings
Accent2=#8048FF     ; the other end of the gradient
Divider=#9678FF     ; section heading text
Panel=#0C0C12E4     ; behind the rows
Bar=#06060AF2       ; tabs, page title, footer
Text=#ECECF4
TextDim=#8C8C9E     ; values, footer
CheckOff=#5C5C6E    ; empty checkboxes
Glow=#FF408C28      ; behind the banner title (#00000000 = none)
```

## Banner

```ini
[Banner]
Image=banner.png    ; PNG or JPG in the themes folder, up to 4096 x 4096; cropped to fill the banner
Title=SKYLINE       ; the text over it; empty = no text
Height=112          ; in pixels at 1080p; 0 = no banner
Sky=1               ; draw the night sky and city: 1 or 0 (default: 1 without a picture, 0 with one)
SkyTop=#0E0A26      ; the sky's colours, when it is drawn
SkyMid=#40185C
SkyLow=#EC5476
CityFar=#1E1234
City=#080612
Windows=#FFCE78
```

A good banner picture is about 4 : 1 (for example 864 x 224).

## Fonts

TrueType or OpenType files in the themes folder:

```ini
[Fonts]
Body=MyFont-Regular.ttf     ; rows
Bold=MyFont-SemiBold.ttf    ; the selected row's value, typed numbers, speedometer labels, script text
Title=MyFont-Bold.ttf       ; the banner title, the speedometer's numbers
Heading=MyFont-Medium.ttf   ; the page path and section headings
```

Check a font's licence before you share a theme that includes it.

## Layout

All sizes are in pixels at 1080p and follow **Menu Size**.

```ini
[Layout]
Side=Left           ; Left or Right
X=56                ; distance from that side
Y=72                ; distance from the top
Width=432
Rows=14             ; rows shown before the list scrolls (4 to 30)
RowHeight=34
Rounding=8          ; corner radius; 0 = square
```

## Problems

If a value can't be read (a colour that isn't `#RRGGBB`, a missing picture or font), the rest of the theme still
applies. The reason is written to `logs/skyline.log`, in lines starting with `menu: theme`.
