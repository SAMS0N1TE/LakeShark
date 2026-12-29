/* SPDX-License-Identifier: GPL-3.0-only
 * TX identity and addressing never inherit a wildcard or a received call. */
static void bench_power(int i) {
    if(i>=0 && i<=31) bench.dbm=i-9;
}
static void bench_color(int i) {
    if(i>=0 && i<=15) bench.cc=i;
}
static void bench_send(void) {
    if(!dmr || ptt.mic || id_dialog>0 || say.dialog>0 || previewing || automatic.stage) return;
    const char *blocked=dmr_tx_block_reason();
    if(blocked) {note(blocked);return;}
    if(say.handle>0 && say.length<=0) {note("Preparing TTS");return;}
    if(!say.selected || say.length<=0 || say.handle<=0) {note("Prepare TTS first");return;}
    if(say.length>DMR_TTS_MAX_SAMPLES) {note("Use 10 seconds or less");return;}
    bench.hz=station(channel);bench.radio=radio.radio;bench.clip=say.handle;
    if(!lap_dmr_bench_valid(&bench)) {note("Invalid DMR settings");return;}
    auto_off();
    int dialog=lap_p25(LAP_DMR_BENCH_ASK,&bench,sizeof bench);
    if(dialog<=0) {note(dialog==LAP_RX_EACCES?"TX permission denied":"TTS firmware needed");return;}
    bench.dialog=dialog;
    memset(&ptt,0,sizeof ptt);
    ptt.mic=-1;ptt.clip=true;ptt.radio=bench.radio;ptt.hz=bench.hz;ptt.start=lap_millis();
    together=suppress=false;notice=NULL;
    close_rx();
}
static void bench_pick(int i) {
    if(!dmr || ptt.mic) return;
    char v[16];
    switch(i) {
    case 0: edit_id(BENCH_SRC);break;
    case 1: edit_id(BENCH_DST);break;
    case 2: bench.individual=!bench.individual;note(bench.individual?"Individual call":"Group call");break;
    case 3:
        if(!lap_picker_open("TX COLOR CODE",bench_color)) return;
        for(int c=0;c<16;c++) {snprintf(v,sizeof v,"%d",c);lap_picker_add(v,NULL);}
        lap_picker_select(bench.cc);break;
    case 4:
        if(!lap_picker_open("DMR TX POWER",bench_power)) return;
        for(int db=-9;db<=22;db++) {snprintf(v,sizeof v,"%d dBm",db);lap_picker_add(v,NULL);}
        lap_picker_select(bench.dbm+9);break;
    case 5: edit_id(BENCH_DELAY);break;
    case 6: if(page==MESSAGES) bench_send();else menu();break;
    }
}
static void bench_menu(void) {
    if(!dmr || ptt.mic || !lap_picker_open("DMR TX / SIMPLEX",bench_pick))return;
    char v[16];
    snprintf(v,sizeof v,"%u",(unsigned)bench.source);
    lap_picker_add("Radio ID",bench.source?v:"Set ID");
    snprintf(v,sizeof v,"%u",(unsigned)bench.destination);
    lap_picker_add("Target ID",bench.destination?v:"Set ID");
    lap_picker_add("Call type",bench.individual?"Individual":"Group");
    snprintf(v,sizeof v,"%d",(int)bench.cc);lap_picker_add("Color code",v);
    snprintf(v,sizeof v,"%d dBm",(int)bench.dbm);lap_picker_add("TX power",v);
    snprintf(v,sizeof v,"%d us",(int)bench.delay_us);lap_picker_add("Delay",v);
    if(page==MESSAGES)
        lap_picker_add("Send once",say.length>DMR_TTS_MAX_SAMPLES?"TTS <=10s":
                      say.length>0?"Confirm":say.handle>0?"Preparing TTS":"Prepare TTS");
    else lap_picker_add("Radio menu",NULL);
}
