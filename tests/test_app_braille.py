"""Braille with positions (bread_app_braille, app.c) over the real translation.c and a fake translator.

The fake is a stand-in libdbus-1.so.3 that answers translation.c's calls the way the firmware's
com.humanware.service.brailletranslator was observed to on NLS eReader 3.1 and Braille Reader 2.6
(the G1 probe, 2026-11-26):

- (isbs) translator info: (grade, language, is_computer, table id).
- forwardW and backW reply (biaiabauaus): direction, 0, an input->output map, its validity flags,
  the output, an echo of the input, and the table id used ("" with every array empty for an
  unknown table).
- Computer braille ("English US Liblouis") fills the whole map, len+2 entries long with a junk
  entry at the end, all flagged. Grade 1 and 2 ("English UEB Duxbury grade N") compute only [0],
  [len] and [cursor]; a cursor whose true cell is 0 is flagged false with value 0.
- Grade 1 and 2 collapse whitespace: a run of n spaces is n-1 cells (at least 1). The extra space
  of a run of 2 before text belongs to the group after it; that of a run of 3 or more, or of a
  run at the end, to the space before it.
- Grade 2 contracts "st", "and", "ing", "the", "knowledge" and "world", and puts the grade 1
  indicator before a lone b or c. Capital and number signs belong to the character they
  introduce; in "World" the capital sign is W's group and o, r, l, d share the contraction's.
  Grade 1 and 2 write e acute as 3 cells; computer braille writes it as an 8-cell escape, with
  digits 1, 2, 3 as 02 06 12 (no dot 8).

Every text, table and cursor recorded on the firmware by the bread_app_braille 0.3-6
verification is checked literally (the recorded table in PROGRAM), call counts included, so the
fake must reproduce each of them.
- forwardW with a negative cursor fills index len/2; backW with a negative cursor crashes the
  service, here abort().

The fake counts calls and every cursor outside 0..len it is sent, so the cases can check call
counts and that no path in translation.c sends a negative cursor."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

import sanitizers

ROOT = Path(__file__).resolve().parents[1]
DBUS = ['-I' + str(ROOT / 'third_party/dbus-armhf-headers/include'),
        '-I' + str(ROOT / 'third_party/dbus-armhf-headers/architecture')]

FAKE_DBUS = r'''
#include <dbus/dbus.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Controls and counters, read and set by the test program. */
int fake_forward_calls, fake_back_calls, fake_table_calls, fake_bad_cursors, fake_last_cursor = -100;
char fake_display[256] = "English UEB Duxbury grade 2";
int fake_display_grade = 2;
int fake_change_after = -1;            /* forwardW calls after this many get an extra cell */
int fake_lie_at = -1, fake_lie_value;  /* this cursor's position is reported as this, flagged */
int fake_short_map;                    /* the map has only len entries */

#define LIBLOUIS "English US Liblouis"
#define GRADE1 "English UEB Duxbury grade 1"
#define GRADE2 "English UEB Duxbury grade 2"

struct DBusMessage {
    char method[64];
    char table[256]; uint32_t *input; int length; dbus_int32_t cursor;   /* a conversion request */
    int kind;                                    /* reply: 1 (isbs), 2 (biaiabauaus) */
    dbus_int32_t grade; dbus_bool_t computer; const char *language; char id[256]; const char *id_text;
    dbus_bool_t direction; dbus_int32_t zero;
    dbus_int32_t *map; dbus_bool_t *valid; int map_count;
    uint32_t *output; int output_count; uint32_t *echo; int echo_count;
};
static int connection;
DBusConnection *dbus_bus_get(DBusBusType type, DBusError *error) { (void)type; (void)error; return (DBusConnection *)&connection; }
void dbus_connection_unref(DBusConnection *c) { (void)c; }
void dbus_connection_set_exit_on_disconnect(DBusConnection *c, dbus_bool_t exit) { (void)c; (void)exit; }
DBusMessage *dbus_message_new_method_call(const char *destination, const char *path, const char *interface,
                                          const char *method) {
    if (strcmp(destination, "com.humanware.service.brailletranslator") || strcmp(path, "/translator") ||
        strcmp(interface, "braille.translator")) abort();
    DBusMessage *m = calloc(1, sizeof *m);
    strncpy(m->method, method, sizeof m->method - 1);
    return m;
}
void dbus_message_unref(DBusMessage *m) {
    if (!m) return;
    free(m->input); free(m->map); free(m->valid); free(m->output); free(m->echo); free(m);
}
dbus_bool_t dbus_message_append_args(DBusMessage *m, int type, ...) {
    va_list list; va_start(list, type);
    /* translation.c sends (string table, array<uint32> input, int32 cursor) */
    if (type != DBUS_TYPE_STRING) abort();
    const char **table = va_arg(list, const char **);
    strncpy(m->table, *table, sizeof m->table - 1);
    if (va_arg(list, int) != DBUS_TYPE_ARRAY || va_arg(list, int) != DBUS_TYPE_UINT32) abort();
    const uint32_t **input = va_arg(list, const uint32_t **);
    m->length = va_arg(list, int);
    m->input = malloc(((size_t)m->length + 1) * sizeof *m->input);
    if (m->length) memcpy(m->input, *input, (size_t)m->length * sizeof *m->input);
    if (va_arg(list, int) != DBUS_TYPE_INT32) abort();
    m->cursor = *va_arg(list, const dbus_int32_t *);
    if (va_arg(list, int) != DBUS_TYPE_INVALID) abort();
    va_end(list);
    return TRUE;
}

static const uint8_t letters[26] = {0x01,0x03,0x09,0x19,0x11,0x0b,0x1b,0x13,0x0a,0x1a,0x05,0x07,0x0d,
                                    0x1d,0x15,0x0f,0x1f,0x17,0x0e,0x1e,0x25,0x27,0x3a,0x2d,0x3d,0x35};
/* Computer braille digits 0..9 (no dot 8: "123" is 02 06 12 on the firmware). */
static const uint8_t computer_digits[10] = {0x34,0x02,0x06,0x12,0x32,0x22,0x16,0x36,0x26,0x14};
static const struct { const char *text; uint8_t cells[2]; int count; } contractions[] = {
    {"knowledge", {0x05}, 1}, {"world", {0x38, 0x3a}, 2}, {"the", {0x2e}, 1}, {"and", {0x2f}, 1},
    {"ing", {0x2c}, 1}, {"st", {0x0c}, 1}};
static int is_upper(uint32_t c) { return c >= 'A' && c <= 'Z'; }
static int is_letter(uint32_t c) { return is_upper(c) || (c >= 'a' && c <= 'z'); }
static uint32_t lower(uint32_t c) { return is_upper(c) ? c + 32 : c; }
static void emit(uint32_t *out, int *count, uint8_t dots) { out[(*count)++] = 0x2800u + dots; }
static uint8_t computer_hex(unsigned digit) { return digit < 10 ? computer_digits[digit] : letters[digit - 10]; }

/* The cells of IN (N scalars) in OUT and the first cell of each index in F (N+1), or -1 for an
 * unknown table. Where the firmware was recorded (the 0.3-6 verification), this reproduces it. */
static int translate(const char *table, const uint32_t *in, int n, uint32_t *out, int32_t *f) {
    int computer = !strcmp(table, LIBLOUIS), grade2 = !strcmp(table, GRADE2);
    if (!computer && !grade2 && strcmp(table, GRADE1)) return -1;
    int c = 0;
    if (computer) {
        for (int i = 0; i < n; i++) {
            uint32_t ch = in[i]; f[i] = c;
            if (ch >= 0x80) {
                /* An escape, 'x' with at least 4 hex digits in quotes: e acute is 04 73 2d 34 34 11 14 04. */
                int digits = 4; while (digits < 8 && (ch >> (4 * digits))) digits++;
                emit(out, &c, 0x04); emit(out, &c, 0x73); emit(out, &c, 0x2d);
                for (int k = digits - 1; k >= 0; k--) emit(out, &c, computer_hex((ch >> (4 * k)) & 15));
                emit(out, &c, 0x04); continue;
            }
            /* Punctuation was not recorded; it gets an arbitrary cell. */
            uint8_t dots = ch == ' ' ? 0 : is_letter(ch) ? (uint8_t)(letters[lower(ch) - 'a'] | (is_upper(ch) ? 0x40 : 0))
                         : ch >= '0' && ch <= '9' ? computer_digits[ch - '0'] : (uint8_t)((ch & 0x3f) | 0x80);
            emit(out, &c, dots);
        }
        f[n] = c; return c;
    }
    int i = 0;
    while (i < n) {
        if (in[i] == ' ') {
            /* A run of n spaces is n-1 cells (at least 1). The extra space of a run of 2 before more
             * text belongs to the group after it; otherwise (a run of 3 or more, or a run at the end)
             * to the space before it: "  the  " is 0 1 1 1 1 2 2 3, "a  b   c" 0 1 2 2 4 5 5 6 8. */
            int j = i; while (j < n && in[j] == ' ') j++;
            int run = j - i, cells = run > 1 ? run - 1 : 1;
            for (int k = 0; k < run; k++) f[i + k] = c + (k < cells ? k : run == 2 && j < n ? cells : cells - 1);
            for (int k = 0; k < cells; k++) emit(out, &c, 0);
            i = j; continue;
        }
        int j = i, count = 0, upper = 0;
        while (j < n && in[j] != ' ') { if (is_letter(in[j])) { count++; upper += is_upper(in[j]); } j++; }
        int caps = count >= 2 && upper == count, pending = -1, digits = 0;
        if (caps) { pending = c; emit(out, &c, 0x20); emit(out, &c, 0x20); }
        for (int k = i; k < j;) {
            uint32_t ch = in[k];
            int start = pending >= 0 ? pending : c; pending = -1;
            if (ch >= '0' && ch <= '9') {
                if (!digits) emit(out, &c, 0x3c);
                digits = 1; emit(out, &c, letters[(ch - '0' + 9) % 10]); f[k++] = start; continue;
            }
            digits = 0;
            if (ch == 0xe9) { emit(out, &c, 0x18); emit(out, &c, 0x0c); emit(out, &c, 0x11); f[k++] = start; continue; }
            /* Other characters were not recorded; they get an arbitrary cell. */
            if (!is_letter(ch)) { emit(out, &c, ch < 0x80 && (ch & 0x3f) ? (uint8_t)(ch & 0x3f) : 0x3f); f[k++] = start; continue; }
            int capital = !caps && is_upper(ch);
            if (capital) emit(out, &c, 0x20);
            /* Grade 2 marks a lone b or c with the grade 1 indicator. */
            if (grade2 && j - i == 1 && (ch == 'b' || ch == 'c')) emit(out, &c, 0x30);
            int matched = 0;
            for (size_t r = 0; grade2 && !matched && r < sizeof contractions / sizeof *contractions; r++) {
                int length = (int)strlen(contractions[r].text);
                if (k + length > j || (!strcmp(contractions[r].text, "ing") && k == i)) continue;
                int same = 1;
                for (int m = 0; m < length && same; m++)
                    same = is_letter(in[k + m]) && (caps || !m || !is_upper(in[k + m])) &&
                           lower(in[k + m]) == (uint32_t)contractions[r].text[m];
                if (!same) continue;
                /* A capital's sign is its first letter's group; the rest of the word maps to the
                 * contraction ("World": W 7, o r l d 8). */
                int contracted = c;
                for (int m = 0; m < contractions[r].count; m++) emit(out, &c, contractions[r].cells[m]);
                for (int m = 0; m < length; m++) f[k + m] = capital && m ? contracted : start;
                k += length; matched = 1;
            }
            if (!matched) { emit(out, &c, letters[lower(ch) - 'a']); f[k++] = start; }
        }
        i = j;
    }
    f[n] = c; return c;
}
static DBusMessage *info(dbus_int32_t grade, dbus_bool_t computer, const char *id) {
    DBusMessage *r = calloc(1, sizeof *r);
    r->kind = 1; r->grade = grade; r->computer = computer; r->language = "en";
    strncpy(r->id, id, sizeof r->id - 1); r->id_text = r->id; return r;
}
static DBusMessage *convert(const DBusMessage *q, int forward) {
    int n = q->length;
    if (q->cursor < 0 || q->cursor > n) fake_bad_cursors++;
    if (!forward && q->cursor < 0) abort();          /* the service's SIGSEGV */
    fake_last_cursor = q->cursor;
    DBusMessage *r = calloc(1, sizeof *r);
    r->kind = 2; r->direction = forward; r->id_text = r->id;
    int32_t *f = malloc(((size_t)n + 1) * sizeof *f);
    uint32_t *out = malloc((12 * (size_t)n + 4) * sizeof *out);
    int count;
    if (forward) {
        count = translate(q->table, q->input, n, out, f);
        if (count >= 0 && fake_change_after >= 0 && fake_forward_calls > fake_change_after) { out[count++] = 0x283f; f[n] = count; }
    } else {
        count = !strcmp(q->table, LIBLOUIS) || !strcmp(q->table, GRADE1) || !strcmp(q->table, GRADE2) ? n : -1;
        for (int i = 0; i < n && count >= 0; i++) { out[i] = q->input[i] == 0x2800 ? ' ' : 'a' + (q->input[i] - 0x2800) % 26; f[i] = i; }
        f[n] = n;
    }
    if (count < 0) { free(f); free(out); return r; } /* unknown table: every array empty, id "" */
    strncpy(r->id, q->table, sizeof r->id - 1);
    int full = forward && !strcmp(q->table, LIBLOUIS);
    r->map_count = fake_short_map ? n : n + 1 + full;
    r->map = calloc((size_t)r->map_count + 1, sizeof *r->map);
    r->valid = calloc((size_t)r->map_count + 1, sizeof *r->valid);
    for (int i = 0; i <= n && i < r->map_count; i++) {
        int at = q->cursor < 0 ? n / 2 : q->cursor;
        if (full || i == 0 || i == n || i == at) { r->map[i] = f[i]; r->valid[i] = full || f[i] != 0 || i == 0; }
        if (i == fake_lie_at && i == q->cursor) { r->map[i] = fake_lie_value; r->valid[i] = TRUE; }
    }
    if (full && !fake_short_map) { r->map[n + 1] = 12345; r->valid[n + 1] = TRUE; }   /* trailing junk */
    r->output = out; r->output_count = count;
    r->echo = malloc(((size_t)n + 1) * sizeof *r->echo); r->echo_count = n;
    if (n) memcpy(r->echo, q->input, (size_t)n * sizeof *r->echo);
    free(f);
    return r;
}
DBusMessage *dbus_connection_send_with_reply_and_block(DBusConnection *c, DBusMessage *q, int timeout, DBusError *e) {
    (void)c; (void)e; if (timeout != 1000) abort();
    if (!strcmp(q->method, "getPreferredBrailleTranslatorForDisplay")) {
        fake_table_calls++; return info(fake_display_grade, FALSE, fake_display);
    }
    if (!strcmp(q->method, "getComputerBrailleTranslator")) { fake_table_calls++; return info(0, TRUE, LIBLOUIS); }
    if (!strcmp(q->method, "forwardW")) { fake_forward_calls++; return convert(q, 1); }
    if (!strcmp(q->method, "backW")) { fake_back_calls++; return convert(q, 0); }
    abort();
}
const char *dbus_message_get_signature(DBusMessage *m) {
    return m->kind == 1 ? "(isbs)" : m->kind == 2 ? "(biaiabauaus)" : "";
}
/* An iterator: the message, the depth (0 the reply, 1 the struct's fields, 2 field INDEX's array)
 * and the field. */
typedef struct { DBusMessage *message; int depth, index; } Place;
_Static_assert(sizeof(Place) <= sizeof(DBusMessageIter), "iterator state fits");
static Place *place(DBusMessageIter *i) { return (Place *)(void *)i; }
dbus_bool_t dbus_message_iter_init(DBusMessage *m, DBusMessageIter *i) {
    memset(i, 0, sizeof *i); *place(i) = (Place){m, 0, 0}; return TRUE;
}
dbus_bool_t dbus_message_iter_next(DBusMessageIter *i) { place(i)->index++; return place(i)->index < (place(i)->message->kind == 1 ? 4 : 7); }
void dbus_message_iter_recurse(DBusMessageIter *i, DBusMessageIter *sub) {
    Place p = *place(i); memset(sub, 0, sizeof *sub);
    *place(sub) = (Place){p.message, p.depth + 1, p.depth ? p.index : 0};
}
void dbus_message_iter_get_basic(DBusMessageIter *i, void *value) {
    Place p = *place(i); DBusMessage *m = p.message;
    if (p.depth != 1) abort();
    if (m->kind == 1) {
        if (p.index == 0) *(dbus_int32_t *)value = m->grade;
        else if (p.index == 1) *(const char **)value = m->language;
        else if (p.index == 2) *(dbus_bool_t *)value = m->computer;
        else if (p.index == 3) *(const char **)value = m->id_text;
        else abort();
    } else {
        if (p.index == 0) *(dbus_bool_t *)value = m->direction;
        else if (p.index == 1) *(dbus_int32_t *)value = m->zero;
        else if (p.index == 6) *(const char **)value = m->id_text;
        else abort();
    }
}
void dbus_message_iter_get_fixed_array(DBusMessageIter *i, void *value, int *n) {
    Place p = *place(i); DBusMessage *m = p.message;
    if (p.depth != 2 || m->kind != 2) abort();
    if (p.index == 2) { *(const dbus_int32_t **)value = m->map; *n = m->map_count; }
    else if (p.index == 3) { *(const dbus_bool_t **)value = m->valid; *n = m->map_count; }
    else if (p.index == 4) { *(const uint32_t **)value = m->output; *n = m->output_count; }
    else if (p.index == 5) { *(const uint32_t **)value = m->echo; *n = m->echo_count; }
    else abort();
}
'''

PROGRAM = r'''
#include "app.c"
#include <assert.h>
#include <stdint.h>

extern int fake_forward_calls, fake_back_calls, fake_table_calls, fake_bad_cursors, fake_last_cursor;
extern char fake_display[256];
extern int fake_display_grade, fake_change_after, fake_lie_at, fake_lie_value, fake_short_map;

const char *brt_error(void) { return "fake runtime error"; }
static uint32_t revision = 42;
int brt_translation_revision(BrtRuntime *r, uint32_t *out) { (void)r; *out = revision; return 0; }

static BreadApp app;
static void reset(void) {
    strcpy(fake_display, "English UEB Duxbury grade 2"); fake_display_grade = 2;
    fake_change_after = fake_lie_at = -1; fake_short_map = 0;
}
static BreadBraille *braille(const char *text, unsigned flags, size_t cursor) {
    return bread_app_braille(&app, text, strlen(text), flags, cursor);
}
/* cell_of of every index of B is EXPECTED (length + 1 entries). */
static void cells_of(BreadBraille *b, const long *expected) {
    for (size_t t = 0; t <= bread_app_braille_length(b); t++) assert(bread_app_braille_cell_of(b, t) == expected[t]);
}

/* Recorded on the firmware by the bread_app_braille 0.3-6 verification (2026-11-26) through
 * libbread-app.so 0.3-6: NLS eReader 3.1.0 with display table grade 2, Braille Reader 2.6.0 (Mantis
 * Q40) with grade 1, and computer braille, which was the same on both; each text with cursor 0,
 * length/2 and length. Each row: table, grade, text, cursor, cells (hex), cursor_cell; the forwardW
 * calls a cell_of pass over every index made, and those a text_of pass over every cell of a fresh
 * object made; cell_of for indices 0..length; text_of {cell, returned, first, last} for cells
 * 0..count. Every one matched direct forwardW sweeps of every cursor on the device. */
typedef struct {
    const char *table; int grade; const char *text; size_t cursor; const char *cells; size_t cursor_cell;
    int cell_of_calls, text_of_calls;
    size_t cell_of_count; long cell_of[16];
    size_t text_of_count; long text_of[16][4];
} Recorded;
static const Recorded recorded[] = {
    {"English UEB Duxbury grade 2", 2, "standing", 0, "0c2f2c", 0, 7, 6, 9, {0, 0, 1, 1, 1, 2, 2, 2, 3}, 4, {{0, 0, 0, 1}, {1, 2, 2, 4}, {2, 5, 5, 7}, {3, 8, 8, 8}}},
    {"English UEB Duxbury grade 2", 2, "standing", 4, "0c2f2c", 1, 6, 5, 9, {0, 0, 1, 1, 1, 2, 2, 2, 3}, 4, {{0, 0, 0, 1}, {1, 2, 2, 4}, {2, 5, 5, 7}, {3, 8, 8, 8}}},
    {"English UEB Duxbury grade 2", 2, "standing", 8, "0c2f2c", 3, 7, 6, 9, {0, 0, 1, 1, 1, 2, 2, 2, 3}, 4, {{0, 0, 0, 1}, {1, 2, 2, 4}, {2, 5, 5, 7}, {3, 8, 8, 8}}},
    {"English US Liblouis", 0, "standing", 0, "0e1e011d190a1d1b", 0, 0, 0, 9, {0, 1, 2, 3, 4, 5, 6, 7, 8}, 9, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}}},
    {"English US Liblouis", 0, "standing", 4, "0e1e011d190a1d1b", 4, 0, 0, 9, {0, 1, 2, 3, 4, 5, 6, 7, 8}, 9, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}}},
    {"English US Liblouis", 0, "standing", 8, "0e1e011d190a1d1b", 8, 0, 0, 9, {0, 1, 2, 3, 4, 5, 6, 7, 8}, 9, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}}},
    {"English UEB Duxbury grade 2", 2, "the knowledge", 0, "2e0005", 0, 12, 6, 14, {0, 0, 0, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3}, 4, {{0, 0, 0, 2}, {1, 3, 3, 3}, {2, 4, 4, 12}, {3, 13, 13, 13}}},
    {"English UEB Duxbury grade 2", 2, "the knowledge", 6, "2e0005", 2, 11, 6, 14, {0, 0, 0, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3}, 4, {{0, 0, 0, 2}, {1, 3, 3, 3}, {2, 4, 4, 12}, {3, 13, 13, 13}}},
    {"English UEB Duxbury grade 2", 2, "the knowledge", 13, "2e0005", 3, 12, 6, 14, {0, 0, 0, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3}, 4, {{0, 0, 0, 2}, {1, 3, 3, 3}, {2, 4, 4, 12}, {3, 13, 13, 13}}},
    {"English US Liblouis", 0, "the knowledge", 0, "1e131100051d153a0711191b11", 0, 0, 0, 14, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13}, 14, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}, {9, 9, 9, 9}, {10, 10, 10, 10}, {11, 11, 11, 11}, {12, 12, 12, 12}, {13, 13, 13, 13}}},
    {"English US Liblouis", 0, "the knowledge", 6, "1e131100051d153a0711191b11", 6, 0, 0, 14, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13}, 14, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}, {9, 9, 9, 9}, {10, 10, 10, 10}, {11, 11, 11, 11}, {12, 12, 12, 12}, {13, 13, 13, 13}}},
    {"English US Liblouis", 0, "the knowledge", 13, "1e131100051d153a0711191b11", 13, 0, 0, 14, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13}, 14, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}, {9, 9, 9, 9}, {10, 10, 10, 10}, {11, 11, 11, 11}, {12, 12, 12, 12}, {13, 13, 13, 13}}},
    {"English UEB Duxbury grade 2", 2, "ABC 123", 0, "2020010309003c010309", 0, 6, 6, 8, {0, 3, 4, 5, 6, 8, 9, 10}, 11, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 1}, {4, 2, 2, 2}, {5, 3, 3, 3}, {6, 4, 4, 4}, {7, 5, 4, 4}, {8, 5, 5, 5}, {9, 6, 6, 6}, {10, 7, 7, 7}}},
    {"English UEB Duxbury grade 2", 2, "ABC 123", 3, "2020010309003c010309", 5, 5, 5, 8, {0, 3, 4, 5, 6, 8, 9, 10}, 11, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 1}, {4, 2, 2, 2}, {5, 3, 3, 3}, {6, 4, 4, 4}, {7, 5, 4, 4}, {8, 5, 5, 5}, {9, 6, 6, 6}, {10, 7, 7, 7}}},
    {"English UEB Duxbury grade 2", 2, "ABC 123", 7, "2020010309003c010309", 10, 6, 6, 8, {0, 3, 4, 5, 6, 8, 9, 10}, 11, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 1}, {4, 2, 2, 2}, {5, 3, 3, 3}, {6, 4, 4, 4}, {7, 5, 4, 4}, {8, 5, 5, 5}, {9, 6, 6, 6}, {10, 7, 7, 7}}},
    {"English US Liblouis", 0, "ABC 123", 0, "41434900020612", 0, 0, 0, 8, {0, 1, 2, 3, 4, 5, 6, 7}, 8, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}}},
    {"English US Liblouis", 0, "ABC 123", 3, "41434900020612", 3, 0, 0, 8, {0, 1, 2, 3, 4, 5, 6, 7}, 8, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}}},
    {"English US Liblouis", 0, "ABC 123", 7, "41434900020612", 7, 0, 0, 8, {0, 1, 2, 3, 4, 5, 6, 7}, 8, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}}},
    {"English UEB Duxbury grade 2", 2, "  the  ", 0, "002e00", 0, 6, 5, 8, {0, 1, 1, 1, 1, 2, 2, 3}, 4, {{0, 0, 0, 0}, {1, 1, 1, 4}, {2, 5, 5, 6}, {3, 7, 7, 7}}},
    {"English UEB Duxbury grade 2", 2, "  the  ", 3, "002e00", 1, 5, 5, 8, {0, 1, 1, 1, 1, 2, 2, 3}, 4, {{0, 0, 0, 0}, {1, 1, 1, 4}, {2, 5, 5, 6}, {3, 7, 7, 7}}},
    {"English UEB Duxbury grade 2", 2, "  the  ", 7, "002e00", 3, 6, 5, 8, {0, 1, 1, 1, 1, 2, 2, 3}, 4, {{0, 0, 0, 0}, {1, 1, 1, 4}, {2, 5, 5, 6}, {3, 7, 7, 7}}},
    {"English US Liblouis", 0, "  the  ", 0, "00001e13110000", 0, 0, 0, 8, {0, 1, 2, 3, 4, 5, 6, 7}, 8, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}}},
    {"English US Liblouis", 0, "  the  ", 3, "00001e13110000", 3, 0, 0, 8, {0, 1, 2, 3, 4, 5, 6, 7}, 8, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}}},
    {"English US Liblouis", 0, "  the  ", 7, "00001e13110000", 7, 0, 0, 8, {0, 1, 2, 3, 4, 5, 6, 7}, 8, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}}},
    {"English UEB Duxbury grade 2", 2, "a  b   c", 0, "0100300300003009", 0, 7, 7, 9, {0, 1, 2, 2, 4, 5, 5, 6, 8}, 9, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 3}, {3, 4, 2, 3}, {4, 4, 4, 4}, {5, 5, 5, 6}, {6, 7, 7, 7}, {7, 8, 7, 7}, {8, 8, 8, 8}}},
    {"English UEB Duxbury grade 2", 2, "a  b   c", 4, "0100300300003009", 4, 6, 6, 9, {0, 1, 2, 2, 4, 5, 5, 6, 8}, 9, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 3}, {3, 4, 2, 3}, {4, 4, 4, 4}, {5, 5, 5, 6}, {6, 7, 7, 7}, {7, 8, 7, 7}, {8, 8, 8, 8}}},
    {"English UEB Duxbury grade 2", 2, "a  b   c", 8, "0100300300003009", 8, 7, 7, 9, {0, 1, 2, 2, 4, 5, 5, 6, 8}, 9, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 3}, {3, 4, 2, 3}, {4, 4, 4, 4}, {5, 5, 5, 6}, {6, 7, 7, 7}, {7, 8, 7, 7}, {8, 8, 8, 8}}},
    {"English US Liblouis", 0, "a  b   c", 0, "0100000300000009", 0, 0, 0, 9, {0, 1, 2, 3, 4, 5, 6, 7, 8}, 9, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}}},
    {"English US Liblouis", 0, "a  b   c", 4, "0100000300000009", 4, 0, 0, 9, {0, 1, 2, 3, 4, 5, 6, 7, 8}, 9, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}}},
    {"English US Liblouis", 0, "a  b   c", 8, "0100000300000009", 8, 0, 0, 9, {0, 1, 2, 3, 4, 5, 6, 7, 8}, 9, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}}},
    {"English UEB Duxbury grade 2", 2, "\303\251", 0, "180c11", 0, 0, 0, 2, {0, 3}, 4, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 1}}},
    {"English UEB Duxbury grade 2", 2, "\303\251", 1, "180c11", 3, 0, 0, 2, {0, 3}, 4, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 1}}},
    {"English US Liblouis", 0, "\303\251", 0, "04732d3434111404", 0, 0, 0, 2, {0, 8}, 9, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 0, 0}, {4, 1, 0, 0}, {5, 1, 0, 0}, {6, 1, 0, 0}, {7, 1, 0, 0}, {8, 1, 1, 1}}},
    {"English US Liblouis", 0, "\303\251", 1, "04732d3434111404", 8, 0, 0, 2, {0, 8}, 9, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 0, 0}, {4, 1, 0, 0}, {5, 1, 0, 0}, {6, 1, 0, 0}, {7, 1, 0, 0}, {8, 1, 1, 1}}},
    {"English UEB Duxbury grade 2", 2, "Hello World", 0, "2013110707150020383a", 0, 10, 10, 12, {0, 2, 3, 4, 5, 6, 7, 8, 8, 8, 8, 10}, 11, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 1, 1}, {3, 2, 2, 2}, {4, 3, 3, 3}, {5, 4, 4, 4}, {6, 5, 5, 5}, {7, 6, 6, 6}, {8, 7, 7, 10}, {9, 11, 7, 10}, {10, 11, 11, 11}}},
    {"English UEB Duxbury grade 2", 2, "Hello World", 5, "2013110707150020383a", 6, 9, 8, 12, {0, 2, 3, 4, 5, 6, 7, 8, 8, 8, 8, 10}, 11, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 1, 1}, {3, 2, 2, 2}, {4, 3, 3, 3}, {5, 4, 4, 4}, {6, 5, 5, 5}, {7, 6, 6, 6}, {8, 7, 7, 10}, {9, 11, 7, 10}, {10, 11, 11, 11}}},
    {"English UEB Duxbury grade 2", 2, "Hello World", 11, "2013110707150020383a", 10, 10, 10, 12, {0, 2, 3, 4, 5, 6, 7, 8, 8, 8, 8, 10}, 11, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 1, 1}, {3, 2, 2, 2}, {4, 3, 3, 3}, {5, 4, 4, 4}, {6, 5, 5, 5}, {7, 6, 6, 6}, {8, 7, 7, 10}, {9, 11, 7, 10}, {10, 11, 11, 11}}},
    {"English US Liblouis", 0, "Hello World", 0, "5311070715007a15170719", 0, 0, 0, 12, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}, 12, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}, {9, 9, 9, 9}, {10, 10, 10, 10}, {11, 11, 11, 11}}},
    {"English US Liblouis", 0, "Hello World", 5, "5311070715007a15170719", 5, 0, 0, 12, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}, 12, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}, {9, 9, 9, 9}, {10, 10, 10, 10}, {11, 11, 11, 11}}},
    {"English US Liblouis", 0, "Hello World", 11, "5311070715007a15170719", 11, 0, 0, 12, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}, 12, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}, {9, 9, 9, 9}, {10, 10, 10, 10}, {11, 11, 11, 11}}},
    {"English UEB Duxbury grade 2", 2, "", 0, "", 0, 0, 0, 1, {0}, 1, {{0, 0, 0, 0}}},
    {"English US Liblouis", 0, "", 0, "", 0, 0, 0, 1, {0}, 1, {{0, 0, 0, 0}}},
    {"English UEB Duxbury grade 1", 1, "standing", 0, "0e1e011d190a1d1b", 0, 7, 7, 9, {0, 1, 2, 3, 4, 5, 6, 7, 8}, 9, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}}},
    {"English UEB Duxbury grade 1", 1, "standing", 4, "0e1e011d190a1d1b", 4, 6, 6, 9, {0, 1, 2, 3, 4, 5, 6, 7, 8}, 9, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}}},
    {"English UEB Duxbury grade 1", 1, "standing", 8, "0e1e011d190a1d1b", 8, 7, 7, 9, {0, 1, 2, 3, 4, 5, 6, 7, 8}, 9, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}}},
    {"English UEB Duxbury grade 1", 1, "the knowledge", 0, "1e131100051d153a0711191b11", 0, 12, 12, 14, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13}, 14, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}, {9, 9, 9, 9}, {10, 10, 10, 10}, {11, 11, 11, 11}, {12, 12, 12, 12}, {13, 13, 13, 13}}},
    {"English UEB Duxbury grade 1", 1, "the knowledge", 6, "1e131100051d153a0711191b11", 6, 11, 11, 14, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13}, 14, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}, {9, 9, 9, 9}, {10, 10, 10, 10}, {11, 11, 11, 11}, {12, 12, 12, 12}, {13, 13, 13, 13}}},
    {"English UEB Duxbury grade 1", 1, "the knowledge", 13, "1e131100051d153a0711191b11", 13, 12, 12, 14, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13}, 14, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3}, {4, 4, 4, 4}, {5, 5, 5, 5}, {6, 6, 6, 6}, {7, 7, 7, 7}, {8, 8, 8, 8}, {9, 9, 9, 9}, {10, 10, 10, 10}, {11, 11, 11, 11}, {12, 12, 12, 12}, {13, 13, 13, 13}}},
    {"English UEB Duxbury grade 1", 1, "ABC 123", 0, "2020010309003c010309", 0, 6, 6, 8, {0, 3, 4, 5, 6, 8, 9, 10}, 11, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 1}, {4, 2, 2, 2}, {5, 3, 3, 3}, {6, 4, 4, 4}, {7, 5, 4, 4}, {8, 5, 5, 5}, {9, 6, 6, 6}, {10, 7, 7, 7}}},
    {"English UEB Duxbury grade 1", 1, "ABC 123", 3, "2020010309003c010309", 5, 5, 5, 8, {0, 3, 4, 5, 6, 8, 9, 10}, 11, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 1}, {4, 2, 2, 2}, {5, 3, 3, 3}, {6, 4, 4, 4}, {7, 5, 4, 4}, {8, 5, 5, 5}, {9, 6, 6, 6}, {10, 7, 7, 7}}},
    {"English UEB Duxbury grade 1", 1, "ABC 123", 7, "2020010309003c010309", 10, 6, 6, 8, {0, 3, 4, 5, 6, 8, 9, 10}, 11, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 1}, {4, 2, 2, 2}, {5, 3, 3, 3}, {6, 4, 4, 4}, {7, 5, 4, 4}, {8, 5, 5, 5}, {9, 6, 6, 6}, {10, 7, 7, 7}}},
    {"English UEB Duxbury grade 1", 1, "  the  ", 0, "001e131100", 0, 6, 6, 8, {0, 1, 1, 2, 3, 4, 4, 5}, 6, {{0, 0, 0, 0}, {1, 1, 1, 2}, {2, 3, 3, 3}, {3, 4, 4, 4}, {4, 5, 5, 6}, {5, 7, 7, 7}}},
    {"English UEB Duxbury grade 1", 1, "  the  ", 3, "001e131100", 2, 5, 5, 8, {0, 1, 1, 2, 3, 4, 4, 5}, 6, {{0, 0, 0, 0}, {1, 1, 1, 2}, {2, 3, 3, 3}, {3, 4, 4, 4}, {4, 5, 5, 6}, {5, 7, 7, 7}}},
    {"English UEB Duxbury grade 1", 1, "  the  ", 7, "001e131100", 5, 6, 6, 8, {0, 1, 1, 2, 3, 4, 4, 5}, 6, {{0, 0, 0, 0}, {1, 1, 1, 2}, {2, 3, 3, 3}, {3, 4, 4, 4}, {4, 5, 5, 6}, {5, 7, 7, 7}}},
    {"English UEB Duxbury grade 1", 1, "a  b   c", 0, "010003000009", 0, 7, 7, 9, {0, 1, 2, 2, 3, 4, 4, 5, 6}, 7, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 3}, {3, 4, 4, 4}, {4, 5, 5, 6}, {5, 7, 7, 7}, {6, 8, 8, 8}}},
    {"English UEB Duxbury grade 1", 1, "a  b   c", 4, "010003000009", 3, 6, 6, 9, {0, 1, 2, 2, 3, 4, 4, 5, 6}, 7, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 3}, {3, 4, 4, 4}, {4, 5, 5, 6}, {5, 7, 7, 7}, {6, 8, 8, 8}}},
    {"English UEB Duxbury grade 1", 1, "a  b   c", 8, "010003000009", 6, 7, 7, 9, {0, 1, 2, 2, 3, 4, 4, 5, 6}, 7, {{0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 3}, {3, 4, 4, 4}, {4, 5, 5, 6}, {5, 7, 7, 7}, {6, 8, 8, 8}}},
    {"English UEB Duxbury grade 1", 1, "\303\251", 0, "180c11", 0, 0, 0, 2, {0, 3}, 4, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 1}}},
    {"English UEB Duxbury grade 1", 1, "\303\251", 1, "180c11", 3, 0, 0, 2, {0, 3}, 4, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 1}}},
    {"English UEB Duxbury grade 1", 1, "Hello World", 0, "20131107071500203a15170719", 0, 10, 10, 12, {0, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 13}, 14, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 1, 1}, {3, 2, 2, 2}, {4, 3, 3, 3}, {5, 4, 4, 4}, {6, 5, 5, 5}, {7, 6, 6, 6}, {8, 7, 6, 6}, {9, 7, 7, 7}, {10, 8, 8, 8}, {11, 9, 9, 9}, {12, 10, 10, 10}, {13, 11, 11, 11}}},
    {"English UEB Duxbury grade 1", 1, "Hello World", 5, "20131107071500203a15170719", 6, 9, 9, 12, {0, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 13}, 14, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 1, 1}, {3, 2, 2, 2}, {4, 3, 3, 3}, {5, 4, 4, 4}, {6, 5, 5, 5}, {7, 6, 6, 6}, {8, 7, 6, 6}, {9, 7, 7, 7}, {10, 8, 8, 8}, {11, 9, 9, 9}, {12, 10, 10, 10}, {13, 11, 11, 11}}},
    {"English UEB Duxbury grade 1", 1, "Hello World", 11, "20131107071500203a15170719", 13, 10, 10, 12, {0, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 13}, 14, {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 1, 1, 1}, {3, 2, 2, 2}, {4, 3, 3, 3}, {5, 4, 4, 4}, {6, 5, 5, 5}, {7, 6, 6, 6}, {8, 7, 6, 6}, {9, 7, 7, 7}, {10, 8, 8, 8}, {11, 9, 9, 9}, {12, 10, 10, 10}, {13, 11, 11, 11}}},
    {"English UEB Duxbury grade 1", 1, "", 0, "", 0, 0, 0, 1, {0}, 1, {{0, 0, 0, 0}}},
};
static int failures;
static void check_recorded(size_t r) {
    const Recorded *e = &recorded[r];
    unsigned flags = e->grade ? 0 : BREAD_BRAILLE_COMPUTER;
    if (e->grade) { strcpy(fake_display, e->table); fake_display_grade = e->grade; }
    int tables = fake_table_calls, forwards = fake_forward_calls, good = 1;
    /* The object: 2 calls, 1 for empty text. */
    BreadBraille *b = braille(e->text, flags, e->cursor);
    size_t count = 0; const uint8_t *cells = bread_app_braille_cells(b, &count);
    char hex[2 * 64 + 1] = "";
    for (size_t c = 0; c < count && c < 64; c++) snprintf(hex + 2 * c, 3, "%02x", cells[c]);
    good = b && !strcmp(hex, e->cells) && bread_app_braille_cursor_cell(b) == e->cursor_cell &&
           bread_app_braille_grade(b) == e->grade && bread_app_braille_exact(b) == 1 &&
           bread_app_braille_length(b) + 1 == e->cell_of_count && fake_table_calls == tables + 1 &&
           fake_forward_calls == forwards + (*e->text ? 1 : 0);
    /* cell_of over every index, in order, then one past the end. */
    int calls = fake_forward_calls;
    for (size_t t = 0; good && t < e->cell_of_count; t++) good = bread_app_braille_cell_of(b, t) == e->cell_of[t];
    good = good && bread_app_braille_cell_of(b, e->cell_of_count) == -1 && fake_forward_calls - calls == e->cell_of_calls;
    bread_app_braille_free(b);
    /* text_of over every cell of a fresh object, in order, then one past the last. */
    b = good ? braille(e->text, flags, e->cursor) : NULL;
    calls = fake_forward_calls;
    good = good && b && e->text_of_count == count + 1;
    for (size_t k = 0; good && k < e->text_of_count; k++) {
        size_t first = SIZE_MAX, last = SIZE_MAX;
        good = bread_app_braille_text_of(b, (size_t)e->text_of[k][0], &first, &last) == e->text_of[k][1] &&
               first == (size_t)e->text_of[k][2] && last == (size_t)e->text_of[k][3];
    }
    good = good && bread_app_braille_text_of(b, count + 1, NULL, NULL) == -1 && fake_forward_calls - calls == e->text_of_calls;
    bread_app_braille_free(b);
    if (!good) { fprintf(stderr, "recorded case %zu (%s, \"%s\", cursor %zu) differs\n", r, e->table, e->text, e->cursor); failures++; }
}

int main(void) {
    app.native = (BrtRuntime *)1; app.translation = bread_translation_open(); assert(app.translation);
    BreadBraille *b; size_t count, first, last; int calls;

    /* Computer braille: one forwardW gives the whole map (its trailing junk entry unread), so no
       position costs a call. A non-ASCII character is an 8-cell escape. */
    reset();
    b = braille("ab \xc3\xa9", BREAD_BRAILLE_COMPUTER, 1);
    assert(b && fake_forward_calls == 1 && fake_table_calls == 1 && fake_last_cursor == 1);
    const uint8_t *cells = bread_app_braille_cells(b, &count);
    assert(count == 11 && cells[0] == 0x01 && cells[1] == 0x03 && cells[2] == 0 && cells[3] == 0x04 && cells[10] == 0x04);
    assert(bread_app_braille_length(b) == 4 && bread_app_braille_cursor_cell(b) == 1);
    assert(bread_app_braille_grade(b) == 0 && bread_app_braille_exact(b) == 1 && bread_app_braille_revision(b) == 42);
    cells_of(b, (const long[]){0, 1, 2, 3, 11});
    /* Cell 5 is inside the 8 cells of the e acute: its group is index 3, and the first index at or
       after it is the end. */
    assert(bread_app_braille_text_of(b, 5, &first, &last) == 4 && first == 3 && last == 3);
    assert(bread_app_braille_text_of(b, 3, &first, &last) == 3 && first == 3 && last == 3);
    assert(bread_app_braille_text_of(b, 11, &first, &last) == 4 && first == 4 && last == 4);
    assert(fake_forward_calls == 1);
    bread_app_braille_free(b);

    /* Grade 2 "standing" is st-and-ing, three cells: positions 0/0/1/1/1/2/2/2 and the end 3. The
       cursor's cell comes with the translation; each other index costs one call, once. */
    reset(); fake_forward_calls = 0;
    b = braille("standing", 0, 4);
    cells = bread_app_braille_cells(b, &count);
    assert(b && count == 3 && cells[0] == 0x0c && cells[1] == 0x2f && cells[2] == 0x2c);
    assert(bread_app_braille_grade(b) == 2 && bread_app_braille_cursor_cell(b) == 1 && fake_forward_calls == 1);
    assert(bread_app_braille_cell_of(b, 4) == 1 && bread_app_braille_cell_of(b, 0) == 0 &&
           bread_app_braille_cell_of(b, 8) == 3 && fake_forward_calls == 1);
    cells_of(b, (const long[]){0, 0, 1, 1, 1, 2, 2, 2, 3});
    assert(fake_forward_calls == 7);          /* indices 1, 2, 3, 5, 6, 7 */
    cells_of(b, (const long[]){0, 0, 1, 1, 1, 2, 2, 2, 3});
    assert(fake_forward_calls == 7);
    assert(bread_app_braille_cell_of(b, 9) == -1 && strstr(bread_app_error(), "out of range"));
    bread_app_braille_free(b);

    /* text_of by binary search: the first index whose cell is at least CELL, and the cell's group. */
    reset(); fake_forward_calls = 0;
    b = braille("standing", 0, 0);
    assert(b && fake_forward_calls == 1 && bread_app_braille_cursor_cell(b) == 0);
    assert(bread_app_braille_text_of(b, 1, &first, &last) == 2 && first == 2 && last == 4);
    assert(fake_forward_calls == 6);          /* 4, 2, 1 for cell 1; 6, 5 for the group's end */
    calls = fake_forward_calls;
    assert(bread_app_braille_text_of(b, 0, &first, &last) == 0 && first == 0 && last == 1 && fake_forward_calls == calls);
    assert(bread_app_braille_text_of(b, 2, &first, &last) == 5 && first == 5 && last == 7 && fake_forward_calls == calls + 1);
    assert(bread_app_braille_text_of(b, 3, &first, &last) == 8 && first == 8 && last == 8);
    assert(bread_app_braille_text_of(b, 1, NULL, NULL) == 2);
    assert(bread_app_braille_text_of(b, 4, &first, &last) == -1 && strstr(bread_app_error(), "out of range"));
    calls = fake_forward_calls;
    for (size_t c = 0; c <= 3; c++) assert(bread_app_braille_text_of(b, c, &first, &last) >= 0);
    assert(fake_forward_calls == calls);
    bread_app_braille_free(b);

    /* The validity quirk: a cursor inside "the" (cell 0) is unflagged, and is cell 0. */
    reset();
    b = braille("the cat", 0, 2);
    assert(b && bread_app_braille_cursor_cell(b) == 0);
    cells = bread_app_braille_cells(b, &count);
    assert(count == 5 && cells[0] == 0x2e && cells[1] == 0);
    cells_of(b, (const long[]){0, 0, 0, 1, 2, 3, 4, 5});
    bread_app_braille_free(b);

    /* Collapsed whitespace, as on the firmware: 2 spaces are 1 cell and 3 are 2, so cells and
       characters differ. The extra space of a run of 2 before text joins the group after it (with
       the grade 1 indicator of a lone b); that of a run of 3, or of a run at the end, the space
       before it. */
    b = braille("a  b   c", 0, 3);
    assert(b && bread_app_braille_cursor_cell(b) == 2);
    cells = bread_app_braille_cells(b, &count);
    assert(count == 8 && cells[2] == 0x30 && cells[3] == 0x03 && cells[6] == 0x30);
    cells_of(b, (const long[]){0, 1, 2, 2, 4, 5, 5, 6, 8});
    assert(bread_app_braille_text_of(b, 1, &first, &last) == 1 && first == 1 && last == 1);
    assert(bread_app_braille_text_of(b, 2, &first, &last) == 2 && first == 2 && last == 3);
    assert(bread_app_braille_text_of(b, 3, &first, &last) == 4 && first == 2 && last == 3);
    assert(bread_app_braille_text_of(b, 5, &first, &last) == 5 && first == 5 && last == 6);
    bread_app_braille_free(b);
    b = braille("  the  ", 0, 0);
    bread_app_braille_cells(b, &count); assert(b && count == 3);
    cells_of(b, (const long[]){0, 1, 1, 1, 1, 2, 2, 3});
    assert(bread_app_braille_text_of(b, 1, &first, &last) == 1 && first == 1 && last == 4);
    bread_app_braille_free(b);

    /* Every case recorded on the firmware (the bread_app_braille 0.3-6 verification). */
    for (size_t r = 0; r < sizeof recorded / sizeof *recorded; r++) check_recorded(r);
    assert(!failures);
    reset();

    /* Capital and number signs belong to the character they introduce: a routing key on either
       sign, or on the letter after them, is that character; the index returned is the next one. */
    b = braille("ABC def", 0, 1);
    bread_app_braille_cells(b, &count);
    assert(b && count == 9 && bread_app_braille_cursor_cell(b) == 3);
    for (size_t c = 0; c < 3; c++) assert(bread_app_braille_text_of(b, c, &first, &last) == (c ? 1 : 0) && first == 0 && last == 0);
    assert(bread_app_braille_text_of(b, 3, &first, &last) == 1 && first == 1 && last == 1);
    bread_app_braille_free(b);
    b = braille("12 34", 0, 3);
    assert(b && bread_app_braille_cursor_cell(b) == 4);
    cells_of(b, (const long[]){0, 2, 3, 4, 6, 7});
    bread_app_braille_free(b);

    /* Grade 1 reports its grade; computer braille is asked for by flag, whatever the display. */
    fake_display_grade = 1; strcpy(fake_display, "English UEB Duxbury grade 1");
    b = braille("standing", 0, 0);
    bread_app_braille_cells(b, &count); assert(b && count == 8 && bread_app_braille_grade(b) == 1);
    bread_app_braille_free(b);
    reset();

    /* The cursor is clamped to 0..length and never sent negative. */
    fake_bad_cursors = 0;
    b = braille("standing", 0, SIZE_MAX);
    assert(b && fake_last_cursor == 8 && bread_app_braille_cursor_cell(b) == 3);
    bread_app_braille_free(b);
    b = braille("standing", 0, (size_t)INT32_MAX + 5);
    assert(b && fake_last_cursor == 8); bread_app_braille_free(b);
    b = braille("standing", 0, 9); assert(b && fake_last_cursor == 8); bread_app_braille_free(b);
    b = braille("standing", 0, 0); assert(b && fake_last_cursor == 0); bread_app_braille_free(b);
    {
        char table[256]; int grade = -1; uint32_t input[3] = {'a', 'b', 'c'}; int32_t map[4]; unsigned char valid[4];
        uint8_t *out; size_t n;
        assert(bread_translation_table(app.translation, 0, table, &grade) && grade == 2);
        assert(bread_translation_forward_map(app.translation, table, input, 3, SIZE_MAX, &out, &n, map, valid));
        assert(fake_last_cursor == 3 && n == 3 && map[3] == 3 && valid[3]); free(out);
    }
    /* Every existing path sends cursor 0: frame text, typed cells and cells back-translated. */
    {
        unsigned char *out; size_t n; uint32_t text[8];
        assert(bread_translation_forward(app.translation, "the cat", 0, &out, &n) && n == 5 && fake_last_cursor == 0); free(out);
        assert(bread_app_backtranslate(&app, 0x01, text, 8) == 1 && fake_last_cursor == 0);
        assert(bread_app_backtranslate_cells(&app, (const uint8_t[]){1, 2, 3}, 3, 0, text, 8) == 3 && fake_last_cursor == 0);
        assert(bread_app_backtranslate_cells(&app, (const uint8_t[]){1, 2}, 2, 1, text, 8) == 2 && fake_last_cursor == 0);
        assert(fake_back_calls == 3);
    }
    assert(fake_bad_cursors == 0);

    /* Empty text: no conversion, the end is cell 0. */
    calls = fake_forward_calls;
    b = braille("", 0, 5);
    assert(b && fake_forward_calls == calls && bread_app_braille_length(b) == 0 && bread_app_braille_cursor_cell(b) == 0);
    assert(bread_app_braille_cells(b, &count) && count == 0 && bread_app_braille_cell_of(b, 0) == 0);
    assert(bread_app_braille_text_of(b, 0, &first, &last) == 0 && first == 0 && last == 0);
    bread_app_braille_free(b);

    /* Failures. A translator that names no table, or one it does not know (empty reply, id ""). */
    strcpy(fake_display, "");
    calls = fake_forward_calls;
    assert(!braille("abc", 0, 0) && strstr(bread_app_error(), "no table") && fake_forward_calls == calls);
    assert(!braille("", 0, 0));
    strcpy(fake_display, "No such table");
    assert(!braille("abc", 0, 0) && strstr(bread_app_error(), "translation failed"));
    reset();
    /* A map shorter than length + 1. */
    fake_short_map = 1;
    assert(!braille("abc", 0, 1) && !braille("abc", BREAD_BRAILLE_COMPUTER, 1));
    reset();
    /* Cells that change between calls for one object: that call fails, and so does every later
       one, cached or not. */
    b = braille("standing", 0, 4); assert(b);
    fake_change_after = fake_forward_calls;
    assert(bread_app_braille_cell_of(b, 2) == -1 && strstr(bread_app_error(), "changed"));
    assert(bread_app_braille_cell_of(b, 4) == -1 && strstr(bread_app_error(), "inconsistent"));
    assert(bread_app_braille_text_of(b, 1, &first, &last) == -1);
    bread_app_braille_free(b);
    reset();
    /* Positions that are not monotone: a later call, the first call, or the whole map. */
    b = braille("standing", 0, 4); assert(b);
    fake_lie_at = 6; fake_lie_value = 0;
    assert(bread_app_braille_cell_of(b, 6) == -1 && strstr(bread_app_error(), "monotone"));
    assert(bread_app_braille_cell_of(b, 0) == -1);
    bread_app_braille_free(b);
    fake_lie_at = 4; fake_lie_value = 5;
    assert(!braille("standing", 0, 4) && strstr(bread_app_error(), "monotone"));
    fake_lie_at = 1; fake_lie_value = 3;
    assert(!braille("abcd", BREAD_BRAILLE_COMPUTER, 1) && strstr(bread_app_error(), "monotone"));
    fake_lie_at = 0; fake_lie_value = 1;
    assert(!braille("abcd", 0, 0) && strstr(bread_app_error(), "cell 0"));
    reset();
    /* Text: valid UTF-8 without NUL, at most 65536 bytes (exactly that is accepted). */
    assert(!braille("a\xff", 0, 0) && strstr(bread_app_error(), "UTF-8"));
    assert(!bread_app_braille(&app, "a\0b", 3, 0, 0) && strstr(bread_app_error(), "NUL"));
    char *huge = malloc(65537); memset(huge, 'a', 65537);
    assert(!bread_app_braille(&app, huge, 65537, 0, 0) && strstr(bread_app_error(), "65536"));
    b = bread_app_braille(&app, huge, 65536, BREAD_BRAILLE_COMPUTER, 70000);
    assert(b && bread_app_braille_length(b) == 65536 && bread_app_braille_cursor_cell(b) == 65536);
    assert(bread_app_braille_cell_of(b, 40000) == 40000);
    bread_app_braille_free(b); free(huge);
    assert(!bread_app_braille(&app, "a", 1, 2, 0) && !bread_app_braille(NULL, "a", 1, 0, 0) &&
           !bread_app_braille(&app, NULL, 1, 0, 0));
    /* NULL objects. */
    assert(bread_app_braille_cell_of(NULL, 0) == -1 && bread_app_braille_text_of(NULL, 0, NULL, NULL) == -1);
    assert(!bread_app_braille_cells(NULL, &count) && count == 0 && bread_app_braille_grade(NULL) == -1);
    bread_app_braille_free(NULL);
    assert(fake_bad_cursors == 0);

    bread_translation_close(app.translation);
    puts("app braille tests passed");
    return 0;
}
'''


@unittest.skipUnless(os.name == 'posix' and shutil.which('gcc') and shutil.which('nm'), 'requires Linux C toolchain')
class AppBraille(unittest.TestCase):
    def test_positions_clamping_calls_and_errors(self):
        sdk = ROOT / 'runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            temporary = Path(temporary)
            flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', *sanitizers.flags()]
            fake, library = temporary / 'fake-dbus.c', temporary / 'libdbus-1.so.3'
            fake.write_text(FAKE_DBUS)
            subprocess.run(['gcc', *flags, *DBUS, '-fPIC', '-shared', '-Wl,-soname,libdbus-1.so.3',
                            str(fake), '-o', str(library)], check=True)
            source, binary = temporary / 'braille.c', temporary / 'braille'
            source.write_text(PROGRAM)
            objects = []
            for name, path in (('braille.o', source), ('view.o', sdk / 'view.c'),
                               ('translation.o', sdk / 'translation.c')):
                objects.append(temporary / name)
                subprocess.run(['gcc', *flags, '-I' + str(sdk), *DBUS, '-c', str(path), '-o', str(objects[-1])],
                               check=True)
            undefined = subprocess.run(['nm', '-u', str(objects[0])], capture_output=True, text=True,
                                       check=True).stdout.split()
            stubs = temporary / 'stubs.c'
            stubs.write_text('#include <stdlib.h>\n' + ''.join(
                f'void {name}(void) {{ abort(); }}\n' for name in undefined if name.startswith(('brt_', 'bread_picker_', 'bread_device_'))))
            # Linked against the fake, so translation.c's dlopen("libdbus-1.so.3") finds it loaded.
            subprocess.run(['gcc', *sanitizers.flags(), *map(str, objects), str(stubs), str(library),
                            '-ldl', '-Wl,-rpath,' + str(temporary), '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=120,
                                    env=sanitizers.ENVIRONMENT)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('app braille tests passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
