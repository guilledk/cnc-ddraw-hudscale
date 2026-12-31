# cnc-ddraw-hudscale

A readable HUD at 1440p and 4K for **Star Wars Galactic Battlegrounds: Expanding
Fronts**.

At high resolutions the game shows much more of the map, but its interface stays
the same number of pixels and becomes tiny. This mod keeps the full-resolution
map view and enlarges only the interface:

- the bottom bar: command buttons, unit info, resources, minimap and menu buttons
- help text and player scores just above the bar
- chat and game messages in the top left
- dialogs: the game menu, objectives, options, chat, diplomacy, confirmations
- the technology tree, which fills the screen; move the mouse left and right to pan it
- the text of the save and load pages, and the hotkeys page

Clicks on the enlarged parts are mapped back to the original buttons.

| Game resolution | Default HUD size |
|---|---|
| 1920x1080 | 1x (unchanged) |
| 2560x1440 | 1.25x |
| 3840x2160 | 2x |

It is a fork of [cnc-ddraw](https://github.com/FunkyFr3sh/cnc-ddraw) by FunkyFr3sh,
which does all the work of running old DirectDraw games on modern systems. The
original README is in [README.upstream.md](README.upstream.md).

## Requirements

- Star Wars Galactic Battlegrounds Saga with the Expanding Fronts mod installed
- Direct3D 9 (on Linux, Proton provides it)

Developed and tested on Linux with the Steam version under Proton, at 3840x2160 in
borderless mode. **Not tested on Windows yet**; reports are welcome.

## Install

The `Game` folder is the one that contains `battlegrounds_x2.exe`. In Steam:
right-click the game, then *Manage > Browse local files*, and open `Game`.

1. If the `Game` folder already has a `ddraw.dll` or `ddraw.ini`, back them up.
2. Download the zip from the [releases page](https://github.com/guilledk/cnc-ddraw-hudscale/releases)
   and copy its `ddraw.dll` into the `Game` folder.
3. **Linux/Proton only:** set the game's Steam launch options to
   `WINEDLLOVERRIDES="ddraw=n,b" %command%`
4. If there is no `ddraw.ini` in the `Game` folder, start Expanding Fronts once and
   quit. The DLL creates the file.
5. Open `ddraw.ini` in a text editor and paste in the whole `[battlegrounds_x2]`
   section from `swgb-expanding-fronts.ini`. If the file already has a
   `[battlegrounds_x2]` section, replace it.
6. For borderless fullscreen, set `fullscreen=true` and `windowed=true` in the
   `[ddraw]` section.
7. Start Expanding Fronts and pick your monitor's resolution in the game options.

## Settings

These go in the `[battlegrounds_x2]` section of `ddraw.ini`.

| Setting | Default | What it does |
|---|---|---|
| `hud_size` | `100` | Your size preference in percent: `125` is bigger, `80` is smaller |
| `hud_scale` | `auto` | `auto` picks a scale from the resolution; a number such as `1.5` fixes it |
| `hud_filter` | `-1` | `0` sharp, `1` smooth, `-1` sharp for whole scales and smooth otherwise |
| `hud_min_width` | `1280` | Scale only when the game is at least this wide, so the 800x600 menus are left alone |
| `hud_debug` | `false` | Write `hud_debug.log` to the `Game` folder |

The log contains folder paths from your computer, which can include your user name.
Check it before you share it.

The other `hud_` lines describe where the interface is on screen and how to recognize
it. They are measured for Expanding Fronts, and you shouldn't need to change them. The
format is documented in [inc/hud.h](inc/hud.h), in case you want to try another game.

## Uninstall

Put back the `ddraw.dll` and `ddraw.ini` you backed up. If there were none, delete
both files and remove the Steam launch option.

## Troubleshooting

- **Nothing is bigger:** check that the resolution is above 1080p, that
  `renderer=direct3d9` is in the `[battlegrounds_x2]` section, and that `ddraw.ini`
  has only one such section. On Linux, also check the launch option.
- **Still stuck:** set `hud_debug=true`, reproduce the problem, and open an issue with
  the log.

## Limitations

- Only the Direct3D 9 renderer draws the enlarged HUD.
- The included layout is for Expanding Fronts (`battlegrounds_x2.exe`) only, not the
  original game or Clone Campaigns.
- The enlarged bar covers more of the map than the original one.
- The save and load pages are not enlarged as a whole, only their text is.

## Build

It needs a 32-bit MinGW-w64 toolchain (`i686-w64-mingw32-gcc`) and `make`:

```sh
make                     # writes ddraw.dll
nix-shell --run make     # the same with Nix, which fetches the toolchain
```

`tools/swgb-harness.sh` runs the game on a virtual display for automated testing. Two
regression tests are built on it: `tools/swgb-hudtest.sh` for the bar, cursor and text in a
match, and `tools/swgb-screens.sh` for the dialogs and full-screen pages. They expect Nix,
steam-run and ImageMagick, and run in a private copy of the game:

```sh
export SANDBOX=~/swgb-sandbox HARNESS_VK='*lvp*'   # lvp: software rendering
tools/swgb-hudtest.sh
SIZE=2560x1440 tools/swgb-screens.sh
```

Without `SANDBOX` the harness replaces the `ddraw.dll` of the installed game. The settings
are listed at the top of `tools/swgb-harness.sh`.

## License

[MIT](LICENSE), the same as cnc-ddraw. Most of the code is by FunkyFr3sh and the
cnc-ddraw contributors.

This is an unofficial fan project, not affiliated with Lucasfilm, Disney or the
Expanding Fronts team. It contains no game files.
