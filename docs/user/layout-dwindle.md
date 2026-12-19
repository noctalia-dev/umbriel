# Dwindle layout

![Four windows splitting the output in the dwindle layout](assets/layout-dwindle.webp)

Dwindle recursively splits tiles into independently sized regions.

## Settings

```toml
[layout.dwindle]
preserve_split = false
new_toward_cursor = false
```

| Key                 | Default | Description                                                            |
| ------------------- | ------- | ---------------------------------------------------------------------- |
| `preserve_split`    | `false` | Keep each split direction fixed after creation.                        |
| `new_toward_cursor` | `false` | Place a new window on the half of the focused tile nearer the pointer. |

## Behavior

A new window splits the focused tile along its longer edge. Without `preserve_split`, split directions may adapt as geometry changes. Enable it for stable, manually shaped regions.

The new window takes the right or bottom half of the split by default. With `new_toward_cursor`, it takes the half on the pointer's side of the tile's center instead, so the pointer stays over the new window when it was over the focused tile. The focused tile is still the one that splits, and the split axis does not change. When the pointer is on another output or the overview is open, the default applies.

Directional moves (`window-move-left`, `window-move-right`, `window-move-up`, `window-move-down`, their `-or-output` and `-or-workspace` variants, and `column-move-left` and `column-move-right`, which do the same here) take the window's tile out of its split and into the tile across that edge. That tile splits along its longer edge, and the moved tile takes the half nearer where it came from. The tile it left goes back to its sibling, so windows it passes through only shrink while it is inside them and keep their place in the layout. Moving toward the one neighbor that shares its split trades sides with that neighbor and resets the split to half. A tab group is one tile: the move carries every tab with it, and the tab that was showing stays shown. To exchange two tiles without changing the tree, use the `window-swap-*` actions. `window-swap-next` and `window-swap-previous` reorder the tabs when the next window is in the same group.

`layout-toggle-split` flips the split holding the focused tile between side by side and stacked, keeping its ratio. The flipped split stays fixed, like one made by a directional drop.

`column-toggle-tabbed` makes the focused tile a tab group. The tile keeps its rectangle, a bar lists its windows, and only the active one is shown. A group of one still shows the bar. `window-consume-or-expel-left`, `window-consume-or-expel-right`, `window-consume-or-expel-up`, and `window-consume-or-expel-down` tab the focused tile if it is not already a group and pull the neighbor on that side into it. When the group already has several windows, the same chord splits the focused window out of the group's own tile on that side, including at the workspace edge, and leaves the neighboring tiles where they are. `window-consume-from-left` and `window-consume-from-right` pull in only the tab the neighbor is showing when that neighbor is a group. A window pulled into a group lands where `new_tab_position` says, after the active tab or at the end. Dropping a window on the group's bar, or on the middle of its tile, adds it to the group. Dropping on an outer edge of the tile still splits that edge. Mod+drag on the window moves the whole group, and the tab that was showing stays shown. Dragging a slot on the bar pulls out that one window; cancelling that drag puts the window back in the group. Toggling the group off splits the other tabs off the shown window, which keeps half the tile. Tiles that are not tabbed still hold one window.

Dwindle has no multi-window columns in the scrolling sense. Moving one into Dwindle places its windows as separate tiles. Moving a dwindle tab group to another workspace or output with `column-move-to-workspace` or `column-move-to-output-*` keeps the group together. `layout.tabs.default_display` does not tab new dwindle windows; a new window still reserves its title bar.

Settings shared by every layout, such as `gap` and struts, are in [Layout](layout.md#settings-for-every-layout).
