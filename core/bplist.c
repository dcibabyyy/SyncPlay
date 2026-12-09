/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See bplist.h for the DiPlay file this follows (BplistCodec.kt, commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54, GPL-3.0, Copyright (c) the
 * DiPlay contributors). Written in C for SyncPlay, 2026. */
#include "bplist.h"

#include <string.h>

/* ---- Writer ---- */

void syncplay_bplist_init(struct syncplay_bplist *p)
{
    p->count = 0;
    p->failed = 0;
}

static int add_node(struct syncplay_bplist *p, uint8_t type)
{
    struct syncplay_bplist_node *n;

    if (p->failed || p->count >= SYNCPLAY_BPLIST_MAX_NODES) {
        p->failed = 1;
        return -1;
    }
    n = &p->nodes[p->count];
    memset(n, 0, sizeof(*n));
    n->type = type;
    n->first = n->last = n->next = -1;
    return (int)p->count++;
}

static void link_child(struct syncplay_bplist *p, int parent, int child)
{
    struct syncplay_bplist_node *n = &p->nodes[parent];

    if (n->first < 0)
        n->first = child;
    else
        p->nodes[n->last].next = child;
    n->last = child;
    n->children++;
}

/* Add a node of type under parent, preceded by its key in a dictionary. */
static int add_under(struct syncplay_bplist *p, int parent, const char *key, uint8_t type)
{
    int k = -1, v;

    if (parent >= 0) {
        if (parent >= (int)p->count ||
            (p->nodes[parent].type != 'd' && p->nodes[parent].type != 'a')) {
            p->failed = 1;
            return -1;
        }
        if (p->nodes[parent].type == 'd') {
            if (key == NULL || (k = add_node(p, 's')) < 0) {
                p->failed = 1;
                return -1;
            }
            p->nodes[k].data = (const uint8_t *)key;
            p->nodes[k].size = strlen(key);
        }
    }
    if ((v = add_node(p, type)) < 0)
        return -1;
    if (k >= 0)
        link_child(p, parent, k);
    if (parent >= 0)
        link_child(p, parent, v);
    return v;
}

int syncplay_bplist_dict(struct syncplay_bplist *p, int parent, const char *key)
{
    return add_under(p, parent, key, 'd');
}

int syncplay_bplist_array(struct syncplay_bplist *p, int parent, const char *key)
{
    return add_under(p, parent, key, 'a');
}

void syncplay_bplist_string(struct syncplay_bplist *p, int parent, const char *key,
                           const char *value)
{
    int v = add_under(p, parent, key, 's');

    if (v >= 0) {
        p->nodes[v].data = (const uint8_t *)value;
        p->nodes[v].size = strlen(value);
    }
}

void syncplay_bplist_data(struct syncplay_bplist *p, int parent, const char *key,
                         const uint8_t *value, size_t size)
{
    int v = add_under(p, parent, key, 'D');

    if (v >= 0) {
        p->nodes[v].data = value;
        p->nodes[v].size = size;
    }
}

void syncplay_bplist_int(struct syncplay_bplist *p, int parent, const char *key, int64_t value)
{
    int v = add_under(p, parent, key, 'i');

    if (v >= 0)
        p->nodes[v].integer = value;
}

void syncplay_bplist_bool(struct syncplay_bplist *p, int parent, const char *key, int value)
{
    int v = add_under(p, parent, key, 'b');

    if (v >= 0)
        p->nodes[v].integer = value != 0;
}

struct out {
    uint8_t *data;
    size_t pos, capacity;
    int overflow;
};

static void put(struct out *o, const void *bytes, size_t size)
{
    if (o->overflow || size > o->capacity - o->pos) {
        o->overflow = 1;
        return;
    }
    if (size > 0)
        memcpy(o->data + o->pos, bytes, size);
    o->pos += size;
}

static void put_byte(struct out *o, unsigned value)
{
    uint8_t b = (uint8_t)value;

    put(o, &b, 1);
}

static void put_be(struct out *o, uint64_t value, unsigned size)
{
    uint8_t b[8];
    unsigned i;

    for (i = 0; i < size; i++)
        b[i] = (uint8_t)(value >> (8 * (size - 1 - i)));
    put(o, b, size);
}

static unsigned width_of(uint64_t value)
{
    return value > 0xffffffffu ? 8 : value > 0xffffu ? 4 : value > 0xffu ? 2 : 1;
}

static unsigned log2_width(unsigned width)
{
    return width == 8 ? 3 : width == 4 ? 2 : width == 2 ? 1 : 0;
}

static void put_marker(struct out *o, unsigned type, uint64_t count)
{
    unsigned width;

    if (count < 0x0f) {
        put_byte(o, (type << 4) | (unsigned)count);
        return;
    }
    width = count > 0xffffu ? 4 : count > 0xffu ? 2 : 1;
    put_byte(o, (type << 4) | 0x0f);
    put_byte(o, 0x10 | log2_width(width));
    put_be(o, count, width);
}

size_t syncplay_bplist_write(const struct syncplay_bplist *p, int root, uint8_t *out,
                            size_t capacity)
{
    static size_t offsets[SYNCPLAY_BPLIST_MAX_NODES];
    struct out o;
    unsigned ref_size, offset_size, i;
    size_t table;

    if (p->failed || p->count == 0 || root < 0 || root >= (int)p->count)
        return 0;
    o.data = out;
    o.pos = 0;
    o.capacity = capacity;
    o.overflow = 0;
    ref_size = p->count > 0xffff ? 4 : p->count > 0xff ? 2 : 1;
    put(&o, "bplist00", 8);
    for (i = 0; i < p->count; i++) {
        const struct syncplay_bplist_node *n = &p->nodes[i];
        int c;
        size_t j;

        offsets[i] = o.pos;
        switch (n->type) {
        case 'b':
            put_byte(&o, n->integer ? 0x09 : 0x08);
            break;
        case 'i':
            if (n->integer >= 0) {
                unsigned w = width_of((uint64_t)n->integer);

                put_byte(&o, 0x10 | log2_width(w));
                put_be(&o, (uint64_t)n->integer, w);
            } else {
                /* As DiPlay: a negative integer goes out as an 8-byte real. */
                double d = (double)n->integer;
                uint64_t bits;

                memcpy(&bits, &d, sizeof(bits));
                put_byte(&o, 0x23);
                put_be(&o, bits, 8);
            }
            break;
        case 's':
            for (j = 0; j < n->size; j++)
                if (n->data[j] > 0x7f)
                    return 0;
            put_marker(&o, 0x5, n->size);
            put(&o, n->data, n->size);
            break;
        case 'D':
            put_marker(&o, 0x4, n->size);
            put(&o, n->data, n->size);
            break;
        case 'a':
            put_marker(&o, 0xa, n->children);
            for (c = n->first; c >= 0; c = p->nodes[c].next)
                put_be(&o, (uint64_t)c, ref_size);
            break;
        case 'd':
            if (n->children % 2 != 0)
                return 0;
            put_marker(&o, 0xd, n->children / 2);
            for (c = n->first; c >= 0; c = p->nodes[p->nodes[c].next].next) {
                put_be(&o, (uint64_t)c, ref_size);
                if (p->nodes[c].next < 0)
                    return 0;
            }
            for (c = n->first; c >= 0; c = p->nodes[p->nodes[c].next].next)
                put_be(&o, (uint64_t)p->nodes[c].next, ref_size);
            break;
        default:
            return 0;
        }
    }
    table = o.pos;
    offset_size = table > 0xffff ? 4 : table > 0xff ? 2 : 1;
    for (i = 0; i < p->count; i++)
        put_be(&o, offsets[i], offset_size);
    for (i = 0; i < 6; i++)
        put_byte(&o, 0);
    put_byte(&o, offset_size);
    put_byte(&o, ref_size);
    put_be(&o, p->count, 8);
    put_be(&o, (uint64_t)root, 8);
    put_be(&o, table, 8);
    return o.overflow ? 0 : o.pos;
}

/* ---- Reader ---- */

static uint64_t be(const uint8_t *p, unsigned size)
{
    uint64_t v = 0;
    unsigned i;

    for (i = 0; i < size; i++)
        v = (v << 8) | p[i];
    return v;
}

int syncplay_bplist_open(struct syncplay_bplist_reader *r, const uint8_t *data, size_t size)
{
    size_t trailer;

    memset(r, 0, sizeof(*r));
    if (data == NULL || size < 40 || memcmp(data, "bplist00", 8) != 0)
        return -1;
    trailer = size - 32;
    r->data = data;
    r->size = size;
    r->offset_size = data[trailer + 6];
    r->ref_size = data[trailer + 7];
    r->objects = be(data + trailer + 8, 8);
    r->top = be(data + trailer + 16, 8);
    if (r->offset_size < 1 || r->offset_size > 8 || r->ref_size < 1 || r->ref_size > 8 ||
        r->objects < 1 || r->objects > trailer || r->top >= r->objects ||
        be(data + trailer + 24, 8) < 8 || be(data + trailer + 24, 8) > trailer)
        return -1;
    r->offset_table = (size_t)be(data + trailer + 24, 8);
    if (r->objects * r->offset_size > trailer - r->offset_table)
        return -1;
    return 0;
}

int syncplay_bplist_get(const struct syncplay_bplist_reader *r, uint64_t index,
                       struct syncplay_bplist_value *v)
{
    size_t pos, end = r->offset_table;
    uint64_t offset, count = 0;
    unsigned type, nibble;

    memset(v, 0, sizeof(*v));
    if (r->data == NULL || index >= r->objects)
        return -1;
    offset = be(r->data + r->offset_table + (size_t)index * r->offset_size, r->offset_size);
    if (offset < 8 || offset >= end)
        return -1;
    pos = (size_t)offset;
    type = r->data[pos] >> 4;
    nibble = r->data[pos] & 0x0f;
    pos++;
    if (type == 0x4 || type == 0x5 || type == 0x6 || type == 0xa || type == 0xd) {
        if (nibble != 0x0f) {
            count = nibble;
        } else {
            unsigned width;

            if (pos >= end || (r->data[pos] >> 4) != 0x1)
                return -1;
            width = 1u << (r->data[pos] & 0x0f);
            if (width > 8 || width > end - pos - 1)
                return -1;
            count = be(r->data + pos + 1, width);
            pos += 1 + width;
        }
        if (count > end - pos)
            return -1;
    }
    v->count = count;
    v->payload = r->data + pos;
    switch (type) {
    case 0x0:
        v->type = nibble == 0x08 || nibble == 0x09 ? 'b' : nibble == 0 ? 'n' : '?';
        v->integer = nibble == 0x09;
        return 0;
    case 0x1:
        if (nibble > 3 || (1u << nibble) > end - pos)
            return -1;
        v->type = 'i';
        v->integer = (int64_t)be(r->data + pos, 1u << nibble);
        return 0;
    case 0x2:
        if ((nibble != 2 && nibble != 3) || (1u << nibble) > end - pos)
            return -1;
        v->type = 'r';
        return 0;
    case 0x4:
        v->type = 'D';
        return 0;
    case 0x5:
        v->type = 's';
        return 0;
    case 0x6:
        if (count > (end - pos) / 2)
            return -1;
        v->type = 'u';
        return 0;
    case 0xa:
        if (count > (end - pos) / r->ref_size)
            return -1;
        v->type = 'a';
        return 0;
    case 0xd:
        if (count > (end - pos) / r->ref_size / 2)
            return -1;
        v->type = 'd';
        return 0;
    default:
        v->type = '?';
        return 0;
    }
}

int syncplay_bplist_child(const struct syncplay_bplist_reader *r,
                         const struct syncplay_bplist_value *container, uint64_t i,
                         uint64_t *index)
{
    uint64_t limit = container->type == 'd' ? 2 * container->count
                     : container->type == 'a' ? container->count
                                              : 0;

    if (i >= limit)
        return -1;
    *index = be(container->payload + (size_t)i * r->ref_size, r->ref_size);
    return *index < r->objects ? 0 : -1;
}

int syncplay_bplist_lookup(const struct syncplay_bplist_reader *r,
                          const struct syncplay_bplist_value *dict, const char *key,
                          uint64_t *index)
{
    size_t key_size = strlen(key);
    uint64_t i, k;
    struct syncplay_bplist_value v;

    if (dict->type != 'd')
        return -1;
    for (i = 0; i < dict->count; i++) {
        if (syncplay_bplist_child(r, dict, i, &k) != 0 || syncplay_bplist_get(r, k, &v) != 0)
            return -1;
        if (v.type == 's' && v.count == key_size && memcmp(v.payload, key, key_size) == 0)
            return syncplay_bplist_child(r, dict, dict->count + i, index);
    }
    return -1;
}
