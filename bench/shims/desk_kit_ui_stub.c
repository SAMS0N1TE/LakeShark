/* The two ls_tui_ui.c calls the desk kit (ls_deskui.c, ls_deskframe.c) makes, for a narrow test that
   stubs its own parts of ls_tui_ui.c and never draws on a desk. Added by bench/CMakeLists.txt. */
#include "ls_deskui.h"
#include "ls_tui_ui.h"

tui_rect ls_dui_field(tui_surface *sf, tui_rect clip, int x, int y, int w)
{
    (void)sf; (void)clip;
    return tui_rect_make(x, y, w, 1);
}

void ls_dui_vfd(tui_surface *sf, tui_rect r, const char *text, int flags)
{
    (void)sf; (void)r; (void)text; (void)flags;
}

#if defined(DESK_KIT_STUB_UNKEEP) && !defined(ls_ink_unkeep)
void ls_ink_unkeep(tui_rect r) { (void)r; }
#endif

/* ls_deskframe.c draws art on its own glass (ls_df_art_begin): the keep, for the same test. */
#if !defined(ls_ink_keep)
void ls_ink_keep(tui_rect r) { (void)r; }
#endif
