/**
 * @file player.h
 * @brief Sound players
 * @defgroup SoundPlayer Players
 * @ingroup Sound
 *
 * A player plays MP3s from a stream of bytes, such as a file, through a
 * voice in a mixer: played, paused, resumed, stopped, and sought, from any
 * thread, with its position and length as it plays, and a callback when it
 * starts, pauses, stops, ends or fails. It decodes as it plays,
 * a little ahead, in events it posts to a run loop's queue, so the run loop
 * has to dispatch them (see snd_player_event_owned() and snd_player_pump()):
 * one at a time, on whichever worker takes it, each decoding one MP3 frame at
 * most. The mixer posts one when there's room for more.
 *
 * Its voice is faded out before it's stopped, sought, or starts another MP3,
 * and faded in again after, so it doesn't click.
 *
 * Players come from a pool of SND_PLAYER_POOL_CAPACITY: decoding takes most
 * of an RP2040's core, so one, unless it's raised.
 *
 * @code
 * static void handle(sys_event_t event) {
 *   if (snd_player_event_owned(event)) {
 *     snd_player_pump(event);
 *   }
 * }
 *
 * snd_player_t *player = snd_player_init_mp3(queue, mixer, NULL, NULL);
 * snd_player_play(player, fs_file_open(...));
 * sys_runloop_run(1, queue, NULL, handle, NULL, NULL);
 * @endcode
 */
#pragma once
#include "mixer.h"
#include <picofuse/sys/event.h>
#include <picofuse/sys/io.h>
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @def SND_PLAYER_POOL_CAPACITY
 * @ingroup SoundPlayer
 * @brief How many players there can be at once.
 */
#ifndef SND_PLAYER_POOL_CAPACITY
#define SND_PLAYER_POOL_CAPACITY 1u
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief A player.
 * @ingroup SoundPlayer
 * @headerfile player.h picofuse/snd.h
 */
typedef struct snd_player_t snd_player_t;

/**
 * @brief What a player's doing, or has done.
 * @ingroup SoundPlayer
 * @headerfile player.h picofuse/snd.h
 *
 * Ended and failed are stopped, too.
 */
typedef enum {
  snd_player_stopped = 0, ///< Nothing to play, or stopped
  snd_player_playing,     ///< Playing, or about to, once it's decoded a little
  snd_player_paused,      ///< Paused, where it was
  snd_player_ended,       ///< Played an MP3 to its end, and stopped
  snd_player_failed,      ///< Stopped, as what it was given wasn't an MP3, or
                          ///< there wasn't the memory to play it
} snd_player_event_t;

/**
 * @brief What a player's doing, and where it is.
 * @ingroup SoundPlayer
 * @headerfile player.h picofuse/snd.h
 */
typedef struct {
  snd_player_event_t event; ///< What it's doing
  uint32_t position_ms;     ///< Where it is in what's playing, as it's heard
  uint32_t duration_ms;     ///< How long what's playing is, once its first
                            ///< frame's decoded and if it says (see
                            ///< snd_mp3_info_t), or 0
  uint32_t underruns;       ///< How many of the mixer's blocks have had
                            ///< silence for want of frames, since it was
                            ///< made, a source that's slow to read, such as
                            ///< a socket, included
} snd_player_state_t;

/**
 * @brief Called when what a player's doing changes.
 * @ingroup SoundPlayer
 * @headerfile player.h picofuse/snd.h
 * @param player The player.
 * @param state What it's doing now, and where it is.
 * @param user What was passed to snd_player_init_mp3().
 *
 * Called from snd_player_pump(), on the run loop's worker, after it's acted
 * on what it's been asked: it can play another. A change undone before then,
 * such as a pause and a resume at once, isn't called back.
 */
typedef void (*snd_player_callback_t)(snd_player_t *player,
                                      const snd_player_state_t *state,
                                      void *user);

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/**
 * @brief Make a player of MP3s.
 * @ingroup SoundPlayer
 * @param queue The run loop's queue, which it posts its events to.
 * @param mixer The mixer its voice plays in.
 * @param callback Called when what it's doing changes, or NULL.
 * @param user Passed to it.
 * @return The player, or NULL if an argument's NULL, there are
 * SND_PLAYER_POOL_CAPACITY already, or there's not enough memory: its
 * decoder takes about 31 KB of the heap, and once it plays, its voice's
 * stream about 16 KB.
 */
snd_player_t *snd_player_init_mp3(sys_event_queue_t *queue, snd_mixer_t *mixer,
                              snd_player_callback_t callback, void *user);

/**
 * @brief Free a player, closing what it's playing.
 * @ingroup SoundPlayer
 * @param player The player, or NULL.
 *
 * It waits for an event it's handling to finish, and for its voice to have
 * gone, which needs the mixer to be filling, or to have been deinitialized.
 * Its events still to be dispatched are ignored.
 */
void snd_player_deinit(snd_player_t *player);

///////////////////////////////////////////////////////////////////////////////
// PLAYING

/**
 * @brief Play an MP3, from its start, instead of what's playing.
 * @ingroup SoundPlayer
 * @param player The player.
 * @param source Its bytes, which the player has from here, and closes once
 * it's done with them.
 * @return Whether it's going to: false, with the source closed, if an
 * argument's NULL, or the player's queue is full and there's nothing
 * playing to try again.
 *
 * The source is read to its end. One that calls back when it's readable
 * (see sys_iostream_set_callback()), such as a socket, is waited for when
 * it's read nothing, until sys_iostream_eof() says it's ended; for one that
 * doesn't, such as a file or a string, reading nothing is its end.
 */
bool snd_player_play(snd_player_t *player, sys_iostream_t *source);

/**
 * @brief Pause, where it is.
 * @ingroup SoundPlayer
 * @param player The player, or NULL.
 */
void snd_player_pause(snd_player_t *player);

/**
 * @brief Play on, from where it was paused.
 * @ingroup SoundPlayer
 * @param player The player, or NULL.
 */
void snd_player_resume(snd_player_t *player);

/**
 * @brief Stop, closing what it's playing, without calling back.
 * @ingroup SoundPlayer
 * @param player The player, or NULL.
 */
void snd_player_stop(snd_player_t *player);

/**
 * @brief Move to a point in what's playing, or paused.
 * @ingroup SoundPlayer
 * @param player The player.
 * @param ms Where, in milliseconds from its start.
 * @return Whether it's going to: false if the player's NULL or stopped, its
 * source can't seek, such as a socket, or its first frames haven't been
 * decoded yet. It plays on where it was if it's past its end.
 */
bool snd_player_seek(snd_player_t *player, uint32_t ms);

/**
 * @brief Set the gain.
 * @ingroup SoundPlayer
 * @param player The player.
 * @param gain From 0 to 1; 1 to start with.
 * @return Whether it's set: false if an argument's wrong.
 */
bool snd_player_set_gain(snd_player_t *player, float gain);

///////////////////////////////////////////////////////////////////////////////
// STATE

/**
 * @brief What the player's doing, and where it is.
 * @ingroup SoundPlayer
 * @param player The player.
 * @return Its state: stopped, and zeros, if it's NULL. What it's been asked
 * is there at once: playing after snd_player_play(), and the position after
 * snd_player_seek().
 */
snd_player_state_t snd_player_state(const snd_player_t *player);

///////////////////////////////////////////////////////////////////////////////
// EVENTS

/**
 * @brief Whether an event is a player's.
 * @ingroup SoundPlayer
 * @param event An event taken from the run loop's queue.
 * @return Whether it is, for snd_player_pump().
 */
bool snd_player_event_owned(sys_event_t event);

/**
 * @brief Handle a player's event: decode a little, and do what it's been
 * asked.
 * @ingroup SoundPlayer
 * @param event An event for which snd_player_event_owned() is true.
 * @return Whether it was handled: false if it's not a player's, or the
 * player's been freed since. If another worker's handling one of its
 * events, it waits for that to finish.
 */
bool snd_player_pump(sys_event_t event);
