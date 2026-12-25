/* Run production requests and deliberately change the mailbox after
 * rasterization, at the last point before a frame becomes visible. */
static unsigned interrupt_count;
static void interrupt_render(void)
{
    map_before_publish=NULL;
    assert(!(carto_host_locks & view_lock));
    carto_host_worker=false;
    switch(interrupt_count++%3) {
    case 0: ls_carto_map_leave();break;
    case 1: assert(ls_carto_map_select("cells"));break;
    default:
        ls_carto_map_pixels(40.7889,-73.4326,12,88,64,22,8,true,NULL,NULL,NULL,NULL,NULL);
    }
    carto_host_worker=true;
}

static void map_worker_checks(const char *check)
{
    double lat=40.7889,lon=-73.4326;    /* streets in the made-up cells */
    /* The six-cell fixture has payload at z8 and the z14 corner only. */
    unsigned z=!strcmp(check,"epoch")?12:8;
    const uint32_t pal[7]={0,1,2,3,4,5,6};
    bool race=!strcmp(check,"epoch");
    uint8_t *pool=NULL;
    size_t fresh_hits=0,fresh_misses=0;
    for(int i=0;i<(race?100:3);i++) {
        carto_host_worker=false;
        if(!ls_carto_map_prepare(&lat,&lon,&z)) {
            carto_host_worker=true;map_service();carto_host_worker=false;
            assert(ls_carto_map_prepare(&lat,&lon,&z));
        }
        ls_carto_map_pixel_style(pal,70);
        int w=i%2?120:96;
        ls_carto_map_pixels(lat,lon,z,w,80,w/4,10,true,NULL,NULL,NULL,NULL,NULL);
        carto_host_worker=true;
        unsigned serial=pix.serial;
        if(race) map_before_publish=interrupt_render;
        map_service();
        if(race) {
            assert(!map_before_publish && pix.serial==serial && !map_mail.frame_ready);
        } else {
            assert(shown && pix.serial==serial+1 && pix.valid);
            fprintf(stderr,"grid %d pool=%p size=%zu hits=%zu misses=%zu bypass=%zu z=%u\n",
                    w,(void *)shown->decoded.data,shown->decoded.size,shown->decoded.hits,
                    shown->decoded.misses,shown->decoded.bypasses,z);
            if(i) assert(pool==shown->decoded.data && shown->decoded.hits);
            else { fresh_hits=shown->decoded.hits; fresh_misses=shown->decoded.misses; assert(fresh_misses); }
            pool=shown->decoded.data;
        }
    }
    if(race) assert(interrupt_count==100);
    else {
        /* An explicit reopen, even of the same file, ends the old lease. */
        assert(ls_carto_map_select("cells"));
        map_service();
        assert(!shown && !pix.valid);
        assert(ls_carto_map_prepare(&lat,&lon,&z));
        ls_carto_map_pixels(lat,lon,z,96,80,24,10,true,NULL,NULL,NULL,NULL,NULL);
        map_service();
        /* Nothing kept: it counts like the first picture, not on from the last. */
        assert(shown && shown->decoded.hits==fresh_hits && shown->decoded.misses==fresh_misses);
    }
    ls_carto_map_leave();map_service();
    assert(!shown && !pix.valid && !sd_map);
    printf("PASS worker %s\n",check);
}
