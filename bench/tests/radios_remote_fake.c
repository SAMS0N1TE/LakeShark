#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

bool t_node_up;

bool ls_radio_remote_up(int n, char *name, size_t len)
{
    if (n != 0 || !t_node_up) { if (name && len) name[0] = '\0'; return false; }
    snprintf(name, len, "LS-NODE-7");
    return true;
}
