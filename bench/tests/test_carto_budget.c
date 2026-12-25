#include "ls_carto_budget.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    carto_budget b;
    size_t overhead=128u*1024u,free_bytes=20890868;
    assert(carto_plan_budget(free_bytes,free_bytes,overhead,true,true,true,true,&b));
    assert(b.idle==0 && b.cache==0 && b.decoded==CARTO_CELLS_DECODED);
    assert(b.cold==CARTO_CELLS_COLD);
    assert(b.cold>=3210105u*3u/2u);
    /* a dense z8 US tile decodes to 3.96 MB, a z12 view to about 4.6 MB */
    assert(b.decoded>=4640000u);
    assert(b.cold+b.idle+b.decoded+overhead+8192u<=23u*CARTO_MIB/2u);
    assert(carto_plan_budget(free_bytes,3u*CARTO_MIB,overhead,true,true,true,true,&b));
    assert(b.cold==3u*CARTO_MIB && b.decoded<=3u*CARTO_MIB);
    assert(carto_plan_budget(8u*CARTO_MIB,8u*CARTO_MIB,overhead,true,true,true,true,&b));
    /* with a 2 MiB reserve, 8 MiB keeps 3 MiB decoded and a 2.5 MiB arena */
    assert(b.cold>=2u*CARTO_MIB && b.decoded==2u*CARTO_CELLS_DECODED_MIN);
    /* the arena comes first: decoded steps down to 3 MiB to make room */
    assert(carto_plan_budget(12u*CARTO_MIB,12u*CARTO_MIB,overhead,true,true,true,true,&b));
    assert(b.decoded==2u*CARTO_CELLS_DECODED_MIN && b.cold>=5u*CARTO_MIB);
    /* the LR2021 board opening MAP (2026-10-30): about 13.5 MB free */
    assert(carto_plan_budget(13500000u,13500000u,overhead,true,true,true,true,&b));
    assert(b.cold>=5u*CARTO_MIB && b.decoded>=3u*CARTO_MIB);
    assert(!carto_plan_budget(5u*CARTO_MIB,5u*CARTO_MIB,overhead,true,true,true,true,&b));
    /* the SX1262 board with ADS-B running, MAP opening (2026-10-31): both fit */
    assert(carto_plan_budget(13580344u,13580344u,401492u,true,true,true,true,&b));
    assert(b.cold==CARTO_CELLS_COLD && b.decoded==CARTO_CELLS_DECODED);
    assert(!carto_plan_budget(2u*CARTO_MIB,2u*CARTO_MIB,overhead,false,false,true,true,&b));
    assert(carto_plan_budget(free_bytes,free_bytes,overhead,false,false,true,true,&b));
    /* a single map file: 4 MiB of arena when PSRAM has it (2 MiB could not
       draw a state file's lowest zoom), decoded and idle as before */
    assert(b.cold==CARTO_FILE_COLD && b.decoded==2u*CARTO_MIB && b.idle==2u*CARTO_MIB && b.cache==0);
    /* the LR2021 board opening that file (2026-11-14): 11.46 MB free */
    assert(carto_plan_budget(11462680u,11462680u,401524u,false,false,true,true,&b));
    assert(b.cold==CARTO_FILE_COLD && b.decoded==2u*CARTO_MIB && b.idle==2u*CARTO_MIB);
    assert(b.cold+b.decoded+b.idle+401524u+CARTO_PSRAM_RESERVE<=11462680u);
    /* short of memory the arena is what is left, never under the old 2 MiB */
    assert(carto_plan_budget(9700000u,9700000u,401524u,false,false,true,true,&b));
    assert(b.cold>=2u*CARTO_MIB && b.cold<CARTO_FILE_COLD && b.decoded==2u*CARTO_MIB);
    assert(!carto_plan_budget(9000000u,9000000u,401524u,false,false,true,true,&b));
    assert(carto_plan_budget(64u*CARTO_MIB,64u*CARTO_MIB,overhead,true,false,true,true,&b));
    assert(b.cold==16u*CARTO_MIB && b.idle==4u*CARTO_MIB && b.decoded==2u*CARTO_MIB);
    assert(carto_plan_budget(free_bytes,free_bytes,overhead,false,false,false,true,&b) && b.cache==4u*CARTO_MIB);
    /* a larger screen: 9 MB of pool with room, the usual 4.5 without, and never
       at the arena's cost or below the reserve */
    assert(carto_plan_budget(24u*CARTO_MIB,24u*CARTO_MIB,overhead,true,true,true,true,&b));
    carto_plan_wide(24u*CARTO_MIB,24u*CARTO_MIB,overhead,&b);
    assert(b.cold==CARTO_CELLS_COLD && b.decoded==9u*CARTO_MIB);
    for(size_t f=6u*CARTO_MIB;f<=24u*CARTO_MIB;f+=100000u) for(size_t l=2u*CARTO_MIB;l<=f;l+=700000u) {
        carto_budget n,w;
        if(!carto_plan_budget(f,l,overhead,true,true,true,true,&n)) continue;
        w=n; carto_plan_wide(f,l,overhead,&w);
        assert(w.cold==n.cold && w.decoded>=n.decoded && w.decoded<=9u*CARTO_MIB);
        if(w.decoded>n.decoded) {
            assert(w.cold==CARTO_CELLS_COLD && w.cold+w.decoded<l);
            assert(w.cold+w.decoded+overhead+CARTO_PSRAM_RESERVE<f);
        }
    }
    assert(carto_plan_budget(12900000u,12900000u,overhead,true,true,true,true,&b));
    { const size_t was=b.decoded; carto_plan_wide(12900000u,12900000u,overhead,&b); assert(b.decoded==was); }
    /* LEAN: where the full plan says no, a smaller map instead of none */
    assert(!carto_plan_budget(6u*CARTO_MIB,6u*CARTO_MIB,401524u,false,false,true,true,&b));
    assert(carto_plan_budget_lean(6u*CARTO_MIB,6u*CARTO_MIB,401524u,false,false,&b));
    assert(b.idle==0 && b.cache==0 && b.decoded==768u*1024u && b.cold>=2u*CARTO_MIB);
    assert(b.cold+b.decoded+401524u+CARTO_PSRAM_RESERVE_LEAN<=6u*CARTO_MIB);
    /* cells on 5 MB free: the full plan fails, the lean one draws */
    assert(!carto_plan_budget(5u*CARTO_MIB,5u*CARTO_MIB,overhead,true,true,true,true,&b));
    assert(carto_plan_budget_lean(5u*CARTO_MIB,5u*CARTO_MIB,overhead,true,true,&b));
    assert(b.decoded==CARTO_MIB && b.cold>=CARTO_LEAN_COLD_MIN);
    /* the board's case (11-22): 3.8 MB free after MAP's pictures took theirs, cells re-open */
    assert(carto_plan_budget_lean(3826752u,3826752u,401556u,true,true,&b) && b.cold>=CARTO_MIB);
    /* fragmented: the arena is no bigger than the largest block */
    assert(carto_plan_budget_lean(9u*CARTO_MIB,1536u*1024u,overhead,false,false,&b) && b.cold==1536u*1024u);
    assert(!carto_plan_budget_lean(9u*CARTO_MIB,512u*1024u,overhead,false,false,&b));
    /* and there is a floor: 2 MB free draws nothing */
    assert(!carto_plan_budget_lean(2u*CARTO_MIB,2u*CARTO_MIB,overhead,false,false,&b));
    puts("PASS: lean cell total, measured margin, reserve, fragmentation and unchanged single-file budgets");
}
