/* cykplay - plays video and audio files in a cykws window, through FFmpeg.
 *
 *   cykplay [-n] [-x] FILE|URL
 *
 *   -n  no sound
 *   -x  exit when the file ends (otherwise the last frame stays up)
 *
 * Keys: Space pauses (and replays once the file has ended), Left/Right seek
 * 10 s, Up/Down seek 60 s, M mutes, F maximises, Esc or Q quits.
 *
 * Video is scaled into the window, keeping its aspect ratio, by libswscale.
 * Sound is resampled to 16-bit stereo by libswresample and streamed to the
 * kernel's PCM stream (SYS_SOUND_STREAM_*), which also gives the clock that
 * video frames are shown by: the samples written minus those still queued.
 * Without sound the clock is the wall clock.
 *
 * One thread does everything: it reads packets while the video queue has
 * room or the sound queue runs low, shows each frame when the clock reaches
 * it (dropping frames that are already late), and waits for window events
 * until the next frame is due. The decoders themselves use threads. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cykos/syscall.h>
#include <cykwin.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/time.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

CYKWIN_APP("Media Player", "Multimedia", "needs=file"); /* for the Home menu (cykwin.h) */

#define VIDEO_QUEUE_MIN 4      /* decoded frames to keep ready */
#define VIDEO_QUEUE_MAX 64     /* hard limit while reading for the sound */
#define AUDIO_TARGET_MS 250    /* sound to keep queued in the kernel */
#define SEEK_SHORT 10
#define SEEK_LONG 60
#define AUDIO_RATE 48000

static int sys3(int n, int a, int b, int c) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* ---- state ----------------------------------------------------------------- */

static AVFormatContext* fmt;
static AVCodecContext *vdec, *adec;
static int vidx = -1, aidx = -1;
static struct SwsContext* sws;
static SwrContext* swr;
static AVPacket* pkt;
static AVFrame* frame;

static AVFrame* vq[VIDEO_QUEUE_MAX]; /* decoded frames, oldest first */
static double vq_pts[VIDEO_QUEUE_MAX];
static int vq_len;
static AVFrame* shown; /* the frame on screen, for redraws */

/* Sound: resampled bytes not yet accepted by the kernel. */
static uint8_t* abuf;
static size_t abuf_len, abuf_cap;
static int audio_rate;        /* 0: no sound device or no sound stream */
static int64_t audio_written; /* bytes accepted since the clock base */
static int muted, no_sound;
static double audio_from; /* after a seek: sound before this is dropped */

/* The clock: media time = base + elapsed (wall or sound). */
static double clock_base;
static double wall_start;
static int paused, eof, ended;

static cykwin_conn_t* conn;
static cykwin_window_t* win;
static const gfx_font_t* font;
static const char* name;

/* ---- sound ----------------------------------------------------------------- */

static void audio_open(void) {
    audio_rate = 0;
    if (aidx < 0 || no_sound) return;
    int r = sys3(SYS_SOUND_STREAM_OPEN, AUDIO_RATE, 0, 0);
    if (r <= 0) return;
    audio_rate = r;
    swr_free(&swr);
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    if (swr_alloc_set_opts2(&swr, &stereo, AV_SAMPLE_FMT_S16, audio_rate, &adec->ch_layout, adec->sample_fmt,
                            adec->sample_rate, 0, 0) < 0 ||
        swr_init(swr) < 0) {
        swr_free(&swr);
        sys3(SYS_SOUND_STREAM_CLOSE, 0, 0, 0);
        audio_rate = 0;
    }
}

static void audio_close(void) {
    if (audio_rate) sys3(SYS_SOUND_STREAM_CLOSE, 0, 0, 0);
    audio_rate = 0;
    abuf_len = 0;
}

static int audio_queued(void) {
    int q = audio_rate ? sys3(SYS_SOUND_STREAM_QUEUED, 0, 0, 0) : 0;
    return q > 0 ? q : 0;
}

/* Hands the kernel as much of the pending sound as it takes. */
static void audio_flush(void) {
    size_t off = 0;
    while (audio_rate && off < abuf_len) {
        int w = sys3(SYS_SOUND_STREAM_WRITE, (int)(uintptr_t)(abuf + off), (int)(abuf_len - off), 0);
        if (w <= 0) break;
        off += (size_t)w;
        audio_written += w;
    }
    memmove(abuf, abuf + off, abuf_len - off);
    abuf_len -= off;
}

static int audio_low(void) {
    return audio_rate && !paused && abuf_len + (size_t)audio_queued() < (size_t)audio_rate * 4 * AUDIO_TARGET_MS / 1000;
}

static void audio_add(AVFrame* f) {
    if (!audio_rate || !swr) return;
    int out = swr_get_out_samples(swr, f->nb_samples);
    if (out <= 0) return;
    size_t need = abuf_len + (size_t)out * 4;
    if (need > abuf_cap) {
        size_t cap = abuf_cap ? abuf_cap : 65536;
        while (cap < need) cap *= 2;
        uint8_t* p = realloc(abuf, cap);
        if (!p) return;
        abuf = p;
        abuf_cap = cap;
    }
    uint8_t* dst = abuf + abuf_len;
    int n = swr_convert(swr, &dst, out, (const uint8_t**)f->extended_data, f->nb_samples);
    if (n <= 0) return;
    if (muted) memset(dst, 0, (size_t)n * 4);
    abuf_len += (size_t)n * 4;
}

/* ---- clock ----------------------------------------------------------------- */

static double media_clock(void) {
    if (paused || ended) return clock_base;
    if (audio_rate) {
        int64_t played = audio_written - audio_queued();
        return clock_base + (double)(played > 0 ? played : 0) / (audio_rate * 4.0);
    }
    return clock_base + (now_s() - wall_start);
}

/* Restarts the clock at media time t (after a pause or a seek). */
static void clock_restart(double t) {
    clock_base = t;
    wall_start = now_s();
    audio_written = 0;
}

/* ---- video ----------------------------------------------------------------- */

static double frame_time(AVFrame* f, AVStream* st) {
    int64_t ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
    if (ts == AV_NOPTS_VALUE) return -1;
    if (st->start_time != AV_NOPTS_VALUE) ts -= st->start_time;
    return ts * av_q2d(st->time_base);
}

static void vq_clear(void) {
    for (int i = 0; i < vq_len; i++) av_frame_free(&vq[i]);
    vq_len = 0;
}

static void format_time(char* out, size_t size, double t) {
    if (t < 0) t = 0;
    int s = (int)t;
    if (s >= 3600) snprintf(out, size, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else snprintf(out, size, "%d:%02d", s / 60, s % 60);
}

/* A one-bit status box in the top-left corner while paused or ended. */
static void draw_status(gfx_surface_t* s) {
    if (!paused && !ended && vidx >= 0) return;
    char now[16], len[16], text[96];
    format_time(now, sizeof now, media_clock());
    format_time(len, sizeof len, fmt->duration > 0 ? fmt->duration / (double)AV_TIME_BASE : 0);
    snprintf(text, sizeof text, "%s  %s / %s", ended ? "Ended" : paused ? "Paused" : "Playing", now, len);
    int fw = gfx_font_width(font), fh = gfx_font_height(font);
    int w = gfx_text_width(font, text) + 2 * fw, h = fh + 8;
    gfx_rect_t r = gfx_rect(8, 8, w, h);
    gfx_fill_rect(s, gfx_rect(r.x + 2, r.y + 2, w, h), GFX_BLACK); /* shadow */
    gfx_fill_rect(s, r, GFX_WHITE);
    gfx_draw_rect(s, r, 1, GFX_BLACK);
    gfx_draw_text(s, font, r.x + fw, r.y + 4, text, GFX_BLACK);
}

/* Draws the shown frame (or, for sound only, the file name) and presents. */
static void redraw(void) {
    gfx_surface_t* s = cykwin_window_surface(win);
    if (!s) return;
    int W = s->width, H = s->height;
    if (shown && W > 0 && H > 0) {
        AVRational sar = shown->sample_aspect_ratio.num ? shown->sample_aspect_ratio : (AVRational){ 1, 1 };
        double aspect = shown->width * av_q2d(sar) / shown->height;
        int w = W, h = (int)(W / aspect + 0.5);
        if (h > H) {
            h = H;
            w = (int)(H * aspect + 0.5);
        }
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        int x = (W - w) / 2, y = (H - h) / 2;
        if (y > 0) {
            gfx_fill_rect(s, gfx_rect(0, 0, W, y), GFX_BLACK);
            gfx_fill_rect(s, gfx_rect(0, y + h, W, H - y - h), GFX_BLACK);
        }
        if (x > 0) {
            gfx_fill_rect(s, gfx_rect(0, y, x, h), GFX_BLACK);
            gfx_fill_rect(s, gfx_rect(x + w, y, W - x - w, h), GFX_BLACK);
        }
        sws = sws_getCachedContext(sws, shown->width, shown->height, shown->format, w, h, AV_PIX_FMT_BGRA,
                                   SWS_BILINEAR, 0, 0, 0);
        if (sws) {
            uint8_t* dst[4] = { (uint8_t*)(s->pixels + (size_t)y * s->stride + x) };
            int dst_stride[4] = { s->stride * 4 };
            sws_scale(sws, (const uint8_t* const*)shown->data, shown->linesize, 0, shown->height, dst, dst_stride);
        }
    } else {
        gfx_clear(s, GFX_WHITE);
        int fh = gfx_font_height(font);
        gfx_draw_text(s, font, (W - gfx_text_width(font, name)) / 2, H / 2 - fh, name, GFX_BLACK);
        if (vidx < 0) { /* sound only: the time under the name */
            char now[16], len[16], text[48];
            format_time(now, sizeof now, media_clock());
            format_time(len, sizeof len, fmt->duration > 0 ? fmt->duration / (double)AV_TIME_BASE : 0);
            snprintf(text, sizeof text, "%s / %s", now, len);
            gfx_draw_text(s, font, (W - gfx_text_width(font, text)) / 2, H / 2 + 4, text, GFX_BLACK);
        }
    }
    draw_status(s);
    cykwin_window_present(win, 0, 0);
}

static void show(AVFrame* f) {
    av_frame_free(&shown);
    shown = f;
    redraw();
}

/* ---- decoding -------------------------------------------------------------- */

static void drain(AVCodecContext* dec, int is_video) {
    while (avcodec_receive_frame(dec, frame) == 0) {
        if (is_video) {
            if (vq_len == VIDEO_QUEUE_MAX) { /* reading far ahead for the sound: drop the oldest */
                av_frame_free(&vq[0]);
                memmove(vq, vq + 1, sizeof vq[0] * (VIDEO_QUEUE_MAX - 1));
                memmove(vq_pts, vq_pts + 1, sizeof vq_pts[0] * (VIDEO_QUEUE_MAX - 1));
                vq_len--;
            }
            vq[vq_len] = av_frame_clone(frame);
            vq_pts[vq_len] = frame_time(frame, fmt->streams[vidx]);
            if (vq[vq_len]) vq_len++;
        } else if (frame_time(frame, fmt->streams[aidx]) + (double)frame->nb_samples / frame->sample_rate >=
                   audio_from) {
            audio_add(frame);
        }
        av_frame_unref(frame);
    }
}

/* Reads and decodes one packet; at the end of the file flushes the decoders. */
static void read_one(void) {
    if (eof) return;
    int r = av_read_frame(fmt, pkt);
    if (r < 0) {
        eof = 1;
        if (vdec) {
            avcodec_send_packet(vdec, 0);
            drain(vdec, 1);
        }
        if (adec) {
            avcodec_send_packet(adec, 0);
            drain(adec, 0);
        }
        return;
    }
    if (pkt->stream_index == vidx && vdec) {
        avcodec_send_packet(vdec, pkt); /* a bad packet is skipped */
        drain(vdec, 1);
    } else if (pkt->stream_index == aidx && adec && audio_rate) {
        avcodec_send_packet(adec, pkt);
        drain(adec, 0);
    }
    av_packet_unref(pkt);
}

static void seek_to(double t) {
    double len = fmt->duration > 0 ? fmt->duration / (double)AV_TIME_BASE : 0;
    if (len > 0 && t > len - 1) t = len - 1;
    if (t < 0) t = 0;
    int64_t ts = (int64_t)(t * AV_TIME_BASE);
    if (fmt->start_time != AV_NOPTS_VALUE) ts += fmt->start_time;
    if (avformat_seek_file(fmt, -1, INT64_MIN, ts, ts, 0) < 0) return;
    if (vdec) avcodec_flush_buffers(vdec);
    if (adec) avcodec_flush_buffers(adec);
    vq_clear();
    eof = ended = 0;
    audio_close();
    if (!paused) audio_open();
    clock_restart(t);
    audio_from = t;
    /* Skip to the first frame at or after t, so the picture matches the clock. */
    if (vidx >= 0) {
        while (!eof) {
            while (vq_len && vq_len > 1 && vq_pts[0] >= 0 && vq_pts[1] <= t) {
                av_frame_free(&vq[0]);
                memmove(vq, vq + 1, sizeof vq[0] * (vq_len - 1));
                memmove(vq_pts, vq_pts + 1, sizeof vq_pts[0] * (vq_len - 1));
                vq_len--;
            }
            if (vq_len >= 2 || (vq_len == 1 && vq_pts[0] >= t)) break;
            read_one();
        }
        if (vq_len) {
            show(vq[0]);
            memmove(vq, vq + 1, sizeof vq[0] * (vq_len - 1));
            memmove(vq_pts, vq_pts + 1, sizeof vq_pts[0] * (vq_len - 1));
            vq_len--;
        }
    }
    redraw();
}

static void set_paused(int p) {
    if (p == paused) return;
    if (p) {
        double t = media_clock();
        audio_close();
        paused = 1;
        clock_base = t;
    } else {
        paused = 0;
        audio_open();
        clock_restart(clock_base);
    }
    redraw();
}

/* ---- setup ----------------------------------------------------------------- */

static AVCodecContext* open_decoder(int idx) {
    AVStream* st = fmt->streams[idx];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) return 0;
    AVCodecContext* c = avcodec_alloc_context3(codec);
    if (!c) return 0;
    avcodec_parameters_to_context(c, st->codecpar);
    c->pkt_timebase = st->time_base;
    c->thread_count = 0; /* as many as there are processors */
    if (avcodec_open2(c, codec, 0) < 0) avcodec_free_context(&c);
    return c;
}

static void usage(void) {
    fprintf(stderr, "usage: cykplay [-n] [-x] FILE|URL\n");
    exit(2);
}

int main(int argc, char** argv) {
    int exit_at_end = 0, opt;
    while ((opt = getopt(argc, argv, "nxh")) != -1) {
        if (opt == 'n') no_sound = 1;
        else if (opt == 'x') exit_at_end = 1;
        else usage();
    }
    if (optind != argc - 1) usage();
    const char* path = argv[optind];
    name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;

    avformat_network_init();
    int r = avformat_open_input(&fmt, path, 0, 0);
    if (r < 0) {
        fprintf(stderr, "cykplay: %s: %s\n", path, av_err2str(r));
        return 1;
    }
    if ((r = avformat_find_stream_info(fmt, 0)) < 0) {
        fprintf(stderr, "cykplay: %s: %s\n", path, av_err2str(r));
        return 1;
    }
    vidx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, 0, 0);
    aidx = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, vidx, 0, 0);
    if (vidx >= 0 && (fmt->streams[vidx]->disposition & AV_DISPOSITION_ATTACHED_PIC)) vidx = -1; /* cover art */
    if (vidx >= 0 && !(vdec = open_decoder(vidx))) {
        fprintf(stderr, "cykplay: no decoder for the video\n");
        vidx = -1;
    }
    if (aidx >= 0 && !(adec = open_decoder(aidx))) {
        fprintf(stderr, "cykplay: no decoder for the sound\n");
        aidx = -1;
    }
    if (vidx < 0 && aidx < 0) {
        fprintf(stderr, "cykplay: %s: nothing to play\n", path);
        return 1;
    }
    pkt = av_packet_alloc();
    frame = av_frame_alloc();

    conn = cykwin_connect("cykplay");
    if (!conn) {
        fprintf(stderr, "cykplay: cannot reach the window server: %s\n", strerror(errno));
        return 1;
    }
    font = gfx_font_default();
    int sw = cykwin_screen_width(conn), sh = cykwin_screen_height(conn);
    int w = 360, h = 120;
    if (vdec) {
        AVRational sar = vdec->sample_aspect_ratio.num ? vdec->sample_aspect_ratio : (AVRational){ 1, 1 };
        w = (int)(vdec->width * av_q2d(sar) + 0.5);
        h = vdec->height;
        /* Fit within most of the screen, below the menu bar. */
        int maxw = sw * 9 / 10, maxh = sh * 8 / 10;
        if (w > maxw) {
            h = h * maxw / w;
            w = maxw;
        }
        if (h > maxh) {
            w = w * maxh / h;
            h = maxh;
        }
    }
    char title[160];
    snprintf(title, sizeof title, "%s - cykplay", name);
    win = cykwin_window_create(conn, title, CYKWIN_POS_AUTO, CYKWIN_POS_AUTO, w, h,
                               CYKWIN_WINDOW_OPAQUE | (vdec ? 0 : CYKWIN_WINDOW_FIXED_SIZE));
    if (!win) {
        fprintf(stderr, "cykplay: cannot make a window: %s\n", strerror(errno));
        return 1;
    }
    if (vdec) cykwin_window_set_size_limits(win, 160, 90, 0, 0);

    audio_open();
    if (aidx >= 0 && !audio_rate && !no_sound) fprintf(stderr, "cykplay: no sound device; playing silently\n");
    clock_restart(0);
    redraw();

    double last_status = 0;
    for (;;) {
        /* Read ahead: enough decoded video, enough queued sound. */
        if (!paused) {
            int guard = 0;
            while (!eof && guard++ < 64 &&
                   ((vidx >= 0 && vq_len < VIDEO_QUEUE_MIN) || audio_low()))
                read_one();
            audio_flush();
        }

        /* Show the newest due frame, dropping older due ones. */
        double clk = media_clock();
        if (!paused && vq_len) {
            int due = -1;
            for (int i = 0; i < vq_len && (vq_pts[i] < 0 || vq_pts[i] <= clk); i++) due = i;
            if (due >= 0) {
                for (int i = 0; i < due; i++) av_frame_free(&vq[i]);
                AVFrame* f = vq[due];
                memmove(vq, vq + due + 1, sizeof vq[0] * (vq_len - due - 1));
                memmove(vq_pts, vq_pts + due + 1, sizeof vq_pts[0] * (vq_len - due - 1));
                vq_len -= due + 1;
                show(f);
            }
        }
        if (vidx < 0 && !paused && clk - last_status >= 0.5) { /* sound only: tick the time */
            last_status = clk;
            redraw();
        }

        /* The end: everything read, shown and played. A driver that keeps
         * some silence queued gets the queued time plus half a second. */
        static double drain_deadline;
        if (!eof || vq_len || abuf_len || ended || paused) drain_deadline = 0;
        else if (!drain_deadline) drain_deadline = now_s() + (audio_rate ? audio_queued() / (audio_rate * 4.0) : 0) + 0.5;
        if (eof && !vq_len && !ended && !paused && abuf_len == 0 && (audio_queued() == 0 || now_s() > drain_deadline)) {
            if (exit_at_end) break;
            double end = media_clock(), len = fmt->duration > 0 ? fmt->duration / (double)AV_TIME_BASE : 0;
            clock_base = len > 0 && end > len ? len : end; /* stops here */
            ended = 1;
            audio_close();
            redraw();
        }

        /* Wait for input until the next frame is due. */
        int timeout = 100;
        if (!paused && !ended) {
            if (vq_len && vq_pts[0] >= 0) {
                double d = (vq_pts[0] - media_clock()) * 1000;
                timeout = d < 1 ? 1 : d > 100 ? 100 : (int)d;
            } else {
                timeout = 10;
            }
        }
        cykwin_event_t ev;
        int got = cykwin_next_event(conn, &ev, timeout);
        if (got < 0) break;
        if (got == 0) continue;
        if (ev.type == CYKWIN_EVENT_CLOSE) break;
        if (ev.type == CYKWIN_EVENT_CONFIGURE) {
            if (ev.width > 0 && ev.height > 0 &&
                (ev.width != cykwin_window_width(win) || ev.height != cykwin_window_height(win)))
                cykwin_window_resize(win, ev.width, ev.height);
            redraw();
        } else if (ev.type == CYKWIN_EVENT_KEY && ev.value) {
            double t = paused ? clock_base : media_clock();
            switch (ev.key) {
            case CYK_KEY_ESC:
            case CYK_KEY_Q: goto out;
            case CYK_KEY_SPACE:
                if (ended) {
                    paused = 0;
                    seek_to(0);
                } else set_paused(!paused);
                break;
            case CYK_KEY_LEFT: seek_to(t - SEEK_SHORT); break;
            case CYK_KEY_RIGHT: seek_to(t + SEEK_SHORT); break;
            case CYK_KEY_DOWN: seek_to(t - SEEK_LONG); break;
            case CYK_KEY_UP: seek_to(t + SEEK_LONG); break;
            case CYK_KEY_M: muted = !muted; break;
            case CYK_KEY_F:
                if (vdec) {
                    static int maximised;
                    maximised = !maximised;
                    cykwin_window_set_state(win, maximised ? CYKWIN_STATE_MAXIMISED : 0);
                }
                break;
            default: break;
            }
        }
    }
out:
    audio_close();
    vq_clear();
    av_frame_free(&shown);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&vdec);
    avcodec_free_context(&adec);
    avformat_close_input(&fmt);
    sws_freeContext(sws);
    swr_free(&swr);
    cykwin_window_destroy(win);
    cykwin_disconnect(conn);
    return 0;
}
