# Drivers

The loadable driver modules (Level 2 drivers). `DRIVERS.LST` lists each source
and the module built from it; every one is installed in `/BOOT/DRIVERS`, and
`/BOOT/MODULES.CFG` names the ones loaded at boot (the others, marked
`ondemand`, are loaded by another module). The kernel side is
`src/kernel/modload.c`; see "Driver Builds" in the top-level README.

## Sound

CykOS uses a **modular, auto-detecting sound subsystem** designed for game porting (e.g., DoomGeneric-style audio):

### Driver Architecture

The sound subsystem loads multiple Level 2 driver modules and auto-selects the best one based on capability bitmask (`SOUND_CAP_*`):

| Driver | Source | Load Address | Capabilities |
|--------|--------|--------------|--------------|
| PC Speaker | `src/drivers/pcsounddrv.c` | `0x50000` | TONE, CHIME, VOLUME |
| HDA Audio | `src/drivers/hdasound.c` | `0x54000` | PCM streams: 16-bit stereo through a polled DMA ring |

- **Driver selection:** `modload` loads all sound drivers from `/BOOT/MODULES.CFG`, calls each driver's `get_caps()`, and auto-selects the one with the highest capability score.
- **Manual override:** Applications can enumerate all drivers via `modload_get_all_sound_drivers()` and select a specific one via `modload_select_sound_driver()`.
- **Kernel fallback:** If no driver is loaded or a driver doesn't support a feature, the kernel falls back to direct PC speaker programming (PIT channel 2 + port 0x61).

### Syscalls (`int 0x80`)

| Syscall | Number | Description |
|---------|--------|-------------|
| `SYS_SOUND_TONE` | 184 | `sound_tone(freq, ms)` — play a tone |
| `SYS_SOUND_CHIME` | 185 | `sound_chime()` — play alert melody |
| `SYS_SOUND_SET_VOLUME` | 192 | `sound_set_volume(volume)` — set volume 0-100 |
| `SYS_SOUND_PLAY_SAMPLE` | 193 | `sound_play_sample(data, len, freq_hz)` — play digitized sample |
| `SYS_SOUND_STOP` | 194 | `sound_stop()` — stop all audio |
| `SYS_SOUND_GET_CAPS` | 195 | `sound_get_caps()` — query driver capabilities |

### Sound Capability Flags (`SOUND_CAP_*`)

| Flag | Value | Meaning |
|------|-------|---------|
| `SOUND_CAP_NONE` | 0x00 | No audio capability |
| `SOUND_CAP_TONE` | 0x01 | Can play tone(freq, ms) |
| `SOUND_CAP_CHIME` | 0x02 | Can play chime melody |
| `SOUND_CAP_SAMPLE` | 0x04 | Can play digitized samples |
| `SOUND_CAP_MUSIC` | 0x08 | Can play background music |
| `SOUND_CAP_VOLUME` | 0x10 | Volume control supported |
| `SOUND_CAP_ALL` | 0xFF | All capabilities |

### Userland API (Rust `apps/cykos.rs`)

```rust
cykos::sound_tone(freq, ms)        -> i32
cykos::sound_chime()                -> i32
cykos::sound_set_volume(volume)     -> i32  // 0-100
cykos::sound_play_sample(data, len, freq_hz) -> i32
cykos::sound_stop()                 -> i32
cykos::sound_get_caps()             -> u32  // SOUND_CAP_* bitmask
```

Used by `apps/soundtest.rs` and `apps/games/cykis.rs`. Suitable for porting DoomGeneric and similar software.
