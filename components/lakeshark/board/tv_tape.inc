EXT_RAM_BSS_ATTR static tv_lab_tape_t tv_history;
static uint32_t tv_repaired,tv_started;
static uint8_t tape_marks[510];
static unsigned tape_n;
static bool tape_fixed,tv_silent=true;
static void tape_push(bool ok)
{
    unsigned bins=tape_n<TV_LAB_TAPE_FRAGS?tape_n:TV_LAB_TAPE_FRAGS;
    memmove(tv_history.mark+1,tv_history.mark,sizeof(tv_history.mark)-sizeof(tv_history.mark[0]));
    memmove(tv_history.frags+1,tv_history.frags,TV_LAB_TAPE_ROWS-1);
    memset(tv_history.mark[0],0,TV_LAB_TAPE_FRAGS);
    if(!bins){bins=1;tv_history.mark[0][0]=TV_FRAG_LOST;}
    for(unsigned i=0;i<tape_n;i++){
        unsigned b=i*bins/tape_n;
        if(tape_marks[i]>tv_history.mark[0][b])tv_history.mark[0][b]=tape_marks[i];
    }
    if(!ok)tv_history.mark[0][bins-1]=TV_FRAG_LOST;
    if(ok&&tape_fixed)tv_repaired++;
    if(tv_history.rows<TV_LAB_TAPE_ROWS)tv_history.rows++;
    tv_history.frags[0]=bins;tv_history.serial++;
    tape_n=0;tape_fixed=false;
}
static void tape_mark_part(void)
{
    if(tv_part==2||tv_part==4||!tv_n)return;
    for(int i=0;i<tv_n&&tape_n<sizeof(tape_marks);i++){
        uint8_t v=tv_seen[i];
        if(v==2)tape_fixed=true;
        tape_marks[tape_n++]=v==2?TV_FRAG_FIXED:v?TV_FRAG_GOT:TV_FRAG_LOST;
    }
    if(tv_mask==3)tape_push(true);
}
static void tape_reset(void)
{
    tv_history=(tv_lab_tape_t){0};
    tape_fixed=false;tape_n=tv_repaired=0;tv_started=esp_timer_get_time()/1000;
}
