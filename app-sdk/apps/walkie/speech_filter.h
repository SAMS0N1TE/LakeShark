/* SPDX-License-Identifier: GPL-3.0-only
 * English TTS guard, independent of the live mic. Keep visible text and
 * spoken text identical. Compare whole words and common spaced spellings. */
static char speech_letter(char c) {
    if(c>='A' && c<='Z') return c-'A'+'a';
    switch(c) {
    case '@':case '4':return 'a';
    case '0':return 'o';
    case '1':case '!':return 'i';
    case '$':case '5':return 's';
    case '3':return 'e';
    case '7':return 't';
    default:return c>='a' && c<='z'?c:0;
    }
}
static bool word_char(char c) {
    return (c>='0' && c<='9') || (c>='A' && c<='Z') || (c>='a' && c<='z');
}
static int match_word(const char *text,const char *word) {
    int j=0;
    for(int i=0;word[i];i++) {
        if(i) while(text[j] && !speech_letter(text[j]) && !word_char(text[j])) j++;
        if(speech_letter(text[j])!=word[i]) return 0;
        ++j;
        if(word[i+1]!=word[i]) while(text[j] && speech_letter(text[j])==word[i]) j++;
    }
    return word_char(text[j])?0:j;
}
static int match_any(const char *p,const char *const *list) {
    for(;*list;list++) {
        int n=match_word(p,*list);
        if(n) return n;
    }
    return 0;
}
static char custom_words[81],pending_words[81];
static bool custom_valid(char *text) {
    int len=0;
    for(int i=0;;i++) {
        char c=text[i];
        if(c==0 || c==' ' || c==',') {
            if(len && len<3) return false;
            if(!c) return true;
            text[i]=' ';len=0;
        } else {
            if(c>='A' && c<='Z') text[i]=c-'A'+'a';
            if(text[i]<'a' || text[i]>'z' || ++len>20) return false;
        }
    }
}
static int custom_match(const char *text) {
    char word[21];
    const char *p=custom_words;
    while(*p) {
        if(*p==' ') {p++;continue;}
        int i=0;
        while(*p && *p!=' ' && i<20) word[i++]=*p++;
        word[i]=0;
        int n=match_word(text,word);
        if(n) return n;
    }
    return 0;
}
static bool speech_clean(char out[81],const char *s) {
    static const char *const blocked[]={
        "fuck","fucks","fucker","fuckers","fucking","motherfucker","motherfucking",
        "bullshit","shit","shitty","shithead","asshole","assholes","bitch","bitches",
        "dickhead","cunt","bastard","piss","pissed","prick","douchebag","cock","whore",
        "nigger","nigga","faggot",NULL
    };
    int used=0;
    for(int i=0;s[i];) {
        int n=i && word_char(s[i-1])?0:match_any(s+i,blocked);
        if(!n && (!i || !word_char(s[i-1]))) n=custom_match(s+i);
        if(n) {
            if(used+4>80) return false;
            memcpy(out+used,"beep",4);used+=4;i+=n;
        } else {
            if(used>=80) return false;
            out[used++]=s[i++];
        }
    }
    out[used]=0;
    return used!=0;
}
static bool report_allowed(const char *s) {
    static const char *const danger[]={
        "mayday","panpan","sos","emergency","distress","evacuate","evacuation",
        "bomb","activeshooter","officerdown","shotsfired","sendhelp","helpme",
        "manoverboard","ceasefire","allclear","firealarm","emergencytraffic",NULL
    };
    bool any=false;
    for(int i=0;s[i];i++) {
        if((unsigned char)s[i]<32 || (unsigned char)s[i]>126) return false;
        if(word_char(s[i])) any=true;
        if((!i || !word_char(s[i-1])) && match_any(s+i,danger)) return false;
    }
    return any;
}
