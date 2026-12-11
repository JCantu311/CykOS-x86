/* cykossink: a GStreamer audio sink for the CykOS kernel's PCM stream
 * (SYS_SOUND_STREAM_*, see src/drivers/README.md). The kernel plays one
 * stream of interleaved 16-bit stereo samples at the rate the sound driver
 * accepts; writes take what fits in its queue, and the queued byte count
 * gives the sink's delay. Ranked primary, so autoaudiosink (and WebKit)
 * picks it. Copied into gst-plugins-good/sys/cykos by ports/gstreamer. */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <gst/gst.h>
#include <gst/audio/audio.h>
#include <gst/audio/gstaudiosink.h>
#include <time.h>
#include <cykos/syscall.h>

#define CYKOS_SINK_RATE 48000        /* the rate asked for; the driver may answer another */
#define CYKOS_SINK_FRAME_BYTES 4     /* S16LE stereo */
#define CYKOS_SINK_WAIT_NS 2000000L  /* sleep while the kernel queue is full */

typedef struct {
  GstAudioSink parent;
  gint rate;                         /* the open stream's rate, or 0 */
  gboolean stopping;
} GstCykosSink;

typedef struct {
  GstAudioSinkClass parent_class;
} GstCykosSinkClass;

GType gst_cykos_sink_get_type (void);
#define GST_TYPE_CYKOS_SINK (gst_cykos_sink_get_type ())
#define GST_CYKOS_SINK(obj) ((GstCykosSink *) (obj))

G_DEFINE_TYPE (GstCykosSink, gst_cykos_sink, GST_TYPE_AUDIO_SINK);

static int
cykos_sound (int number, int a, int b)
{
  int r;
  __asm__ volatile ("int $0x80":"=a" (r):"a" (number), "b" (a), "c" (b),
      "d" (0):"memory");
  return r;
}

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS ("audio/x-raw, format = (string) S16LE, "
        "layout = (string) interleaved, rate = (int) [ 8000, 192000 ], "
        "channels = (int) 2, channel-mask = (bitmask) 0x3"));

/* The driver's rate, learned by opening the stream (kept open). */
static gboolean
gst_cykos_sink_open (GstAudioSink * asink)
{
  GstCykosSink *self = GST_CYKOS_SINK (asink);
  int rate = cykos_sound (SYS_SOUND_STREAM_OPEN, CYKOS_SINK_RATE, 0);
  if (rate <= 0) {
    GST_ELEMENT_ERROR (self, RESOURCE, OPEN_WRITE,
        ("No sound device plays PCM streams."), ("SYS_SOUND_STREAM_OPEN: %d", rate));
    return FALSE;
  }
  self->rate = rate;
  return TRUE;
}

static GstCaps *
gst_cykos_sink_getcaps (GstBaseSink * bsink, GstCaps * filter)
{
  GstCykosSink *self = GST_CYKOS_SINK (bsink);
  GstCaps *caps;
  if (self->rate > 0) {
    caps = gst_caps_new_simple ("audio/x-raw",
        "format", G_TYPE_STRING, "S16LE",
        "layout", G_TYPE_STRING, "interleaved",
        "rate", G_TYPE_INT, self->rate,
        "channels", G_TYPE_INT, 2,
        "channel-mask", GST_TYPE_BITMASK, (guint64) 0x3, NULL);
  } else {
    caps = gst_pad_get_pad_template_caps (GST_BASE_SINK_PAD (bsink));
  }
  if (filter) {
    GstCaps *both = gst_caps_intersect_full (filter, caps, GST_CAPS_INTERSECT_FIRST);
    gst_caps_unref (caps);
    caps = both;
  }
  return caps;
}

static gboolean
gst_cykos_sink_prepare (GstAudioSink * asink, GstAudioRingBufferSpec * spec)
{
  GstCykosSink *self = GST_CYKOS_SINK (asink);
  if (GST_AUDIO_INFO_RATE (&spec->info) != self->rate
      || GST_AUDIO_INFO_CHANNELS (&spec->info) != 2
      || GST_AUDIO_INFO_FORMAT (&spec->info) != GST_AUDIO_FORMAT_S16LE)
    return FALSE;
  /* Segments of 10 ms, 25 of them: the ring buffer holds 250 ms, as
   * cykplay keeps queued. */
  spec->segsize = self->rate / 100 * CYKOS_SINK_FRAME_BYTES;
  spec->segtotal = 25;
  self->stopping = FALSE;
  return TRUE;
}

static gboolean
gst_cykos_sink_unprepare (GstAudioSink * asink)
{
  (void) asink;
  return TRUE;
}

static gboolean
gst_cykos_sink_close (GstAudioSink * asink)
{
  GstCykosSink *self = GST_CYKOS_SINK (asink);
  if (self->rate > 0)
    cykos_sound (SYS_SOUND_STREAM_CLOSE, 0, 0);
  self->rate = 0;
  return TRUE;
}

/* Blocks until every byte is queued in the kernel (or reset is called). */
static gint
gst_cykos_sink_write (GstAudioSink * asink, gpointer data, guint length)
{
  GstCykosSink *self = GST_CYKOS_SINK (asink);
  const guint8 *bytes = data;
  guint done = 0;
  length &= ~(guint) (CYKOS_SINK_FRAME_BYTES - 1);
  while (done < length && !g_atomic_int_get (&self->stopping)) {
    int written = cykos_sound (SYS_SOUND_STREAM_WRITE, (int) (gsize) (bytes + done),
        (int) (length - done));
    if (written < 0) {
      GST_ELEMENT_ERROR (self, RESOURCE, WRITE, (NULL),
          ("SYS_SOUND_STREAM_WRITE: %d", written));
      return -1;
    }
    done += (guint) written;
    if (done < length) {
      struct timespec wait = { 0, CYKOS_SINK_WAIT_NS };
      nanosleep (&wait, NULL);
    }
  }
  return (gint) length;
}

/* Frames written but not yet played. */
static guint
gst_cykos_sink_delay (GstAudioSink * asink)
{
  GstCykosSink *self = GST_CYKOS_SINK (asink);
  int queued = self->rate > 0 ? cykos_sound (SYS_SOUND_STREAM_QUEUED, 0, 0) : 0;
  return queued > 0 ? (guint) queued / CYKOS_SINK_FRAME_BYTES : 0;
}

/* Drops what is queued: the kernel has no flush, so close and reopen. */
static void
gst_cykos_sink_reset (GstAudioSink * asink)
{
  GstCykosSink *self = GST_CYKOS_SINK (asink);
  g_atomic_int_set (&self->stopping, TRUE);
  if (self->rate > 0) {
    cykos_sound (SYS_SOUND_STREAM_CLOSE, 0, 0);
    int rate = cykos_sound (SYS_SOUND_STREAM_OPEN, self->rate, 0);
    if (rate != self->rate)
      GST_WARNING_OBJECT (self, "reopened the stream at %d Hz, not %d", rate, self->rate);
  }
  g_atomic_int_set (&self->stopping, FALSE);
}

static void
gst_cykos_sink_class_init (GstCykosSinkClass * klass)
{
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstBaseSinkClass *basesink_class = GST_BASE_SINK_CLASS (klass);
  GstAudioSinkClass *audiosink_class = GST_AUDIO_SINK_CLASS (klass);

  gst_element_class_set_static_metadata (element_class, "CykOS audio sink",
      "Sink/Audio", "Plays audio through the CykOS kernel's PCM stream",
      "CykOS");
  gst_element_class_add_static_pad_template (element_class, &sink_template);

  basesink_class->get_caps = GST_DEBUG_FUNCPTR (gst_cykos_sink_getcaps);
  audiosink_class->open = GST_DEBUG_FUNCPTR (gst_cykos_sink_open);
  audiosink_class->prepare = GST_DEBUG_FUNCPTR (gst_cykos_sink_prepare);
  audiosink_class->unprepare = GST_DEBUG_FUNCPTR (gst_cykos_sink_unprepare);
  audiosink_class->close = GST_DEBUG_FUNCPTR (gst_cykos_sink_close);
  audiosink_class->write = GST_DEBUG_FUNCPTR (gst_cykos_sink_write);
  audiosink_class->delay = GST_DEBUG_FUNCPTR (gst_cykos_sink_delay);
  audiosink_class->reset = GST_DEBUG_FUNCPTR (gst_cykos_sink_reset);
}

static void
gst_cykos_sink_init (GstCykosSink * self)
{
  self->rate = 0;
  self->stopping = FALSE;
}

static gboolean
plugin_init (GstPlugin * plugin)
{
  return gst_element_register (plugin, "cykossink", GST_RANK_PRIMARY,
      GST_TYPE_CYKOS_SINK);
}

GST_PLUGIN_DEFINE (GST_VERSION_MAJOR, GST_VERSION_MINOR, cykos,
    "CykOS audio output", plugin_init, VERSION, "LGPL", GST_PACKAGE_NAME,
    GST_PACKAGE_ORIGIN);
