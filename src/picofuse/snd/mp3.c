#include "pvmp3decoder_api.h"
#include <picofuse/snd/mp3.h>
#include <picofuse/sys.h>
#include <string.h>

// MP3 decoding, around PacketVideo's decoder (third_party/pvmp3), which
// decodes a whole MP3 frame at a time. An MP3 frame's a "packet" here, to
// tell it from a frame of samples.
//
// What's written's held until there's a whole packet at the front, which is
// decoded as it's written, one called back a write at most. Packets are found by their headers: to start
// with, or after what isn't an MP3, a packet's only taken as one when another
// like it follows it. Packets are counted from the first one of audio, after
// a Xing or Info header, if there is one; the decoder's frames, from the
// start of the first packet, are "raw" here, and the MP3's own start's later
// by the encoder's delay, and the decoder's own, when the LAME tag says.
//
// As packets go by, where some start is noted, about a second apart, so as
// to seek back to them. A packet can be made partly from those before it
// (its "bit reservoir", up to 511 bytes back, or 255 for MPEG-2 and 2.5),
// and its frames overlap the last packet's: so after a seek, enough packets
// before the one sought are decoded, by the least any packet's held so far,
// and their frames dropped.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define _SND_MP3_INPUT 1448    // the largest packet, 1441 bytes, and a header
#define _SND_MP3_INDEX 512     // packet starts noted for seeking
#define _SND_MP3_SAMPLES 1152  // a packet's frames, at most
#define _SND_MP3_BEFORE 257    // packets before one sought, at most, to decode
#define _SND_MP3_DELAY 529     // the decoder's own delay, in frames

// What stays the same from packet to packet: its sync, version, layer and
// rate
#define _SND_MP3_SAME 0xFFFE0C00u

///////////////////////////////////////////////////////////////////////////////
// TYPES

// A packet, from its header
typedef struct {
  uint32_t header;
  uint32_t rate;
  uint32_t bitrate; // kbit/s
  uint16_t length;  // bytes
  uint16_t samples; // frames
  uint8_t channels;
  uint8_t side; // its header, CRC and side information, in bytes
} _snd_mp3_packet_t;

struct snd_mp3_t {
  snd_mp3_callback_t callback;
  void *user;
  tPVMP3DecoderExternal ext;
  void *decoder; // its state, after this, in the same allocation

  // Written, not yet decoded: in[0]'s at offset in the MP3
  uint8_t in[_SND_MP3_INPUT];
  size_t in_len;
  uint64_t offset;
  uint64_t skip; // bytes still to skip, of a tag
  bool head;     // at the MP3's start, where there might be a tag
  bool synced;   // in[0]'s a packet's start
  bool flushing; // at the end of what's written

  // What it is, from its first packet
  bool known;
  snd_mp3_info_t info;
  uint32_t same;    // its header, the parts that stay the same
  uint16_t samples; // frames a packet
  uint64_t start;   // the raw frame of its first
  uint64_t end;     // the raw frame after its last, or 0 for unknown
  uint16_t least;   // the fewest bytes of main data a packet's had

  // Packets
  uint64_t packet; // the one at in[0], once synced
  uint64_t from;   // packets before this aren't decoded
  uint64_t sought; // the one with the frame sought
  uint64_t target; // raw frames before this are dropped

  // Decoded
  int16_t out[_SND_MP3_SAMPLES * 2];
  uint64_t position; // the next to call back with
  bool finished;     // called back with its end
  bool done;         // flushed to its end: what's written next is a new MP3

  // Where packets start: every so many, from the first
  uint32_t index[_SND_MP3_INDEX];
  size_t indexed;
  uint64_t every;
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// kbit/s, for MPEG-1, and MPEG-2 and 2.5
static const uint16_t _snd_mp3_bitrates[2][16] = {
    {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0},
    {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0},
};

// Hz, for MPEG-1, 2 and 2.5
static const uint32_t _snd_mp3_rates[3][3] = {
    {44100, 48000, 32000},
    {22050, 24000, 16000},
    {11025, 12000, 8000},
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static uint32_t _snd_mp3_be32(const uint8_t *p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 |
         p[3];
}

// Whether there's a Layer III packet's header at p, and what it says
static bool _snd_mp3_parse(const uint8_t *p, _snd_mp3_packet_t *packet) {
  uint32_t h = _snd_mp3_be32(p);
  uint32_t version = (h >> 19) & 3u; // 3 MPEG-1, 2 MPEG-2, 0 MPEG-2.5
  uint32_t bitrate = (h >> 12) & 15u;
  uint32_t rate = (h >> 10) & 3u;
  if ((h & 0xFFE00000u) != 0xFFE00000u || version == 1 ||
      ((h >> 17) & 3u) != 1 || bitrate == 0 || bitrate == 15 || rate == 3) {
    return false;
  }
  uint32_t mpeg = version == 3 ? 0 : (version == 2 ? 1 : 2);
  bool lsf = mpeg != 0; // MPEG-2 and 2.5: half the frames
  packet->header = h;
  packet->bitrate = _snd_mp3_bitrates[lsf][bitrate];
  packet->rate = _snd_mp3_rates[mpeg][rate];
  packet->channels = ((h >> 6) & 3u) == 3 ? 1 : 2;
  packet->samples = lsf ? 576 : 1152;
  packet->length =
      (uint16_t)((lsf ? 72000u : 144000u) * packet->bitrate / packet->rate +
                 ((h >> 9) & 1u));
  uint8_t side = lsf ? (packet->channels == 1 ? 9 : 17)
                     : (packet->channels == 1 ? 17 : 32);
  packet->side = (uint8_t)(4 + side + (((h >> 16) & 1u) ? 0 : 2));
  return true;
}

// Drops n bytes from the front of what's held
static void _snd_mp3_drop(snd_mp3_t *mp3, size_t n) {
  memmove(mp3->in, mp3->in + n, mp3->in_len - n);
  mp3->in_len -= n;
  mp3->offset += n;
}

// At the MP3's start: skips any tags, once there's enough to tell
static void _snd_mp3_head(snd_mp3_t *mp3) {
  while (mp3->head && mp3->skip == 0) {
    if (mp3->in_len < 10) {
      // Not a tag, if it doesn't start like one
      if (memcmp(mp3->in, "ID3", mp3->in_len < 3 ? mp3->in_len : 3) != 0) {
        mp3->head = false;
      }
      return;
    }
    const uint8_t *p = mp3->in;
    if (memcmp(p, "ID3", 3) != 0) {
      mp3->head = false;
      return;
    }
    // Its size, 7 bits a byte, after its 10-byte header; and a footer
    uint64_t size =
        10u + ((uint32_t)(p[6] & 0x7F) << 21 | (uint32_t)(p[7] & 0x7F) << 14 |
               (uint32_t)(p[8] & 0x7F) << 7 | (p[9] & 0x7F));
    if (p[5] & 0x10) {
      size += 10;
    }
    size_t held = size < mp3->in_len ? (size_t)size : mp3->in_len;
    _snd_mp3_drop(mp3, held);
    mp3->skip = size - held;
  }
}

// Finds a packet's start: one like the MP3's, with another like it after
// it, or held whole when flushing, as nothing comes after it. False if there
// isn't one yet, keeping what might be
static bool _snd_mp3_sync(snd_mp3_t *mp3) {
  _snd_mp3_packet_t packet, next;
  for (size_t i = 0; i + 4 <= mp3->in_len; i++) {
    if (!_snd_mp3_parse(mp3->in + i, &packet) ||
        (mp3->known && (packet.header & _SND_MP3_SAME) != mp3->same)) {
      continue;
    }
    if (i + packet.length + 4 > mp3->in_len) {
      if (mp3->flushing) {
        if (i + packet.length > mp3->in_len) {
          continue; // not whole, so not one
        }
        _snd_mp3_drop(mp3, i);
        mp3->synced = true;
        return true;
      }
      _snd_mp3_drop(mp3, i); // can't tell yet
      return false;
    }
    if (_snd_mp3_parse(mp3->in + i + packet.length, &next) &&
        (next.header & _SND_MP3_SAME) == (packet.header & _SND_MP3_SAME)) {
      _snd_mp3_drop(mp3, i);
      mp3->synced = true;
      return true;
    }
  }
  _snd_mp3_drop(mp3, mp3->in_len > 3 ? mp3->in_len - 3 : 0);
  return false;
}

// The first packet: what the MP3 is, and if it's a Xing or Info header, its
// length, and its encoder's delay and padding. True if it's that header
static bool _snd_mp3_first(snd_mp3_t *mp3, const _snd_mp3_packet_t *packet) {
  mp3->known = true;
  mp3->same = packet->header & _SND_MP3_SAME;
  mp3->samples = packet->samples;
  mp3->info.rate = packet->rate;
  mp3->info.channels = packet->channels;
  mp3->info.bitrate = packet->bitrate;
  mp3->info.frames = 0;
  mp3->every = packet->rate / packet->samples; // about a second
  mp3->every = mp3->every > 0 ? mp3->every : 1;

  const uint8_t *p = mp3->in + packet->side;
  const uint8_t *last = mp3->in + packet->length;
  if (p + 8 > last || (memcmp(p, "Xing", 4) != 0 && memcmp(p, "Info", 4))) {
    return false;
  }
  uint32_t flags = _snd_mp3_be32(p + 4);
  uint64_t packets = 0;
  p += 8;
  if ((flags & 1u) && p + 4 <= last) {
    packets = _snd_mp3_be32(p);
    p += 4;
  }
  p += (flags & 2u) ? 4 : 0;   // bytes
  p += (flags & 4u) ? 100 : 0; // table of contents
  p += (flags & 8u) ? 4 : 0;   // quality

  // The LAME tag, which FFmpeg writes too: its delay and padding, 12 bits
  // each, after its encoder's name and 12 bytes more
  uint64_t frames = packets * packet->samples;
  if (frames > 0 && p + 24 <= last && p[0] >= 'A' && p[0] <= 'Z') {
    uint32_t delay = (uint32_t)p[21] << 4 | p[22] >> 4;
    uint32_t padding = (uint32_t)(p[22] & 0x0F) << 8 | p[23];
    if (frames > (uint64_t)delay + padding) {
      mp3->start = delay + _SND_MP3_DELAY;
      frames -= delay + padding;
    }
  }
  mp3->info.frames = frames;
  mp3->end = frames > 0 ? mp3->start + frames : 0;
  mp3->target = mp3->start;
  return true;
}

// How many packets before one sought to decode: its frames need the last
// granule before it whole, so that granule's packet, and the one before it
// for MPEG-2 and 2.5, which have one granule a packet; and enough before
// those for their bit reservoir, from the least main data seen. A VBR MP3
// seeking ahead, to packets smaller than any seen yet, might start too late
// for the first frames to be exact
static uint64_t _snd_mp3_before(const snd_mp3_t *mp3) {
  bool lsf = mp3->samples == 576;
  uint32_t reservoir = lsf ? 255 : 511;
  if (mp3->least == 0) {
    return _SND_MP3_BEFORE;
  }
  uint64_t before = (lsf ? 2u : 1u) + (reservoir + mp3->least - 1u) / mp3->least;
  return before < _SND_MP3_BEFORE ? before : _SND_MP3_BEFORE;
}

// Whether the packets up to the MP3's end have all been taken, or it's all
// been called back with, if its end is known
static bool _snd_mp3_ended(const snd_mp3_t *mp3) {
  return mp3->known && mp3->end > 0 &&
         (mp3->packet * mp3->samples >= mp3->end ||
          mp3->start + mp3->position >= mp3->end);
}

// Notes where the packet at in[0] starts, if it's one to note. The index
// is halved, every other dropped, when it's full
static void _snd_mp3_note(snd_mp3_t *mp3) {
  if (mp3->packet % mp3->every != 0) {
    return;
  }
  if (mp3->packet / mp3->every == _SND_MP3_INDEX) {
    for (size_t i = 0; i < _SND_MP3_INDEX / 2; i++) {
      mp3->index[i] = mp3->index[i * 2];
    }
    mp3->indexed = _SND_MP3_INDEX / 2;
    mp3->every *= 2;
    if (mp3->packet % mp3->every != 0) {
      return;
    }
  }
  if (mp3->packet / mp3->every == mp3->indexed) {
    mp3->index[mp3->indexed++] = (uint32_t)mp3->offset;
  }
}

// Calls back with the end, once
static void _snd_mp3_finish(snd_mp3_t *mp3) {
  if (!mp3->finished) {
    mp3->finished = true;
    mp3->callback(mp3->known ? &mp3->info : NULL, mp3->position, NULL, 0,
                  mp3->user);
  }
}

// Decodes the packet at in[0], and calls back with its frames, but those
// before the target, and after the end; and with the end, if that's
// reached. A packet the decoder can't make sense of is silence. True if it
// called back with frames
static bool _snd_mp3_decode(snd_mp3_t *mp3, const _snd_mp3_packet_t *packet) {
  tPVMP3DecoderExternal *ext = &mp3->ext;
  ext->pInputBuffer = mp3->in;
  ext->inputBufferCurrentLength = packet->length;
  ext->inputBufferUsedLength = 0;
  ext->inputBufferMaxLength = 0;
  ext->pOutputBuffer = mp3->out;
  ext->outputFrameSize = _SND_MP3_SAMPLES * 2;
  ERROR_CODE error = pvmp3_framedecoder(ext, mp3->decoder);
  size_t channels = mp3->info.channels;
  if (error != NO_DECODING_ERROR || ext->num_channels != (int16)channels ||
      (size_t)ext->outputFrameSize != packet->samples * channels) {
    memset(mp3->out, 0, packet->samples * channels * sizeof(int16_t));
  }

  uint64_t first = mp3->packet * mp3->samples;
  uint64_t last = first + packet->samples;
  if (mp3->end > 0 && last > mp3->end) {
    last = mp3->end > first ? mp3->end : first;
  }
  size_t from =
      mp3->target > first
          ? (size_t)(mp3->target < last ? mp3->target - first : last - first)
          : 0;
  size_t n = (size_t)(last - first) - from;
  if (n > 0) {
    uint64_t position = mp3->position;
    mp3->position += n;
    mp3->callback(&mp3->info, position, mp3->out + from * channels, n,
                  mp3->user);
  }
  if (mp3->end > 0 && mp3->start + mp3->position >= mp3->end) {
    _snd_mp3_finish(mp3);
  }
  return n > 0;
}

// Takes the next packet: decoded, or skipped before a frame sought. False
// if there isn't one yet; called set if it called back with frames
static bool _snd_mp3_next(snd_mp3_t *mp3, bool *called) {
  // Not while a tag at its start might be coming
  if (mp3->head || mp3->skip > 0) {
    return false;
  }
  if (!mp3->synced && !_snd_mp3_sync(mp3)) {
    return false;
  }
  _snd_mp3_packet_t packet;
  if (mp3->in_len < 4) {
    return false;
  }
  if (!_snd_mp3_parse(mp3->in, &packet) ||
      (mp3->known && (packet.header & _SND_MP3_SAME) != mp3->same)) {
    mp3->synced = false;
    return true;
  }
  if (mp3->in_len < packet.length) {
    return false;
  }
  if (!mp3->known && _snd_mp3_first(mp3, &packet)) {
    _snd_mp3_drop(mp3, packet.length); // a header, not audio
    return true;
  }
  _snd_mp3_note(mp3);
  if (packet.length > packet.side &&
      (mp3->least == 0 || packet.length - packet.side < mp3->least)) {
    mp3->least = (uint16_t)(packet.length - packet.side);
  }

  // Before one sought: skipped, unless it's one of those it's made from
  if (mp3->packet < mp3->from &&
      mp3->sought - mp3->packet <= _snd_mp3_before(mp3)) {
    mp3->from = mp3->packet;
  }
  if (mp3->packet >= mp3->from) {
    *called = _snd_mp3_decode(mp3, &packet);
  }
  _snd_mp3_drop(mp3, packet.length);
  mp3->packet++;
  return true;
}

// Takes packets held, until one's called back with, or there's none whole.
// True if one was
static bool _snd_mp3_take(snd_mp3_t *mp3) {
  bool called = false;
  while (!called && !_snd_mp3_ended(mp3) && _snd_mp3_next(mp3, &called)) {
  }
  return called;
}

// To a new MP3's start
static void _snd_mp3_reset(snd_mp3_t *mp3) {
  snd_mp3_callback_t callback = mp3->callback;
  void *user = mp3->user;
  void *decoder = mp3->decoder;
  memset(mp3, 0, sizeof(snd_mp3_t));
  mp3->callback = callback;
  mp3->user = user;
  mp3->decoder = decoder;
  mp3->ext.equalizerType = flat;
  mp3->ext.crcEnabled = false;
  pvmp3_InitDecoder(&mp3->ext, mp3->decoder);
  mp3->head = true;
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

snd_mp3_t *snd_mp3_init(snd_mp3_callback_t callback, void *user) {
  if (callback == NULL) {
    return NULL;
  }
  // The decoder's state after it, aligned
  size_t size = (sizeof(snd_mp3_t) + 7u) & ~(size_t)7u;
  uint8_t *mem = sys_malloc(size + pvmp3_decoderMemRequirements());
  if (mem == NULL) {
    return NULL;
  }
  snd_mp3_t *mp3 = (snd_mp3_t *)mem;
  mp3->callback = callback;
  mp3->user = user;
  mp3->decoder = mem + size;
  _snd_mp3_reset(mp3);
  return mp3;
}

void snd_mp3_deinit(snd_mp3_t *mp3) {
  sys_free(mp3);
}

size_t snd_mp3_write(snd_mp3_t *mp3, const void *data, size_t n) {
  if (mp3 == NULL) {
    return 0;
  }
  // A new MP3 after one that's done: reset only now, so it can still seek
  if (data != NULL && mp3->done) {
    _snd_mp3_reset(mp3);
  }
  // What's held first
  mp3->flushing = data == NULL;
  bool called = _snd_mp3_take(mp3);
  mp3->flushing = false;
  if (data == NULL) {
    // Once there's nothing more, or it's called back with its end
    if (!called || mp3->finished) {
      _snd_mp3_finish(mp3);
      mp3->done = true;
    }
    return 0;
  }

  const uint8_t *p = data;
  size_t taken = 0;
  while (taken < n) {
    // What's after its end, such as a tag
    if (_snd_mp3_ended(mp3)) {
      _snd_mp3_finish(mp3);
      return n;
    }
    // The rest of a tag
    if (mp3->skip > 0) {
      size_t k = mp3->skip < n - taken ? (size_t)mp3->skip : n - taken;
      mp3->skip -= k;
      mp3->offset += k;
      taken += k;
      continue;
    }
    size_t room = _SND_MP3_INPUT - mp3->in_len;
    if (room == 0 && !mp3->synced) {
      _snd_mp3_sync(mp3); // what isn't an MP3 makes room
      room = _SND_MP3_INPUT - mp3->in_len;
    }
    size_t k = room < n - taken ? room : n - taken;
    if (k == 0) {
      break;
    }
    memcpy(mp3->in + mp3->in_len, p + taken, k);
    mp3->in_len += k;
    taken += k;
    _snd_mp3_head(mp3);
    if (!called) {
      called = _snd_mp3_take(mp3);
    }
  }
  return taken;
}

void snd_mp3_reset(snd_mp3_t *mp3) {
  if (mp3 != NULL) {
    _snd_mp3_reset(mp3);
  }
}

int64_t snd_mp3_seek(snd_mp3_t *mp3, uint64_t frame) {
  if (mp3 == NULL || !mp3->known || mp3->indexed == 0 ||
      (mp3->info.frames > 0 && frame > mp3->info.frames)) {
    return -1;
  }
  uint64_t raw = mp3->start + frame;
  uint64_t sought = raw / mp3->samples;

  // The last noted that's far enough before it, or the last noted
  uint64_t before = _snd_mp3_before(mp3);
  uint64_t first = sought > before ? sought - before : 0;
  size_t i = (size_t)(first / mp3->every);
  i = i < mp3->indexed ? i : mp3->indexed - 1;

  pvmp3_InitDecoder(&mp3->ext, mp3->decoder);
  mp3->in_len = 0;
  mp3->offset = mp3->index[i];
  mp3->skip = 0;
  mp3->head = false;
  mp3->synced = true;
  mp3->packet = i * mp3->every;
  mp3->from = sought;
  mp3->sought = sought;
  mp3->target = raw;
  mp3->position = frame;
  mp3->finished = false;
  mp3->done = false;
  return (int64_t)mp3->offset;
}
