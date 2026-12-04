/* iconv: conversions between Unicode encodings and a few single-byte
 * character sets, through code points. See <iconv.h> for the list. */
#include <iconv.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    ENC_UTF8, ENC_UTF16, ENC_UTF16LE, ENC_UTF16BE, ENC_UTF32, ENC_UTF32LE, ENC_UTF32BE,
    ENC_UCS2, ENC_UCS2LE, ENC_UCS2BE, ENC_UCS4, ENC_UCS4LE, ENC_UCS4BE,
    ENC_ASCII, ENC_LATIN1, ENC_LATIN9, ENC_CP1252
};

enum { ORDER_UNKNOWN, ORDER_LE, ORDER_BE };

typedef struct {
    int from, to;
    int from_order;    /* UTF-16/UTF-32 input: byte order from the BOM */
    int bom_written;   /* UTF-16/UTF-32 output: BOM already written */
    int translit, ignore;
} conv_t;

static const struct { const char* name; int enc; } g_names[] = {
    { "UTF8", ENC_UTF8 },
    { "UTF16", ENC_UTF16 }, { "UTF16LE", ENC_UTF16LE }, { "UTF16BE", ENC_UTF16BE },
    { "UTF32", ENC_UTF32 }, { "UTF32LE", ENC_UTF32LE }, { "UTF32BE", ENC_UTF32BE },
    { "UCS2", ENC_UCS2 }, { "UCS2LE", ENC_UCS2LE }, { "UCS2BE", ENC_UCS2BE },
    { "UCS4", ENC_UCS4 }, { "UCS4LE", ENC_UCS4LE }, { "UCS4BE", ENC_UCS4BE },
    { "WCHART", ENC_UCS4LE },
    { "ASCII", ENC_ASCII }, { "USASCII", ENC_ASCII }, { "ANSIX341968", ENC_ASCII },
    { "ISO646US", ENC_ASCII }, { "646", ENC_ASCII }, { "CSASCII", ENC_ASCII },
    { "ISO88591", ENC_LATIN1 }, { "LATIN1", ENC_LATIN1 }, { "L1", ENC_LATIN1 },
    { "CP819", ENC_LATIN1 }, { "IBM819", ENC_LATIN1 }, { "CSISOLATIN1", ENC_LATIN1 },
    { "ISO885915", ENC_LATIN9 }, { "LATIN9", ENC_LATIN9 }, { "LATIN0", ENC_LATIN9 },
    { "WINDOWS1252", ENC_CP1252 }, { "CP1252", ENC_CP1252 }, { "MSANSI", ENC_CP1252 },
};

/* Windows-1252 0x80-0x9F; 0 marks the five unassigned bytes. */
static const uint16_t g_cp1252_high[32] = {
    0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
    0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178,
};

/* ISO-8859-15 differs from ISO-8859-1 in these eight positions. */
static const struct { uint8_t byte; uint16_t cp; } g_latin9[8] = {
    { 0xA4, 0x20AC }, { 0xA6, 0x0160 }, { 0xA8, 0x0161 }, { 0xB4, 0x017D },
    { 0xB8, 0x017E }, { 0xBC, 0x0152 }, { 0xBD, 0x0153 }, { 0xBE, 0x0178 },
};

/* Looks up NAME (up to the first '/'), ignoring case and "-_.:". */
static int lookup(const char* name, size_t len) {
    char key[24];
    size_t k = 0;
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        if (c == '-' || c == '_' || c == '.' || c == ':') continue;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (k + 1 >= sizeof(key)) return -1;
        key[k++] = c;
    }
    key[k] = '\0';
    if (k == 0) return ENC_UTF8;   /* "": the locale's encoding */
    for (size_t i = 0; i < sizeof(g_names) / sizeof(g_names[0]); i++)
        if (strcmp(key, g_names[i].name) == 0) return g_names[i].enc;
    return -1;
}

/* Upper-cases a //SUFFIX word for comparison. */
static int suffix_is(const char* s, size_t len, const char* word) {
    if (strlen(word) != len) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (c != word[i]) return 0;
    }
    return 1;
}

iconv_t iconv_open(const char* tocode, const char* fromcode) {
    if (!tocode || !fromcode) { errno = EINVAL; return (iconv_t)-1; }
    const char* to_slash = strchr(tocode, '/');
    const char* from_slash = strchr(fromcode, '/');
    int to = lookup(tocode, to_slash ? (size_t)(to_slash - tocode) : strlen(tocode));
    int from = lookup(fromcode, from_slash ? (size_t)(from_slash - fromcode) : strlen(fromcode));
    if (to < 0 || from < 0) { errno = EINVAL; return (iconv_t)-1; }

    conv_t* cd = calloc(1, sizeof(*cd));
    if (!cd) { errno = ENOMEM; return (iconv_t)-1; }
    cd->to = to;
    cd->from = from;
    /* Suffixes: "//TRANSLIT", "//IGNORE", "//TRANSLIT//IGNORE", ... */
    for (const char* p = to_slash; p && *p; ) {
        while (*p == '/') p++;
        const char* end = p;
        while (*end && *end != '/') end++;
        if (suffix_is(p, (size_t)(end - p), "TRANSLIT")) cd->translit = 1;
        else if (suffix_is(p, (size_t)(end - p), "IGNORE")) cd->ignore = 1;
        p = end;
    }
    return (iconv_t)cd;
}

int iconv_close(iconv_t cd) {
    if (cd == (iconv_t)-1 || !cd) { errno = EBADF; return -1; }
    free(cd);
    return 0;
}

#define NO_CHAR 0xFFFFFFFFu

static uint32_t get16(const unsigned char* p, int le) {
    return le ? (uint32_t)(p[0] | (p[1] << 8)) : (uint32_t)((p[0] << 8) | p[1]);
}

static uint32_t get32(const unsigned char* p, int le) {
    return le ? ((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24))
              : (((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3]);
}

/* Decodes one character from IN (LEN > 0 bytes). Returns the bytes used,
 * with *CP = NO_CHAR for a byte order mark, or -EINVAL (incomplete) or
 * -EILSEQ (invalid). */
static int decode(conv_t* cd, const unsigned char* in, size_t len, uint32_t* cp) {
    switch (cd->from) {
    case ENC_UTF8: {
        unsigned char c = in[0];
        int n;
        uint32_t v, min;
        if (c < 0x80) { *cp = c; return 1; }
        if (c >= 0xC2 && c <= 0xDF) { n = 2; v = c & 0x1F; min = 0x80; }
        else if (c >= 0xE0 && c <= 0xEF) { n = 3; v = c & 0x0F; min = 0x800; }
        else if (c >= 0xF0 && c <= 0xF4) { n = 4; v = c & 0x07; min = 0x10000; }
        else return -EILSEQ;
        for (int i = 1; i < n; i++) {
            if ((size_t)i >= len) return -EINVAL;
            if ((in[i] & 0xC0) != 0x80) return -EILSEQ;
            v = (v << 6) | (in[i] & 0x3F);
        }
        if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return -EILSEQ;
        *cp = v;
        return n;
    }
    case ENC_UTF16: case ENC_UTF16LE: case ENC_UTF16BE:
    case ENC_UCS2: case ENC_UCS2LE: case ENC_UCS2BE: {
        if (len < 2) return -EINVAL;
        int le;
        if (cd->from == ENC_UTF16) {
            if (cd->from_order == ORDER_UNKNOWN) {
                if (in[0] == 0xFE && in[1] == 0xFF) { cd->from_order = ORDER_BE; *cp = NO_CHAR; return 2; }
                if (in[0] == 0xFF && in[1] == 0xFE) { cd->from_order = ORDER_LE; *cp = NO_CHAR; return 2; }
                cd->from_order = ORDER_BE;
            }
            le = cd->from_order == ORDER_LE;
        } else {
            le = cd->from == ENC_UTF16LE || cd->from == ENC_UCS2 || cd->from == ENC_UCS2LE;
        }
        uint32_t u = get16(in, le);
        if (u < 0xD800 || u > 0xDFFF) { *cp = u; return 2; }
        if (cd->from >= ENC_UCS2 || u >= 0xDC00) return -EILSEQ;   /* UCS-2, or a lone low surrogate */
        if (len < 4) return -EINVAL;
        uint32_t lo = get16(in + 2, le);
        if (lo < 0xDC00 || lo > 0xDFFF) return -EILSEQ;
        *cp = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
        return 4;
    }
    case ENC_UTF32: case ENC_UTF32LE: case ENC_UTF32BE:
    case ENC_UCS4: case ENC_UCS4LE: case ENC_UCS4BE: {
        if (len < 4) return -EINVAL;
        int le;
        if (cd->from == ENC_UTF32) {
            if (cd->from_order == ORDER_UNKNOWN) {
                if (in[0] == 0 && in[1] == 0 && in[2] == 0xFE && in[3] == 0xFF) {
                    cd->from_order = ORDER_BE; *cp = NO_CHAR; return 4;
                }
                if (in[0] == 0xFF && in[1] == 0xFE && in[2] == 0 && in[3] == 0) {
                    cd->from_order = ORDER_LE; *cp = NO_CHAR; return 4;
                }
                cd->from_order = ORDER_BE;
            }
            le = cd->from_order == ORDER_LE;
        } else {
            le = cd->from == ENC_UTF32LE || cd->from == ENC_UCS4LE;
        }
        uint32_t v = get32(in, le);
        if (v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return -EILSEQ;
        *cp = v;
        return 4;
    }
    case ENC_ASCII:
        if (in[0] >= 0x80) return -EILSEQ;
        *cp = in[0];
        return 1;
    case ENC_LATIN1:
        *cp = in[0];
        return 1;
    case ENC_LATIN9:
        *cp = in[0];
        for (int i = 0; i < 8; i++)
            if (g_latin9[i].byte == in[0]) *cp = g_latin9[i].cp;
        return 1;
    case ENC_CP1252:
        if (in[0] >= 0x80 && in[0] < 0xA0) {
            if (!g_cp1252_high[in[0] - 0x80]) return -EILSEQ;
            *cp = g_cp1252_high[in[0] - 0x80];
        } else {
            *cp = in[0];
        }
        return 1;
    }
    return -EILSEQ;
}

static void put16(unsigned char* p, uint32_t v, int le) {
    if (le) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
    else { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }
}

static void put32(unsigned char* p, uint32_t v, int le) {
    for (int i = 0; i < 4; i++) p[le ? i : 3 - i] = (unsigned char)(v >> (8 * i));
}

/* Encodes CP into OUT (ROOM bytes). Returns the bytes written, or -E2BIG,
 * or -EILSEQ when the target cannot represent CP. */
static int encode(conv_t* cd, uint32_t cp, unsigned char* out, size_t room) {
    switch (cd->to) {
    case ENC_UTF8:
        if (cp < 0x80) { if (room < 1) return -E2BIG; out[0] = (unsigned char)cp; return 1; }
        if (cp < 0x800) {
            if (room < 2) return -E2BIG;
            out[0] = (unsigned char)(0xC0 | (cp >> 6));
            out[1] = (unsigned char)(0x80 | (cp & 0x3F));
            return 2;
        }
        if (cp < 0x10000) {
            if (room < 3) return -E2BIG;
            out[0] = (unsigned char)(0xE0 | (cp >> 12));
            out[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
            out[2] = (unsigned char)(0x80 | (cp & 0x3F));
            return 3;
        }
        if (room < 4) return -E2BIG;
        out[0] = (unsigned char)(0xF0 | (cp >> 18));
        out[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (unsigned char)(0x80 | (cp & 0x3F));
        return 4;
    case ENC_UTF16: case ENC_UTF16LE: case ENC_UTF16BE:
    case ENC_UCS2: case ENC_UCS2LE: case ENC_UCS2BE: {
        int le = cd->to != ENC_UTF16BE && cd->to != ENC_UCS2BE;
        int bom = cd->to == ENC_UTF16 && !cd->bom_written ? 2 : 0;
        int units = cp >= 0x10000 ? 2 : 1;
        if (units == 2 && cd->to >= ENC_UCS2) return -EILSEQ;
        if (room < (size_t)(bom + 2 * units)) return -E2BIG;
        if (bom) { put16(out, 0xFEFF, le); cd->bom_written = 1; }
        if (units == 1) {
            put16(out + bom, cp, le);
        } else {
            put16(out + bom, 0xD800 + ((cp - 0x10000) >> 10), le);
            put16(out + bom + 2, 0xDC00 + ((cp - 0x10000) & 0x3FF), le);
        }
        return bom + 2 * units;
    }
    case ENC_UTF32: case ENC_UTF32LE: case ENC_UTF32BE:
    case ENC_UCS4: case ENC_UCS4LE: case ENC_UCS4BE: {
        int le = cd->to == ENC_UTF32 || cd->to == ENC_UTF32LE || cd->to == ENC_UCS4LE;
        int bom = cd->to == ENC_UTF32 && !cd->bom_written ? 4 : 0;
        if (room < (size_t)(bom + 4)) return -E2BIG;
        if (bom) { put32(out, 0xFEFF, le); cd->bom_written = 1; }
        put32(out + bom, cp, le);
        return bom + 4;
    }
    case ENC_ASCII: case ENC_LATIN1: case ENC_LATIN9: case ENC_CP1252: {
        int byte = -1;
        if (cp < 0x80) byte = (int)cp;
        else if (cd->to == ENC_LATIN1) { if (cp < 0x100) byte = (int)cp; }
        else if (cd->to == ENC_LATIN9) {
            if (cp < 0x100) byte = (int)cp;
            for (int i = 0; i < 8; i++) {
                if (g_latin9[i].byte == cp) byte = -1;   /* replaced in Latin-9 */
                if (g_latin9[i].cp == cp) byte = g_latin9[i].byte;
            }
        } else if (cd->to == ENC_CP1252) {
            if (cp >= 0xA0 && cp < 0x100) byte = (int)cp;
            for (int i = 0; i < 32; i++)
                if (g_cp1252_high[i] == cp) byte = 0x80 + i;
        }
        if (byte < 0) return -EILSEQ;
        if (room < 1) return -E2BIG;
        out[0] = (unsigned char)byte;
        return 1;
    }
    }
    return -EILSEQ;
}

/* Bytes to skip over an invalid input sequence with //IGNORE. */
static size_t unit_size(int enc) {
    if (enc >= ENC_UTF16 && enc <= ENC_UTF16BE) return 2;
    if (enc >= ENC_UCS2 && enc <= ENC_UCS2BE) return 2;
    if ((enc >= ENC_UTF32 && enc <= ENC_UTF32BE) || (enc >= ENC_UCS4 && enc <= ENC_UCS4BE)) return 4;
    return 1;
}

size_t iconv(iconv_t handle, char** inbuf, size_t* inbytesleft, char** outbuf, size_t* outbytesleft) {
    if (handle == (iconv_t)-1 || !handle) { errno = EBADF; return (size_t)-1; }
    conv_t* cd = (conv_t*)handle;

    if (!inbuf || !*inbuf) {
        /* Return to the initial state; no encoder here holds pending output. */
        cd->from_order = ORDER_UNKNOWN;
        cd->bom_written = 0;
        return 0;
    }
    if (!inbytesleft || !outbuf || !*outbuf || !outbytesleft) { errno = EINVAL; return (size_t)-1; }

    size_t irreversible = 0;
    while (*inbytesleft > 0) {
        const unsigned char* in = (const unsigned char*)*inbuf;
        uint32_t cp = 0;
        int n = decode(cd, in, *inbytesleft, &cp);
        if (n == -EINVAL) { errno = EINVAL; return (size_t)-1; }
        if (n == -EILSEQ) {
            if (!cd->ignore) { errno = EILSEQ; return (size_t)-1; }
            size_t skip = unit_size(cd->from);
            if (skip > *inbytesleft) skip = *inbytesleft;
            *inbuf += skip;
            *inbytesleft -= skip;
            irreversible++;
            continue;
        }
        if (cp != NO_CHAR) {
            int m = encode(cd, cp, (unsigned char*)*outbuf, *outbytesleft);
            if (m == -EILSEQ) {
                if (cd->translit) {
                    m = encode(cd, '?', (unsigned char*)*outbuf, *outbytesleft);
                    if (m >= 0) irreversible++;
                } else if (cd->ignore) {
                    m = 0;
                    irreversible++;
                } else {
                    errno = EILSEQ;
                    return (size_t)-1;
                }
            }
            if (m == -E2BIG) { errno = E2BIG; return (size_t)-1; }
            *outbuf += m;
            *outbytesleft -= (size_t)m;
        }
        *inbuf += n;
        *inbytesleft -= (size_t)n;
    }
    return irreversible;
}
