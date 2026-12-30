/* Swipeable keypad page. Sliders follow the original contact column so
 * crossing the next fader cannot change it. RF reads the applied SDK gain. */
static face_t mix_box(void) { return deck; }
static const lap_radio_info_t *gain_radio(void) {
    if(main_usb()) {
        const int u=find_usb();
        return u>=0 && hw[u].gain_max>hw[u].gain_min?&hw[u]:NULL;
    }
    int i=radio.radio;
    if(!radio.h || i<0 || i>=radio.n)return NULL;
    const lap_radio_info_t *r=&radio.radios[i];
    return (r->features&LAP_RXF_GAIN) && r->gain_max>r->gain_min?r:NULL;
}
static void rf_level(int value) {
    if(main_usb()) {watch_gain=value;return;}
    if(!gain_radio() || lap_rx_gain(radio.h,value)<0){note("RF gain unavailable");return;}
    radio.gain=value;
}
static void mix_set(int x,int y,bool tap) {
    face_t b=mix_box();
    if(ptt.mic || b.w<24 || b.h<8 || x<b.x || x>=b.x+b.w)return;
    int c=(x-b.x)*4/b.w;
    if(c==3) {
        if(!tap || y<b.y || y>=b.y+b.h)return;
        switch((y-b.y)*3/b.h) {
        case 0:mute();break;
        case 1:rf_level(LAP_GAIN_AUTO);break;
        case 2:audio_level=mic_level=100;break;
        }
        return;
    }
    int span=b.h-6,dy=b.y+b.h-3-y;
    dy=dy<0?0:dy>span?span:dy;
    if(c==0)audio_level=(100*dy+span/2)/span;
    if(c==1)mic_level=50+(250*dy+span/2)/span;
    if(c==2 && tap) {
        const lap_radio_info_t *r=gain_radio();
        if(r)rf_level(r->gain_min+((r->gain_max-r->gain_min)*dy+span/2)/span);
        else note("The gain is automatic");
    }
}
static void mix_drag(void) {
    static int held=-1,last_y;
    lap_touch_t t={0};int cw,ch;
    lap_cell_px(&cw,&ch);
    if(page!=MIX || ptt.mic || lap_ui_overlay() || cw<=0 || ch<=0) {held=-1;return;}
    if(!lap_touch(&t) || !t.down) {
        if(held>=0)mix_set(held,last_y,true);
        held=-1;return;
    }
    int x=t.x0/cw,y=t.y0/ch;
    face_t f=mix_box();
    if(!inside(f,x,y) || (x-f.x)*4>=f.w*3 || t.y<0)return;
    int dx=t.x-t.x0,dy=t.y-t.y0;
    if(held<0 && ((dy<0?-dy:dy)<ch || (dx<0?-dx:dx)>(dy<0?-dy:dy)))return;
    held=x;last_y=t.y/ch;
    mix_set(x,last_y,false);
}
static void mix_panel(void) {
    face_t b=mix_box();
    if(b.w<24 || b.h<8)return;
    const lap_radio_info_t *r=gain_radio();
    int gain=main_usb()?watch_gain:radio.st.gain_tenths_db;
    bool manual=r && gain!=LAP_GAIN_AUTO;
    static const char *const names[]={"VOL","MIC","RF"};
    for(int k=0;k<3;k++) {
        int x=b.x+(b.w*k+3)/4,w=b.x+(b.w*(k+1)+3)/4-x;
        uint8_t ink=ATTR(k==0?LAP_GREEN:k==1?LAP_YELLOW:LAP_CYAN);
        int val=k==0?(int)audio_level:k==1?((int)mic_level-50)*100/250:
            manual?(gain-r->gain_min)*100/(r->gain_max-r->gain_min):0;
        int span=b.h-6,fill=(val*span+50)/100;
        char v[16];
        if(k<2)snprintf(v,sizeof v,"%u%%",k?mic_level:audio_level);
        else if(manual)snprintf(v,sizeof v,"%ddB",gain/10);
        else strcpy(v,r?"AUTO":"FIX");
        key_face((face_t){x,b.y,w,4},names[k],NULL,k==0?LAP_GREEN:k==1?LAP_YELLOW:LAP_CYAN,false);
        center((face_t){x,b.y+b.h-2,w,2},v,ink);
        for(int j=0;j<span;j++) {
            int y=b.y+b.h-3-j;
            bool active=j<fill;
            int inset=w>=10?3:2;
            lap_put_cell(x+1,y,j%3?'|':'+',LAP_UI_DIM);
            lap_put_cell(x+w-2,y,j%3?'|':'+',LAP_UI_DIM);
            /* Each sextant shares its full-width pixels with its neighbour.
             * The longer thumb marks the exact setting, including zero. */
            if(j==(fill?fill-1:0) && (k!=2 || manual))
                lap_hline(x+2,y,w-4,LAP_BLOCK,ink);
            else if(k!=2 || manual)
                lap_hline(x+inset,y,w-2*inset,LAP_SEXT(0x0c),active?ink:LAP_UI_DIM);
            else lap_put_cell(x+w/2,y,LAP_SEXT(0x0c),LAP_UI_DIM);
        }
    }
    int edge=(b.w*3+3)/4;
    for(int j=0;j<3;j++) {
        int y=j*b.h/3,h=(j+1)*b.h/3-y;
        key_face((face_t){b.x+edge,b.y+y,b.w-edge,h},
            !j?audible?"MUTE":"HEAR":j==1?"AGC":"RESET",NULL,
            !j?(audible?LAP_RED:LAP_GREEN):LAP_YELLOW,!j?!audible:j==1 && r && !manual);
    }
}
