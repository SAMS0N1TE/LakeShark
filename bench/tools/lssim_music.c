/* Simulator fixtures only. Production screen and renderer are unchanged. */
#include "ls_music_backend.h"
#include "esp_timer.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static ls_music_state_t state;
static bool warm;
static int track;
int audio_volume_get(void);void audio_volume_set(int v);
#ifdef LSSIM_MUSIC_AUDIO      /* a test with no other speaker */
static int vol=43;
int audio_volume_get(void){return vol;}
void audio_volume_set(int v){vol=v;}
void audio_volume_preview(int v){vol=v;}
bool audio_is_muted(void){return false;}
#endif
static uint32_t position, archive_ms;
static unsigned sample_rate=44100,channels=2;
static int64_t since;
static const char*names[]={"forge-test.wav","Gojira - The art of dying.wav","Night Dive - Below the surface.wav","LakeShark - Midnight radio.wav"};
bool ls_music_open(void){state=LS_MUSIC_STOPPED;return true;}
void ls_music_close(void){state=LS_MUSIC_STOPPED;}
void ls_music_close_request(void) { ls_music_close(); }
bool ls_music_close_pending(void) { return false; }
static int from;
bool ls_music_scan(int source){from=source;return true;}
int ls_music_count(void){return !from&&getenv("LSSIM_MUSIC_EMPTY")?0:4;}
const char*ls_music_name(int i){return i>=0&&i<4?names[i]:"";}
const char*ls_music_error(void){return "";}
bool ls_music_play(int i){if(i<0||i>=4)return false;track=i;archive_ms=0;sample_rate=44100;channels=2;position=i==0?2000:72000;since=esp_timer_get_time();state=LS_MUSIC_PLAYING;return true;}
uint32_t ls_music_position_ms(void){return position+(state==LS_MUSIC_PLAYING?(uint32_t)((esp_timer_get_time()-since)/1000):0);}
uint32_t ls_music_duration_ms(void){return archive_ms?archive_ms:track==0?8000:594000;}
bool ls_music_toggle(void){if(state==LS_MUSIC_PLAYING){position=ls_music_position_ms();state=LS_MUSIC_PAUSED;}else{since=esp_timer_get_time();state=LS_MUSIC_PLAYING;}return true;}
void ls_music_stop(void){state=LS_MUSIC_STOPPED;position=0;}
ls_music_state_t ls_music_state(void){return state;}
int ls_music_volume(void){return audio_volume_get();}
void ls_music_volume_step(int d){d+=audio_volume_get();audio_volume_set(d<0?0:d>100?100:d);}
const char*ls_music_output(void){return "SIMULATED AUDIO";}
bool ls_music_warm(void){return warm;}
void ls_music_set_warm(bool b){warm=b;}
static int eq_db[LS_MUSIC_EQ_BANDS],pre_db;
const char *ls_music_eq_name(int b){(void)b;return "";}
int ls_music_eq_get(int b){return b>=0&&b<LS_MUSIC_EQ_BANDS?eq_db[b]:0;}
void ls_music_eq_set(int b,int d){if(b>=0&&b<LS_MUSIC_EQ_BANDS)eq_db[b]=d;}
int ls_music_preamp_get(void){return pre_db;}
void ls_music_preamp_set(int d){pre_db=d;}
int ls_music_eq_preset(void){return 4;}
void ls_music_eq_preset_set(int p){(void)p;for(int i=0;i<LS_MUSIC_EQ_BANDS;i++)eq_db[i]=0;}
unsigned ls_music_peak(int ch){double t=esp_timer_get_time()/1000000.0;return ls_music_live()?(unsigned)((.12+.8*fabs(sin(t*7+ch*.9))*fabs(sin(t*1.3)))*32768):0;}
/* A falling tilt with each band breathing at its own rate. */
int ls_music_spectrum(float lo,float hi,int n,float*db){(void)lo;(void)hi;double t=esp_timer_get_time()/1000000.0;for(int i=0;i<n;i++)db[i]=ls_music_live()?(float)(-10-2.2*i+9*sin(t*(1.7+.37*i)+i)):-INFINITY;return ls_music_live()?n:0;}
bool ls_music_format(ls_music_format_t*f){f->epoch=0;f->rate_hz=sample_rate;f->bits=16;f->channels=channels;f->mono_out=true;return true;}
float ls_music_volume_db(void){return (audio_volume_get()-100)*0.5f;}
static ls_music_mic_t mic;
bool ls_music_mic_start(bool record){state=LS_MUSIC_STOPPED;mic=record?LS_MIC_RECORDING:LS_MIC_LIVE;since=esp_timer_get_time();return true;}
void ls_music_mic_stop(void){mic=LS_MIC_OFF;}
ls_music_mic_t ls_music_mic_state(void){return mic;}
const char*ls_music_mic_file(void){return "/sdcard/music/REC-001.wav";}
uint32_t ls_music_mic_ms(void){return mic==LS_MIC_RECORDING?(uint32_t)((esp_timer_get_time()-since)/1000):0;}
bool ls_music_mic_step(void){return true;}
bool ls_music_live(void){return state==LS_MUSIC_PLAYING||mic!=LS_MIC_OFF;}
/* A scene to read in the waterfall: a little tune with harmonics and a kick
   drum, a sweep, CQ in Morse at 2 kHz and a word written in the 12-19 kHz
   band, the way messages are hidden in audio. The cursor counts lines here. */
static const uint8_t WORD[][5]={{0x7F,0x40,0x40,0x40,0x40},{0x7E,0x09,0x09,0x09,0x7E},{0x7F,0x08,0x14,0x22,0x41},
 {0x7F,0x49,0x49,0x49,0x41},{0x26,0x49,0x49,0x49,0x32},{0x7F,0x08,0x08,0x08,0x7F},{0x7E,0x09,0x09,0x09,0x7E},
 {0x7F,0x09,0x19,0x29,0x46},{0x7F,0x08,0x14,0x22,0x41}}; /* LAKESHARK, 5x7 columns */
static const char MORSE[]="-.-. --.-  .-.. ...   ";
static double noise(uint32_t a,uint32_t b){uint32_t h=a*2654435761u^b*2246822519u;h^=h>>15;h*=2654435761u;h^=h>>13;return (h&0xFFFF)/65535.0;}
static void tone(float*p,double hz,double power){double at=hz*LS_MUSIC_FFT_SIZE/sample_rate;int k=(int)(at+0.5);
 static const double lobe[3]={.16,.66,.16};for(int d=-1;d<=1;d++)if(k+d>0&&k+d<LS_MUSIC_FFT_SIZE/2)p[k+d]+=(float)(power*lobe[d+1]);}
static bool morse_on(double t){double dot=.06;int i=(int)(t/dot);int n=0,len=(int)strlen(MORSE);
 for(int c=0;;c=(c+1)%len){int units=MORSE[c]=='-'?4:MORSE[c]=='.'?2:2;if(i<n+units){return MORSE[c]!=' '&&i<n+units-1;}n+=units;if(n>100000)return false;}}
bool ls_music_spectrogram_line(ls_music_cursor_t*c,unsigned hop,float*p){
 if(!ls_music_live()||hop<LS_MUSIC_HOP_MIN)return false;
 uint32_t due=(uint32_t)((uint64_t)esp_timer_get_time()*sample_rate/hop/1000000);
 if(!c->started||c->rate!=hop){c->started=true;c->rate=hop;c->next=due>900?due-900:0;}
 if(c->next>=due)return false;
 uint32_t line=c->next++;double t=line*(double)hop/sample_rate;
 for(int k=0;k<LS_MUSIC_FFT_SIZE/2;k++)p[k]=(float)(2e-11*(0.3+noise(line,k))*(1+30.0/(1+k)));
 static const double notes[]={220,262,330,392,330,262};double beat=fmod(t,.5);int n=(int)(t/.5)%6;
 for(int h=1;h<=10;h++)tone(p,notes[n]*h,3e-3/(h*h)*exp(-beat*2));
 if(beat<.12)for(int k=1;k<12;k++)p[k]+=(float)(2e-2*exp(-beat*30)*noise(line,k+7000));
 tone(p,6000+2000*fmod(t,2),1e-5);
 if(morse_on(t))tone(p,2000,4e-4);
 double phase=fmod(t,7.0);int column=(int)(phase/.07);
 if(column<9*6){int g=column/6,cx=column%6;uint8_t bits=cx<5?WORD[g][cx]:0;
  for(int r=0;r<7;r++)if(bits&(1<<r)){double lo=19000-(r+1)*1000,hi=lo+900;
   for(int k=(int)(lo*LS_MUSIC_FFT_SIZE/sample_rate);k<(int)(hi*LS_MUSIC_FFT_SIZE/sample_rate)&&k<LS_MUSIC_FFT_SIZE/2;k++)p[k]+=(float)(3e-5*(0.6+0.4*noise(line,k)));}}
 return true;}

static unsigned le32(const unsigned char *b){return b[0]|b[1]<<8|b[2]<<16|(unsigned)b[3]<<24;}
bool ls_music_play_path(const char *path){
 unsigned char h[44];FILE *f=fopen(path,"rb");archive_ms=0;sample_rate=44100;channels=2;
 if(f){if(fread(h,1,44,f)==44){sample_rate=le32(h+24);channels=h[22];if(sample_rate&&channels)archive_ms=(uint64_t)le32(h+40)*1000/(sample_rate*channels*2);}fclose(f);}
 track=0;position=0;since=esp_timer_get_time();state=LS_MUSIC_PLAYING;return true;}
bool ls_music_is_open(void){return state!=LS_MUSIC_STOPPED;}
bool ls_music_seek_ms(uint32_t ms){position=ms>ls_music_duration_ms()?ls_music_duration_ms():ms;since=esp_timer_get_time();return true;}

static bool music_muted;
bool ls_music_muted(void){return music_muted;}
void ls_music_mute_toggle(void){music_muted=!music_muted;}
bool ls_music_mic_repair(void){return true;}
