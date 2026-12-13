/**
 * @file stream.h
 * @brief Sound streams
 * @defgroup SoundStream Streams
 * @ingroup Sound
 *
 * A stream carries frames which come as they're made, such as an MP3's as
 * it's decoded, to a voice which plays them (see snd_voice_init_stream()).
 * It's a ring: frames are written in at one end, from one thread at a time,
 * and the mixer takes them from the other as it plays, without a lock
 * between them. Written ahead of the mixer, by as much as there's room for,
 * it plays without a gap; when the mixer catches up, it plays silence until
 * there's more, and counts it as an underrun.
 *
 * @code
 * snd_stream_t *stream = snd_stream_init(44100, 2, 4096);
 * snd_voice_t *voice = snd_voice_init_stream(mixer, stream, 1.0f);
 * snd_voice_start(voice);
 * while (...) {
 *   if (snd_stream_room(stream) >= n) {
 *     snd_stream_write(stream, frames, n);
 *   }
 * }
 * snd_stream_write(stream, NULL, 0); // the end: it stops once it's played
 * @endcode
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief A stream of frames, for a voice to play.
 * @ingroup SoundStream
 * @headerfile stream.h picofuse/snd.h
 */
typedef struct snd_stream_t snd_stream_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/**
 * @brief Make a stream.
 * @ingroup SoundStream
 * @param rate Its frames a second.
 * @param channels 1 for mono, 2 for stereo.
 * @param frames How many frames it holds, at least: rounded up to a power of
 * 2, up to 1048576.
 * @return The stream, or NULL if an argument's wrong or there's not enough
 * memory: it takes its frames' size of the heap, and a little more, in one
 * allocation.
 */
snd_stream_t *snd_stream_init(uint32_t rate, uint8_t channels, size_t frames);

/**
 * @brief Free a stream.
 * @ingroup SoundStream
 * @param stream The stream, or NULL.
 * @return Whether it's been freed: false while a voice has it, until the
 * voice has been deinitialized and has finished releasing, which needs the
 * mixer to be filling. True for NULL.
 */
bool snd_stream_deinit(snd_stream_t *stream);

///////////////////////////////////////////////////////////////////////////////
// WRITING

/**
 * @brief Write frames to a stream, or say it's ended.
 * @ingroup SoundStream
 * @param stream The stream.
 * @param frames The frames: a frame's one sample for mono, or two, left then
 * right, for stereo. NULL at its end.
 * @param n How many.
 * @return How many it's taken: as many as there's room for. 0 if the stream's
 * NULL, or the frames are.
 *
 * At its end, a voice playing it stops once it's played every frame written
 * before. Frames written after that are a new start: written before it's
 * played up to its end, it plays on into them without a gap; written after,
 * it plays them once it's started again.
 */
size_t snd_stream_write(snd_stream_t *stream, const int16_t *frames, size_t n);

/**
 * @brief How many frames there's room to write.
 * @ingroup SoundStream
 * @param stream The stream.
 * @return How many; 0 if it's NULL.
 */
size_t snd_stream_room(const snd_stream_t *stream);

/**
 * @brief How many times a voice playing the stream has caught up with what's
 * been written, before its end.
 * @ingroup SoundStream
 * @param stream The stream.
 * @return How many of the mixer's blocks have had silence in them, for want
 * of frames; 0 if it's NULL.
 */
uint32_t snd_stream_underruns(const snd_stream_t *stream);
