"""Host tests for the actual module parser and the header-last flash writer.
Pass a trusted diagnostic .bin on the command line. No hardware is opened."""
import ctypes as c
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
PREFIX = r"""
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <assert.h>
#define MOD_CAP 0x5c0000u
#define ESP_APP_DESC_MAGIC_WORD 0xabcd5432
#define ESP_OK 0
#define ESP_FAIL -1
#define ls_nvs_run(fn,arg,stack) fn(arg)
#define vTaskDelay(n) ((void)0)
#define mod_step(n) ((void)0)
typedef int esp_err_t;
typedef int esp_partition_t;
typedef struct { unsigned revision; } esp_chip_info_t;
static void esp_chip_info(esp_chip_info_t *c) { c->revision=103; }
typedef struct { uint32_t magic_word; uint8_t pad[12]; char version[32],project_name[32]; } esp_app_desc_t;
typedef struct { char project[32],version[33],id[13]; uint32_t len; uint8_t hash[32]; } mod_image_t;
typedef struct { uint8_t *buffer; uint32_t off, size; } mod_chunk_t;
static uint8_t flash[MOD_CAP];
static int counter,stop;
static esp_partition_t guest;
static struct { const esp_partition_t *slot; } library={ &guest };
static int (*mbedtls_sha256)(const void*,size_t,void*,int);
static int esp_partition_erase_range(const esp_partition_t *p, unsigned off,unsigned n) {
    assert(p==&guest && n==4096 && off%4096==0 && off+n<=MOD_CAP);
    if (++counter==stop) return -1;
    memset(flash+off,0xff,n); return 0;
}
static int esp_partition_write(const esp_partition_t *p, unsigned off,const void *b,unsigned n) {
    assert(p==&guest && n<=512 && off+n<=MOD_CAP);
    if (++counter==stop) return -1;
    memcpy(flash+off,b,n); return 0;
}
static bool mod_copy_out(uint8_t *buf,size_t n) {
    memcpy(buf,flash,n);
    if (stop==-1) buf[n/2]^=1;
    return true;
}
"""
POST = r"""
int test_image(uint8_t *b,size_t len,int fail,int (*sha)(const void*,size_t,void*,int)) {
    mod_image_t img;
    mbedtls_sha256=sha;
    if (!mod_image(b,len,true,&img)) return -2;
    stop=fail; counter=0;
    memset(flash,0,MOD_CAP);
    if (!mod_install(b,&img)) {
        if (fail==1) assert(flash[0]==0);
        else assert(flash[0]==0xff);
        return -1;
    }
    assert(flash[0]==233 && !memcmp(flash,b,len));
    return counter;
}
"""


def run(path):
    store = (ROOT/'main/ls_module_store.inc').read_text(encoding='utf8')
    ota = (ROOT/'main/ls_ota.c').read_text(encoding='utf8')
    code = PREFIX + ota[ota.index('static bool native_guest'):ota.index('static esp_err_t slot_begin')]
    code += store[store.index('static bool mod_image('):store.index('static bool mod_read(')]
    code += store[store.index('static esp_err_t mod_invalidate'):store.index('static const char *mod_execute')] + POST
    with tempfile.TemporaryDirectory() as folder:
        d = Path(folder)
        src = d/'check.c'
        lib = d/('test.dll' if os.name=='nt' else 'test.so')
        src.write_text(code, encoding='utf8')
        subprocess.run([os.environ.get('CC','gcc'),'-std=c11','-D_POSIX_C_SOURCE=200809L','-shared','-fPIC','-O2',str(src),'-o',str(lib)],check=True)
        dll = c.CDLL(str(lib))
        cbtype = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_size_t, c.c_void_p, c.c_int)

        @cbtype
        def sha(data, n, out, _):
            c.memmove(out, hashlib.sha256(c.string_at(data,n)).digest(),32)
            return 0

        dll.test_image.argtypes = [c.c_void_p,c.c_size_t,c.c_int,cbtype]
        def call(buf, fail=0):
            return dll.test_image(c.create_string_buffer(buf),len(buf),fail,sha)
        try:
            data = Path(path).read_bytes()
            count = call(data)
            assert count>0
            for invalid in (data[:200], data[:-1], data+b'x', data[:12]+b'\0'+data[13:],data[:-1]+bytes([data[-1]^1])):
                assert call(invalid)==-2
            for n in (-1,1,2,3,count//2,count-2,count-1,count):
                assert call(data,n)==-1
            print('PASS: ESP digest, size, truncation, target, erase and write failures, corrupt readback and successful install')
        finally:
            if os.name=='nt':
                import _ctypes
                _ctypes.FreeLibrary(dll._handle)


if __name__=='__main__':
    run(sys.argv[1])
