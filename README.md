# hypr-live-drag

**See where a tiled window will land while you're still dragging it.**

With this plugin, the dragged window follows your cursor from its center. Other tiles move aside as you drag, so you can see the layout take shape before you release the mouse.

![Before and after: stock Hyprland compared with live drag previews](docs/hypr-live-drag-demo.gif)

[View the static diagram](docs/drag-behavior.svg)

## Why I made it

When I picked up a tiled window in Hyprland, the one next to it would expand into the empty space, then shrink again when I dropped the window. That quick stretch and snap back sometimes felt jarring. I wanted the neighboring window to stay put until I moved close enough to show where the dragged window would land.

## How it works

- **Swap at the midpoint.** Drag across the middle of a neighboring tile to trade places. Keep holding the mouse and drag back across the other tile's midpoint to swap back.
- **Insert at an edge.** Approach the top or bottom of a side-by-side tile, or the left or right edge of a stacked tile. Dwindle previews the split and applies the new arrangement when you release.
- **Aim at smaller tiles.** The top and bottom insertion zones take up a larger share of short tiles, with a narrower center still available for swapping.

The plugin handles tiled windows on the same workspace. Floating windows use Hyprland's regular drag behavior. The current version was tried in two- and four-window Dwindle layouts.

## Build and enable

The plugin was developed against **Hyprland 0.57.2**, commit [`11cbc6c`](https://github.com/hyprwm/Hyprland/commit/11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947). You need headers matching the Hyprland build you're running, its development dependencies, `pkg-config`, `make`, and a C++23 compiler. Check that `pkg-config --modversion hyprland` finds your headers before building.

From the repository directory:

```sh
make
make install
```

The default install path is `~/.local/share/hypr/plugins/live-drag/live-drag.so`. Copy the [Lua module](examples/live-drag.lua) next to your `hyprland.lua` and add:

```lua
require("live-drag")
```

The plugin uses Hyprland's built-in window drag binding. If you already have one, use it. For **Super + left mouse button**, the binding is:

```lua
hl.bind("SUPER + mouse:272", hl.dsp.window.drag(), { mouse = true })
```

Run `hyprctl reload` and look for `live-drag` in `hyprctl plugin list`.

## Compatibility and removal

This is an experimental plugin for Dwindle. It hooks internal Hyprland functions and rejects an incompatible build. After updating Hyprland, rebuild with the installed headers using `make -B`; source changes may also be needed. To disable it, remove `require("live-drag")` from your config and reload Hyprland.

## Feedback

This was vibe-coded with Codex and refined by trying it on a real desktop. If you find a bug, a drag that feels off, or a layout the plugin handles poorly, please [open an issue](https://github.com/Nikita-Lartsyn/hypr-live-drag/issues/new). Include your Hyprland version, how the windows were arranged, and where you dragged. A short clip is welcome if you have one.

## License

[BSD 3-Clause](LICENSE)
