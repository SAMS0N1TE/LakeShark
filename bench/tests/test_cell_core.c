/* LS_TEST_SOURCES: ${APP}/cell/cell_core.c ${FW}/components/lakeshark/dsp/ls_sweep_core.c */
/* LS_TEST_INCLUDE: ${APP}/cell ${FW}/components/lakeshark/dsp */
#include "ls_test.h"
#include "cell_core.h"
#include "ls_sweep_core.h"
#include <string.h>
#include <math.h>
LS_CASE(change_requires_three_complete_comparable_passes)
{
    int8_t base[]={-90,-60,-128,-95}, now[]={-60,-59,-50,-80}; uint8_t hits[4]={0};
    LS_EQ_INT(cell_compare(base,now,hits,4,true),0);
    LS_EQ_INT(cell_compare(base,now,hits,4,true),0);
    LS_EQ_INT(cell_compare(base,now,hits,4,true),1);
    LS_EQ_INT(cell_compare(base,now,hits,4,false),0);
    LS_EQ_INT(cell_compare(base,now,hits,4,true),0);
    now[0]=-128;
    LS_EQ_INT(cell_compare(base,now,hits,4,true),0);
    LS_EQ_INT(hits[0],0);
}
LS_CASE(baseline_rejects_corruption_wrong_site_band_gain_and_antenna)
{
    cell_baseline_t b={0}; b.magic=0x43454c4c;b.version=CELL_BASELINE_VERSION;b.receiver=CELL_RECEIVER_RTL;b.calibration=CELL_CALIBRATION;b.band=0;
    b.count=1000;b.rate=CELL_RATE;b.gain=CELL_GAIN;b.passes=3;
    b.located=1;b.lat_tile=43000;b.lon_tile=-71000;
    memset(b.power,-90,sizeof(b.power));b.checksum=cell_checksum(&b);
    LS_CHECK(cell_baseline_valid(&b,0,CELL_GAIN,43000,-71000,true,false));
    LS_CHECK(!cell_baseline_valid(&b,1,CELL_GAIN,43000,-71000,true,false));
    LS_CHECK(!cell_baseline_valid(&b,0,CELL_GAIN,43001,-71000,true,false));
    LS_CHECK(!cell_baseline_valid(&b,0,CELL_GAIN,43000,-71000,true,true));
    b.power[1]++;LS_CHECK(!cell_baseline_valid(&b,0,CELL_GAIN,43000,-71000,true,false));
    b.power[1]=-128;b.checksum=cell_checksum(&b);
    LS_CHECK(!cell_baseline_valid(&b,0,CELL_GAIN,43000,-71000,true,false));
    b.power[1]=-90;b.gain++;b.checksum=cell_checksum(&b);
    LS_CHECK(!cell_baseline_valid(&b,0,CELL_GAIN,43000,-71000,true,false));
}
LS_CASE(orientation_is_not_stationarity)
{
    LS_CHECK(cell_motion_quiet(0,0,1,0,0,0));
    LS_CHECK(!cell_motion_quiet(0,0,1,0,10,0));
    LS_CHECK(!cell_motion_quiet(.6f,0,1,0,0,0));
    LS_CHECK(!cell_motion_quiet(NAN,0,1,0,0,0));
}
LS_CASE(a_still_board_with_gyro_bias_reads_still)
{
    /* This board's gyro rests near -7.4, -8.1, +4.4 deg/s. */
    cell_motion_t m; cell_motion_reset(&m);
    for(int i=0;i<12;i++) LS_CHECK(cell_motion_step(&m,0,0,1,-7.4f,-8.1f,4.4f));
    LS_CHECK(!cell_motion_quiet(0,0,1,-7.4f,-8.1f,4.4f));
    /* A slow turn on top of it is movement. */
    LS_CHECK(!cell_motion_step(&m,0,0,1,-7.4f,-8.1f,14.4f));
    /* Back at rest it is still again. */
    LS_CHECK(cell_motion_step(&m,0,0,1,-7.4f,-8.1f,4.4f));
    /* Tipped off 1 g is not still, whatever the gyro says. */
    LS_CHECK(!cell_motion_step(&m,.6f,0,1,-7.4f,-8.1f,4.4f));
}
LS_CASE(all_band_sweeps_fit_tuner_and_cover_every_bin)
{
    static int8_t bins[CELL_MAX_BINS];float fft[512];
    for(int i=0;i<512;i++)fft[i]=-70;
    for(unsigned b=0;b<cell_band_total;b++) {
        if(!cell_row_rtl(b))continue;
        ls_sweep_plan_t p;
        LS_CHECK(ls_sweep_plan(cell_bands[b].low,cell_bands[b].high,CELL_BIN,CELL_RATE,&p));
        LS_CHECK(p.n_bins<=CELL_MAX_BINS);
        LS_CHECK(p.start_hz-p.half_span_hz>24000000);
        LS_CHECK(p.stop_hz+p.half_span_hz<1766000000);
        ls_sweep_reset(&p,bins);
        for(unsigned i=0;i<p.n_tunes;i++)ls_sweep_fold(&p,ls_sweep_tune_center(&p,i),fft,512,bins);
        LS_EQ_INT(ls_sweep_gaps(&p,bins),0);
    }
}

LS_CASE(gps_evidence_rejects_poor_stale_future_and_invalid_coordinates)
{
    LS_CHECK(cell_gps_valid(true,1000000,2000000,43,-71,1));
    LS_CHECK(!cell_gps_valid(true,1000000,2000000,43,-71,7.5f));
    LS_CHECK(!cell_gps_valid(true,3000000,2000000,43,-71,1));
    LS_CHECK(!cell_gps_valid(true,1000000,6000000,43,-71,1));
    LS_CHECK(!cell_gps_valid(true,1000000,2000000,NAN,-71,1));
    LS_CHECK(!cell_gps_valid(true,1000000,2000000,91,-71,1));
    LS_CHECK(!cell_gps_valid(true,1000000,2000000,43,181,1));
    LS_CHECK(!cell_gps_valid(false,1000000,2000000,43,-71,1));
}
LS_CASE(lte_coverage_requires_every_window)
{
    LS_CHECK(cell_coverage_complete(10,10,10,0));
    LS_CHECK(!cell_coverage_complete(10,10,0,10));
    LS_CHECK(!cell_coverage_complete(10,10,9,1));
    LS_CHECK(!cell_coverage_complete(10,9,9,0));
    LS_CHECK(!cell_coverage_complete(0,0,0,0));
}
LS_CASE(legacy_and_wrong_receiver_calibration_baselines_are_rejected)
{
    cell_baseline_t b={0};b.magic=0x43454c4c;b.version=CELL_BASELINE_VERSION;
    b.receiver=CELL_RECEIVER_RTL;b.calibration=CELL_CALIBRATION;b.count=1000;
    b.rate=CELL_RATE;b.gain=CELL_GAIN;b.passes=3;memset(b.power,-90,sizeof(b.power));
    b.checksum=cell_checksum(&b);LS_CHECK(cell_baseline_valid(&b,0,CELL_GAIN,0,0,false,false));
    b.version=1;b.checksum=cell_checksum(&b);LS_CHECK(!cell_baseline_valid(&b,0,CELL_GAIN,0,0,false,false));
    b.version=CELL_BASELINE_VERSION;b.receiver=2;b.checksum=cell_checksum(&b);
    LS_CHECK(!cell_baseline_valid(&b,0,CELL_GAIN,0,0,false,false));
    b.receiver=CELL_RECEIVER_RTL;b.calibration++;b.checksum=cell_checksum(&b);
    LS_CHECK(!cell_baseline_valid(&b,0,CELL_GAIN,0,0,false,false));
}
LS_CASE(a_baseline_is_compared_only_at_the_gain_it_was_learned_at)
{
    cell_baseline_t b={0};b.magic=0x43454c4c;b.version=CELL_BASELINE_VERSION;
    b.receiver=CELL_RECEIVER_RTL;b.calibration=CELL_CALIBRATION;b.count=1000;
    b.rate=CELL_RATE;b.gain=197;b.passes=3;memset(b.power,-90,sizeof(b.power));
    b.checksum=cell_checksum(&b);
    LS_CHECK(cell_baseline_valid(&b,0,197,0,0,false,false));
    LS_CHECK(!cell_baseline_valid(&b,0,CELL_GAIN,0,0,false,false));
    LS_CHECK(!cell_baseline_valid(&b,0,0,0,0,false,false));
    /* The list the survey offers: R820T steps, the usual gain among them. */
    LS_CHECK(cell_gain_valid(CELL_GAIN));
    for(unsigned i=0;i<CELL_GAINS;i++) {LS_CHECK(cell_gain_valid(cell_gains[i]));LS_CHECK(!i || cell_gains[i]>cell_gains[i-1]);}
    LS_CHECK(!cell_gain_valid(0));LS_CHECK(!cell_gain_valid(300));LS_CHECK(!cell_gain_valid(-297));
}
LS_CASE(baselines_saved_before_b28_still_load_for_every_shipped_window)
{
    /* What the firmware wrote before this table grew: band field = index,
     * count = its 25 kHz bins, gain 29.7 dB, version 2. */
    static const struct {uint32_t low,high;} shipped[]={
        {869000000,894000000},{925000000,960000000},{729000000,746000000},
        {746000000,756000000},{791000000,821000000},{758000000,768000000},
        {734000000,746000000},{859000000,894000000},{617000000,652000000}};
    LS_EQ_UINT(CELL_BASELINE_VERSION,2);
    for(unsigned i=0;i<9;i++) {
        cell_baseline_t b={0};b.magic=0x43454c4c;b.version=2;b.receiver=CELL_RECEIVER_RTL;
        b.calibration=CELL_CALIBRATION;b.band=i;b.count=(shipped[i].high-shipped[i].low)/25000;
        b.rate=256000;b.gain=297;b.passes=3;b.located=1;b.lat_tile=-34600;b.lon_tile=-58400;
        memset(b.power,-70,sizeof(b.power));b.checksum=cell_checksum(&b);
        LS_CHECK(cell_baseline_valid(&b,i,CELL_GAIN,-34600,-58400,true,false));
        /* and is not mistaken for either new window */
        LS_CHECK(!cell_baseline_valid(&b,9,CELL_GAIN,-34600,-58400,true,false));
        LS_CHECK(!cell_baseline_valid(&b,10,CELL_GAIN,-34600,-58400,true,false));
    }
}
LS_CASE(a_tune_is_overloaded_past_one_rail_byte_in_a_thousand)
{
    /* 8 transforms of 512 complex samples: 8192 I/Q bytes a tune. */
    LS_CHECK(!cell_overloaded(0,8192));
    LS_CHECK(!cell_overloaded(8,8192));       /* 0.098% */
    LS_CHECK(cell_overloaded(9,8192));        /* 0.11% */
    LS_CHECK(!cell_overloaded(1,1000));LS_CHECK(cell_overloaded(2,1000));
    LS_CHECK(cell_overloaded(8192,8192));
    LS_CHECK(!cell_overloaded(5,0));          /* nothing measured is not overload */
    LS_CHECK(cell_overloaded(UINT32_MAX,UINT32_MAX));
}

LS_CASE(duplex_follows_the_band_plan)
{
    LS_EQ_INT(cell_duplex(739000000),1);LS_EQ_INT(cell_duplex(1960000000),1);LS_EQ_INT(cell_duplex(2145000000),1);
    LS_EQ_INT(cell_duplex(2593000000),2);LS_EQ_INT(cell_duplex(2506000000),2);LS_EQ_INT(cell_duplex(1890000000),2);
    LS_EQ_INT(cell_duplex(2355000000),3);LS_EQ_INT(cell_duplex(2655000000),3);
}
