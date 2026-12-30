/* Keep the C++ module's constructors together. The module calls them on its
   owning task before entering C++ code. */
SECTIONS
{
    .ls_mod_init_array :
    {
        PROVIDE_HIDDEN(ls_mod_init_first = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN(ls_mod_init_end = .);
    }
} INSERT AFTER .data.rel.ro;
