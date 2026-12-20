int tv_lab_lineup(tv_lab_channel_t *out,int max)
{
    if(!out||max<=0)return 0;
    tv_gate();
    int n=0;
    for(int i=0;i<svc_slots&&n<max;i++)if(services[i].number)out[n++]=services[i];
    tv_ungate();return n;
}
esp_err_t tv_lab_channel(uint8_t number)
{
    tv_gate();int pos=0;
    if(number){
        while(pos<svc_slots&&services[pos].number!=number)pos++;
        if(pos==svc_slots){
            if(!svc_slots)want_channel=number;
            tv_ungate();return ESP_ERR_NOT_FOUND;
        }
    }
    if(!number){
        int lowest=256;
        for(int i=0;i<svc_slots;i++)if(services[i].kind==TV_KIND_VIDEO&&
           services[i].number&&services[i].number<lowest){pos=i;lowest=services[i].number;}
        if(lowest==256){tv_ungate();return ESP_ERR_NOT_FOUND;}
    }
    if(pos!=selected&&ts.writer){tv_ungate();return ESP_ERR_INVALID_STATE;}
    if(ts.reader)rec_close();
    want_channel=0;
    if(selected!=pos){selected=pos;tv_reset_choice();}
    tv_ungate();return ESP_OK;
}
uint8_t tv_lab_channel_now(void){return services[selected].number;}
bool tv_lab_text(uint16_t page,tv_lab_text_t *out)
{
    if(page<100||page>199||!out)return false;
    tv_gate();
    int i=page-100;bool ready=txt[i]&&txt_rows[i]==2047;
    if(ready)*out=*txt[i];
    tv_ungate();return ready;
}
int tv_lab_text_index(uint16_t *pages,int max)
{
    if(!pages||max<=0)return 0;
    tv_gate();int n=0;
    for(int i=0;i<100&&n<max;i++)if(txt_rows[i]==2047)pages[n++]=i+100;
    tv_ungate();return n;
}
void tv_lab_levels(uint8_t *out,int n)
{
    if(!out||n<=0)return;
    tv_gate();
    for(int j=0;j<n;j++)out[j]=n-j>128?0:meter[(meter_at-n+j)&127];
    tv_ungate();
}

void tv_lab_config_get(tv_lab_config_t *out)
{
    if(out){tv_gate();*out=tv_knobs;out->jitter_ms=pace_ms;tv_ungate();}
}
esp_err_t tv_lab_config_set(const tv_lab_config_t *in)
{
    if(!in||in->volume>100||in->conceal>2||in->lock_timeout_ms<400||
       in->lock_timeout_ms>5000||in->jitter_ms>500)return ESP_ERR_INVALID_ARG;
    tv_gate();
    if(in->jitter_ms!=pace_ms||in->half_res!=tv_knobs.half_res)pace_clear();
    tv_knobs=*in;pace_ms=in->jitter_ms;
    tv_ungate();
    return ESP_OK;
}
