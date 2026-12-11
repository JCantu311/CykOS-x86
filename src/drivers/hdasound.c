#include "module.h"
#include "cykastd.h"
#include "pci.h"
#include "paging.h"

/*
 * Intel High Definition Audio playback driver.
 *
 * Brings up the controller, talks to the codec through the CORB/RIRB command
 * rings (falling back to the immediate command registers), routes every
 * usable output pin (speaker, line out, headphones) to a DAC, and plays a
 * looping DMA buffer of signed 16-bit stereo PCM.
 *
 * The driver is polled: each call that touches the stream reads the DMA
 * position (LPIB), clears the part of the buffer that has already played and
 * reports how much room there is. If nobody writes for a while the DMA engine
 * simply plays silence.
 */

/* Controller registers */
#define HDA_GCAP      0x00
#define HDA_GCTL      0x08
#define HDA_STATESTS  0x0E
#define HDA_INTCTL    0x20
#define HDA_CORBLBASE 0x40
#define HDA_CORBUBASE 0x44
#define HDA_CORBWP    0x48
#define HDA_CORBRP    0x4A
#define HDA_CORBCTL   0x4C
#define HDA_CORBSIZE  0x4E
#define HDA_RIRBLBASE 0x50
#define HDA_RIRBUBASE 0x54
#define HDA_RIRBWP    0x58
#define HDA_RINTCNT   0x5A
#define HDA_RIRBCTL   0x5C
#define HDA_RIRBSTS   0x5D
#define HDA_RIRBSIZE  0x5E
#define HDA_ICOI      0x60
#define HDA_ICII      0x64
#define HDA_ICIS      0x68

/* Stream descriptor registers (offsets from the descriptor base) */
#define SD_CTL   0x00
#define SD_STS   0x03
#define SD_LPIB  0x04
#define SD_CBL   0x08
#define SD_LVI   0x0C
#define SD_FMT   0x12
#define SD_BDPL  0x18
#define SD_BDPU  0x1C

/* Widget types */
#define WT_AUDIO_OUT 0x0
#define WT_AUDIO_IN  0x1
#define WT_MIXER     0x2
#define WT_SELECTOR  0x3
#define WT_PIN       0x4

#define HDA_BUFFER_BYTES 65536u
#define HDA_BDL_ENTRIES  4u
#define HDA_STREAM_TAG   1u
#define HDA_LEAD_BYTES   1024u
#define HDA_GUARD_BYTES  2048u
#define HDA_MAX_NODES    128u
#define HDA_MAX_CONN     16u
#define HDA_MAX_DACS     8u

typedef struct {
    unsigned char type;
    unsigned char nconn;
    unsigned char conn[HDA_MAX_CONN];
    unsigned int caps;
    unsigned int pincaps;
    unsigned int amp_out;
    unsigned int amp_in;
} hda_node_t;

static volatile unsigned char* g_mmio;
static volatile unsigned int* g_corb;
static volatile unsigned int* g_rirb;
static unsigned int g_corb_entries;
static unsigned int g_rirb_entries;
static unsigned int g_corb_wp;
static unsigned int g_rirb_rp;
static int g_use_immediate;
static unsigned int g_codec;
static unsigned int g_afg;
static hda_node_t g_nodes[HDA_MAX_NODES];
static unsigned char g_dacs[HDA_MAX_DACS];
static unsigned int g_dac_count;
static unsigned int g_rates;          /* supported-rate bits of the DACs */
static unsigned int g_sd;             /* output stream descriptor offset */
static unsigned char* g_buffer;       /* DMA ring */
static volatile unsigned int* g_bdl;
static unsigned int g_format;
static unsigned int g_rate;
static int g_ready;
static int g_running;
static int g_app_stream;              /* an application has the stream open */
static unsigned int g_write_pos;
/* Nothing written since the stream started or last ran dry: the ring holds
 * only the silent lead, so the stream API reports nothing queued. */
static int g_stream_empty;
static unsigned int g_last_pos;
static unsigned int g_last_poll_ms;
static unsigned int g_volume = 80;    /* 0-100 */

// ---------------------------------------------------------------------------
// Register and memory helpers
// ---------------------------------------------------------------------------

static inline unsigned char r8(unsigned int reg) { return *(volatile unsigned char*)(g_mmio + reg); }
static inline unsigned short r16(unsigned int reg) { return *(volatile unsigned short*)(g_mmio + reg); }
static inline unsigned int r32(unsigned int reg) { return *(volatile unsigned int*)(g_mmio + reg); }
static inline void w8(unsigned int reg, unsigned char v) { *(volatile unsigned char*)(g_mmio + reg) = v; }
static inline void w16(unsigned int reg, unsigned short v) { *(volatile unsigned short*)(g_mmio + reg) = v; }
static inline void w32(unsigned int reg, unsigned int v) { *(volatile unsigned int*)(g_mmio + reg) = v; }

/* Allocated once at boot: the heap is identity mapped, so the address is
 * also the bus address the controller uses for DMA. */
static void* alloc_dma(unsigned int bytes, unsigned int align) {
    unsigned int raw = (unsigned int)malloc(bytes + align);
    if (!raw) return (void*)0;
    unsigned int aligned = (raw + align - 1u) & ~(align - 1u);
    memset((void*)aligned, 0, bytes);
    return (void*)aligned;
}

/* Waits until (read() & mask) == value; returns 0, or -1 after timeout_ms. */
static int wait_bits8(unsigned int reg, unsigned char mask, unsigned char value, unsigned int timeout_ms) {
    unsigned int start = idt_get_millis();
    while ((r8(reg) & mask) != value) {
        if (idt_get_millis() - start > timeout_ms) return -1;
    }
    return 0;
}

static int wait_bits16(unsigned int reg, unsigned short mask, unsigned short value, unsigned int timeout_ms) {
    unsigned int start = idt_get_millis();
    while ((r16(reg) & mask) != value) {
        if (idt_get_millis() - start > timeout_ms) return -1;
    }
    return 0;
}

static int wait_bits32(unsigned int reg, unsigned int mask, unsigned int value, unsigned int timeout_ms) {
    unsigned int start = idt_get_millis();
    while ((r32(reg) & mask) != value) {
        if (idt_get_millis() - start > timeout_ms) return -1;
    }
    return 0;
}

static void print_hex(unsigned int value, int digits) {
    static const char hex[] = "0123456789ABCDEF";
    for (int i = digits - 1; i >= 0; i--) print_char(hex[(value >> (i * 4)) & 0xF]);
}

static void print_dec(unsigned int value) {
    char buf[12];
    int n = 0;
    do { buf[n++] = (char)('0' + value % 10u); value /= 10u; } while (value && n < 11);
    while (n) print_char(buf[--n]);
}

// ---------------------------------------------------------------------------
// Codec commands
// ---------------------------------------------------------------------------

static int immediate_command(unsigned int cmd, unsigned int* response) {
    if (wait_bits16(HDA_ICIS, 0x1, 0x0, 20) != 0) return -1;
    w16(HDA_ICIS, 0x2);                 /* clear "result valid" */
    w32(HDA_ICOI, cmd);
    w16(HDA_ICIS, 0x1);                 /* busy: send */
    if (wait_bits16(HDA_ICIS, 0x3, 0x2, 20) != 0) return -1;
    *response = r32(HDA_ICII);
    return 0;
}

/* Sends verb (12-bit verb + 8-bit payload, or 4-bit verb + 16-bit payload,
 * packed in the low 20 bits) to node nid. */
static int hda_command(unsigned int nid, unsigned int verb, unsigned int* response) {
    unsigned int cmd = (g_codec << 28) | ((nid & 0x7Fu) << 20) | (verb & 0xFFFFFu);
    unsigned int dummy;
    if (!response) response = &dummy;
    if (!g_use_immediate) {
        g_corb_wp = (g_corb_wp + 1u) % g_corb_entries;
        g_corb[g_corb_wp] = cmd;
        w16(HDA_CORBWP, (unsigned short)g_corb_wp);
        unsigned int start = idt_get_millis();
        while (idt_get_millis() - start <= 20u) {
            unsigned int wp = r16(HDA_RIRBWP) & 0xFFu;
            if (wp == g_rirb_rp) continue;
            g_rirb_rp = (g_rirb_rp + 1u) % g_rirb_entries;
            unsigned int resp = g_rirb[g_rirb_rp * 2u];
            unsigned int extra = g_rirb[g_rirb_rp * 2u + 1u];
            w8(HDA_RIRBSTS, 0x5);
            if (extra & 0x10u) continue; /* unsolicited response */
            *response = resp;
            return 0;
        }
        print_color_string("[SOUND] HDA: command ring timed out; using immediate commands.\n",
                           VGA_YELLOW);
        g_use_immediate = 1;
    }
    return immediate_command(cmd, response);
}

static unsigned int get_param(unsigned int nid, unsigned int param) {
    unsigned int r = 0;
    if (hda_command(nid, 0xF0000u | param, &r) != 0) return 0;
    return r;
}

// ---------------------------------------------------------------------------
// Controller bring-up
// ---------------------------------------------------------------------------

static int hda_reset_controller(void) {
    w8(HDA_CORBCTL, 0);
    w8(HDA_RIRBCTL, 0);
    (void)wait_bits8(HDA_CORBCTL, 0x2, 0x0, 10);
    (void)wait_bits8(HDA_RIRBCTL, 0x2, 0x0, 10);
    w32(HDA_GCTL, r32(HDA_GCTL) & ~1u);
    if (wait_bits32(HDA_GCTL, 1u, 0u, 100) != 0) return -1;
    msecwait(1);
    w32(HDA_GCTL, r32(HDA_GCTL) | 1u);
    if (wait_bits32(HDA_GCTL, 1u, 1u, 100) != 0) return -1;
    msecwait(2); /* codecs need at least 521 us after reset to request an address */
    w32(HDA_INTCTL, 0);
    return 0;
}

static unsigned int ring_entries(unsigned char size_reg, unsigned char* select) {
    if (size_reg & 0x40) { *select = 2; return 256; }
    if (size_reg & 0x20) { *select = 1; return 16; }
    *select = 0;
    return 2;
}

static int hda_setup_rings(void) {
    unsigned char sel;
    g_corb_entries = ring_entries(r8(HDA_CORBSIZE), &sel);
    w8(HDA_CORBSIZE, (unsigned char)((r8(HDA_CORBSIZE) & ~3u) | sel));
    g_rirb_entries = ring_entries(r8(HDA_RIRBSIZE), &sel);
    w8(HDA_RIRBSIZE, (unsigned char)((r8(HDA_RIRBSIZE) & ~3u) | sel));

    if (!g_corb) g_corb = (volatile unsigned int*)alloc_dma(1024, 128);
    if (!g_rirb) g_rirb = (volatile unsigned int*)alloc_dma(2048, 128);
    if (!g_corb || !g_rirb) return -1;

    w32(HDA_CORBLBASE, (unsigned int)g_corb);
    w32(HDA_CORBUBASE, 0);
    /* Reset the read pointer. Some controllers never report the bit as set,
     * so both waits are best effort. */
    w16(HDA_CORBRP, 0x8000);
    (void)wait_bits16(HDA_CORBRP, 0x8000, 0x8000, 5);
    w16(HDA_CORBRP, 0);
    (void)wait_bits16(HDA_CORBRP, 0x8000, 0, 5);
    w16(HDA_CORBWP, 0);
    g_corb_wp = 0;

    w32(HDA_RIRBLBASE, (unsigned int)g_rirb);
    w32(HDA_RIRBUBASE, 0);
    w16(HDA_RIRBWP, 0x8000);
    g_rirb_rp = 0;
    w16(HDA_RINTCNT, 1);

    w8(HDA_CORBCTL, 0x2);
    w8(HDA_RIRBCTL, 0x2);
    g_use_immediate = 0;
    return 0;
}

// ---------------------------------------------------------------------------
// Codec discovery and output routing
// ---------------------------------------------------------------------------

static void read_connections(unsigned int nid, hda_node_t* node) {
    unsigned int len_param = get_param(nid, 0x0E);
    unsigned int count = len_param & 0x7Fu;
    int long_form = (len_param & 0x80u) != 0;
    unsigned int per_response = long_form ? 2u : 4u;
    unsigned int prev = 0;
    node->nconn = 0;
    for (unsigned int i = 0; i < count; i += per_response) {
        unsigned int r = 0;
        if (hda_command(nid, 0xF0200u | i, &r) != 0) break;
        for (unsigned int j = 0; j < per_response && i + j < count; j++) {
            unsigned int entry = long_form ? (r >> (16u * j)) & 0xFFFFu : (r >> (8u * j)) & 0xFFu;
            int range = long_form ? (entry & 0x8000u) != 0 : (entry & 0x80u) != 0;
            unsigned int id = entry & (long_form ? 0x7FFFu : 0x7Fu);
            if (range && prev) {
                for (unsigned int k = prev + 1u; k <= id && node->nconn < HDA_MAX_CONN; k++)
                    node->conn[node->nconn++] = (unsigned char)k;
            } else if (node->nconn < HDA_MAX_CONN) {
                node->conn[node->nconn++] = (unsigned char)id;
            }
            prev = id;
        }
    }
}

/* Depth-first search from nid to a DAC; records the chosen input of each
 * node in path_conn. Returns the DAC nid or 0. */
static unsigned int find_dac(unsigned int nid, unsigned int depth,
                             unsigned char* path, unsigned char* path_conn, unsigned int* path_len) {
    if (nid == 0 || nid >= HDA_MAX_NODES || depth > 6) return 0;
    hda_node_t* node = &g_nodes[nid];
    if (node->type == WT_AUDIO_OUT) {
        path[*path_len] = (unsigned char)nid;
        path_conn[*path_len] = 0;
        (*path_len)++;
        return nid;
    }
    if (node->type != WT_PIN && node->type != WT_MIXER && node->type != WT_SELECTOR) return 0;
    for (unsigned int i = 0; i < node->nconn; i++) {
        unsigned int saved = *path_len;
        path[*path_len] = (unsigned char)nid;
        path_conn[*path_len] = (unsigned char)i;
        (*path_len)++;
        unsigned int dac = find_dac(node->conn[i], depth + 1u, path, path_conn, path_len);
        if (dac) return dac;
        *path_len = saved;
    }
    return 0;
}

static unsigned int amp_gain(unsigned int caps) {
    unsigned int offset = caps & 0x7Fu;        /* step that is 0 dB */
    unsigned int steps = (caps >> 8) & 0x7Fu;
    return offset ? offset : steps;
}

static void enable_path(const unsigned char* path, const unsigned char* path_conn, unsigned int len) {
    for (unsigned int i = 0; i < len; i++) {
        unsigned int nid = path[i];
        hda_node_t* node = &g_nodes[nid];
        hda_command(nid, 0x70500, (void*)0);                     /* power state D0 */
        if (node->type == WT_MIXER) {
            /* Mixers sum all inputs: unmute the one on our path. */
            if (node->caps & (1u << 1))
                hda_command(nid, 0x37000u | ((unsigned int)path_conn[i] << 8) | amp_gain(node->amp_in), (void*)0);
        } else if (node->nconn > 1 && node->type != WT_AUDIO_OUT) {
            hda_command(nid, 0x70100u | path_conn[i], (void*)0);  /* connection select */
        }
        if (node->caps & (1u << 2))                              /* output amp: unmute, 0 dB */
            hda_command(nid, 0x3B000u | amp_gain(node->amp_out), (void*)0);
    }
}

static int add_dac(unsigned int dac) {
    for (unsigned int i = 0; i < g_dac_count; i++) if (g_dacs[i] == dac) return 0;
    if (g_dac_count >= HDA_MAX_DACS) return 0;
    g_dacs[g_dac_count++] = (unsigned char)dac;
    return 1;
}

static int route_pin(unsigned int pin) {
    unsigned char path[8], path_conn[8];
    unsigned int len = 0;
    unsigned int dac = find_dac(pin, 0, path, path_conn, &len);
    if (!dac) return 0;
    enable_path(path, path_conn, len);
    unsigned int config = 0;
    hda_command(pin, 0xF1C00, &config);
    unsigned int device = (config >> 20) & 0xFu;
    unsigned int control = 0x40;                                /* output enable */
    if (device == 0x2 && (g_nodes[pin].pincaps & (1u << 3))) control |= 0x80; /* headphone amp */
    hda_command(pin, 0x70700u | control, (void*)0);
    if (g_nodes[pin].pincaps & (1u << 16)) hda_command(pin, 0x70C02, (void*)0); /* EAPD on */
    add_dac(dac);
    return 1;
}

static int hda_setup_codec(unsigned int codec) {
    g_codec = codec;
    unsigned int vendor = get_param(0, 0x00);
    if (vendor == 0 || vendor == 0xFFFFFFFFu) return 0;

    unsigned int sub = get_param(0, 0x04);
    unsigned int start = (sub >> 16) & 0xFFu, count = sub & 0xFFu;
    g_afg = 0;
    for (unsigned int nid = start; nid < start + count; nid++) {
        if ((get_param(nid, 0x05) & 0xFFu) == 0x01) { g_afg = nid; break; }
    }
    if (!g_afg) return 0;
    hda_command(g_afg, 0x70500, (void*)0);                       /* AFG to D0 */
    msecwait(10);

    unsigned int afg_amp_out = get_param(g_afg, 0x12);
    unsigned int afg_amp_in = get_param(g_afg, 0x0D);
    unsigned int afg_rates = get_param(g_afg, 0x0A);

    memset(g_nodes, 0, sizeof(g_nodes));
    sub = get_param(g_afg, 0x04);
    start = (sub >> 16) & 0xFFu;
    count = sub & 0xFFu;
    for (unsigned int nid = start; nid < start + count && nid < HDA_MAX_NODES; nid++) {
        hda_node_t* node = &g_nodes[nid];
        node->caps = get_param(nid, 0x09);
        node->type = (unsigned char)((node->caps >> 20) & 0xFu);
        int amp_override = (node->caps & (1u << 3)) != 0;
        node->amp_out = amp_override ? get_param(nid, 0x12) : afg_amp_out;
        node->amp_in = amp_override ? get_param(nid, 0x0D) : afg_amp_in;
        if (node->type == WT_PIN) node->pincaps = get_param(nid, 0x0C);
        if (node->caps & (1u << 8)) read_connections(nid, node);
    }

    /* Route every connected output pin; if the pin configuration marks none
     * as connected (some virtual codecs), fall back to any output pin. */
    g_dac_count = 0;
    for (int pass = 0; pass < 2 && g_dac_count == 0; pass++) {
        for (unsigned int nid = start; nid < start + count && nid < HDA_MAX_NODES; nid++) {
            hda_node_t* node = &g_nodes[nid];
            if (node->type != WT_PIN || !(node->pincaps & (1u << 4))) continue;
            unsigned int config = 0;
            hda_command(nid, 0xF1C00, &config);
            unsigned int connectivity = config >> 30;
            unsigned int device = (config >> 20) & 0xFu;
            if (pass == 0 && (connectivity == 1 || device > 0x2)) continue;
            route_pin(nid);
        }
    }
    if (g_dac_count == 0) return 0;

    g_rates = 0xFFFu;
    for (unsigned int i = 0; i < g_dac_count; i++) {
        unsigned int r = get_param(g_dacs[i], 0x0A);
        g_rates &= (r ? r : afg_rates) & 0xFFFu;
    }

    print_string("[SOUND] HDA codec ");
    print_dec(codec);
    print_string(" (");
    print_hex(vendor >> 16, 4);
    print_char(':');
    print_hex(vendor & 0xFFFFu, 4);
    print_string("): ");
    print_dec(g_dac_count);
    print_string(" output path(s)\n");
    return 1;
}

// ---------------------------------------------------------------------------
// Output stream
// ---------------------------------------------------------------------------

static void set_converter_format(void) {
    for (unsigned int i = 0; i < g_dac_count; i++) {
        hda_command(g_dacs[i], 0x70600u | (HDA_STREAM_TAG << 4), (void*)0); /* stream 1, channel 0 */
        hda_command(g_dacs[i], 0x20000u | g_format, (void*)0);
    }
}

static int hda_setup_stream(void) {
    unsigned int gcap = r16(HDA_GCAP);
    unsigned int iss = (gcap >> 8) & 0xFu, oss = (gcap >> 12) & 0xFu;
    if (oss == 0) return -1;
    g_sd = 0x80u + iss * 0x20u;

    g_buffer = (unsigned char*)alloc_dma(HDA_BUFFER_BYTES, 128);
    g_bdl = (volatile unsigned int*)alloc_dma(HDA_BDL_ENTRIES * 16u, 128);
    if (!g_buffer || !g_bdl) return -1;
    unsigned int chunk = HDA_BUFFER_BYTES / HDA_BDL_ENTRIES;
    for (unsigned int i = 0; i < HDA_BDL_ENTRIES; i++) {
        g_bdl[i * 4u + 0] = (unsigned int)g_buffer + i * chunk;
        g_bdl[i * 4u + 1] = 0;
        g_bdl[i * 4u + 2] = chunk;
        g_bdl[i * 4u + 3] = 0;                     /* no completion interrupt */
    }

    w8(g_sd + SD_CTL, (unsigned char)(r8(g_sd + SD_CTL) & ~0x2u));
    (void)wait_bits8(g_sd + SD_CTL, 0x2, 0x0, 10);
    w8(g_sd + SD_CTL, (unsigned char)(r8(g_sd + SD_CTL) | 0x1u));
    (void)wait_bits8(g_sd + SD_CTL, 0x1, 0x1, 10);
    w8(g_sd + SD_CTL, (unsigned char)(r8(g_sd + SD_CTL) & ~0x1u));
    if (wait_bits8(g_sd + SD_CTL, 0x1, 0x0, 10) != 0) return -1;

    w8(g_sd + SD_CTL + 2, (unsigned char)(HDA_STREAM_TAG << 4));
    w8(g_sd + SD_STS, 0x1C);
    w32(g_sd + SD_CBL, HDA_BUFFER_BYTES);
    w16(g_sd + SD_LVI, (unsigned short)(HDA_BDL_ENTRIES - 1u));
    w32(g_sd + SD_BDPL, (unsigned int)g_bdl);
    w32(g_sd + SD_BDPU, 0);

    g_rate = 48000;
    g_format = 0x0011;                             /* 48 kHz, 16-bit, 2 channels */
    w16(g_sd + SD_FMT, (unsigned short)g_format);
    set_converter_format();
    return 0;
}

static unsigned int dma_position(void) {
    return (r32(g_sd + SD_LPIB) % HDA_BUFFER_BYTES) & ~3u;
}

static void zero_ring(unsigned int from, unsigned int to) {
    while (from != to) {
        unsigned int end = to > from ? to : HDA_BUFFER_BYTES;
        memset(g_buffer + from, 0, end - from);
        from = end % HDA_BUFFER_BYTES;
    }
}

static void start_dma(void) {
    if (g_running) return;
    memset(g_buffer, 0, HDA_BUFFER_BYTES);
    w8(g_sd + SD_CTL, (unsigned char)(r8(g_sd + SD_CTL) | 0x2u));
    g_running = 1;
    g_last_pos = dma_position();
    g_write_pos = (g_last_pos + HDA_LEAD_BYTES) % HDA_BUFFER_BYTES;
    g_stream_empty = 1;
    g_last_poll_ms = idt_get_millis();
}

static void stop_dma(void) {
    if (!g_running) return;
    w8(g_sd + SD_CTL, (unsigned char)(r8(g_sd + SD_CTL) & ~0x2u));
    (void)wait_bits8(g_sd + SD_CTL, 0x2, 0x0, 10);
    g_running = 0;
}

/* Tracks the DMA position: clears what has played, and recovers from an
 * underrun by restarting the queue just ahead of the hardware. */
static void hda_update(void) {
    if (!g_running) return;
    unsigned int pos = dma_position();
    unsigned int now = idt_get_millis();
    unsigned int elapsed = now - g_last_poll_ms;
    unsigned int played = (pos + HDA_BUFFER_BYTES - g_last_pos) % HDA_BUFFER_BYTES;
    unsigned int queued = (g_write_pos + HDA_BUFFER_BYTES - g_last_pos) % HDA_BUFFER_BYTES;
    /* The position register alone cannot tell how many times the ring
     * wrapped, so estimate playback from elapsed time as well. Only declare
     * an underrun when the queue has really been used up. */
    unsigned int estimated = elapsed > 5000u ? 0xFFFFFFFFu : elapsed * (g_rate * 4u / 1000u);
    if (played > queued || estimated > queued + HDA_BUFFER_BYTES / 8u) {
        memset(g_buffer, 0, HDA_BUFFER_BYTES);
        g_write_pos = (pos + HDA_LEAD_BYTES) % HDA_BUFFER_BYTES;
        g_stream_empty = 1;
    } else {
        zero_ring(g_last_pos, pos);
    }
    g_last_pos = pos;
    g_last_poll_ms = now;
}

static unsigned int queued_bytes(void) {
    return (g_write_pos + HDA_BUFFER_BYTES - g_last_pos) % HDA_BUFFER_BYTES;
}

static unsigned int free_bytes(void) {
    unsigned int used = queued_bytes() + HDA_GUARD_BYTES;
    return used >= HDA_BUFFER_BYTES ? 0 : (HDA_BUFFER_BYTES - used) & ~3u;
}

static unsigned int write_frames(const short* samples, unsigned int bytes) {
    hda_update();
    unsigned int space = free_bytes();
    if (bytes > space) bytes = space;
    bytes &= ~3u;
    int scale = (int)(g_volume * 256u / 100u);
    unsigned int count = bytes / 2u;
    short* ring = (short*)g_buffer;
    unsigned int index = g_write_pos / 2u;
    const unsigned int ring_samples = HDA_BUFFER_BYTES / 2u;
    for (unsigned int i = 0; i < count; i++) {
        ring[index] = (short)(((int)samples[i] * scale) >> 8);
        if (++index == ring_samples) index = 0;
    }
    g_write_pos = (g_write_pos + bytes) % HDA_BUFFER_BYTES;
    if (bytes) g_stream_empty = 0;
    return bytes;
}

static int select_rate(unsigned int rate) {
    unsigned int format = 0x0011, actual = 48000;
    if (rate == 44100 && (g_rates & (1u << 5))) { format = 0x4011; actual = 44100; }
    if (format != g_format) {
        int was_running = g_running;
        stop_dma();
        g_format = format;
        w16(g_sd + SD_FMT, (unsigned short)g_format);
        set_converter_format();
        if (was_running) start_dma();
    }
    g_rate = actual;
    return (int)actual;
}

// ---------------------------------------------------------------------------
// Sound driver API
// ---------------------------------------------------------------------------

static int hda_stream_open(unsigned int rate) {
    if (!g_ready) return -1;
    int actual = select_rate(rate);
    stop_dma();
    start_dma();
    g_app_stream = 1;
    return actual;
}

static int hda_stream_write(const void* frames, unsigned int bytes) {
    if (!g_ready || !g_running || !frames) return 0;
    return (int)write_frames((const short*)frames, bytes);
}

static int hda_stream_queued(void) {
    if (!g_ready || !g_running) return 0;
    hda_update();
    return g_stream_empty ? 0 : (int)queued_bytes();
}

static void hda_stream_close(void) {
    g_app_stream = 0;
    stop_dma();
}

/* Writes generated audio, sleeping while the ring is full. */
static void play_blocking(short (*gen)(unsigned int frame, void* ctx), void* ctx, unsigned int frames) {
    short chunk[512];
    unsigned int done = 0;
    while (done < frames) {
        unsigned int n = frames - done;
        if (n > 256u) n = 256u;
        for (unsigned int i = 0; i < n; i++) {
            short v = gen(done + i, ctx);
            chunk[i * 2u] = v;
            chunk[i * 2u + 1u] = v;
        }
        unsigned int written = 0;
        unsigned int start = idt_get_millis();
        while (written < n * 4u) {
            written += write_frames(chunk + written / 2u, n * 4u - written);
            if (written < n * 4u) {
                if (idt_get_millis() - start > 1000u) return;
                msecwait(2);
            }
        }
        done += n;
    }
}

typedef struct { unsigned int period; unsigned int frames; } tone_ctx_t;

static short tone_gen(unsigned int frame, void* p) {
    tone_ctx_t* t = (tone_ctx_t*)p;
    int v = ((frame % t->period) * 2u < t->period) ? 6000 : -6000;
    unsigned int fade = g_rate / 200u;                 /* 5 ms ramps avoid clicks */
    if (frame < fade) v = v * (int)frame / (int)fade;
    else if (t->frames - frame < fade) v = v * (int)(t->frames - frame) / (int)fade;
    return (short)v;
}

static void hda_tone(unsigned int frequency, unsigned int milliseconds) {
    if (!g_ready || frequency == 0 || milliseconds == 0) return;
    if (g_app_stream) return;              /* an application owns the stream */
    if (frequency < 20u) frequency = 20u;
    if (frequency > 20000u) frequency = 20000u;
    start_dma();
    tone_ctx_t t;
    t.period = g_rate / frequency;
    if (t.period < 2u) t.period = 2u;
    t.frames = g_rate * milliseconds / 1000u;
    play_blocking(tone_gen, &t, t.frames);
    /* Wait for the tone to finish, then release the DMA engine. */
    unsigned int start = idt_get_millis();
    while (queued_bytes() > HDA_LEAD_BYTES && idt_get_millis() - start < milliseconds + 500u) {
        msecwait(2);
        hda_update();
    }
    msecwait(60); /* let the device play what it has already fetched */
    if (!g_app_stream) stop_dma();
}

static void hda_chime(void) {
    hda_tone(784, 180);
    msecwait(60);
    hda_tone(988, 240);
}

static int hda_set_volume(unsigned int volume) {
    g_volume = volume > 100u ? 100u : volume;
    return 0;
}

typedef struct { const unsigned char* data; unsigned int len; unsigned int step; } sample_ctx_t;

static short sample_gen(unsigned int frame, void* p) {
    sample_ctx_t* s = (sample_ctx_t*)p;
    unsigned int index = (unsigned int)(((unsigned long long)frame * s->step) >> 16);
    if (index >= s->len) index = s->len - 1u;
    return (short)(((int)s->data[index] - 128) << 8);
}

/* Plays 8-bit unsigned mono PCM; returns once it is queued. */
static int hda_play_sample(const unsigned char* data, unsigned int len, unsigned int freq_hz) {
    if (!g_ready || !data || !len || !freq_hz) return -1;
    if (g_app_stream) return -1;
    start_dma();
    sample_ctx_t s;
    s.data = data;
    s.len = len;
    if (freq_hz > 65535u) freq_hz = 65535u;
    /* 32-bit arithmetic only: modules are linked without libgcc. */
    s.step = (freq_hz << 16) / g_rate;
    unsigned int frames = (len / freq_hz) * g_rate + ((len % freq_hz) * g_rate) / freq_hz;
    play_blocking(sample_gen, &s, frames);
    return 0;
}

static int hda_stop(void) {
    g_app_stream = 0;
    stop_dma();
    return 0;
}

static int hda_get_caps(void) {
    if (!g_ready) return SOUND_CAP_NONE;
    return SOUND_CAP_TONE | SOUND_CAP_CHIME | SOUND_CAP_SAMPLE | SOUND_CAP_VOLUME | SOUND_CAP_STREAM;
}

// ---------------------------------------------------------------------------
// Initialisation
// ---------------------------------------------------------------------------

static int find_controller(unsigned char* out_bus, unsigned char* out_slot, unsigned char* out_func) {
    for (unsigned int bus = 0; bus < 256u; bus++) {
        for (unsigned char slot = 0; slot < 32; slot++) {
            unsigned char b = (unsigned char)bus;
            unsigned short vendor0 = pci_read_config_word(b, slot, 0, PCI_VENDOR_ID);
            if (vendor0 == 0xFFFFu || vendor0 == 0x0000u) continue;
            unsigned char funcs = (pci_read_config_byte(b, slot, 0, 0x0Eu) & 0x80u) ? 8u : 1u;
            for (unsigned char func = 0; func < funcs; func++) {
                unsigned short vendor = func == 0 ? vendor0 : pci_read_config_word(b, slot, func, PCI_VENDOR_ID);
                if (vendor == 0xFFFFu || vendor == 0x0000u) continue;
                if (pci_read_config_byte(b, slot, func, PCI_CLASS) == PCI_CLASS_MULTIMEDIA &&
                    pci_read_config_byte(b, slot, func, PCI_SUBCLASS) == PCI_SUBCLASS_HDA) {
                    *out_bus = b; *out_slot = slot; *out_func = func;
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int hdasound_init(void) {
    unsigned char bus, slot, func;
    g_ready = 0;
    if (!find_controller(&bus, &slot, &func)) {
        print_color_string("[SOUND] No HDA audio controller found on PCI bus.\n", VGA_WHITE);
        return 0;
    }

    unsigned int bar0 = pci_read_config_dword(bus, slot, func, PCI_BAR0);
    unsigned int bar1 = pci_read_config_dword(bus, slot, func, PCI_BAR1);
    if (bar0 & 1u) {
        print_color_string("[SOUND] HDA: registers are not in memory space.\n", VGA_YELLOW);
        return 0;
    }
    unsigned long long base = bar0 & ~0xFu;
    if (((bar0 >> 1) & 3u) == 2u) base |= (unsigned long long)bar1 << 32;   /* 64-bit BAR */
    g_mmio = base ? (volatile unsigned char*)paging_ioremap(base, 0x4000u) : 0;
    if (!g_mmio) {
        print_color_string("[SOUND] HDA: cannot map controller registers.\n", VGA_YELLOW);
        return 0;
    }
    unsigned short cmd = pci_read_config_word(bus, slot, func, PCI_COMMAND);
    pci_write_config_word(bus, slot, func, PCI_COMMAND, (unsigned short)(cmd | 0x0406u) /* memory, bus master, no INTx: polled */);

    if (hda_reset_controller() != 0 || hda_setup_rings() != 0) {
        print_color_string("[SOUND] HDA: controller did not come out of reset.\n", VGA_YELLOW);
        return 0;
    }
    msecwait(10);
    unsigned int codecs = r16(HDA_STATESTS) & 0x7FFFu;
    w16(HDA_STATESTS, (unsigned short)codecs);
    int found = 0;
    for (unsigned int c = 0; c < 15 && !found; c++) {
        if (codecs & (1u << c)) found = hda_setup_codec(c);
    }
    if (!found) {
        print_color_string("[SOUND] HDA: no codec with a usable output found.\n", VGA_YELLOW);
        return 0;
    }
    if (hda_setup_stream() != 0) {
        print_color_string("[SOUND] HDA: could not set up the output stream.\n", VGA_YELLOW);
        return 0;
    }
    g_ready = 1;
    print_color_string("[SOUND] HDA playback ready (48 kHz, 16-bit stereo).\n", VGA_GREEN);
    return 0;
}

// ---------------------------------------------------------------------------
// Module header
// ---------------------------------------------------------------------------

__attribute__((section(".header"), used))
const cyk_sound_driver_t cyk_hdasound_driver = {
    .header = {
        .magic = CYKOS_MODULE_MAGIC,
        .name = "hdasound",
        .version = 0x00020000,
        .type = MODULE_TYPE_SOUND,
        .load_address = MODULE_LOAD_ADDRESS, // relocated by the module loader
        .init = hdasound_init,
    },
    .tone = hda_tone,
    .chime = hda_chime,
    .set_volume = hda_set_volume,
    .play_sample = hda_play_sample,
    .stop = hda_stop,
    .get_caps = hda_get_caps,
    .hardware_name = "Intel HDA Audio",
    .stream_open = hda_stream_open,
    .stream_write = hda_stream_write,
    .stream_queued = hda_stream_queued,
    .stream_close = hda_stream_close,
};
