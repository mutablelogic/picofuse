/**
 * @file mp3.h
 * @brief MP3 decoding
 * @defgroup SoundMP3 MP3
 * @ingroup Sound
 *
 * Decodes MP3 (MPEG-1, 2 and 2.5 Layer III) into 16-bit frames: its bytes
 * are written in, from a file, a network connection or memory, as they come,
 * and frames are read out as they're decoded. A tag before it (ID3v2) is
 * skipped. Its length, in frames, is known if its first frame says (a Xing
 * or Info header, which LAME and FFmpeg write), and then so is the encoder's
 * delay and padding, which are trimmed, so a track decodes to exactly its
 * length, and tracks play one after another without a gap.
 *
 * It can seek to any frame, exactly: it says where in the MP3 to write from
 * next. Seeking back's quick, as it notes where frames start as it goes;
 * seeking ahead past what's been written means it's written from the last
 * one it noted, and it skips ahead, reading only each frame's header.
 *
 * The decoder is PacketVideo's, from Android (third_party/pvmp3), in integers
 * only. On an RP2040 at 125 MHz, it decodes 44.1 kHz stereo at about 1.5
 * times the speed it plays.
 *
 * @code
 * snd_mp3_t *mp3 = snd_mp3_init();
 * char data[512];
 * int16_t frames[256 * 2];
 * size_t n;
 * while ((n = sys_iostream_read(file, data, sizeof(data))) > 0) {
 *   size_t written = 0;
 *   while (written < n) {
 *     written += snd_mp3_write(mp3, data + written, n - written);
 *     size_t decoded;
 *     while ((decoded = snd_mp3_read(mp3, frames, 256)) > 0) {
 *       // ...play them
 *     }
 *   }
 * }
 * snd_mp3_deinit(mp3);
 * @endcode
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief An MP3 decoder.
 * @ingroup SoundMP3
 * @headerfile mp3.h picofuse/snd.h
 */
typedef struct snd_mp3_t snd_mp3_t;

/**
 * @brief What an MP3 is, from its first frame.
 * @ingroup SoundMP3
 * @headerfile mp3.h picofuse/snd.h
 */
typedef struct {
  uint32_t rate;    ///< Frames a second
  uint8_t channels; ///< 1 for mono, 2 for stereo
  uint64_t frames;  ///< Its length, or 0 if its first frame doesn't say
  uint32_t bitrate; ///< Its first frame's bitrate, in kbit/s
} snd_mp3_info_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/**
 * @brief Make an MP3 decoder.
 * @ingroup SoundMP3
 * @return The decoder, or NULL if there's not enough memory: it takes about
 * 37 KB of the heap.
 */
snd_mp3_t *snd_mp3_init(void);

/**
 * @brief Free an MP3 decoder.
 * @ingroup SoundMP3
 * @param mp3 The decoder, or NULL.
 */
void snd_mp3_deinit(snd_mp3_t *mp3);

///////////////////////////////////////////////////////////////////////////////
// DECODING

/**
 * @brief Write an MP3's bytes to the decoder, in order.
 * @ingroup SoundMP3
 * @param mp3 The decoder.
 * @param data Its next bytes.
 * @param n How many.
 * @return How many it's taken: fewer than n once it's holding a frame or
 * two, until they've been read with snd_mp3_read(). 0 if an argument's NULL.
 *
 * What isn't an MP3, such as a tag after it, is skipped. Once its length's
 * known and it's all been written, the rest's taken and dropped.
 */
size_t snd_mp3_write(snd_mp3_t *mp3, const void *data, size_t n);

/**
 * @brief Read decoded frames from the decoder.
 * @ingroup SoundMP3
 * @param mp3 The decoder.
 * @param frames Where to put them: a frame's one sample for mono, or two,
 * left then right, for stereo.
 * @param n How many frames there's room for.
 * @return How many it's read: fewer than n once it needs more written, and
 * 0 at the MP3's end, if its length is known. 0 if an argument's NULL.
 *
 * A frame the decoder can't make sense of is read as silence, so the frames
 * after it are where they should be.
 */
size_t snd_mp3_read(snd_mp3_t *mp3, int16_t *frames, size_t n);

/**
 * @brief What the MP3 is.
 * @ingroup SoundMP3
 * @param mp3 The decoder.
 * @param info Set to what it is.
 * @return Whether it's known: once its first frame's been written.
 */
bool snd_mp3_info(const snd_mp3_t *mp3, snd_mp3_info_t *info);

/**
 * @brief The frame snd_mp3_read() reads next.
 * @ingroup SoundMP3
 * @param mp3 The decoder.
 * @return Its position, from 0 at the MP3's start; 0 if it's NULL.
 */
uint64_t snd_mp3_position(const snd_mp3_t *mp3);

/**
 * @brief Seek to a frame.
 * @ingroup SoundMP3
 * @param mp3 The decoder.
 * @param frame The frame snd_mp3_read() is to read next, from 0 at the MP3's
 * start, up to its length, if that's known.
 * @return Where in the MP3, in bytes from its start, to write from next, or
 * -1 if the decoder's NULL, the MP3's first frame hasn't been written yet,
 * or the frame's past its end.
 *
 * What the decoder's holding is dropped. From where it says, it skips what
 * comes before the frame, decoding only the few frames just before it that
 * the frame's made from, so it reads exactly what it would have, had it
 * decoded from the start.
 */
int64_t snd_mp3_seek(snd_mp3_t *mp3, uint64_t frame);
