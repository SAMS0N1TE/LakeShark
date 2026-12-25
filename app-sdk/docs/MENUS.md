# Menus in the window's bar (API 2.19)

On the desktop (a Nano with a screen, or the board shown on a PC) an app runs in
a window, and the window has one menu bar. `lap_menu_bar` puts the app's own
menus in it, left of the desktop's Desk, Window and Help.
`apps/dissect` uses it; [CALLS.md](CALLS.md#menus-in-the-windows-bar-api-219) has
a short program.

| Call | What it does |
|---|---|
| `lap_menu_bar(rows, n)` | gives the menus for this frame; answers the id chosen, or 0 |
| `lap_menu_is_open()` | 1 while one is down |

```c
static const lap_menu_t MENUS[] = {
    { "File", 0, 0, LAP_MENU_TITLE },
    { "Open...", "O", OPEN, 0 },
    { "Save", "Ctrl+S", SAVE, 0 },
    { "View", 0, 0, LAP_MENU_TITLE },
    { "Grid", "G", GRID, LAP_MENU_CHECK },
};
```

- Call it inside `draw`, at every draw. The table is read then and there, so it
  can be made on the spot: grey a row with `LAP_MENU_OFF`, tick it with
  `LAP_MENU_CHECK`, and an open menu changes with it.
- The answer comes once, at the first draw after the choice.
- The board draws the bar and the menu that is down, over the app, and keeps the
  keys and clicks that go to them. Arrows move, Enter chooses, Esc closes.
- Alt and the first letter of a title opens it. D, W and H are the desktop's, so
  leave Help out: the window has one, and F10 opens it.
- `keys` is what the row shows at its right. The app acts on that key itself, in
  `key()`.
- On the handheld the answer is `LAP_SYS_EUNSUPPORTED`. Nothing is drawn: keep
  `lap_ui_keys` for it. In a window those keys become a toolbar, in a row of
  its own under the menus.
- Up to 10 titles, 160 rows in all and 40 in one menu.

On the PC: `lsdk sim APP --desk` opens the app in a desktop window.
