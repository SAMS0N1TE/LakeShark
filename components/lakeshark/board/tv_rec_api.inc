static void rec_cache(FILE *f)
{
    if(!ts.cache)ts.cache=heap_caps_malloc(16384,MALLOC_CAP_SPIRAM);
    if(ts.cache)setvbuf(f,ts.cache,_IOFBF,16384);
}
esp_err_t tv_lab_record(bool on)
{
    tv_gate();
    esp_err_t err=ESP_OK;
    if(!on){
        if(ts.writer){rec_close();if(ts.errors)err=ESP_FAIL;}
    }else if(!tv_screen||ts.writer||ts.reader||tv_stride!=168||!services[selected].number){
        err=ESP_ERR_INVALID_STATE;
    }else{
        if(!ts.pending)ts.pending=ls_mem_plain(heap_caps_malloc(REC_DEPTH*sizeof(rec_row),MALLOC_CAP_SPIRAM));
        if(!ts.pending){tv_ungate();return ESP_ERR_NO_MEM;}
        ts.slot=selected;ts.rows=ts.crc=ts.errors=0;
        ts.closing=ts.active=false;ts.failed=ts.max_us=ts.high=ts.put=ts.get=0;
        rec_header h={{'L','S','R','1'},selected,services[selected].number,
                      services[selected].kind,0,tv_rec_freq(),sizeof(rec_row)};
        ts.writer=tv_new_file("rec","lstv",ts.path,sizeof(ts.path));
        if(!ts.writer)err=ESP_FAIL;
        else{
            rec_cache(ts.writer);
            if(fwrite(&h,1,sizeof(h),ts.writer)!=sizeof(h)){rec_close();err=ESP_FAIL;}
            else{
                ts.active=true;
                if(xTaskCreatePinnedToCore(rec_writer,"tvstore",5120,NULL,2,NULL,0)!=pdPASS){
                    ts.active=false;rec_close();err=ESP_ERR_NO_MEM;
                }
            }
        }
    }
    tv_ungate();return err;
}
esp_err_t tv_lab_play(const char *path)
{
    tv_gate();esp_err_t err=ESP_OK;
    if(ts.writer||!tv_screen||tv_stride!=168)err=ESP_ERR_INVALID_STATE;
    else if(!path||!*path){
        if(ts.reader){rec_close();tv_reset_choice();}
    }else if(strncmp(path,"/sdcard/tv/rec-",15)||strstr(path,"..")||strchr(path+15,'/')||
             strlen(path)<20||strcmp(path+strlen(path)-5,".lstv"))err=ESP_ERR_INVALID_ARG;
    else{
        rec_close();
        ts.reader=fopen(path,"rb");
        if(!ts.reader)err=ESP_ERR_NOT_FOUND;
        else{
            rec_cache(ts.reader);
            rec_header h;
            if(fread(&h,1,sizeof(h),ts.reader)!=sizeof(h)||memcmp(h.magic,"LSR1",4)||
               h.slot>=16||h.kind>TV_KIND_TEXT||h.size!=sizeof(rec_row)){
                rec_close();err=ESP_ERR_INVALID_RESPONSE;
            }else{
                selected=ts.slot=h.slot;tv_reset_choice();
                if(svc_slots<=selected)svc_slots=selected+1;
                services[selected].number=h.channel;services[selected].kind=h.kind;
                ts.t0=esp_timer_get_time();ts.seq=tv_num;
                ts.played=ts.played_crc=ts.errors=0;
            }
        }
    }
    tv_ungate();return err;
}
static void rec_report(int err)
{
    printf("TVLAB store %u %u %u %u\n",ts.put,ts.get,ts.high,ts.max_us);
    printf("TVLAB file %d %d %d %u %u %u %08x %08x %s\n",err,!!ts.writer,!!ts.reader,
        ts.rows,ts.played,ts.errors,(unsigned)ts.crc,(unsigned)ts.played_crc,ts.path);
}
