#include "module.h"
#include "modload.h"
#include "cykastd.h"
#include "pci.h"

/*
 * CykOS sound auto-detector ("cysound").
 *
 * This is the only sound module listed in MODULES.CFG. At boot it looks at the
 * audio hardware that is actually present and loads the matching driver(s)
 * from /BOOT/DRIVERS with modload_load_module(). The loaded drivers register
 * as normal sound drivers and the kernel picks the most capable one.
 *
 *   PCI class 04/03 (Intel HD Audio)  -> CYHDA.DRV
 *   PCI class 04/01 (AC'97 audio)     -> reported; no driver yet
 *   port 0x61 (PC speaker)            -> CYPCSPK.DRV, unless an already-loaded
 *                                        driver can play tones itself
 *
 * To support new hardware, add its driver to DRIVERS.LST with the "ondemand"
 * flag and add a rule to the table below.
 */

#define SPEAKER_PORT 0x61

#define HDA_DRIVER_PATH    "/BOOT/DRIVERS/CYHDA.DRV"
#define PCSPK_DRIVER_PATH  "/BOOT/DRIVERS/CYPCSPK.DRV"

typedef struct {
    unsigned char subclass;
    const char* description;
    const char* driver_path; /* NULL: recognised but no driver available */
} sound_pci_rule_t;

static const sound_pci_rule_t g_pci_rules[] = {
    { PCI_SUBCLASS_HDA,   "Intel HD Audio controller", HDA_DRIVER_PATH },
    { PCI_SUBCLASS_AUDIO, "AC'97 audio controller",    (const char*)0 },
};
#define PCI_RULE_COUNT (sizeof(g_pci_rules) / sizeof(g_pci_rules[0]))

static void print_hex8(unsigned char value) {
    static const char digits[] = "0123456789ABCDEF";
    print_char(digits[(value >> 4) & 0xF]);
    print_char(digits[value & 0xF]);
}

static void print_hex16(unsigned short value) {
    print_hex8((unsigned char)(value >> 8));
    print_hex8((unsigned char)value);
}

static int speaker_port_present(void) {
    /* Port 0x61 is implemented by every PC chipset and emulator. A floating
     * bus reads back as 0xFF. Whether a physical speaker is wired to it
     * cannot be detected. */
    for (int i = 0; i < 4; i++) {
        if (inb(SPEAKER_PORT) != 0xFF) return 1;
    }
    return 0;
}

static int driver_caps(const cyk_module_header_t* header) {
    if (!header || header->type != MODULE_TYPE_SOUND) return SOUND_CAP_NONE;
    const cyk_sound_driver_t* drv = (const cyk_sound_driver_t*)header;
    return drv->get_caps ? drv->get_caps() : SOUND_CAP_NONE;
}

/* Scans every PCI function for multimedia audio controllers and loads the
 * driver for each kind found (once per kind). Returns the union of the
 * capabilities of the drivers it loaded. */
static int probe_pci_audio(void) {
    int caps = SOUND_CAP_NONE;
    int handled[PCI_RULE_COUNT];
    for (unsigned int i = 0; i < PCI_RULE_COUNT; i++) handled[i] = 0;

    for (unsigned int bus = 0; bus < 256u; bus++) {
        for (unsigned char slot = 0; slot < 32u; slot++) {
            unsigned char b = (unsigned char)bus;
            unsigned short vendor0 = pci_read_config_word(b, slot, 0, PCI_VENDOR_ID);
            if (vendor0 == 0xFFFFu || vendor0 == 0x0000u) continue;
            unsigned char funcs =
                (pci_read_config_byte(b, slot, 0, 0x0Eu) & 0x80u) ? 8u : 1u;
            for (unsigned char func = 0; func < funcs; func++) {
                unsigned short vendor = func == 0 ? vendor0 :
                    pci_read_config_word(b, slot, func, PCI_VENDOR_ID);
                if (vendor == 0xFFFFu || vendor == 0x0000u) continue;
                if (pci_read_config_byte(b, slot, func, PCI_CLASS) != PCI_CLASS_MULTIMEDIA)
                    continue;
                unsigned char subclass = pci_read_config_byte(b, slot, func, PCI_SUBCLASS);
                for (unsigned int r = 0; r < PCI_RULE_COUNT; r++) {
                    if (g_pci_rules[r].subclass != subclass) continue;
                    unsigned short device = pci_read_config_word(b, slot, func, PCI_DEVICE_ID);
                    print_string("[SOUND] Found ");
                    print_string(g_pci_rules[r].description);
                    print_string(" ");
                    print_hex16(vendor);
                    print_char(':');
                    print_hex16(device);
                    print_string(" at PCI ");
                    print_hex8(b);
                    print_char(':');
                    print_hex8(slot);
                    print_char('.');
                    print_char((char)('0' + func));
                    print_char('\n');
                    if (handled[r]) break;
                    handled[r] = 1;
                    if (!g_pci_rules[r].driver_path) {
                        print_color_string("[SOUND]  -> No driver available for this controller yet.\n",
                                           VGA_YELLOW);
                        break;
                    }
                    caps |= driver_caps(modload_load_module(g_pci_rules[r].driver_path));
                    break;
                }
            }
        }
    }
    return caps;
}

static int sound_detect_init(void) {
    print_color_string("[SOUND] Detecting audio hardware...\n", VGA_WHITE);

    int caps = probe_pci_audio();

    /* The PC speaker provides tones and beeps. Load it unless a PCI driver
     * already provides them. */
    if (!(caps & SOUND_CAP_TONE)) {
        if (speaker_port_present()) {
            cyk_module_header_t* pcspk = modload_load_module(PCSPK_DRIVER_PATH);
            caps |= driver_caps(pcspk);
            if (pcspk && (caps & SOUND_CAP_CHIME)) {
                const cyk_sound_driver_t* drv = (const cyk_sound_driver_t*)pcspk;
                if (drv->chime) drv->chime();
            }
        } else {
            print_color_string("[SOUND] PC speaker port 0x61 not responding.\n", VGA_YELLOW);
        }
    }

    if (caps == SOUND_CAP_NONE) {
        print_color_string("[SOUND] No usable audio output; sound is disabled.\n", VGA_YELLOW);
    }
    /* Detection never fails the boot. */
    return 0;
}

__attribute__((section(".header"), used))
const cyk_module_header_t cyk_sound_detector = {
    .magic = CYKOS_MODULE_MAGIC,
    .name = "cysound",
    .version = 0x00020000,
    .type = MODULE_TYPE_UNKNOWN,
    .load_address = MODULE_LOAD_ADDRESS,
    .init = sound_detect_init,
};
