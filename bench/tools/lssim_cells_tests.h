/* Real worker transaction tests, invoked only by the isolated host fixture. */
static void lssim_cells_transactions(void) {
    cells_init();assert(cw.catalog>=0);
    const char *relative="cells/catalog.ccm",*path=CELLS_ROOT "cells/catalog.ccm";
    struct stat st;assert(!stat(path,&st));size_t size=(size_t)st.st_size;
    uint8_t *data=malloc(size);assert(data);FILE *f=fopen(path,"rb");assert(f && fread(data,1,size,f)==size);fclose(f);
    uint8_t sha[32];char hex[65];assert(!mbedtls_sha256(data,size,sha,0));
    for(unsigned i=0;i<32;i++)snprintf(hex+2*i,3,"%02x",sha[i]);
    assert(!cells_upload_begin("cells/../oops",size,hex));
    assert(cells_upload_begin(relative,size,hex));assert(upload.offset==0);
    assert(!cells_upload_data(0,data,128,0));assert(!upload.offset);
    assert(!cells_upload_data(1,data,128,cells_crc(data,128)));
    assert(cells_upload_data(0,data,128,cells_crc(data,128)));
    upload.active=false;assert(cells_upload_begin(relative,size,hex));assert(upload.offset==128);
    assert(cells_upload_data(0,data,128,cells_crc(data,128)));assert(upload.offset==128);
    assert(cells_upload_data(128,data+128,size-128,cells_crc(data+128,size-128)));
    assert(cells_upload_end());assert(cells_matches(path,size,sha));
    char wrong[65];memset(wrong,'0',64);wrong[64]=0;
    assert(cells_upload_begin(relative,size,wrong));assert(cells_upload_data(0,data,size,cells_crc(data,size)));
    assert(!cells_upload_end());assert(cells_matches(path,size,sha));
    char size_text[24];snprintf(size_text,sizeof(size_text),"%zu",size);
    char *begin[]={"carto","upload","begin",(char*)relative,size_text,hex};assert(!cells_upload_command(6,begin));
    for(size_t at=0;at<size;at+=32) {
        size_t n=size-at<32?size-at:32;char offset[24],crc[9],bytes[65];
        snprintf(offset,sizeof(offset),"%zu",at);snprintf(crc,sizeof(crc),"%08x",cells_crc(data+at,n));
        for(size_t i=0;i<n;i++)snprintf(bytes+2*i,3,"%02x",data[at+i]);
        char *chunk[]={"carto","upload","data",offset,crc,bytes};assert(!cells_upload_command(6,chunk));
    }
    char *end[]={"carto","upload","end"};assert(!cells_upload_command(3,end));free(data);
    if(cw.catalog>=0) { close(cw.catalog);cw.catalog=-1; }
    assert(!rename(path,CELLS_ROOT "cells/catalog.ccm.bak"));cells_recover(CELLS_ROOT "cells");assert(!stat(path,&st));assert(cells_catalog());
    memset(cw.cover,0,CELLS_BITS);unsigned id=75*256+96;cw.cover[id/8]|=(1u<<(id&7));
    assert(cells_record(1,"Shared A",cw.cover,false));assert(cells_record(2,"Shared B",cw.cover,false));
    char file[96],rel[64];cells_name(id+1,rel,sizeof(rel),false);snprintf(file,sizeof(file),CELLS_ROOT "%s",rel);
    f=fopen(file,"wb");assert(f);assert(fwrite("owned",1,5,f)==5);fclose(f);
    assert(cells_delete(1));assert(!stat(file,&st));assert(cells_delete(2));assert(stat(file,&st));
    printf("PASS: real worker upload CRC, offset, duplicate ACK, resume, SHA rejection, atomic recovery, shared ownership\n");
    printf("cells memory: worker=%zu mailbox=%zu publication=%zu download=%zu upload=%zu bytes PSRAM; guard=%zu bytes internal\n",
        sizeof(cw),sizeof(cells_mail)+sizeof(cells_request),sizeof(cells_pub)+sizeof(cells_work),sizeof(dl),sizeof(upload),sizeof(cells_guard));
}
static void lssim_maps_split_transactions(void) {
    cells_init();assert(cw.direct && cells_states_count==1);
    uint32_t id=1+75*256+96,bytes;uint8_t sha[32];struct stat st;
    putenv("LSSIM_MAPS_TOKEN=");
    assert(cells_id_allowed(id) && !cells_id_allowed(id+65536));
    cells_state_command(7,('C'<<8)|'O');
    unsigned steps=0;
    while(cw.queue_loaded && steps++<200) { if(dl.active)cells_download_step();else cells_queue_step(); }
    assert(!cw.queue_loaded && steps<200);
    assert(cells_entry(id,&bytes,sha) && cells_present(id,bytes));
    assert(stat(CELLS_ROOT "cells/8-75-96.detail.ctile",&st));
    assert(!cells_download(6,"cells/8/75/96.detail.ctile","cells/8-75-96.detail.ctile",100,sha));
    /* TILES is reading the list: the count runs only then. */
    cells_states_asked=true;cells_states_dirty=true;cells_states_publish();cells_publish();
    /* detail_on remains field 10; field 11 is the appended outdated count. */
    char expected[256];
    snprintf(expected,sizeof(expected),"CO|Colorado|free|1|%llu|1|0|%llu|%llu|0|0\n",
        (unsigned long long)cells_states[0].bytes,(unsigned long long)cells_states[0].base_bytes,
        (unsigned long long)cells_states[0].detail_bytes);
    assert(!strcmp(cells_work.states,expected));
    assert(cells_states[0].base_bytes && cells_states[0].detail_bytes);
    putenv("LSSIM_MAPS_TOKEN=fixture-entitlement");
    cells_state_command(7,('C'<<8)|'O');cells_queue_step();assert(dl.active && strstr(dl.relative,".detail.ctile"));
    cells_download_step();uint64_t offset=dl.offset;assert(offset>0);
    putenv("LSSIM_MAPS_TOKEN=");cells_step();assert(!dl.active && cw.queue_loaded);
    putenv("LSSIM_MAPS_TOKEN=fixture-entitlement");cells_retry_reset(NULL);
    cells_queue_step();assert(dl.active && dl.offset==offset);
    steps=0;while(cw.queue_loaded && steps++<200) { if(dl.active)cells_download_step();else cells_queue_step(); }
    assert(!cw.queue_loaded && steps<200);
    assert(cells_entry(id+65536,&bytes,sha) && cells_present(id+65536,bytes));
    cells_states_asked=true;cells_states_dirty=true;cells_states_publish();cells_publish();
    snprintf(expected,sizeof(expected),"CO|Colorado|free|1|%llu|1|0|%llu|%llu|1|0\n",
        (unsigned long long)cells_states[0].bytes,(unsigned long long)cells_states[0].base_bytes,
        (unsigned long long)cells_states[0].detail_bytes);
    assert(!strcmp(cells_work.states,expected));
    cells_state_command(8,('C'<<8)|'O');assert(stat(CELLS_ROOT "cells/8-75-96.ctile",&st));
    assert(stat(CELLS_ROOT "cells/8-75-96.detail.ctile",&st));
    puts("PASS: split base all states, detail token gate, revoke/resume, detail publication and removal");
}
/* Nationwide backend fixture: no network, board or screen interaction. */
static void lssim_maps_transactions(void) {
    if(getenv("LSSIM_MAPS_SPLIT_TEST")) { lssim_maps_split_transactions();return; }
    cells_init();assert(cw.catalog>=0 && cw.direct && !cw.index_size);assert(cells_states_count==2);
    assert(cells_asset_valid(CELLS_ROOT "cells/catalog.ccm","cells/catalog.ccm"));
    close(cw.catalog);cw.catalog=-1;assert(!cells_file_current(0,CELLS_ROOT "cells/overview.ctile"));assert(cells_catalog());
    const char *bad=CELLS_ROOT "cells/bad.json";FILE *bad_file=fopen(bad,"wb");assert(bad_file);fputs("{\"NH\":{\"name\":\"Broken\",\"tier\":\"free\",\"bytes\":0,\"cells\":[[256,0]]}}",bad_file);fclose(bad_file);
    assert(!cells_states_parse(bad,true));assert(cells_states_count==2);unlink(bad);
    const char *full=getenv("LSSIM_MAPS_STATES_FIXTURE");assert(full && cells_states_parse(full,false));assert(cells_states_count==2);
    uint8_t malformed[224];assert(carto_sd_read_at(cw.catalog,sizeof(malformed),0,malformed,sizeof(malformed),NULL,0));malformed[220]=0;
    FILE *bad_catalog=fopen(CELLS_ROOT "cells/bad.ccm","wb");assert(bad_catalog);assert(fwrite(malformed,1,sizeof(malformed),bad_catalog)==sizeof(malformed));fclose(bad_catalog);
    assert(!cells_asset_valid(CELLS_ROOT "cells/bad.ccm","cells/catalog.ccm"));unlink(CELLS_ROOT "cells/bad.ccm");
    cells_jtoken small_tokens[8];const char *invalid[]={"{", "[1,]", "{\"a\":01}", "{\"a\":1e}", "[[[[[[[[[0]]]]]]]]]"};
    for(unsigned i=0;i<sizeof(invalid)/sizeof(*invalid);i++) { cells_jparser parser={.s=invalid[i],.n=strlen(invalid[i]),.t=small_tokens,.cap=8};assert(!cells_jparse(&parser)); }
    uint32_t part,count;assert(cells_parts_in(false,1+75*256+96,&part,&count));assert(part==2u*1024u*1024u && count==26);
    uint32_t size;uint8_t sha[32];assert(cells_entry(1+75*256+96,&size,sha));
    assert(!cells_entry(65536,&size,sha));
    putenv("LSSIM_MAPS_TOKEN=");assert(ls_cells_state_action(false,"CO"));cells_step();
    assert(cw.queue_loaded);assert(!cells_token_load());
    assert(cells_id_allowed(1+75*256+96));assert(!cells_id_allowed(65537+75*256+96));
    assert(cells_json_bounds("{}",2));assert(!cells_json_bounds("[[[[[[[[[0]]]]]]]]]",19));
    assert(!ls_cells_state_action(false,"../"));
    assert(ls_cells_state_action(false,"NH"));cells_step();assert(cw.queue_loaded);
    cells_queue_step();assert(dl.active && dl.kind==6 && dl.part_count==26 && dl.offset==0);
    uint32_t generation=cw.generation;bool dirty=cells_states_dirty;
    for(unsigned i=0;i<3;i++) {
        assert(!cells_download_step());assert(cw.generation==generation && cells_states_dirty==dirty);
    }
    uint64_t saved_offset=dl.offset;assert(saved_offset>0 && saved_offset<part);
    cells_download_fail("test interruption");cells_retry_reset(NULL);cells_queue_step();assert(dl.active && dl.offset==saved_offset);
    /* Resume inside a late part, not just p0. */
    unsigned advance=0;
    while(dl.offset<=24u*part && advance++<8000) {
        if(dl.active)cells_download_step();else cells_queue_step();
    }
    assert(dl.active && dl.offset>=24u*part && dl.offset<25u*part);
    saved_offset=dl.offset;cells_download_fail("late part interruption");cells_retry_reset(NULL);
    cells_queue_step();assert(dl.active && dl.offset==saved_offset && strstr(dl.remote,".p24"));
    uint64_t read_before=carto_host_read_bytes;
    unsigned steps=0;while(cw.queue_loaded && steps++<8000) {
        if(dl.active)cells_download_step();else cells_queue_step();
    }
    assert(!cw.queue_loaded);assert(steps<8000);
    /* Only one whole-file hash: install writes the already verified digest. */
    assert(carto_host_read_bytes-read_before>=size && carto_host_read_bytes-read_before<size+1024u*1024u);
    read_before=carto_host_read_bytes;
    assert(cells_entry(1+75*256+96,&size,sha));assert(cells_present(1+75*256+96,size));
    assert(cells_present(1+75*256+96,size) && carto_host_read_bytes-read_before<32768);
    struct stat file_stat;assert(!stat(CELLS_ROOT "cells/8-75-96.ctile",&file_stat));assert(stat(CELLS_ROOT "cells/index.cci",&file_stat));
    /* The count runs for a reader: TILES reads the list, the worker counts, TILES reads again. */
    static char rows[8192];assert(ls_cells_maps_text(0,rows,sizeof(rows)));
    cells_states_dirty=true;cells_states_publish();cells_publish();
    assert(ls_cells_maps_text(0,rows,sizeof(rows)));
    assert(strstr(rows,"NH|New Hampshire|free|1|") && strstr(rows,"CO|Colorado|free|1|"));
    assert(strstr(rows,"|1|1|"));float progress;assert(ls_cells_maps_progress(&progress) && progress==1);
    /* A second state owns the same cell. Removal must keep its bytes. */
    putenv("LSSIM_MAPS_TOKEN=fixture-entitlement");cells_state_command(7,('C'<<8)|'O');
    putenv("LSSIM_MAPS_TOKEN=");cells_queue_step();assert(!cw.queue_loaded);
    cells_state_command(7,('C'<<8)|'O');
    putenv("LSSIM_MAPS_TOKEN=fixture-entitlement");
    steps=0;while(cw.queue_loaded && steps++<10)cells_queue_step();assert(!cw.queue_loaded);
    cells_state_command(8,('N'<<8)|'H');assert(!stat(CELLS_ROOT "cells/8-75-96.ctile",&file_stat));
    cells_state_command(8,('C'<<8)|'O');assert(stat(CELLS_ROOT "cells/8-75-96.ctile",&file_stat));
    /* Split metadata and detail transport use the same persisted token seam. */
    assert(cells_states[0].base_bytes && cells_states[0].detail_bytes==0);
    assert(!strcmp(cells_work.free_max_zoom,"12"));
    const char *split=CELLS_ROOT "cells/split.json";
    FILE *sf=fopen(split,"wb");assert(sf);
    fputs("{\"free_max_zoom\":12,\"CO\":{\"name\":\"Colorado\",\"bytes\":300,\"base_bytes\":100,\"detail_bytes\":200,\"cells\":[[75,96]]}}",sf);fclose(sf);
    assert(cells_states_parse(split,false));unlink(split);
    /* Corrupted second host part fails the hash of the joined whole file. */
    char remote[1200];snprintf(remote,sizeof(remote),"%scells/8/75/96.ctile.p1",cw.server+7);
    FILE *f=fopen(remote,"r+b");assert(f);int c=fgetc(f);rewind(f);fputc(c^1,f);fclose(f);
    cells_state_command(7,('N'<<8)|'H');steps=0;
    while(steps++<8000) {
        if(dl.active)cells_download_step();else { if(!cells_retry_ready(dl.relative))break;cells_queue_step(); }
    }
    /* The first rejection loads the catalog, in case the server's has moved
       on; this one is the server's own, so the second rejection stops. */
    assert(strstr(cells_work.message,"new catalog") && cw.catalog_refresh);
    cw.catalog_refresh=false;cells_retry_reset(NULL);assert(cells_catalog());steps=0;
    while(steps++<8000) {
        if(dl.active)cells_download_step();else { if(!cells_retry_ready(dl.relative))break;cells_queue_step(); }
    }
    assert(strstr(cells_work.message,"SHA256"));assert(!cells_present(1+75*256+96,size));
    assert(stat(CELLS_ROOT "cells/8-75-96.ctile.part",&file_stat));
    puts("PASS: CCMAPS2 catalog, states parse, zoom entitlement, resumable ordered part joining, whole SHA rejection, shared removal, no-index map open");
}

/* Exercise the real v2 catalog, status feeds, and region queue on file://. */
static void lssim_world_view(const ls_cells_world_jobs *jobs,ls_world_view *view,const char *preview) {
    unsigned serial=0;
    (void)ls_cells_world(view,&serial);
    ls_cells_region_preview("",false);
    for(unsigned i=0;i<100;i++) {
        jobs->step();
        if(!dl.active)continue;
        unsigned done=cells_download_step();
        if(done==9)assert(world_catalog());
        if(done>=9)jobs->downloaded(done);
    }
    ls_cells_region_preview(preview,false);
    jobs->step();
    assert(ls_cells_world(view,&serial));
}
static void lssim_maps_world_transactions(void) {
    cells_init();
    assert(world_catalog());
    const ls_cells_world_jobs *jobs=atomic_load(&cells_world_jobs);
    static ls_world_view view;
    assert(jobs);
    jobs->command(9,"LU",0);
    lssim_world_view(jobs,&view,"LU-G");
    assert(view.indexed && view.regions==2);
    assert(ls_world_has(view.published,"LU") && ls_world_has(view.published,"BR"));
    assert(!ls_world_has(view.published,"CA"));
    assert(!strcmp(view.region[0].name,"Grevenmacher"));
    assert(view.region[0].cells==1 && view.region[0].partial==1);
    assert(!view.region[0].have && !view.region[0].outdated);
    assert(ls_world_has(view.building,"CA") && !ls_world_has(view.building,"DE"));
    assert(!jobs->manifest_valid(CELLS_ROOT "bad-world.json"));
    jobs->command(10,"LU-NO",0);
    assert(!cw.queue_loaded);
    jobs->command(10,"LU-G",CELLS_REGION_BASE_ONLY);
    assert(cw.queue_loaded && cw.base_only && LS_WORLD_KEY(cw.queue_key) && !strcmp(cw.queue_name,"LU-G Grevenmacher"));
    cw.queue_loaded=false;cw.base_only=false;cells_library();
    assert(cw.queue_loaded && cw.base_only);
    assert(view.grid.w==1 && view.grid.h==1 && view.grid.grid[0][0]==LS_CELL_MISSING);
    /* A reboot can find a saved queue before the screen module is available. */
    ls_cells_world_attach(NULL);
    world_catalog_close();
    unsigned steps=0;
    bool verified=false;
    while(cw.queue_loaded && steps++<100) {
        cells_step();
        verified|=cells_work.queue_cells==1 && cells_work.verified_cells==1;
    }
    assert(!cw.queue_loaded && steps<100 && verified);
    ls_cells_world_attach(jobs);
    assert(cells_present_in(true,1+75*256+96));
    assert(!cells_present_in(false,1+75*256+96));
    assert(!cells_present_in(true,65537+75*256+96));
    jobs->command(9,"LU",0);
    lssim_world_view(jobs,&view,"LU-G");
    assert(view.grid.grid[0][0]==LS_CELL_HAVE);
    assert(view.region[0].have==1 && view.region[0].owned);
    FILE *f=cells_fopen(CELLS_ROOT CELLS_WORLD "cells/8-75-96.ctile","ab");
    assert(f && fputc(0,f)!=EOF && !fclose(f));
    jobs->command(9,"LU",0);
    lssim_world_view(jobs,&view,"LU-G");
    assert(!view.region[0].have && view.region[0].outdated==1);
    assert(view.grid.grid[0][0]==LS_CELL_OLD);
    jobs->command(11,"LU-G",0);
    assert(!cells_present_in(true,1+75*256+96));
    puts("PASS: world manifest, build status, region queue, verified install, update and removal");
}
