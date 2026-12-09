/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Apple binary property lists (bplist00), the subset the CarPlay control
 * channel uses: dictionaries, arrays, ASCII strings, data, integers, reals
 * and booleans.
 *
 * Ported to C for SyncPlay, 2026, from DiPlay
 * shared/src/main/java/com/shilapi/xcertplay/airplay/BplistCodec.kt at commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54 (GPL-3.0, Copyright (c) the
 * DiPlay contributors): the writer keeps its encoding choices (dictionary
 * keys in insertion order, the smallest integer width, negative integers
 * as 8-byte reals, one-byte references below 256 objects). The reader is a
 * bounded lookup interface rather than a tree decoder. */
#ifndef SYNCPLAY_BPLIST_H
#define SYNCPLAY_BPLIST_H

#include <stddef.h>
#include <stdint.h>

/* ---- Writer ---- */

enum { SYNCPLAY_BPLIST_MAX_NODES = 400 };

struct syncplay_bplist_node {
    uint8_t type; /* 'd' dict, 'a' array, 's' string, 'D' data, 'i' integer, 'b' bool */
    int64_t integer;
    const uint8_t *data; /* strings and data: caller memory, kept until written */
    size_t size;
    int first, last, next; /* children, in order; dict children alternate key, value */
    unsigned children;
};

struct syncplay_bplist {
    struct syncplay_bplist_node nodes[SYNCPLAY_BPLIST_MAX_NODES];
    unsigned count;
    int failed;
};

void syncplay_bplist_init(struct syncplay_bplist *p);
/* Each adder puts a value under parent (-1 for the root). key is required
 * when parent is a dictionary and ignored otherwise. Containers return
 * their index, or -1 (the plist is then marked failed). */
int syncplay_bplist_dict(struct syncplay_bplist *p, int parent, const char *key);
int syncplay_bplist_array(struct syncplay_bplist *p, int parent, const char *key);
void syncplay_bplist_string(struct syncplay_bplist *p, int parent, const char *key,
                           const char *value);
void syncplay_bplist_data(struct syncplay_bplist *p, int parent, const char *key,
                         const uint8_t *value, size_t size);
void syncplay_bplist_int(struct syncplay_bplist *p, int parent, const char *key, int64_t value);
void syncplay_bplist_bool(struct syncplay_bplist *p, int parent, const char *key, int value);
/* Serialize with root as the top object. Returns the size, or 0 when the
 * plist failed or does not fit. */
size_t syncplay_bplist_write(const struct syncplay_bplist *p, int root, uint8_t *out,
                            size_t capacity);

/* ---- Reader ---- */

struct syncplay_bplist_reader {
    const uint8_t *data;
    size_t size, offset_table;
    uint64_t objects, top;
    unsigned offset_size, ref_size;
};

struct syncplay_bplist_value {
    uint8_t type; /* as above, plus 'r' real, 'n' null, '?' other */
    uint64_t count; /* strings, data, arrays and dictionaries */
    int64_t integer; /* integers and booleans */
    const uint8_t *payload; /* string or data bytes, or the reference list */
};

/* Returns 0 when the trailer and offset table are consistent. */
int syncplay_bplist_open(struct syncplay_bplist_reader *r, const uint8_t *data, size_t size);
/* Read object index; returns 0, or -1 when it is malformed or out of range. */
int syncplay_bplist_get(const struct syncplay_bplist_reader *r, uint64_t index,
                       struct syncplay_bplist_value *v);
/* Element i of an array, or key i (value: count + i) of a dictionary. */
int syncplay_bplist_child(const struct syncplay_bplist_reader *r,
                         const struct syncplay_bplist_value *container, uint64_t i,
                         uint64_t *index);
/* Look up an ASCII key in a dictionary; returns 0 and the value's index. */
int syncplay_bplist_lookup(const struct syncplay_bplist_reader *r,
                          const struct syncplay_bplist_value *dict, const char *key,
                          uint64_t *index);

#endif
