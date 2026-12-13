/**
 * @file mp3.h
 * @brief MP3 decoding
 * @defgroup SoundMP3 MP3
 * @ingroup Sound
 *
 * Decodes MP3 (MPEG-1, 2 and 2.5 Layer III) into 16-bit frames: its bytes
 * are written in, from a file, a network connection or memory, as they come,
 * and the decoder calls back with frames as it decodes them. A tag before it
 * (ID3v2) is skipped. Its length, in frames, is known if its first frame says
 * (a Xing or Info header, which LAME and FFmpeg write), and then so is the
 * encoder's delay and padding, which are trimmed, so a track decodes to
 * exactly its length, and tracks play one after another without a gap.
 *
 * Each write calls back with one MP3 frame's worth at most, 1152 frames, so
 * whatever the frames go to only needs room for that before each write.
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
 * static void decoded(const snd_mp3_info_t *info, uint64_t position,
 *                     const int16_t *frames, size_t n, void *user) {
 *   if (n == 0) {
 *     // ...the end
 *   }
 *   // ...play them
 * }
 *
 * snd_mp3_t *mp3 = snd_mp3_init(decoded, NULL);
 * char data[512];
 * size_t n;
 * while ((n = sys_iostream_read(file, data, sizeof(data))) > 0) {
 *   size_t written = 0;
 *   while (written < n) {
 *     // ...wait for room for 1152 frames
 *     written += snd_mp3_write(mp3, data + written, n - written);
 *   }
 * }
 * // ...until it calls back with the end, waiting for room as before
 * snd_mp3_write(mp3, NULL, 0);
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

/**
 * @brief Called with frames as they're decoded, and at the MP3's end.
 * @ingroup SoundMP3
 * @headerfile mp3.h picofuse/snd.h
 * @param info What the MP3 is; NULL at the end of one whose first frame never
 * came.
 * @param position Where the first of the frames is, from 0 at the MP3's
 * start; at the end, its length.
 * @param frames The frames: a frame's one sample for mono, or two, left then
 * right, for stereo. NULL at the end.
 * @param n How many, up to 1152; 0 at the end.
 * @param user What was passed to snd_mp3_init().
 *
 * A frame the decoder can't make sense of comes as silence, so the frames
 * after it are where they should be. It mustn't call snd_mp3_write(),
 * snd_mp3_seek() or snd_mp3_deinit().
 */
typedef void (*snd_mp3_callback_t)(const snd_mp3_info_t *info,
                                   uint64_t position, const int16_t *frames,
                                   size_t n, void *user);

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/**
 * @brief Make an MP3 decoder.
 * @ingroup SoundMP3
 * @param callback Called with frames as they're decoded.
 * @param user Passed to it.
 * @return The decoder, or NULL if the callback's NULL or there's not enough
 * memory: it takes about 31 KB of the heap, in one allocation.
 */
snd_mp3_t *snd_mp3_init(snd_mp3_callback_t callback, void *user);

/**
 * @brief Free an MP3 decoder.
 * @ingroup SoundMP3
 * @param mp3 The decoder, or NULL.
 */
void snd_mp3_deinit(snd_mp3_t *mp3);

///////////////////////////////////////////////////////////////////////////////
// DECODING

/**
 * @brief Write an MP3's bytes to the decoder, in order, or say it's ended.
 * @ingroup SoundMP3
 * @param mp3 The decoder.
 * @param data Its next bytes, or NULL at its end.
 * @param n How many.
 * @return How many it's taken. 0 if the decoder's NULL, or data is.
 *
 * Each call either takes some bytes, or calls back with frames, or both;
 * it calls back with one MP3 frame's worth at most, and holds the rest
 * until the next call: with n 0, it just calls back with what's held. What isn't an MP3, such as a tag after it, is
 * skipped. Once its length's known, it calls back with the end when that's
 * reached, and takes and drops whatever's written after.
 *
 * With NULL, at the end of what there is to write: it calls back with what
 * it's holding, a frame's worth a call, including a last frame with nothing
 * after it, and then with the end, if it hasn't already. After the call which
 * calls back with the end, or has nothing to call back with, what's written's
 * a new MP3, unless snd_mp3_seek() is called first: the MP3 can still be
 * sought until then.
 */
size_t snd_mp3_write(snd_mp3_t *mp3, const void *data, size_t n);

/**
 * @brief Drop what the decoder's holding, for a new MP3.
 * @ingroup SoundMP3
 * @param mp3 The decoder, or NULL.
 *
 * It doesn't call back: what's written next is a new MP3, from its start.
 */
void snd_mp3_reset(snd_mp3_t *mp3);

/**
 * @brief Seek to a frame.
 * @ingroup SoundMP3
 * @param mp3 The decoder.
 * @param frame The frame to call back with next, from 0 at the MP3's start,
 * up to its length, if that's known.
 * @return Where in the MP3, in bytes from its start, to write from next, or
 * -1 if the decoder's NULL, the MP3's first frame hasn't been written yet,
 * or the frame's past its end.
 *
 * What the decoder's holding is dropped. From where it says, it skips what
 * comes before the frame, decoding only the few frames just before it that
 * the frame's made from, so it calls back with exactly what it would have,
 * had it decoded from the start.
 */
int64_t snd_mp3_seek(snd_mp3_t *mp3, uint64_t frame);
