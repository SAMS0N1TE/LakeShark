/* T-Display module jobs. Included in ls_ota.c to share its flash worker,
 * OTA exclusion and verified trial boot path. No SD file is run on scan. */
#include "ls_sdcard.h"
#include "esp_chip_info.h"
#include "esp_app_format.h"
#include <dirent.h>
#include <unistd.h>
#include <strings.h>
#include <errno.h>

#define MOD_ROOT "/sdcard/modules"
#define MOD_CAP 0x5c0000u
#define MOD_LIMIT 64
#define MOD_FILE 96
typedef enum { M_SCAN, M_SAVE, M_PREVIEW, M_LOAD, M_LOCK, M_RELEASE, M_PARK, M_HOME } mod_op_t;
typedef struct {
    char project[32], version[33], id[13];
    uint32_t len;
    uint8_t hash[32];
} mod_image_t;
typedef struct {
    const esp_partition_t *slot;
    esp_app_desc_t resident;
    mod_image_t preview;
    char file[MOD_FILE], names[MOD_LIMIT][MOD_FILE];
    int count;
    bool full, present, pinned, ready, card, reviewed;
    bool spare;     /* the slot holds LakeShark's own older copy: free to load over */
    bool away;      /* LakeShark runs in slot 2 and can move back to slot 1 */
    mod_op_t op;
    const char *note, *held;
} mod_store_t;
static EXT_RAM_BSS_ATTR mod_store_t library;
/* Published only between jobs. While busy the UI reads just progress. */
static bool mod_busy;
static unsigned mod_progress;
static bool mod_working(void) { return __atomic_load_n(&mod_busy,__ATOMIC_ACQUIRE); }
static void mod_step(unsigned p) { __atomic_store_n(&mod_progress,p,__ATOMIC_RELAXED); }
/* A save's own meter, in bytes really moved: the step under way fills it
 * from `mod_from` to `mod_to` percent. Both 0 while no save runs. It takes
 * the first quarter of mod_progress, where a load backs up the old module. */
static unsigned mod_from, mod_to;
static void mod_meter(size_t done,size_t of)
{
    if (!mod_to || !of) return;
    const unsigned pct=mod_from+(unsigned)((uint64_t)(mod_to-mod_from)*done/of);
    s_saved=pct;
    mod_step(1+pct*23/100);
}

/* A guest is locked by default. A release applies only to this exact build.
 * NVS read failure therefore never unlocks a new image. */
static esp_err_t mod_pref(void *arg)
{
    mod_op_t op = *(mod_op_t *)arg;
    nvs_handle_t h;
    bool write = op != M_SCAN;
    esp_err_t e = nvs_open("ls_modules", write ? NVS_READWRITE : NVS_READONLY, &h);
    if (e != ESP_OK) return e;
    uint8_t token[32] = {0};
    size_t n = sizeof(token);
    if (!write) {
        e = nvs_get_blob(h,"released",token,&n);
        if (e == ESP_OK && n == sizeof(token) &&
            !memcmp(token, library.resident.app_elf_sha256, n)) library.pinned=false;
    } else {
        if (op == M_RELEASE) e=nvs_set_blob(h,"released",library.resident.app_elf_sha256,32);
        else {
            e=nvs_erase_key(h,"released");
            if (e == ESP_ERR_NVS_NOT_FOUND) e=ESP_OK;
        }
        if (e == ESP_OK) e=nvs_commit(h);
    }
    nvs_close(h);
    return e;
}

static esp_err_t mod_probe(void *unused)
{
    (void)unused;
    const esp_partition_t *run=esp_ota_get_running_partition();
    const esp_partition_t *boot=esp_ota_get_boot_partition();
    const esp_partition_t *p=esp_ota_get_next_update_partition(NULL);
    library.ready=false;
    library.present=false;
    library.pinned=true;
    library.spare=library.away=false;
    library.held="Needs a confirmed Home slot.";
    if (run && run->subtype==ESP_PARTITION_SUBTYPE_APP_OTA_1) {
        library.held="LakeShark runs in slot 2.";
        library.away=boot && boot->address==run->address && slots_expanded() && home_settled(run);
        if (!library.away) library.held="Update on trial. Rescan soon.";
    }
    if (!run || !boot || !p || run->address!=0x10000 || boot->address!=run->address ||
        run->subtype!=ESP_PARTITION_SUBTYPE_APP_OTA_0 || p->subtype!=ESP_PARTITION_SUBTYPE_APP_OTA_1 ||
        p->address!=0x5d0000 || p->size!=MOD_CAP || run->size!=MOD_CAP)
        return ESP_ERR_INVALID_STATE;
    if (!home_settled(run)) {
        library.held="Update on trial. Rescan soon.";
        return ESP_ERR_INVALID_STATE;
    }
    library.slot=p;
    /* Bytes an older layout left in slot 2 (a web install does not erase the
       chip) and an install cut before its first byte read as an empty slot;
       a read error holds the slot. */
    bool app;
    if (slot_app(p,&library.resident,&app)!=ESP_OK) {
        library.held="Slot 2 could not be read.";
        return ESP_FAIL;
    }
    if (app) {
        if (native_guest(&library.resident)) {
            library.present=true;
            mod_op_t read=M_SCAN;
            mod_pref(&read);
        } else {
            /* A Wi-Fi update leaves the build it replaced here. This build
               is past its trial, so that copy is only a spare. */
            library.spare=!strncmp(library.resident.project_name,
                                   esp_app_get_description()->project_name,
                                   sizeof(library.resident.project_name));
            if (!library.spare) {
                library.held="Slot 2 holds other firmware.";
                return ESP_ERR_NOT_SUPPORTED;
            }
        }
    }
    library.ready=true;
    return ESP_OK;
}

static bool mod_filename(const char *s)
{
    size_t n=strlen(s);
    if (n<5 || n>=MOD_FILE || s[0]=='.' || strcasecmp(s+n-4,".bin")) return false;
    for (;*s;++s) if ((unsigned char)*s<32 || (unsigned char)*s>126 ||
                       *s=='/' || *s=='\\' || *s==':') return false;
    return true;
}
static int mod_cmp(const void *a,const void *b) { return strcasecmp(a,b); }
static void mod_scan(void)
{
    library.count=0;
    library.full=false;
    library.card=ls_sdcard_mounted();
    if (!library.card) return;
    DIR *d=opendir(MOD_ROOT);
    if (!d) return;
    struct dirent *ent;
    while ((ent=readdir(d))) {
        if (!mod_filename(ent->d_name)) continue;
        if (library.count==MOD_LIMIT) { library.full=true; break; }
        strcpy(library.names[library.count++],ent->d_name);
    }
    closedir(d);
    qsort(library.names,library.count,MOD_FILE,mod_cmp);
}

/* Both archived and incoming images pass the same bounds and digest checks.
 * The file has to end at the appended ESP digest. It is not a signature. */
static bool mod_image(const uint8_t *b, size_t cap, bool exact, mod_image_t *out)
{
    if (cap<288 || cap>MOD_CAP || b[0]!=0xe9 || b[1]<1 || b[1]>16 ||
        b[12]!=18 || b[13]!=0 || b[23]!=1) return false;
    const esp_app_desc_t *app=(const esp_app_desc_t *)(b+32);
    if (app->magic_word!=ESP_APP_DESC_MAGIC_WORD || !native_guest(app)) return false;
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    unsigned lo=b[15]|b[16]<<8, hi=b[17]|b[18]<<8;
    if (chip.revision<lo || (hi && chip.revision>hi)) return false;
    size_t pos=24;
    uint8_t sum=0xef, digest[32];
    for (unsigned i=0; i<b[1]; ++i) {
        uint32_t len;
        if (cap-pos<8) return false;
        memcpy(&len,b+pos+4,4);
        pos+=8;
        if (len>cap-pos) return false;
        for (size_t j=0; j<len; ++j) sum^=b[pos+j];
        pos+=len;
    }
    pos=(pos+16)&~(size_t)15;
    if (pos+32>cap || (exact && pos+32!=cap) || b[pos-1]!=sum ||
        mbedtls_sha256(b,pos,digest,0) || memcmp(b+pos,digest,32)) return false;
    out->len=pos+32;
    if (mbedtls_sha256(b,out->len,out->hash,0)) return false;
    for (int i=0; i<6; ++i) snprintf(out->id+2*i,3,"%02x",out->hash[i]);
    memcpy(out->project,app->project_name,32);
    for (int i=0;i<32;i++) {
        unsigned char c=app->version[i];
        out->version[i]=c && (c<32 || c>126) ? '?' : (char)c;
    }
    out->version[32]=0;
    return true;
}

static bool mod_read(const char *path,uint8_t *buf,mod_image_t *out)
{
    struct stat st;
    if (stat(path,&st) || !S_ISREG(st.st_mode) || st.st_size<288 || st.st_size>MOD_CAP) return false;
    FILE *f=fopen(path,"rb");
    if (!f) return false;
    size_t size=(size_t)st.st_size, got=0;
    while (got<size) {
        const size_t want=size-got>65536 ? 65536 : size-got, n=fread(buf+got,1,want,f);
        got+=n;
        mod_meter(got,size);
        if (n!=want) break;
    }
    bool ok=got==size && fgetc(f)==EOF && !ferror(f);
    return fclose(f)==0 && ok && mod_image(buf,size,true,out);
}

typedef struct { uint8_t *buffer; uint32_t off, size; } mod_chunk_t;
static esp_err_t mod_read_flash(void *ctx)
{
    mod_chunk_t *p=ctx;
    return esp_partition_read(library.slot,p->off,p->buffer+p->off,p->size);
}
static bool mod_copy_out(uint8_t *buf,size_t n)
{
    for (size_t i=0;i<n;i+=65536) {
        mod_chunk_t part={buf,i,n-i>65536 ? 65536 : n-i};
        if (ls_nvs_run(mod_read_flash,&part,0)!=ESP_OK) return false;
        mod_meter(i+part.size,n);
        if (i%262144==0) vTaskDelay(1);
    }
    return true;
}
static bool mod_mkdir(const char *path)
{
    return mkdir(path,0777)==0 || errno==EEXIST;
}
static bool mod_matches(const char *path,uint8_t *buf,const mod_image_t *want)
{
    mod_image_t copy;
    return mod_read(path,buf,&copy) && !memcmp(copy.hash,want->hash,32);
}
/* How a save ended. SAVE_BAD: the app in the slot fails its own image check,
 * so no try will ever save it; s_broken holds which one it was. */
typedef enum { SAVE_FAILED, SAVE_OK, SAVE_FULL, SAVE_BAD, SAVE_NO_CARD } mod_save_t;
/* A save cut off by a reset or by the card coming out leaves its part. */
static void mod_sweep(void)
{
    DIR *d=opendir(MOD_ROOT);
    if (!d) return;
    char path[160];
    for (struct dirent *e;(e=readdir(d));) {
        const size_t n=strlen(e->d_name);
        if (n<17 || n>=MOD_FILE+20 || strcmp(e->d_name+n-4,".tmp") || memcmp(e->d_name+n-17,".bin.",5)) continue;
        snprintf(path,sizeof(path),MOD_ROOT "/%s",e->d_name);
        unlink(path);
    }
    closedir(d);
}
static mod_save_t mod_archive_run(uint8_t *buf)
{
    mod_image_t img;
    mod_from=0; mod_to=20;
    if (!mod_copy_out(buf,MOD_CAP)) return SAVE_FAILED;
    if (!mod_image(buf,MOD_CAP,false,&img)) {
        memcpy(s_broken,((const esp_app_desc_t *)(buf+32))->app_elf_sha256,sizeof(s_broken));
        s_broken_set=true;
        return SAVE_BAD;
    }
    if (!ls_sdcard_mounted()) return SAVE_NO_CARD;
    if (!mod_mkdir(MOD_ROOT)) return SAVE_FAILED;
    mod_sweep();
    char path[152], tmp[168];
    snprintf(path,sizeof(path),MOD_ROOT "/%s-%s.bin",img.project,img.id);
    struct stat st;
    mod_from=20; mod_to=100;
    const bool damaged=!stat(path,&st);
    if (damaged) {
        if (mod_matches(path,buf,&img)) return SAVE_OK;
        /* The name holds the image's own hash, so a copy that differs is a
           broken one. It stays until a good one is ready to replace it. */
        mod_from=0; mod_to=20;
        if (!mod_copy_out(buf,MOD_CAP) || !mod_image(buf,MOD_CAP,false,&img)) return SAVE_FAILED;
        mod_from=20;
    } else if (errno!=ENOENT) return SAVE_FAILED;
    mod_to=60;
    snprintf(tmp,sizeof(tmp),"%s.%08lx.tmp",path,(unsigned long)esp_random());
    if (!stat(tmp,&st) || errno!=ENOENT) return SAVE_FAILED;
    FILE *f=fopen(tmp,"wb");
    bool ok=f!=NULL;
    for (size_t i=0;ok && i<img.len;) {
        const size_t n=img.len-i>65536 ? 65536 : img.len-i;
        ok=fwrite(buf+i,1,n,f)==n;
        i+=n;
        mod_meter(i,img.len);
    }
    ok=ok && !fflush(f) && !fsync(fileno(f));
    if (f && fclose(f)) ok=false;
    if (!ok) {
        uint64_t left;
        unlink(tmp);
        return ls_sdcard_size(NULL,&left) && left<img.len ? SAVE_FULL : SAVE_FAILED;
    }
    mod_from=60; mod_to=80;
    if (!mod_matches(tmp,buf,&img) || (damaged && unlink(path)) || rename(tmp,path)) {
        unlink(tmp);
        return SAVE_FAILED;
    }
    mod_from=80; mod_to=100;
    return mod_matches(path,buf,&img) ? SAVE_OK : SAVE_FAILED;
}
static mod_save_t mod_archive(uint8_t *buf)
{
    const mod_save_t end=mod_archive_run(buf);
    mod_from=mod_to=0;
    return end;
}
static bool guest_broken(const esp_app_desc_t *d)
{
    return s_broken_set && !memcmp(d->app_elf_sha256,s_broken,sizeof(s_broken));
}

/* A sector holds core 0 for some 60 ms. One tick between them goes to the
 * tasks that waited; every eighth pause is long enough for the idle task too,
 * or the task watchdog reports it after 5 s. */
static void mod_give_way(uint32_t off)
{
    vTaskDelay(off%32768 ? 1 : pdMS_TO_TICKS(20));
}

/* Invalidate the old header first. Program the new header last so a reset
 * leaves an empty slot until every other sector is in place. Only launch
 * changes the boot selector, through IDF's full image verifier. */
static esp_err_t mod_invalidate(void *unused)
{
    (void)unused;
    return esp_partition_erase_range(library.slot,0,4096);
}
static esp_err_t mod_sector(void *arg)
{
    mod_chunk_t *part=arg;
    const esp_partition_t *p=library.slot;
    if (part->off && esp_partition_erase_range(p,part->off,4096)!=ESP_OK) return ESP_FAIL;
    /* The image's first byte goes in last of all: until then the slot
       reads as empty, so a cut write never looks like a guest. */
    const size_t first=part->off ? 0 : 1;
    uint8_t block[512];
    for (size_t i=first;i<part->size;i+=sizeof(block)) {
        size_t n=part->size-i;
        if (n>sizeof(block)) n=sizeof(block);
        memcpy(block,part->buffer+part->off+i,n);
        if (esp_partition_write(p,part->off+i,block,n)!=ESP_OK) return ESP_FAIL;
    }
    if (first) {
        block[0]=part->buffer[0];
        if (esp_partition_write(p,0,block,1)!=ESP_OK) return ESP_FAIL;
    }
    return ESP_OK;
}
static bool mod_install(uint8_t *buf,const mod_image_t *img)
{
    if (ls_nvs_run(mod_invalidate,NULL,0)!=ESP_OK) return false;
    for (uint32_t off=4096;;off+=4096) {
        if (off>=img->len) off=0;
        mod_chunk_t part={buf,off,img->len-off>4096 ? 4096 : img->len-off};
        if (ls_nvs_run(mod_sector,&part,0)!=ESP_OK) {
            if (!off) ls_nvs_run(mod_invalidate,NULL,0);
            return false;
        }
        if (!off) break;
        mod_step(35+off*60/img->len);
        mod_give_way(off);
    }
    uint8_t hash[32];
    if (!mod_copy_out(buf,img->len) || mbedtls_sha256(buf,img->len,hash,0) ||
        memcmp(img->hash,hash,32)) {
        ls_nvs_run(mod_invalidate,NULL,0);
        return false;
    }
    return true;
}

/* ---- the updater's side: a native app is in the way of an install ---- */

static esp_err_t guest_look(void *found)
{
    const esp_partition_t *p=esp_ota_get_next_update_partition(NULL);
    esp_app_desc_t d;
    *(bool *)found=p && slots_expanded() && slot_guest(p,&d);
    if (!*(bool *)found) return ESP_OK;
    library.slot=p;
    guest_name(&d,s_guest);
    s_guest_bad=guest_broken(&d);
    return ESP_OK;
}
static bool guest_waits(void)
{
    bool found=false;
    return ls_nvs_run(guest_look,&found,0)==ESP_OK && found;
}

/* NULL once the app in the slot has a verified copy on the card; from then
 * on slot_begin lets this very app be written over. Otherwise why not, with
 * the slot as it was. An app that fails its own check cannot be saved and
 * cannot start: s_guest_bad comes on, the owner is asked again, and a second
 * yes (clear) gives it up without a copy. */
static const char *guest_save(bool clear)
{
    if (clear && s_guest_bad) {
        memcpy(s_parked,s_broken,sizeof(s_parked));
        return NULL;
    }
    uint8_t *buf=heap_caps_malloc(MOD_CAP,MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM);
    if (!buf) return "park: close other apps to free RAM";
    library.op=M_PARK;
    mod_step(1);
    __atomic_store_n(&mod_busy,true,__ATOMIC_RELEASE);
    const mod_save_t end=mod_archive(buf);
    /* The buffer holds the copy as it was read back from the card. */
    if (end==SAVE_OK) memcpy(s_parked,((const esp_app_desc_t *)(buf+32))->app_elf_sha256,sizeof(s_parked));
    free(buf);
    __atomic_store_n(&mod_busy,false,__ATOMIC_RELEASE);
    s_guest_bad=end==SAVE_BAD;
    return end==SAVE_OK ? NULL : end==SAVE_BAD ? "park: the app fails its check"
         : end==SAVE_NO_CARD ? "park: insert a writable SD card"
         : end==SAVE_FULL ? "park: SD card is full, slot 2 kept" : "park: SD copy failed, slot 2 kept";
}

/* ---- back to slot 1 ----
 * After a Wi-Fi update LakeShark can be running from slot 2, where modules
 * go. It writes itself to slot 1 the way an update does: into the slot it is
 * not running from, checked by IDF, started on trial. A build that does not
 * come up there leaves the board where it was. */
typedef struct { const esp_partition_t *from; uint32_t len; } mod_self_t;
static esp_err_t mod_self(void *arg)
{
    mod_self_t *self=arg;
    const esp_partition_t *p=esp_ota_get_running_partition();
    uint8_t head[24], seg[8];
    if (!p || p->subtype!=ESP_PARTITION_SUBTYPE_APP_OTA_1 || !slots_expanded() || !home_settled(p))
        return ESP_ERR_INVALID_STATE;
    esp_err_t e=esp_partition_read(p,0,head,sizeof(head));
    if (e!=ESP_OK) return e;
    if (head[0]!=0xe9 || !head[1] || head[1]>16) return ESP_FAIL;
    uint32_t pos=sizeof(head);
    for (int i=0;i<head[1];i++) {
        uint32_t len;
        if ((e=esp_partition_read(p,pos,seg,sizeof(seg)))!=ESP_OK) return e;
        memcpy(&len,seg+4,4);
        pos+=sizeof(seg);
        if (len>p->size-pos) return ESP_ERR_INVALID_SIZE;
        pos+=len;
        if (p->size-pos<64) return ESP_ERR_INVALID_SIZE;
    }
    self->from=p;
    self->len=((pos+16)&~15u)+(head[23]==1 ? 32 : 0);
    return ESP_OK;
}
typedef struct { const esp_partition_t *from; uint32_t off; uint8_t *buf; size_t len; } mod_piece_t;
static esp_err_t mod_piece(void *arg)
{
    mod_piece_t *q=arg;
    return esp_partition_read(q->from,q->off,q->buf,q->len);
}
static esp_err_t home_begin(void *arg)
{
    slot_job_t *j=arg;
    j->part=esp_ota_get_next_update_partition(NULL);
    if (!j->part || j->part->subtype!=ESP_PARTITION_SUBTYPE_APP_OTA_0) return ESP_ERR_NOT_FOUND;
    return esp_ota_begin(j->part,OTA_WITH_SEQUENTIAL_WRITES,&j->h);
}
static const char *mod_go_home(void)
{
    mod_self_t self={0};
    slot_job_t j={0};
    if (ls_nvs_run(mod_self,&self,0)!=ESP_OK) return "Slot 2 could not be read.";
    uint8_t *buf=malloc(CHUNK);
    if (!buf) return "Close other apps to free RAM";
    if (ls_nvs_run(home_begin,&j,0)!=ESP_OK) { free(buf); return "Slot 1 could not be opened."; }
    esp_err_t e=ESP_OK;
    for (uint32_t off=0;off<self.len && e==ESP_OK;off+=CHUNK) {
        mod_piece_t q={self.from,off,buf,self.len-off>CHUNK ? CHUNK : self.len-off};
        e=ls_nvs_run(mod_piece,&q,0);
        j.buf=buf;
        j.len=q.len;
        if (e==ESP_OK) e=ls_nvs_run(slot_write,&j,0);
        mod_step(1+(unsigned)((uint64_t)(off+q.len)*98/self.len));
        mod_give_way(off);
    }
    free(buf);
    if (e!=ESP_OK) { ls_nvs_run(slot_abort,&j,0); return "Slot 1 write failed. Still in slot 2."; }
    if (ls_nvs_run(slot_end,&j,0)!=ESP_OK || ls_nvs_run(slot_boot,&j,0)!=ESP_OK)
        return "Slot 1 check failed. Still in slot 2.";
    static EXT_RAM_BSS_ATTR ls_ota_manifest_t moved;
    snprintf(moved.build,sizeof(moved.build),"%s",running_build());
    snprintf(moved.notes,sizeof(moved.notes),"LakeShark is back in slot 1. MODULES can load an app again.");
    (void)ls_nvs_run(notes_save,&moved,3072);
    return NULL;
}
static void go_home(void)
{
    const char *bad=mod_go_home();
    if (!bad) restart_now();
    library.note=bad;
    __atomic_store_n(&mod_busy,false,__ATOMIC_RELEASE);
}

static const char *mod_execute(uint8_t *buf)
{
    mod_op_t op=library.op;
    if (ls_nvs_run(mod_probe,NULL,0)!=ESP_OK) return "Reserved for system recovery";
    if (op==M_SCAN) return NULL;
    if (op==M_LOCK || op==M_RELEASE) {
        if (!library.present || ls_nvs_run(mod_pref,&op,0)!=ESP_OK) return "Pin update failed";
        return op==M_LOCK ? "Pinned in slot 2" : "Unpinned. Swap or park it.";
    }
    if (!buf) return "Close other apps to free RAM";
    const bool broken=library.present && guest_broken(&library.resident);
    if (!ls_sdcard_mounted() && !(op==M_PARK && broken)) return "Insert a writable SD card";
    if (op==M_PARK || op==M_LOAD) {
        if (library.present && library.pinned) return "Unpin the resident first";
        if (op==M_PARK && !library.present) return "Slot already empty";
    }
    if (op==M_SAVE || ((op==M_PARK || op==M_LOAD) && library.present)) {
        const mod_save_t end=!library.present ? SAVE_FAILED : op==M_PARK && broken ? SAVE_OK : mod_archive(buf);
        if (end==SAVE_BAD) return "It fails its check. PARK clears it.";
        if (end==SAVE_FULL) return "SD card is full. Slot unchanged.";
        if (end!=SAVE_OK) return "Save failed. Slot unchanged.";
        if (op==M_SAVE) return "Verified SD copy";
    }
    mod_step(25);
    if (op==M_PARK) {
        if (ls_nvs_run(mod_invalidate,NULL,0)!=ESP_OK) return "Could not clear slot";
        mod_op_t lock=M_LOCK;
        ls_nvs_run(mod_pref,&lock,0);
        return broken ? "Cleared. Slot 2 free." : "Parked on SD. Slot 2 free.";
    }
    mod_image_t candidate;
    char path[160];
    snprintf(path,sizeof(path),MOD_ROOT "/%s",library.file);
    if (!mod_read(path,buf,&candidate)) return "Invalid module. Slot unchanged.";
    if (op==M_PREVIEW) {
        library.preview=candidate;
        library.reviewed=true;
        return NULL;
    }
    if (op!=M_LOAD || memcmp(library.preview.hash,candidate.hash,32)) return "File changed. Review it again.";
    if (library.present && !memcmp(((esp_app_desc_t *)(buf+32))->app_elf_sha256,
                                   library.resident.app_elf_sha256,32)) return "Already installed";
    mod_op_t lock=M_LOCK;
    if (ls_nvs_run(mod_pref,&lock,0)!=ESP_OK) return "Pin failed. Slot unchanged.";
    return mod_install(buf,&candidate) ? "Installed and pinned" : "Write failed. Reload from SD.";
}

static void mod_worker(void *arg)
{
    (void)arg;
    mod_op_t op=library.op;
    uint8_t *buf=(op==M_SCAN || op==M_LOCK || op==M_RELEASE) ? NULL :
        heap_caps_malloc(MOD_CAP,MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM);
    library.note=mod_execute(buf);
    free(buf);
    if (op!=M_SCAN) ls_nvs_run(mod_probe,NULL,0);
    mod_scan();
    ls_ota_c6_release();
    __atomic_store_n(&mod_busy,false,__ATOMIC_RELEASE);
    ls_task_retire_self();
}
