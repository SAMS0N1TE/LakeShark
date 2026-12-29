/* A cell-only surface has no global grid. Use the handheld font metrics. */
void ls_tui_geometry(int *cols, int *rows, int *cw, int *ch)
{
    if (cols) *cols = 0;
    if (rows) *rows = 0;
    if (cw) *cw = 10;
    if (ch) *ch = 17;
}
