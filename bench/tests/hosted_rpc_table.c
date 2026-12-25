/* The stripped tables against the generated ones: every message both know packs and unpacks to the same bytes. */
#include "protobuf-c.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern const ProtobufCMessageDescriptor full_rpc__descriptor, rpc__descriptor;
static unsigned seed = 1;
static unsigned rnd(void) { return seed = seed * 1103515245u + 12345u, seed >> 16; }
/* One message with every field set, by the full description. */
static ProtobufCMessage *fill(const ProtobufCMessageDescriptor *d, const ProtobufCFieldDescriptor *only)
{
    ProtobufCMessage *m = malloc(d->sizeof_message);
    d->message_init(m);
    for (unsigned i = 0; i < d->n_fields; i++) {
        const ProtobufCFieldDescriptor *f = d->fields + i;
        if (only && (f->flags & PROTOBUF_C_FIELD_FLAG_ONEOF) && f != only) continue;
        void *p = (char *)m + f->offset, *q = (char *)m + f->quantifier_offset;
        if (f->flags & PROTOBUF_C_FIELD_FLAG_ONEOF) *(uint32_t *)q = f->id;
        const unsigned v = 1 + rnd() % 100;
        const size_t n = f->label == PROTOBUF_C_LABEL_REPEATED ? 3 : 1;
        size_t w = f->type == PROTOBUF_C_TYPE_MESSAGE || f->type == PROTOBUF_C_TYPE_STRING ? sizeof(void *)
                 : f->type == PROTOBUF_C_TYPE_BYTES ? sizeof(ProtobufCBinaryData)
                 : f->type == PROTOBUF_C_TYPE_INT64 || f->type == PROTOBUF_C_TYPE_UINT64 || f->type == PROTOBUF_C_TYPE_SINT64 ||
                   f->type == PROTOBUF_C_TYPE_FIXED64 || f->type == PROTOBUF_C_TYPE_DOUBLE ? 8 : 4;
        char *a = p;
        if (f->label == PROTOBUF_C_LABEL_REPEATED) { *(size_t *)q = n; a = *(char **)p = calloc(n, w); }
        for (size_t k = 0; k < n; k++, a += w) {
            if (f->type == PROTOBUF_C_TYPE_MESSAGE) *(void **)a = fill(f->descriptor, NULL);
            else if (f->type == PROTOBUF_C_TYPE_STRING) *(char **)a = "text";
            else if (f->type == PROTOBUF_C_TYPE_BYTES) *(ProtobufCBinaryData *)a = (ProtobufCBinaryData){6, (uint8_t *)"\1\2\0\4\5\6"};
            else if (w == 8) *(uint64_t *)a = v;
            else *(uint32_t *)a = f->type == PROTOBUF_C_TYPE_BOOL ? 1 : v;
        }
    }
    return m;
}
int main(void)
{
    unsigned same = 0, skipped = 0;
    const ProtobufCMessageDescriptor *F = &full_rpc__descriptor, *S = &rpc__descriptor;
    for (unsigned i = 0; i < F->n_fields; i++) {
        const ProtobufCFieldDescriptor *f = F->fields + i;
        if (!(f->flags & PROTOBUF_C_FIELD_FLAG_ONEOF)) continue;
        ProtobufCMessage *m = fill(F, f);
        static uint8_t a[65536], b[65536], c[65536];
        const size_t n = protobuf_c_message_pack(m, a);
        const ProtobufCFieldDescriptor *s = protobuf_c_message_descriptor_get_field(S, f->id);
        ProtobufCMessage *u = protobuf_c_message_unpack(S, NULL, n, a);
        assert(u && u->descriptor == S);
        assert(protobuf_c_message_pack(u, b) == n && !memcmp(a, b, n));    /* a skipped one is kept as an unknown field */
        if (s) {
            assert(s->offset == f->offset && !u->n_unknown_fields);
            m->descriptor = S;
            assert(protobuf_c_message_pack(m, c) == n && !memcmp(a, c, n));
            assert(*(uint32_t *)((char *)u + f->quantifier_offset) == f->id);
            same++;
        } else {
            assert(u->n_unknown_fields == 1 && !*(void **)((char *)u + f->offset));
            skipped++;
        }
        protobuf_c_message_free_unpacked(u, NULL);
    }
    printf("%u messages the same, %u skipped\n", same, skipped);
    return same < 100;
}
