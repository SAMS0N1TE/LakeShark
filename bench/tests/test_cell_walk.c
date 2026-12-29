/* LS_TEST_SOURCES: ${APP}/cell/cell_walk.c ${APP}/cell/cell_core.c */
/* LS_TEST_INCLUDE: ${APP}/cell */
#include "ls_test.h"
#include "cell_walk.h"
#include "cell_core.h"
#include <math.h>
static float power(float codes){return 2*codes*codes;}
LS_CASE(gain_settles_near_the_aim_from_any_start_and_never_hunts)
{
    /* A receiver whose average is `air` dB re one code at 0 dB of gain. */
    for(int air=-95;air<=-20;air+=5)for(int start=CELL_GAIN_LOW;start<=CELL_GAIN_HIGH;start+=14) {
        int db=start,moves=0,last=-1;
        for(int k=0;k<8;k++) {
            float codes=powf(10,(air+db)/20.f);
            float rail=codes>60?.4f:codes>40?.09f:codes>30?.003f:0;
            if(codes>70)codes=70;
            int next=cell_gain_next(db,power(codes),rail);
            if(next!=db){moves++;last=k;}
            db=next;
        }
        float codes=powf(10,(air+db)/20.f);
        LS_CHECK(last<=5 && moves<=6);LS_EQ_INT(db%2,0);
        LS_CHECK(db>=CELL_GAIN_LOW && db<=CELL_GAIN_HIGH);
        if(db>CELL_GAIN_LOW && db<CELL_GAIN_HIGH)LS_CHECK(codes>7 && codes<20);
    }
}
LS_CASE(the_levels_measured_here_get_the_right_answer)
{
    LS_CHECK(cell_gain_next(62,power(2.5f),0)>=74);          /* rms 2 to 3 at LNA 32 VGA 30 */
    LS_EQ_INT(cell_gain_next(76,power(13),0),76);            /* rms 8 to 22 at VGA 44 */
    LS_CHECK(cell_gain_next(88,power(55),.09f)<=76);         /* 9% clipped at VGA 56 */
    LS_CHECK(!cell_gain_good(power(55),.09f));LS_CHECK(!cell_gain_good(power(1),0));LS_CHECK(cell_gain_good(power(3),0));
    LS_EQ_INT(cell_gain_setting(64),320);
}
LS_CASE(a_walk_visits_each_channel_and_stays_while_a_cell_is_unread)
{
    cell_walk_t w;uint32_t hz;int db;cell_walk_begin(&w);
    LS_CHECK(!cell_walk_next(&w,&hz,&db));
    LS_CHECK(cell_walk_add(&w,739000000));LS_CHECK(cell_walk_add(&w,751000000));LS_CHECK(cell_walk_add(&w,739000000));
    LS_EQ_INT(w.n,2);
    LS_CHECK(cell_walk_next(&w,&hz,&db));LS_EQ_INT(hz,739000000);LS_EQ_INT(db,CELL_GAIN_START);
    cell_walk_done(&w,true,2,1,power(3),0);
    LS_CHECK(cell_walk_next(&w,&hz,&db));LS_EQ_INT(hz,739000000);LS_EQ_INT(db,CELL_GAIN_START+12);
    cell_walk_done(&w,true,2,0,power(12),0);
    LS_CHECK(cell_walk_next(&w,&hz,&db));LS_EQ_INT(hz,751000000);LS_EQ_INT(db,CELL_GAIN_START+12);
    /* A cell that never gives its number holds the walk for four more looks,
     * and one more on later visits. */
    int looks=0;do{cell_walk_done(&w,true,1,1,power(12),0);looks++;cell_walk_next(&w,&hz,&db);}while(hz==751000000);
    LS_EQ_INT(looks,1+CELL_WALK_EXTRA);LS_EQ_INT(w.round,1);
    cell_walk_done(&w,true,1,0,power(12),0);cell_walk_next(&w,&hz,&db);LS_EQ_INT(hz,751000000);
    looks=0;do{cell_walk_done(&w,true,1,1,power(12),0);looks++;cell_walk_next(&w,&hz,&db);}while(hz==751000000);
    LS_EQ_INT(looks,2);
}
LS_CASE(clipped_is_taken_again_once_and_a_failed_capture_changes_nothing)
{
    cell_walk_t w;uint32_t hz;int db;cell_walk_begin(&w);cell_walk_add(&w,739000000);cell_walk_add(&w,751000000);
    cell_walk_next(&w,&hz,&db);cell_walk_done(&w,true,0,0,power(60),.2f);
    cell_walk_next(&w,&hz,&db);LS_EQ_INT(hz,739000000);LS_CHECK(db<=CELL_GAIN_START-12);
    cell_walk_done(&w,true,0,0,power(60),.2f);
    cell_walk_next(&w,&hz,&db);LS_EQ_INT(hz,751000000);
    int before=w.gain;cell_walk_done(&w,false,0,0,0,0);LS_EQ_INT(w.gain,before);LS_EQ_INT(w.stop[1].quiet,0);
}
LS_CASE(quiet_channels_wait_their_turn_but_are_never_given_up)
{
    cell_walk_t w;uint32_t hz;int db;unsigned busy=0,quiet=0;cell_walk_begin(&w);
    for(unsigned i=0;i<40;i++)cell_walk_add(&w,700000000+i*100000);
    while(w.round<2 && cell_walk_next(&w,&hz,&db))cell_walk_done(&w,true,hz==700500000,0,power(12),0);
    unsigned from=w.round;
    while(cell_walk_next(&w,&hz,&db) && w.round<from+40) {
        if(hz==700500000)busy++;else quiet++;
        cell_walk_done(&w,true,hz==700500000,0,power(12),0);
    }
    LS_CHECK(busy>=39);LS_CHECK(quiet>=39*9 && quiet<=39*11);
    /* All quiet still walks on. */
    cell_walk_begin(&w);cell_walk_add(&w,1);cell_walk_add(&w,2);
    for(int i=0;i<50;i++){LS_CHECK(cell_walk_next(&w,&hz,&db));cell_walk_done(&w,true,0,0,power(12),0);}
}
LS_CASE(plan_points_are_on_the_raster_inside_the_band_and_hold_the_known_cells)
{
    uint32_t out[96];
    static const uint32_t here[]={731500000,739000000,751000000,763000000,885000000};
    for(unsigned k=0;k<5;k++) {
        int band=cell_band_for_hz(here[k]);bool got=false;
        unsigned n=cell_plan_points((unsigned)band,out,0,96);
        for(unsigned i=0;i<n;i++)got|=out[i]==here[k];
        LS_CHECK(got);
    }
    unsigned total=0;
    for(unsigned b=0;b<cell_band_total;b++) {
        out[0]=cell_bands[b].low+900000;
        unsigned n=cell_plan_points(b,out,1,96);
        for(unsigned i=0;i<n;i++) {
            LS_CHECK(cell_hz_to_earfcn(b,out[i],NULL));
            for(unsigned j=0;j<i;j++)LS_CHECK(out[j]!=out[i]);
        }
        LS_CHECK(n<48);total+=n;
        LS_CHECK(cell_plan_points(b,out,0,3)<=3);
    }
    LS_CHECK(total>90);
}

LS_CASE(a_gap_or_a_skipped_stop_never_completes_a_band)
{
    cell_walk_t w;
    cell_walk_begin(&w);
    cell_walk_add(&w,740000000);
    cell_walk_add(&w,881500000);
    uint32_t a=cell_rows_at(w.stop[0].hz),b=cell_rows_at(w.stop[1].hz);
    cell_walk_done(&w,true,0,0,power(12),0);
    w.at=1;
    cell_walk_done(&w,false,0,0,0,0);
    LS_EQ_UINT(cell_walk_covered(&w,a|b),a);
    cell_walk_done(&w,true,0,0,power(12),0);
    LS_EQ_UINT(cell_walk_covered(&w,a|b),b);
    LS_EQ_UINT(cell_walk_covered(&w,a|b),0);
}
