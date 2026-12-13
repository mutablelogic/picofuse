# The display attached, whose tests run: PICO_DISPLAY names it, and with none,
# no display tests run. A board's are its packs and its own screen, and a
# host's its window system, which is ignored without its library.
set(PICO_DISPLAY "" CACHE STRING "The display attached, for its tests: inkypack, picodisplay114, picodisplay280 or presto on a board; pitft, waveshare750-mono, waveshare970-gray4, waveshare970-mono, sdl or drm on a host")
if(DEFINED PICO_BOARD)
	set(_test_displays inkypack picodisplay114 picodisplay280 presto)
else()
	set(_test_displays pitft waveshare750-mono waveshare970-gray4 waveshare970-mono sdl drm)
endif()
set(TEST_DISPLAY "${PICO_DISPLAY}")
if(TEST_DISPLAY STREQUAL "")
	message(STATUS "PICO_DISPLAY isn't set, so no display tests run")
elseif(NOT TEST_DISPLAY IN_LIST _test_displays)
	list(JOIN _test_displays ", " _test_displays_text)
	message(WARNING "PICO_DISPLAY=${TEST_DISPLAY} isn't one of ${_test_displays_text}, so no display tests run")
	set(TEST_DISPLAY "")
elseif(TEST_DISPLAY STREQUAL "presto" AND NOT PICO_BOARD STREQUAL "pimoroni_presto")
	message(WARNING "PICO_DISPLAY=presto needs PICO_BOARD=pimoroni_presto, so no display tests run")
	set(TEST_DISPLAY "")
elseif(TEST_DISPLAY MATCHES "^(pitft|waveshare.*)$" AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
	message(STATUS "PICO_DISPLAY=${TEST_DISPLAY} is on Linux only, so it's ignored")
	set(TEST_DISPLAY "")
elseif(TEST_DISPLAY STREQUAL "sdl")
	if(PICOFUSE_SDL)
		find_package(PkgConfig QUIET)
		if(PkgConfig_FOUND)
			pkg_check_modules(TEST_SDL3 QUIET IMPORTED_TARGET sdl3)
		endif()
	endif()
	if(NOT PICOFUSE_SDL OR NOT TEST_SDL3_FOUND)
		message(STATUS "PICO_DISPLAY=sdl, without PICOFUSE_SDL and SDL3, is ignored")
		set(TEST_DISPLAY "")
	endif()
elseif(TEST_DISPLAY STREQUAL "drm" AND NOT (PICOFUSE_DRM AND PICOFUSE_HAVE_DRM_UAPI))
	message(STATUS "PICO_DISPLAY=drm, without PICOFUSE_DRM and the kernel's DRM headers, is ignored")
	set(TEST_DISPLAY "")
endif()
if(TEST_DISPLAY)
	message(STATUS "PICO_DISPLAY=${TEST_DISPLAY}: its display tests run")
endif()


# Just print "hello world" to verify that the test framework is working.
picofuse_test(sys_001
	sys_001/main.c
)

# Attempt to grab a mutex from the pool.
picofuse_test(sys_002
	sys_002/main.c
)

# Exhaust the mutex pool, up to its compiled-in SYS_MUTEX_CAPACITY.
picofuse_test(sys_003
	sys_003/main.c
)

# A second thread must actually block on a held mutex until it's released.
picofuse_test(sys_004
	sys_004/main.c
)

# printf %c formatting
picofuse_test(sys_005
	sys_005/main.c
)

# printf %s formatting
picofuse_test(sys_006
	sys_006/main.c
)

# printf %d/%u/%x/%X/%b/%o formatting, 32- and 64-bit paths
picofuse_test(sys_007
	sys_007/main.c
)

# printf %f/%F/%e/%E/%g/%G formatting
picofuse_test(sys_008
	sys_008/main.c
)

# printf %x/%X/%o/%b formatting
picofuse_test(sys_009
	sys_009/main.c
)

# printf %p formatting
picofuse_test(sys_010
	sys_010/main.c
)

# printf custom format handler (sys_sprintf_ex)
picofuse_test(sys_011
	sys_011/main.c
)

# printf %% and a trailing lone '%' at end of format string
picofuse_test(sys_012
	sys_012/main.c
)

# sys_sleep_ms/sys_timestamp_ms
picofuse_test(sys_013
	sys_013/main.c
)

# sys_random_uint32/sys_random_uint64 bit-coverage smoke test
picofuse_test(sys_014
	sys_014/main.c
)

# sys_thread_numcores/sys_thread_create(_on_core) + sys_waitgroup_*
picofuse_test(sys_015
	sys_015/main.c
)

# sys_atomic_inc under real concurrent load from many threads/cores at once
picofuse_test(sys_016
	sys_016/main.c
)

# sys_atomic_set_bits/clear_bits with distinct bits set/cleared concurrently
picofuse_test(sys_017
	sys_017/main.c
)

# sys_mutex_lock/unlock under real concurrent contention from many threads
picofuse_test(sys_018
	sys_018/main.c
)

# Multiple concurrent waiters on the same sys_waitgroup_t, all released together
picofuse_test(sys_019
	sys_019/main.c
)

# sys_waitgroup_add/done edge cases, non-blocking wait, and pool exhaustion
picofuse_test(sys_020
	sys_020/main.c
)

# Reusing the same sys_waitgroup_t across multiple add/dispatch/wait rounds
picofuse_test(sys_021
	sys_021/main.c
)

# sys_mutex_trylock, including real cross-thread contention
picofuse_test(sys_022
	sys_022/main.c
)

# sys_atomic_inc/sys_atomic_dec return-value correctness, single- and
# multi-threaded
picofuse_test(sys_023
	sys_023/main.c
)

# Thread pool/capacity exhaustion: dispatch fails when full, succeeds again
# once a slot frees up
picofuse_test(sys_024
	sys_024/main.c
)

# sys_thread_create/create_on_core correctness per the documented contract
picofuse_test(sys_025
	sys_025/main.c
)

# Basic sys_cond_* producer/consumer handoff across real threads/cores
picofuse_test(sys_026
	sys_026/main.c
)

# sys_cond_broadcast wakes every waiter, and signal/broadcast with no
# waiters is a true no-op 
picofuse_test(sys_027
	sys_027/main.c
)

# sys_cond_signal/timedwait under a real waiter/signal-count imbalance
# (more waiters than signals)
picofuse_test(sys_028
	sys_028/main.c
)

# Remaining sys_cond_* code paths: bare wait(), timedwait signaled-quickly,
# timeout_ms=0, deinit's internal safety broadcast, pool exhaustion
picofuse_test(sys_029
	sys_029/main.c
)

# sys_waitgroup_deinit's safety net releases a genuinely-stranded waiter
picofuse_test(sys_030
	sys_030/main.c
)

# sys_rune_next: every UTF-8 decode path
picofuse_test(sys_031
	sys_031/main.c
)

# sys_rune_count and sys_rune_valid, including the U+FFFD-vs-decode-error
# ambiguity that sys_rune_valid has to resolve correctly
picofuse_test(sys_032
	sys_032/main.c
)

# sys_rune_is_digit/is_space/is_alpha/is_upper/is_lower/is_punct/is_control
# classifiers - every ASCII boundary plus non-ASCII/error inputs
picofuse_test(sys_033
	sys_033/main.c
)

# sys_rune_to_upper/to_lower case conversion, ASCII + Latin-1 round trips
# and the no-single-codepoint-mapping cases (sharp s, y diaeresis)
picofuse_test(sys_034
	sys_034/main.c
)

# sys_rune_is_symbol, plus an exhaustive partition check that every
# printable ASCII char is exactly one of digit/alpha/punct/symbol
picofuse_test(sys_035
	sys_035/main.c
)

# sys_rune_isa classification dispatch, including the documented
# space-before-control priority for '\t' and NEL (codepoints where the
# two predicates overlap)
picofuse_test(sys_036
	sys_036/main.c
)

# sys_rune_tokenize_init/tokenize_next: maximal same-class runs, byte vs.
# rune counts, malformed UTF-8 grouping, and full-string contiguous
# coverage
picofuse_test(sys_037
	sys_037/main.c
)

# sys_string_bytes and sys_string_runes
picofuse_test(sys_038
	sys_038/main.c
)

# sys_string_compare 
picofuse_test(sys_039
	sys_039/main.c
)

# sys_string_to_upper/to_lower 
picofuse_test(sys_040
	sys_040/main.c
)

# sys_string_trimspace 
picofuse_test(sys_041
	sys_041/main.c
)

# sys_string_hasprefix / sys_string_hassuffix
picofuse_test(sys_042
	sys_042/main.c
)

# sys_string_contains 
picofuse_test(sys_043
	sys_043/main.c
)

# sys_string_trimprefix / sys_string_trimsuffix
picofuse_test(sys_044
	sys_044/main.c
)

# sys_scanner_init/scanner_next 
picofuse_test(sys_045
	sys_045/main.c
)

# sys_scanner_escapes 
picofuse_test(sys_046
	sys_046/main.c
)

# sys_string_read / sys_iostream_* 
picofuse_test(sys_047
	sys_047/main.c
)

# sys_scanner_newlines 
picofuse_test(sys_048
	sys_048/main.c
)

# sys_scanner_keywords 
picofuse_test(sys_049
	sys_049/main.c
)

# sys_scanner_quotes_single 
picofuse_test(sys_050
	sys_050/main.c
)

# sys_scanner_quotes_double 
picofuse_test(sys_051
	sys_051/main.c
)

# sys_scanner_comments_hash 
picofuse_test(sys_052
	sys_052/main.c
)

# sys_scanner_comments_slash 
picofuse_test(sys_053
	sys_053/main.c
)

# sys_scanner_numbers 
picofuse_test(sys_054
	sys_054/main.c
)

# sys_scanner_numbers_octal 
picofuse_test(sys_055
	sys_055/main.c
)

# sys_scanner_numbers_binary 
picofuse_test(sys_056
	sys_056/main.c
)

# sys_scanner_numbers_hex 
picofuse_test(sys_057
	sys_057/main.c
)

# sys_scanner_numbers_float 
picofuse_test(sys_058
	sys_058/main.c
)

# sys_scanner_punct/_symbol/_newline/_control are always exactly one
# rune per token
picofuse_test(sys_059
	sys_059/main.c
)

# sys_string_parse_escape 
picofuse_test(sys_060
	sys_060/main.c
)

# sys_string_parse_bool 
picofuse_test(sys_061
	sys_061/main.c
)

# sys_string_parse_quoted 
picofuse_test(sys_062
	sys_062/main.c
)

# sys_string_parse_int32 
picofuse_test(sys_063
	sys_063/main.c
)

# sys_string_parse_int64
picofuse_test(sys_064
	sys_064/main.c
)

# sys_string_parse_uint32 
picofuse_test(sys_065
	sys_065/main.c
)

# sys_string_parse_uint64 
picofuse_test(sys_066
	sys_066/main.c
)

# sys_string_parse_float32 
picofuse_test(sys_067
	sys_067/main.c
)

# sys_string_parse_float64 
picofuse_test(sys_068
	sys_068/main.c
)

# sys_hash_djb2 
picofuse_test(sys_069
	sys_069/main.c
)

# sys_hash_* (MD5/SHA-256 lifecycle) (openssl on darwin/linux, mbedtls on pico);
get_property(_picofuse_hash_backend GLOBAL PROPERTY PICOFUSE_HASH_BACKEND)
if(_picofuse_hash_backend STREQUAL "openssl" OR _picofuse_hash_backend STREQUAL "mbedtls")
	picofuse_test(sys_070
		sys_070/main.c
	)
endif()

# sys_date_get_time_utc/_local and sys_date_get_date_utc/_local
picofuse_test(sys_071
	sys_071/main.c
)

# sys_date_set_time_utc/_set_date_utc and sys_date_compare_ns
picofuse_test(sys_072
	sys_072/main.c
)

# sys_date_get_now/_set_now
picofuse_test(sys_073
	sys_073/main.c
)

# sys_env_signalhandler
picofuse_test(sys_074
	sys_074/main.c
)

# sys_env_serial/_name/_system/_version 
picofuse_test(sys_075
	sys_075/main.c
)

# sys_env_arg_parse/_arg_parse_*/_arg_usage 
if(NOT DEFINED PICO_BOARD)
	# sys_env_arg_parse
	picofuse_test(sys_076
		sys_076/main.c
	)

	# sys_env_arg_parse_bool/_int32/_uint32/_int64/_uint64/_float32/
	# _float64/_string
	picofuse_test(sys_077
		sys_077/main.c
	)

	# sys_env_arg_error: why sys_env_arg_parse failed
	picofuse_test(sys_122
		sys_122/main.c
	)
else()
	# The argument functions without a command line
	picofuse_test(sys_123
		sys_123/main.c
	)
endif()

# sys_file_open() and readiness callbacks on a named pipe - see sys_124/main.c
picofuse_test(sys_124
	sys_124/main.c
)

# sys_mem_psram(): the arena over PSRAM, or a stand-in on a host - see
# sys_125/main.c
picofuse_test(sys_125
	sys_125/main.c
)

# An event queue's any and main rings, and sys_runloop_post_main(): main's
# events only on worker 0, in order, with every core - see sys_126/main.c
picofuse_test(sys_126
	sys_126/main.c
)

# Every worker polls, and the others keep polling while worker 0's held in a
# long event - see sys_127/main.c
picofuse_test(sys_127
	sys_127/main.c
)

# sys_iostream_set_close_callback(): called once as a stream's closed - see
# sys_128/main.c
picofuse_test(sys_128
	sys_128/main.c
)

# sys_string_open
picofuse_test(sys_078
	sys_078/main.c
)

if(NOT DEFINED PICO_BOARD)
	# sys_env_arg_usage
	picofuse_test(sys_079
		sys_079/main.c
	)
endif()

# sys_timer_init/_start/_deinit lifecycle
picofuse_test(sys_080
	sys_080/main.c
)

# sys_timer_* periodic firing and sys_timer_userdata.
picofuse_test(sys_081
	sys_081/main.c
)

# sys_timer_* one-shot timer (self-deinit from within the callback).
picofuse_test(sys_082
	sys_082/main.c
)

# sys_timer_deinit blocking on an in-flight callback, and overlapping
# fires being serialized/skipped rather than run concurrently - on Pico
# this starts its timer from core 1 (to test cross-core callback affinity
# per timer.h's platform note). Was Pico-excluded pending investigation
# into a timer started on core 1 never actually firing there - root
# cause turned out to be sys/pico/timer.c's own alarm_pool_create() call
# mistakenly passing a core number as its hardware alarm number
# argument, sometimes colliding with an alarm another subsystem (CYW43's
# own background async context, on a Wi-Fi board) had already claimed.
picofuse_test(sys_083
	sys_083/main.c
)

# sys_mem_arena_init argument validation: size/malloc_fn/free_fn rules for
# both the first arena in a chain and appended ones.
picofuse_test(sys_084
	sys_084/main.c
)

# sys_mem_arena_alloc/_free basics: alignment, distinct regions, stats.
picofuse_test(sys_085
	sys_085/main.c
)

# Gap reuse after freeing a middle allocation (first-fit, address order).
picofuse_test(sys_086
	sys_086/main.c
)

# Arena exhaustion and recovery once space is freed.
picofuse_test(sys_087
	sys_087/main.c
)

# sys_mem_arena_realloc
picofuse_test(sys_088
	sys_088/main.c
)

# sys_mem_arena_next traversal
picofuse_test(sys_089
	sys_089/main.c
)

# sys_mem_arena_delete
picofuse_test(sys_090
	sys_090/main.c
)

# Concurrent sys_mem_arena_alloc/_free from multiple threads/cores
picofuse_test(sys_091
	sys_091/main.c
)

# Concurrent sys_malloc/_calloc/_realloc/_free from multiple threads/cores
picofuse_test(sys_092
	sys_092/main.c
)

# sys_event_queue_init and sys_event_queue_deinit
picofuse_test(sys_093
	sys_093/main.c
)

# sys_event_queue_push/_try_push/_pop/_try_pop 
picofuse_test(sys_094
	sys_094/main.c
)

# sys_event_queue_push, try_push() fails 
picofuse_test(sys_095
	sys_095/main.c
)

# sys_event_queue_peek() alongside sys_event_queue_lock/_unlock(), and
# sys_event_queue_size/_empty() across a push/pop lifecycle.
picofuse_test(sys_096
	sys_096/main.c
)

# sys_event_queue_timed_pop(): the timeout_ms==0 alias, timing out with no
# event, and waking early from a push on another thread/core.
picofuse_test(sys_097
	sys_097/main.c
)

# sys_event_queue_shutdown(): wakes a consumer blocked in pop(), fails all
# future pushes, and drains already-queued events before pop() starts
# returning NULL.
picofuse_test(sys_098
	sys_098/main.c
)

# NULL-safety across the whole event queue API: a NULL queue never crashes
# and always reports a safe value, and NULL is rejected as an event.
picofuse_test(sys_099
	sys_099/main.c
)

# Concurrent producers/consumer against one small event queue - exercises
# try_push()'s full path and pop()'s blocking/wakeup path under real
# contention, and verifies no event is ever lost, duplicated, or corrupted.
picofuse_test(sys_100
	sys_100/main.c
)

# sys_runloop_run() entry-argument validation (NULL queue/event_fn) and a
# basic single-worker round trip through sys_runloop_shutdown()'s exit value.
picofuse_test(sys_101
	sys_101/main.c
)

# Calling sys_runloop_run() again while already running fails immediately
# (0) instead of recursing, and doesn't corrupt the singleton for later runs.
picofuse_test(sys_102
	sys_102/main.c
)

# init_fn/exit_fn hooks: called exactly once per worker that actually
# started (including worker 0), regardless of how work happened to be
# split between them.
picofuse_test(sys_103
	sys_103/main.c
)

# sys_runloop_post(): fails before the loop is running and after it stops,
# succeeds (from another thread/core) while running, and preserves FIFO
# order alongside events pre-seeded directly on the queue.
picofuse_test(sys_104
	sys_104/main.c
)

# sys_runloop_shutdown(): a safe no-op when nothing is running, wakes an
# idle loop with nothing queued, and drains already-pending events before
# the loop actually stops.
picofuse_test(sys_105
	sys_105/main.c
)

# poll_fn fires on a steady cadence while worker 0 is otherwise idle, with
# no events ever posted.
picofuse_test(sys_106
	sys_106/main.c
)

# Concurrent producers posting via sys_runloop_post() against a single
# small queue while the run loop consumes - verifies no event is ever
# lost, duplicated, or corrupted.
picofuse_test(sys_107
	sys_107/main.c
)

# sys_date_to_string()'s three formats (iso8601/rfc2822/log), tzoffset
# handling, NULL-uses-current-time, and truncation semantics.
picofuse_test(sys_108
	sys_108/main.c
)

# Each core locks the other out, as flash erases and writes do, including core
# 1 while it waits on a mutex core 0 holds (#113) - see sys_109/main.c.
# Pico-only.
if(DEFINED PICO_BOARD)
	picofuse_test(sys_109
		sys_109/main.c
	)
endif()

# sys_date_add_ns, sys_date_compare_ns saturating, and years out of range
picofuse_test(sys_110
	sys_110/main.c
)

# sys_iostream_peek on a stream which can't seek back (issue #26)
picofuse_test(sys_111
	sys_111/main.c
)

# sys_string_parse_duration
picofuse_test(sys_112
	sys_112/main.c
)

# sys_date_parse, in every format
picofuse_test(sys_113
	sys_113/main.c
)

# sys_scanner_dates and sys_scanner_durations
picofuse_test(sys_114
	sys_114/main.c
)

# sys_string_base64_encode and sys_string_parse_base64
picofuse_test(sys_115
	sys_115/main.c
)

# sys_hash_update_bytes (openssl on darwin/linux, mbedtls on pico)
if(_picofuse_hash_backend STREQUAL "openssl" OR _picofuse_hash_backend STREQUAL "mbedtls")
	picofuse_test(sys_116
		sys_116/main.c
	)
endif()

# rune classes beyond Latin-1: Unicode spaces and General Punctuation
picofuse_test(sys_117
	sys_117/main.c
)

# zero bytes in a stream, for the scanner and the rune tokenizer
picofuse_test(sys_118
	sys_118/main.c
)

# sys_printf() and sys_debugf() flush, so they're in order with sys_stdout
picofuse_test(sys_119
	sys_119/main.c
)

# sys_atomic_compare_swap, and a lock made from it, across threads or cores
picofuse_test(sys_120
	sys_120/main.c
)

# sys_runloop_post() from a timer callback (an interrupt on Pico), as the loop stops
picofuse_test(sys_121
	sys_121/main.c
)

# hw_gpio_* basic lifecycle
if(NOT APPLE)
	picofuse_test(hw_001
		hw_001/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_gpio_set_callback(): a callback for each pin, its edges made by its pull
# on a Pico, with nothing on GP2 and GP3, and HID's buttons on their pins'
# callbacks - see
# hw_040/main.c
picofuse_test(hw_040
	hw_040/main.c
	LIBRARIES picofuse-hw picofuse-hid
)
if(DEFINED PICO_BOARD)
	target_link_libraries(hw_040 PRIVATE hardware_gpio_headers hardware_timer_headers)
endif()

# hw_infrared_*: one side or both, receiving edges made by a pin's pull,
# transmitting's timing, the pins released, and the pool - see hw_041/main.c
picofuse_test(hw_041
	hw_041/main.c
	LIBRARIES picofuse-hw
)
if(DEFINED PICO_BOARD)
	target_link_libraries(hw_041 PRIVATE hardware_gpio_headers pico_time_headers hardware_irq_headers hardware_pio_headers)
endif()

# hw_buzzer_*: arguments, and on a Pimoroni Presto its piezo's, or on another
# Pico GP2's, tones, timing, a scale, and calls from two threads - see
# hw_042/main.c
picofuse_test(hw_042
	hw_042/main.c
	LIBRARIES picofuse-hw
	TESTRUNNER_TIMEOUT 60
)

# hw_poll() from every worker at once, while Wi-Fi scans end, where there's
# Wi-Fi - see hw_043/main.c
picofuse_test(hw_043
	hw_043/main.c
	LIBRARIES picofuse-hw
	TESTRUNNER_TIMEOUT 150 # past SCANS x SCAN_TIMEOUT_MS
)

# hw_gpio_count/_init argument validation
picofuse_test(hw_002
	hw_002/main.c
	LIBRARIES picofuse-hw
)

# hw_adc_* basic lifecycle
if(DEFINED PICO_BOARD)
	picofuse_test(hw_003
		hw_003/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_adc_read_dma() round-robin capture
if(DEFINED PICO_BOARD)
	picofuse_test(hw_004
		hw_004/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_adc_read_dma() driven from both cores at once
if(DEFINED PICO_BOARD)
	picofuse_test(hw_005
		hw_005/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_i2s_init_out(): I2S out, read back from its pins on a Pico - see hw_045/main.c
picofuse_test(hw_045
	hw_045/main.c
	LIBRARIES picofuse-hw
)
if(DEFINED PICO_BOARD)
	target_link_libraries(hw_045 PRIVATE hardware_gpio_headers pico_time_headers)
endif()

# snd_output_init(), snd_output_init_i2s(): sound out, through SDL's dummy
# driver on a host, or read back from I2S's pins on a Pico - see
# snd_001/main.c
picofuse_test(snd_001
	snd_001/main.c
	LIBRARIES picofuse-snd picofuse-hw
)
get_property(_snd_sdl GLOBAL PROPERTY PICOFUSE_SND_SDL)
if(_snd_sdl)
	target_compile_definitions(snd_001 PRIVATE TEST_SND_SDL)
endif()
if(DEFINED PICO_BOARD)
	target_link_libraries(snd_001 PRIVATE hardware_gpio_headers pico_time_headers)
endif()

# snd_mixer_init(), snd_voice_init_wave(): sines mixed, by calling the
# output's callback - see snd_002/main.c
picofuse_test(snd_002
	snd_002/main.c
	LIBRARIES picofuse-snd
)

# snd_voice_set_frequency(), snd_voice_set_gain(), snd_voice_set_pan(): a
# voice changed while it plays - see snd_003/main.c
picofuse_test(snd_003
	snd_003/main.c
	LIBRARIES picofuse-snd
)

# snd_voice_set_envelope(): a voice's attack, decay, sustain and release -
# see snd_004/main.c
picofuse_test(snd_004
	snd_004/main.c
	LIBRARIES picofuse-snd
)

# snd_voice_init_sample(): a sample in memory, played once or looped, at its
# rate or another frequency - see snd_005/main.c
picofuse_test(snd_005
	snd_005/main.c
	LIBRARIES picofuse-snd
)

# snd_voice_init_wave(): square, saw, triangle and noise, smoothed at their
# edges, and a square's duty - see snd_006/main.c
picofuse_test(snd_006
	snd_006/main.c
	LIBRARIES picofuse-snd
)

# snd_mp3_init(): MP3s made by FFmpeg's LAME, decoded to their length,
# however they're written and read, and seeked in exactly - see
# snd_007/main.c
picofuse_test(snd_007
	snd_007/main.c
	TESTRUNNER_TIMEOUT 120
	LIBRARIES picofuse-snd
)

# snd_stream_init(), snd_voice_init_stream(): frames written to a stream,
# played as they come, silence and underruns when it's empty, its end, stereo
# and rates - see snd_008/main.c
picofuse_test(snd_008
	snd_008/main.c
	LIBRARIES picofuse-snd
)

# snd_player_init_mp3(): MP3s played from streams of their bytes, through the
# run loop's events: to their end, sought, paused, stopped, replaced, and what
# isn't an MP3 - see snd_009/main.c
picofuse_test(snd_009
	snd_009/main.c
	TESTRUNNER_TIMEOUT 120
	LIBRARIES picofuse-snd
)

# snd_voice_deinit_wait(): returns once the voice is freed, at once if it's never
# sounded, or after its release while another thread mixes - see snd_010/main.c
picofuse_test(snd_010
	snd_010/main.c
	LIBRARIES picofuse-snd
)

# hw_dma_fifo_init_out(): a buffer's partitions sent round-robin to a FIFO,
# looped back through PIO and captured - see hw_044/main.c
if(DEFINED PICO_BOARD)
	picofuse_test(hw_044
		hw_044/main.c
		LIBRARIES picofuse-hw
	)
	target_link_libraries(hw_044 PRIVATE hardware_dma_headers hardware_clocks_headers hardware_pio_headers pico_time_headers)
endif()

# hw_i2c_* basic lifecycle
if(DEFINED PICO_BOARD)
	picofuse_test(hw_006
		hw_006/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_i2c_detect() swept across every 7-bit address
if(DEFINED PICO_BOARD)
	picofuse_test(hw_007
		hw_007/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_spi_* basic lifecycle
if(DEFINED PICO_BOARD)
	picofuse_test(hw_008
		hw_008/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_pwm_* wrap-callback timing: measured interval between wraps tracks the
# configured period. Pico-only - no other backend supports wrap callbacks.
if(DEFINED PICO_BOARD)
	picofuse_test(hw_009
		hw_009/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_pwm_* configuration/control lifecycle and argument validation
if(DEFINED PICO_BOARD)
	picofuse_test(hw_010
		hw_010/main.c
		LIBRARIES picofuse-hw
	)
endif()

# dev_ili9341_display(): the SPI block's loopback on a Pico, with nothing
# attached, or a PiTFT on a Raspberry Pi, with PICO_DISPLAY=pitft - see
# dev_ili9341/main.c
if(DEFINED PICO_BOARD)
	picofuse_test(dev_ili9341
		dev_ili9341/main.c
		LIBRARIES picofuse-dev picofuse-hw picofuse-pix
	)
	target_link_libraries(dev_ili9341 PRIVATE hardware_spi_headers)
elseif(TEST_DISPLAY STREQUAL "pitft")
	picofuse_test(dev_ili9341
		dev_ili9341/main.c
		LIBRARIES picofuse-dev picofuse-hw picofuse-pix
	)
endif()

# dev_st7789_display() on a Pimoroni Pico Display Pack - see dev_st7789/main.c
if(TEST_DISPLAY STREQUAL "picodisplay114")
	picofuse_test(dev_st7789
		dev_st7789/main.c
		LIBRARIES picofuse-dev picofuse-hw picofuse-pix
	)
endif()

# dev_ssd1677_display() on Waveshare's 7.5inch HD e-Paper HAT, on a Raspberry
# Pi - see dev_ssd1677/main.c
if(TEST_DISPLAY STREQUAL "waveshare750-mono")
	picofuse_test(dev_ssd1677
		dev_ssd1677/main.c
		LIBRARIES picofuse-dev picofuse-hw picofuse-pix
	)
endif()

# dev_it8951_display() on Waveshare's 9.7inch e-Paper HAT, on a Raspberry Pi,
# with partial refreshes in grays or in black and white, as its name says - see
# dev_it8951/main.c
if(TEST_DISPLAY MATCHES "^waveshare970-")
	picofuse_test(dev_it8951
		dev_it8951/main.c
		LIBRARIES picofuse-dev picofuse-hw picofuse-pix
		TESTRUNNER_TIMEOUT 60
	)
	if(TEST_DISPLAY STREQUAL "waveshare970-mono")
		target_compile_definitions(dev_it8951 PRIVATE TEST_IT8951_FAST=1)
	endif()
endif()

# dev_uc8151_display() on a Pimoroni Pico Inky Pack - see dev_uc8151/main.c
if(TEST_DISPLAY STREQUAL "inkypack")
	picofuse_test(dev_uc8151
		dev_uc8151/main.c
		LIBRARIES picofuse-dev picofuse-hw picofuse-pix
		TESTRUNNER_TIMEOUT 40
	)
endif()

# dev_inkypack_init() on a Pimoroni Pico Inky Pack, with its buttons - see
# dev_inkypack/main.c
if(TEST_DISPLAY STREQUAL "inkypack")
	picofuse_test(dev_inkypack
		dev_inkypack/main.c
		LIBRARIES picofuse-dev picofuse-hid picofuse-hw picofuse-pix
		TESTRUNNER_TIMEOUT 40
	)
endif()

# dev_picodisplay_init() on a Pimoroni Pico Display Pack, with its LEDs and
# buttons - see dev_picodisplay/main.c
if(TEST_DISPLAY STREQUAL "picodisplay114")
	picofuse_test(dev_picodisplay
		dev_picodisplay/main.c
		LIBRARIES picofuse-dev picofuse-hid picofuse-hw picofuse-pix
		TESTRUNNER_TIMEOUT 20
	)
endif()

# dev_picodisplay28_init() on a Pimoroni Pico Display Pack 2.8" - see
# dev_picodisplay28/main.c
if(TEST_DISPLAY STREQUAL "picodisplay280")
	picofuse_test(dev_picodisplay28
		dev_picodisplay28/main.c
		LIBRARIES picofuse-dev picofuse-hid picofuse-hw picofuse-pix
		TESTRUNNER_TIMEOUT 20
	)
endif()

# A Pico Display Pack's whole screen animated at each rotation, to see it
# doesn't tear, with
# PICO_DISPLAY=picodisplay114 or picodisplay280 - see
# dev_picodisplay_animation/main.c
if(TEST_DISPLAY STREQUAL "picodisplay114" OR TEST_DISPLAY STREQUAL "picodisplay280")
	picofuse_test(dev_picodisplay_animation
		dev_picodisplay_animation/main.c
		LIBRARIES picofuse-dev picofuse-pix
		TESTRUNNER_TIMEOUT 20
	)
	if(TEST_DISPLAY STREQUAL "picodisplay280")
		target_compile_definitions(dev_picodisplay_animation PRIVATE PICODISPLAY_INIT=dev_picodisplay28_init)
	else()
		target_compile_definitions(dev_picodisplay_animation PRIVATE PICODISPLAY_INIT=dev_picodisplay_init)
	endif()
endif()

# dev_presto_init() on a Pimoroni Presto - see dev_presto/main.c
if(TEST_DISPLAY STREQUAL "presto")
	picofuse_test(dev_presto
		dev_presto/main.c
		LIBRARIES picofuse-dev picofuse-hid picofuse-hw picofuse-pix
		TESTRUNNER_TIMEOUT 60
	)
	target_link_libraries(dev_presto PRIVATE hardware_clocks_headers)
endif()

# dev_drm_init() on the first DRM device's connected display, such as a
# Raspberry Pi's DSI display, with PICO_DISPLAY=drm - see dev_drm/main.c
if(TEST_DISPLAY STREQUAL "drm")
	picofuse_test(dev_drm
		dev_drm/main.c
		LIBRARIES picofuse-dev picofuse-pix
	)
endif()

# dev_sdl_init() in a window, with PICO_DISPLAY=sdl - see dev_sdl/main.c
if(TEST_DISPLAY STREQUAL "sdl")
	picofuse_test(dev_sdl
		dev_sdl/main.c
		LIBRARIES picofuse-dev picofuse-pix
	)
endif()

# dev_sdl_register_hid(): SDL's keys, mouse and quitting as HID events, with
# PICO_DISPLAY=sdl - see dev_sdl_hid/main.c
if(TEST_DISPLAY STREQUAL "sdl")
	picofuse_test(dev_sdl_hid
		dev_sdl_hid/main.c
		LIBRARIES picofuse-dev picofuse-hid picofuse-pix PkgConfig::TEST_SDL3
	)
endif()

# The display manager draws a display only when it's changed, its interval has
# passed and its backend is ready, with the area which changed - see
# pix_001/main.c
picofuse_test(pix_001
	pix_001/main.c
	LIBRARIES picofuse-pix
)

# PIX_FMT_XRGB8888's bytes, reading back, fills and blending - see pix_002/main.c
picofuse_test(pix_002
	pix_002/main.c
	LIBRARIES picofuse-pix
)

# PIX_FMT_MONO's bits, reading back, fills across bytes and blending - see
# pix_003/main.c
picofuse_test(pix_003
	pix_003/main.c
	LIBRARIES picofuse-pix
)

# PIX_FMT_GRAY4's nibbles, its sixteen grays, fills across bytes and blending -
# see pix_004/main.c
picofuse_test(pix_004
	pix_004/main.c
	LIBRARIES picofuse-pix
)

# pix_jpeg_*: JPEGs from a stream, drawn into bitmaps at scales and origins,
# and those which can't be refused - see pix_005/main.c
picofuse_test(pix_005
	pix_005/main.c
	LIBRARIES picofuse-pix
)

# PIX_FMT_RGB565: rounded to the nearest level, as a GPU does (#142), read back
# with the high bits repeated, and the same pixel when it's set again - see
# pix_006/main.c
picofuse_test(pix_006
	pix_006/main.c
	LIBRARIES picofuse-pix
)

# The display manager in a run loop on every core: draws on any worker, one at
# a time, the main worker's display only there, and the interval kept - see
# pix_007/main.c
picofuse_test(pix_007
	pix_007/main.c
	LIBRARIES picofuse-pix
)

# Draws posted without a poll: on an invalidate, and when a backend says it's
# ready - see pix_008/main.c
picofuse_test(pix_008
	pix_008/main.c
	LIBRARIES picofuse-pix
)

# SPI by DMA on a Pico, blocking and in the background, with the SPI block's
# own loopback - see hw_032/main.c
if(DEFINED PICO_BOARD)
	picofuse_test(hw_032
		hw_032/main.c
		LIBRARIES picofuse-hw
	)
	target_link_libraries(hw_032 PRIVATE hardware_spi_headers)
endif()

# hw_deviceio_xfr_async() on a host, for any backend, on a thread - see
# hw_033/main.c
if(NOT DEFINED PICO_BOARD)
	picofuse_test(hw_033
		hw_033/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_sdcard_init() against a card simulated in memory: SDHC and SDSC, reads and
# writes, failures, and the protocol - see hw_035/main.c
if(NOT DEFINED PICO_BOARD)
	picofuse_test(hw_035
		hw_035/main.c
		LIBRARIES picofuse-hw
	)
endif()

# An SD card in a Pimoroni Presto's slot, read only - skips without a card,
# see hw_036/main.c
if(PICO_BOARD STREQUAL "pimoroni_presto")
	picofuse_test(hw_036
		hw_036/main.c
		LIBRARIES picofuse-hw
	)
	target_link_libraries(hw_036 PRIVATE hardware_spi_headers)
endif()

# An SD card in a Pimoroni Presto's slot, watched for a minute while it's
# pulled out and pushed in, each change reported, and shown on its screen, with
# PICO_DISPLAY=presto - see hw_037/main.c
if(TEST_DISPLAY STREQUAL "presto")
	picofuse_test(hw_037
		hw_037/main.c
		LIBRARIES picofuse-dev picofuse-hw picofuse-pix
		TESTRUNNER_TIMEOUT 300
	)
endif()

# hw_block_init_device() on a disk image: read, written only when opened to
# write, and on disk - see hw_038/main.c
if(NOT DEFINED PICO_BOARD)
	picofuse_test(hw_038
		hw_038/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_deviceio_lock() against a simulated device, with threads: held across
# transfers, recursive, chains, and waiting - see hw_039/main.c
if(NOT DEFINED PICO_BOARD)
	picofuse_test(hw_039
		hw_039/main.c
		LIBRARIES picofuse-hw
	)
endif()

# Both need FAT and LittleFS
if(PICOFUSE_FATFS AND PICOFUSE_LITTLEFS)
	# fs_volume_*(): FAT and LittleFS on a RAM disk, and on a host, disk images of
	# FAT32 and exFAT, and FAT without a partition table - see fs_001/main.c
	picofuse_test(fs_001
		fs_001/main.c
		LIBRARIES picofuse-fs picofuse-hw
	)

	# Files and directories on FAT and LittleFS, on a RAM disk - see fs_003/main.c
	picofuse_test(fs_003
		fs_003/main.c
		LIBRARIES picofuse-fs picofuse-hw
	)
endif()

# On a Pico, only the filesystems a program names: with just FAT, or just
# LittleFS, the other's neither formatted nor mounted (a host has both) - see
# fs_005/main.c
if(DEFINED PICO_BOARD AND PICOFUSE_FATFS)
	picofuse_test(fs_005_fat
		fs_005/main.c
		LIBRARIES picofuse-fs picofuse-hw
	)
	target_compile_definitions(fs_005_fat PRIVATE FS_005_FAT)
endif()
if(DEFINED PICO_BOARD AND PICOFUSE_LITTLEFS)
	picofuse_test(fs_005_littlefs
		fs_005/main.c
		LIBRARIES picofuse-fs picofuse-hw
	)
	target_compile_definitions(fs_005_littlefs PRIVATE FS_005_LITTLEFS)
endif()

# LittleFS on the Pico's own flash, from both cores, mounted again, and filled
# (#201); and FAT, linked, refused - see fs_004/main.c
if(DEFINED PICO_BOARD AND PICOFUSE_FATFS AND PICOFUSE_LITTLEFS)
	picofuse_test(fs_004
		fs_004/main.c
		LIBRARIES picofuse-fs picofuse-hw
		TESTRUNNER_TIMEOUT 120
	)
endif()

# fs_volume_init() on the SD card in a Pimoroni Presto's slot, from
# dev_presto_sdcard_init(), read only - see
# fs_002/main.c
if(PICO_BOARD STREQUAL "pimoroni_presto" AND PICOFUSE_FATFS AND PICOFUSE_LITTLEFS)
	picofuse_test(fs_002
		fs_002/main.c
		LIBRARIES picofuse-dev picofuse-fs picofuse-hw
	)
endif()

# LittleFS on a Pimoroni Presto's flash, written while its display streams from
# PSRAM, which shares the QSPI bus, with PICO_DISPLAY=presto - see fs_006/main.c
if(TEST_DISPLAY STREQUAL "presto" AND PICOFUSE_LITTLEFS)
	picofuse_test(fs_006
		fs_006/main.c
		LIBRARIES picofuse-dev picofuse-fs picofuse-hw picofuse-pix
		TESTRUNNER_TIMEOUT 120
	)
	target_link_libraries(fs_006 PRIVATE hardware_clocks_headers)
endif()

# I2C in the background on a Pico, by interrupt, against I2C1 as a target wired
# to I2C0 (GP12-GP14, GP13-GP15) - see hw_034/main.c
if(DEFINED PICO_BOARD)
	picofuse_test(hw_034
		hw_034/main.c
		LIBRARIES picofuse-hw
	)
	target_link_libraries(hw_034 PRIVATE hardware_i2c_headers hardware_irq_headers)
endif()

# hw_led_* against the board's default on-board LED (GPIO/PWM/Wi-Fi/
# NeoPixel, or a Linux LED-class device, whichever it resolves to) - exits
# cleanly if none is available, as on a Mac, or on Linux without root, see
# hw_011/main.c.
picofuse_test(hw_011
	hw_011/main.c
	LIBRARIES picofuse-hw
	TESTRUNNER_TIMEOUT 30 # a Pico W's LED is its Wi-Fi chip's, which takes a while to start
)

# hw_led_init_gpio() against a single GPIO pin - no LED needs to be
# attached, see hw_012/main.c. Skips on Darwin (stub GPIO backend).
if(NOT APPLE)
	picofuse_test(hw_012
		hw_012/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_led_init_pwm() against a single PWM channel - no LED needs to be
# attached, see hw_013/main.c. Skips on Darwin (no PWM backend) and on
# Linux (hw_pwm_init() is a stub there - only hw_pwm_init_device() is
# real).
if(NOT APPLE)
	picofuse_test(hw_013
		hw_013/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_led_init_neopixel() against a small in-memory chain - no physical
# NeoPixels need to be attached, see hw_014/main.c. PIO is Pico-only.
if(DEFINED PICO_BOARD)
	picofuse_test(hw_014
		hw_014/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_led_init_device("PWR") against a real Linux LED-class entry
picofuse_test(hw_015
	hw_015/main.c
	LIBRARIES picofuse-hw
)

# hw_wifi_init_client()/hw_wifi_deinit() lifecycle plus a real
# hw_wifi_scan(), on a Pico, or Linux with NetworkManager
if(DEFINED PICO_BOARD OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
	picofuse_test(hw_016
		hw_016/main.c
		LIBRARIES picofuse-hw picofuse-net
		TESTRUNNER_TIMEOUT 40
	)
endif()

# hw_wifi_connect()/hw_wifi_disconnect() against a real network - skips if
# WIFI_SSID isn't set, see hw_017/main.c.
if(DEFINED PICO_BOARD)
	picofuse_test(hw_017
		hw_017/main.c
		LIBRARIES picofuse-hw picofuse-net
		TESTRUNNER_TIMEOUT 60
	)

	# Wi-Fi credentials from environment (export WIFI_SSID and WIFI_PASSWORD)
	set(WIFI_SSID "$ENV{WIFI_SSID}")
	set(WIFI_PASSWORD "$ENV{WIFI_PASSWORD}")

	# Add Wi-Fi credentials as compile definitions
	target_compile_definitions(hw_017 PRIVATE
		WIFI_SSID="${WIFI_SSID}"
		WIFI_PASSWORD="${WIFI_PASSWORD}"
	)
endif()

# hw_wifi_init_accesspoint()/hw_wifi_deinit() lifecycle, plus confirming
# scan/connect/disconnect are rejected on an AP handle, see hw_018/main.c.
if(DEFINED PICO_BOARD)
	picofuse_test(hw_018
		hw_018/main.c
		LIBRARIES picofuse-hw picofuse-net
	)
endif()

# hw_uart_init()/flush() lifecycle plus sys_iostream_read/write/peek/
# set_callback/close() against a real UART instance - see hw_019/main.c
if(DEFINED PICO_BOARD)
	picofuse_test(hw_019
		hw_019/main.c
		LIBRARIES picofuse-hw
	)
	target_link_libraries(hw_019 PRIVATE hardware_uart_headers)
endif()

# hw_uart_init_device() lifecycle 
if(NOT DEFINED PICO_BOARD)
	picofuse_test(hw_020
		hw_020/main.c
		LIBRARIES picofuse-hw
	)

	set(HW_UART_TEST_DEVICE "$ENV{HW_UART_TEST_DEVICE}")
	target_compile_definitions(hw_020 PRIVATE
		HW_UART_TEST_DEVICE="${HW_UART_TEST_DEVICE}"
	)
endif()

# hw_watchdog_* singleton lifecycle - real backend on Pico and Linux, stub
# (all no-ops/NULL) on Darwin - see hw_021/main.c.
picofuse_test(hw_021
	hw_021/main.c
	LIBRARIES picofuse-hw
)

# hw_watchdog_reset()/hw_watchdog_did_reset() against a real device -
# deliberately NOT picofuse_test()/ctest-registered, since running it
# actually reboots the machine (see hw_022/main.c's own doc on why, and
# how to run it by hand). Host-only (matches hw_020/hw_021's own gate) -
# harmless/no-op on Darwin's stub backend, meaningful on Linux with real
# hardware.
if(NOT DEFINED PICO_BOARD)
	picofuse_executable(
		NAME hw_022
		LIBRARIES picofuse-sys picofuse-hw
		SOURCES hw_022/main.c
	)
	target_include_directories(hw_022 PRIVATE ${CMAKE_SOURCE_DIR}/include)
endif()

# hw_watchdog_did_reset() on a Pico, across a timeout, and after a run which finished -
# see hw_029/main.c. A timeout is the watchdog's maximum, about 8s.
if(DEFINED PICO_BOARD)
	picofuse_test(hw_029
		hw_029/main.c
		LIBRARIES picofuse-hw
		TESTRUNNER_TIMEOUT 30
	)
	target_link_libraries(hw_029 PRIVATE hardware_watchdog_headers)
endif()

# The internal temperature sensor on a host: a Linux thermal zone or hwmon sensor, if
# there's one - see hw_030/main.c
if(NOT DEFINED PICO_BOARD)
	picofuse_test(hw_030
		hw_030/main.c
		LIBRARIES picofuse-hw
	)
endif()

# A host UART's callback is told about bytes which arrived before it was set, with a
# pseudo-terminal as the device - see hw_031/main.c
if(NOT DEFINED PICO_BOARD)
	picofuse_test(hw_031
		hw_031/main.c
		LIBRARIES picofuse-hw
	)
endif()

# hw_usb_device_class_to_string() (always available), plus hw_usb_* init/
# enumerate/deinit lifecycle - stub (always NULL) by default, real libusb
# backend if PICOFUSE_USB=ON and libusb-1.0 was found - see hw_023/main.c.
picofuse_test(hw_023
	hw_023/main.c
	LIBRARIES picofuse-hw
)

# hw_memory_get_usage() reports sys allocator use on every backend and marks
# PSRAM, stack, and flash unavailable until their platform backends exist.
picofuse_test(hw_024
	hw_024/main.c
	LIBRARIES picofuse-hw
)

# Generic block dispatch, private context storage, and fixed handle-pool
# exhaustion/reuse across all platforms.
picofuse_test(hw_025
	hw_025/main.c
	LIBRARIES picofuse-hw
)

# Flash blocks erase/program real reserved flash sectors, so this runs only
# on a Pico target.
if(DEFINED PICO_BOARD)
	picofuse_test(hw_026
		hw_026/main.c
		LIBRARIES picofuse-hw
	)

	# Saturate the block pool, exercise a released reservation, then repeatedly
	# erase/program/read while the core-1 runloop worker is actively paused.
	picofuse_test(hw_027
		hw_027/main.c
		LIBRARIES picofuse-hw
		TESTRUNNER_TIMEOUT 60
	)

	# Same erase/program/read exercise as hw_027, but from an event handler,
	# which runs on either core: both succeed, under a mutex both take, so the
	# core locked out is often waiting on it (#113) - see hw_028/main.c.
	picofuse_test(hw_028
		hw_028/main.c
		LIBRARIES picofuse-hw
		TESTRUNNER_TIMEOUT 60
	)
endif()

# dev_bme280_* against a BME280 or BMP280 on the default I2C bus, at either
# address - passes having done nothing without one, see dev_bme280/main.c
if(DEFINED PICO_BOARD)
	picofuse_test(dev_bme280
		dev_bme280/main.c
		LIBRARIES picofuse-hw picofuse-hid picofuse-dev
	)
endif()

# dev_lsm6ds3_* against a still LSM6DS3TR-C on the default I2C bus, at either
# address - passes having done nothing without one, see dev_lsm6ds3/main.c
if(DEFINED PICO_BOARD)
	picofuse_test(dev_lsm6ds3
		dev_lsm6ds3/main.c
		LIBRARIES picofuse-hw picofuse-hid picofuse-dev
	)
endif()

# dev_ltr559_* against an LTR559 on the default I2C bus - passes having done
# nothing without one, see dev_ltr559/main.c
if(DEFINED PICO_BOARD)
	picofuse_test(dev_ltr559
		dev_ltr559/main.c
		LIBRARIES picofuse-hw picofuse-hid picofuse-dev
	)
endif()

# dev_bme680_* against a real sensor, detected over I2C (both addresses)
# or SPI - see the detection order/reasoning in dev_bme680/main.c.
if(DEFINED PICO_BOARD)
	picofuse_test(dev_bme680
		dev_bme680/main.c
		LIBRARIES picofuse-hw picofuse-dev
	)
endif()

# dev_tca9555_* and dev_qwstpad_* against a Qw/ST Pad on the default I2C bus,
# at any of its addresses - passes having done nothing without one, see
# dev_qwstpad/main.c
if(DEFINED PICO_BOARD)
	picofuse_test(dev_qwstpad
		dev_qwstpad/main.c
		LIBRARIES picofuse-hw picofuse-hid picofuse-dev
	)
endif()

# dev_ft6236_* against Presto's own touch panel over I2C - no-ops cleanly
# on any other board (its PRESTO_TOUCH_* pins won't be defined),
# see dev_ft6236/main.c.
if(DEFINED PICO_BOARD)
	picofuse_test(dev_ft6236
		dev_ft6236/main.c
		LIBRARIES picofuse-hw picofuse-dev
	)
endif()

# hid_init/_deinit singleton lifecycle 
picofuse_test(hid_001
	hid_001/main.c
	LIBRARIES picofuse-hw picofuse-hid
)

# hid_keycode_to_string/hid_state_to_string formatting
picofuse_test(hid_002
	hid_002/main.c
	LIBRARIES picofuse-hw picofuse-hid
)

# hid_register_timer: repeating/one-shot firing, hid_device_userdata()
# unwrapping, and deferred device-pool release on one-shot completion.
picofuse_test(hid_003
	hid_003/main.c
	LIBRARIES picofuse-hw picofuse-hid
)

# hid_register_signal: a real raised SIGTERM producing a hid_event_type_signal
# event, single-registration enforcement, and NULL on platforms with no
# signal support at all.
picofuse_test(hid_004
	hid_004/main.c
	LIBRARIES picofuse-hw picofuse-hid
)

# hid_register_gpio(): NULL when there's no GPIO hardware at all, and
# a register/userdata-unwrap/deregister round trip when there is. Skips on
# Darwin (stub GPIO backend), same as hw_001/hw_012.
if(NOT APPLE)
	picofuse_test(hid_005
		hid_005/main.c
		LIBRARIES picofuse-hw picofuse-hid
	)
endif()

# hid_register_user_button(): a register/userdata-unwrap/deregister round
# trip against the board's known user-button pin. Pico-only - the pin
# macros it depends on only ever come from a pico-sdk board header.
if(DEFINED PICO_BOARD)
	picofuse_test(hid_006
		hid_006/main.c
		LIBRARIES picofuse-hw picofuse-hid
	)
endif()

# hid_register_adc()/hid_register_temperature(): registration, metadata,
# and change-detected metric events. Pico-only, same gating as hw_003.
if(DEFINED PICO_BOARD)
	picofuse_test(hid_007
		hid_007/main.c
		LIBRARIES picofuse-hw picofuse-hid
	)
endif()

# hid_register_wifi(): attaches to an already hw_wifi_init_client()'d
# handle and forwards a real scan as hid_event_type_wifi events. Pico-only,
# same gating/timeout as hw_016.
if(DEFINED PICO_BOARD)
	picofuse_test(hid_008
		hid_008/main.c
		LIBRARIES picofuse-hw picofuse-hid
		TESTRUNNER_TIMEOUT 30
	)
endif()

# hid_register_iostream(): attaches to an already-open sys_iostream_t* and
# forwards readiness as hid_event_type_iostream events, verified with a
# real PL011 hardware loopback (see hid_009/main.c and hw_019). Pico-only,
# same gating as hw_019.
if(DEFINED PICO_BOARD)
	picofuse_test(hid_009
		hid_009/main.c
		LIBRARIES picofuse-hw picofuse-hid
	)
	target_link_libraries(hid_009 PRIVATE hardware_uart_headers)
endif()

# hw_usb_register_hid(): attaches to an already hw_usb_init()'d handle and
# forwards real hotplug activity as hid_event_type_usb events, up to and
# including the enumeration-complete marker. Unconditional, same
# cross-platform gating as hw_023 (stub by default, real libusb/TinyUSB
# backend only with PICOFUSE_USB=ON) - unlike hid_008's Wi-Fi client, which
# only has a real backend on Pico.
picofuse_test(hid_010
	hid_010/main.c
	LIBRARIES picofuse-hw picofuse-hid
)

# hid_event_owned: telling HID's events from others in the same queue
picofuse_test(hid_011
	hid_011/main.c
	LIBRARIES picofuse-hw picofuse-hid
)

# Timers firing at once, on threads of their own on a host, never share an event slot
picofuse_test(hid_012
	hid_012/main.c
	LIBRARIES picofuse-hw picofuse-hid
)

# hid_register_evdev(): Linux input events through named pipes - see hid_013/main.c
picofuse_test(hid_013
	hid_013/main.c
	LIBRARIES picofuse-hw picofuse-hid
)

# hid_event_current(): an event for a device whose slot's been reused - see
# hid_014/main.c
picofuse_test(hid_014
	hid_014/main.c
	LIBRARIES picofuse-hw picofuse-hid
)

# A repeating timer's ticks are skipped while its last is pending - see
# hid_015/main.c
picofuse_test(hid_015
	hid_015/main.c
	LIBRARIES picofuse-hw picofuse-hid
)

# A backend outside the HID module: its device context, and custom events, a
# value copied in and data freed with the event - see hid_016/main.c
picofuse_test(hid_016
	hid_016/main.c
	LIBRARIES picofuse-hw picofuse-hid
)

# hid_poll() from every worker at once: a device read by one at a time, and a
# main device only on worker 0 - see hid_017/main.c
picofuse_test(hid_017
	hid_017/main.c
	LIBRARIES picofuse-hw picofuse-hid
)

# hid_register_iostream() over a loopback TCP connection: what arrived before
# it's registered, many arrivals as one event, and none lost while the queue's
# full - see hid_018/main.c
picofuse_test(hid_018
	hid_018/main.c
	LIBRARIES picofuse-net picofuse-hid
)

# net_addr_v4()/_v4_any()/_v6()/_v6_any()/_to_string() - pure logic, no
# sockets, so this runs (and is expected to fully pass) on every platform.
picofuse_test(net_001
	net_001/main.c
	LIBRARIES picofuse-net
)

# net_open()/net_listener_init(net_proto_tcp, ...) round trip over
# loopback. Skips gracefully wherever there's no real backend yet (Pico's
# net/pico/socket.c is a stub - see its own @todo), same pattern hw_016
# uses for missing Wi-Fi hardware.
picofuse_test(net_002
	net_002/main.c
	LIBRARIES picofuse-net
)

# Same as net_002, but net_proto_udp - the single-shot stream contract
# (one read, one reply write, then closed).
picofuse_test(net_003
	net_003/main.c
	LIBRARIES picofuse-net
)

# NULL-safety, NET_LISTENER_CAPACITY exhaustion, address/port already in
# use, and connection-refused - see net_002's own comment on skipping.
picofuse_test(net_004
	net_004/main.c
	LIBRARIES picofuse-net
)

# net_ntp_init()/_read()/_deinit() against a real NTP server over the
# network - skips (not asserted) if no reply arrives, since that needs
# actual internet access - see net_005/main.c's own comment.
picofuse_test(net_005
	net_005/main.c
	LIBRARIES picofuse-net
)

# net_ntp_register_hid() against a real NTP server, via a real hid_t
# instance - see net_006/main.c's own comment on why a real reply is
# skipped rather than asserted.
picofuse_test(net_006
	net_006/main.c
	LIBRARIES picofuse-net picofuse-hid
)

# net_open() over IPv6 against a real Wi-Fi network - skips if WIFI_SSID
# isn't set, or if the network has no real IPv6 route, see net_007/main.c's
# own comment. Pico-only for now, mirrors hw_017's own scan/connect
# scaffolding (needs an actual join, unlike net_005/net_006).
if(DEFINED PICO_BOARD)
	picofuse_test(net_007
		net_007/main.c
		LIBRARIES picofuse-hw picofuse-net
		TESTRUNNER_TIMEOUT 60
	)

	# Wi-Fi credentials from environment (export WIFI_SSID and WIFI_PASSWORD)
	set(WIFI_SSID "$ENV{WIFI_SSID}")
	set(WIFI_PASSWORD "$ENV{WIFI_PASSWORD}")

	# Add Wi-Fi credentials as compile definitions
	target_compile_definitions(net_007 PRIVATE
		WIFI_SSID="${WIFI_SSID}"
		WIFI_PASSWORD="${WIFI_PASSWORD}"
	)
endif()

# TCP backpressure: a payload bigger than the POSIX backend's own RX ring
# buffer arrives byte-for-byte even when the reader doesn't drain it
# until well after the writer has finished - see net_008/main.c's own
# comment. Skips gracefully wherever there's no real backend yet, same as
# net_002.
picofuse_test(net_008
	net_008/main.c
	LIBRARIES picofuse-net
	TESTRUNNER_TIMEOUT 30
)

# net_mqtt_init()/_deinit()/_default_config() handle lifecycle
picofuse_test(net_009
	net_009/main.c
	LIBRARIES picofuse-net
)

# net_ntp_read() against a real NTP server, over a real Wi-Fi join done by
# this test itself - the Pico-only counterpart to net_005, which assumes
# a network route already exists (true on host platforms, not on Pico
# until something actually joins one). See net_007/hw_017 for the same
# scan/connect scaffolding this mirrors.
if(DEFINED PICO_BOARD)
	picofuse_test(net_010
		net_010/main.c
		LIBRARIES picofuse-hw picofuse-net
		TESTRUNNER_TIMEOUT 60
	)

	# Wi-Fi credentials from environment (export WIFI_SSID and WIFI_PASSWORD)
	set(WIFI_SSID "$ENV{WIFI_SSID}")
	set(WIFI_PASSWORD "$ENV{WIFI_PASSWORD}")

	# Add Wi-Fi credentials as compile definitions
	target_compile_definitions(net_010 PRIVATE
		WIFI_SSID="${WIFI_SSID}"
		WIFI_PASSWORD="${WIFI_PASSWORD}"
	)
endif()

# net_ntp_register_hid() against a real NTP server, over a real Wi-Fi
# join - the Pico-only counterpart to net_006, same reasoning as net_010.
if(DEFINED PICO_BOARD)
	picofuse_test(net_011
		net_011/main.c
		LIBRARIES picofuse-hw picofuse-net picofuse-hid
		TESTRUNNER_TIMEOUT 60
	)

	# Wi-Fi credentials from environment (export WIFI_SSID and WIFI_PASSWORD)
	set(WIFI_SSID "$ENV{WIFI_SSID}")
	set(WIFI_PASSWORD "$ENV{WIFI_PASSWORD}")

	# Add Wi-Fi credentials as compile definitions
	target_compile_definitions(net_011 PRIVATE
		WIFI_SSID="${WIFI_SSID}"
		WIFI_PASSWORD="${WIFI_PASSWORD}"
	)
endif()

# net_open()'s timeout_ms actually bounds a connect that gets no response
# at all (a real black hole, not net_004's near-instant ECONNREFUSED) -
# see net_012/main.c's own comment on why the elapsed-time check is soft.
picofuse_test(net_012
	net_012/main.c
	LIBRARIES picofuse-net
	TESTRUNNER_TIMEOUT 15
)

# net_mqtt_connect()/_disconnect() against a real public test broker -
# see net_013/main.c's own comment on why a real reply is skipped rather
# than asserted.
picofuse_test(net_013
	net_013/main.c
	LIBRARIES picofuse-hw picofuse-net
	TESTRUNNER_TIMEOUT 60
)
target_compile_definitions(net_013 PRIVATE
	WIFI_SSID="$ENV{WIFI_SSID}"
	WIFI_PASSWORD="$ENV{WIFI_PASSWORD}"
)

# net_mqtt_connect() against test.mosquitto.org's authenticated listener
# (port 1884) - real published test credentials, both accepted and a
# deliberately wrong password rejected - see net_014/main.c's own
# comment.
picofuse_test(net_014
	net_014/main.c
	LIBRARIES picofuse-hw picofuse-net
	TESTRUNNER_TIMEOUT 60
)
target_compile_definitions(net_014 PRIVATE
	WIFI_SSID="$ENV{WIFI_SSID}"
	WIFI_PASSWORD="$ENV{WIFI_PASSWORD}"
)

# net_mqtt_publish() (QoS 0) against a real broker - see net_015/main.c's
# own comment on scope (no subscribe yet to verify round-trip delivery
# with) and why a real reply is skipped rather than asserted.
picofuse_test(net_015
	net_015/main.c
	LIBRARIES picofuse-hw picofuse-net
	TESTRUNNER_TIMEOUT 60
)
target_compile_definitions(net_015 PRIVATE
	WIFI_SSID="$ENV{WIFI_SSID}"
	WIFI_PASSWORD="$ENV{WIFI_PASSWORD}"
)

# net_mqtt_publish() genuinely blocks (not busy-waits) on a full publish
# slot, and wakes up on either a real net_poll() drain or a disconnect -
# see net_016/main.c's own comment on the real cross-thread/core
# verification and why a real reply is skipped rather than asserted.
picofuse_test(net_016
	net_016/main.c
	LIBRARIES picofuse-hw picofuse-net
	TESTRUNNER_TIMEOUT 60
)
target_compile_definitions(net_016 PRIVATE
	WIFI_SSID="$ENV{WIFI_SSID}"
	WIFI_PASSWORD="$ENV{WIFI_PASSWORD}"
)

# net_mqtt_publish() QoS 1 against a real broker - the actual
# PUBLISH/PUBACK round trip - see net_017/main.c's own comment on why a
# real reply is skipped rather than asserted.
picofuse_test(net_017
	net_017/main.c
	LIBRARIES picofuse-hw picofuse-net
	TESTRUNNER_TIMEOUT 60
)
target_compile_definitions(net_017 PRIVATE
	WIFI_SSID="$ENV{WIFI_SSID}"
	WIFI_PASSWORD="$ENV{WIFI_PASSWORD}"
)

# net_mqtt_publish() QoS 2 against a real broker - the actual
# PUBLISH/PUBREC/PUBREL/PUBCOMP round trip - see net_018/main.c's own
# comment on why a real reply is skipped rather than asserted.
picofuse_test(net_018
	net_018/main.c
	LIBRARIES picofuse-hw picofuse-net
	TESTRUNNER_TIMEOUT 60
)
target_compile_definitions(net_018 PRIVATE
	WIFI_SSID="$ENV{WIFI_SSID}"
	WIFI_PASSWORD="$ENV{WIFI_PASSWORD}"
)

# net_mqtt_subscribe()/net_mqtt_unsubscribe() QoS 0 against a real
# broker - the actual SUBSCRIBE/SUBACK and UNSUBSCRIBE/UNSUBACK round
# trips - see net_019/main.c's own comment on why a real reply is
# skipped rather than asserted.
picofuse_test(net_019
	net_019/main.c
	LIBRARIES picofuse-hw picofuse-net
	TESTRUNNER_TIMEOUT 60
)
target_compile_definitions(net_019 PRIVATE
	WIFI_SSID="$ENV{WIFI_SSID}"
	WIFI_PASSWORD="$ENV{WIFI_PASSWORD}"
)

# Incoming PUBLISH delivery (net_mqtt_event_received) QoS 0 against a
# real broker - subscribe, publish to the same topic, confirm the
# message comes back with the right content - see net_020/main.c's own
# comment on why a real reply is skipped rather than asserted.
picofuse_test(net_020
	net_020/main.c
	LIBRARIES picofuse-hw picofuse-net
	TESTRUNNER_TIMEOUT 60
)
target_compile_definitions(net_020 PRIVATE
	WIFI_SSID="$ENV{WIFI_SSID}"
	WIFI_PASSWORD="$ENV{WIFI_PASSWORD}"
)

# sys_iostream_eof() over a local loopback connection - detects a
# peer-closed TCP connection distinct from "nothing to read yet" - see
# net_021/main.c's own comment.
picofuse_test(net_021
	net_021/main.c
	LIBRARIES picofuse-net
	TESTRUNNER_TIMEOUT 15
)

# Regression: a PUBACK arriving after net_mqtt_publish()'s own timeout_ms
# already gave up on it locally used to crash the process - see
# net_022/main.c's own comment.
picofuse_test(net_022
	net_022/main.c
	LIBRARIES picofuse-net
	TESTRUNNER_TIMEOUT 15
)

# net_mqtt_publish() rejects a topic too long to encode its 2-byte length
# prefix, rather than silently corrupting the wire - see net_023/main.c's
# own comment.
picofuse_test(net_023
	net_023/main.c
	LIBRARIES picofuse-net
	TESTRUNNER_TIMEOUT 15
)

# Keepalive: automatic PINGREQ/PINGRESP round trip doesn't crash or
# disconnect the connection - see net_024/main.c's own comment.
picofuse_test(net_024
	net_024/main.c
	LIBRARIES picofuse-net
	TESTRUNNER_TIMEOUT 15
)

# Incoming PUBLISH delivery (net_mqtt_event_received) QoS 1 against a
# real broker - subscribe at QoS 1, publish to the same topic at QoS 1,
# confirm the message comes back with the right content and our own
# PUBACK is accepted - see net_025/main.c's own comment on why a real
# reply is skipped rather than asserted.
picofuse_test(net_025
	net_025/main.c
	LIBRARIES picofuse-hw picofuse-net
	TESTRUNNER_TIMEOUT 60
)
target_compile_definitions(net_025 PRIVATE
	WIFI_SSID="$ENV{WIFI_SSID}"
	WIFI_PASSWORD="$ENV{WIFI_PASSWORD}"
)

# NTP never waits: a request to a server which doesn't reply, and its HID
# source, whose polls return at once - see net_026/main.c
picofuse_test(net_026
	net_026/main.c
	LIBRARIES picofuse-net picofuse-hid
)

# net_addr_parse() and DNS's wire format: queries, and replies built by the
# test - see net_027/main.c
picofuse_test(net_027
	net_027/main.c
	LIBRARIES picofuse-net
)

# The DNS resolver without a network: addresses, localhost, a server which
# never answers, HID events, cancelling and limits - see net_028/main.c
picofuse_test(net_028
	net_028/main.c
	LIBRARIES picofuse-net picofuse-hid
)

# A real DNS lookup through the system's servers, joining Wi-Fi first on a
# Pico - see net_029/main.c
picofuse_test(net_029
	net_029/main.c
	LIBRARIES picofuse-hw picofuse-net
	TESTRUNNER_TIMEOUT 60
)
target_compile_definitions(net_029 PRIVATE
	WIFI_SSID="$ENV{WIFI_SSID}"
	WIFI_PASSWORD="$ENV{WIFI_PASSWORD}"
)

# NTP by its server's name, through the shared DNS resolver - see
# net_030/main.c
picofuse_test(net_030
	net_030/main.c
	LIBRARIES picofuse-net picofuse-hid
	TESTRUNNER_TIMEOUT 30
)

# net_ntp_init() and net_dns_init() from several threads at once: one gets the
# NTP handle, and all share the resolver - see net_031/main.c
picofuse_test(net_031
	net_031/main.c
	LIBRARIES picofuse-net
)

# Closing from a callback on the thread which calls it: listeners deinitialized
# from their accept callbacks, and a connection closed from its read callback
# (#117) - see net_032/main.c
picofuse_test(net_032
	net_032/main.c
	LIBRARIES picofuse-net
	TESTRUNNER_TIMEOUT 30
)

# Sockets without waiting, as HID events: connecting, accepting, watching
# streams, and what's closed with an event - see net_033/main.c
picofuse_test(net_033
	net_033/main.c
	LIBRARIES picofuse-hw picofuse-net picofuse-hid
	TESTRUNNER_TIMEOUT 30
)

# A real connection without waiting, to 1.1.1.1's web server, and one which
# runs out of time, joining Wi-Fi first on a Pico - see net_034/main.c
picofuse_test(net_034
	net_034/main.c
	LIBRARIES picofuse-hw picofuse-net picofuse-hid
	TESTRUNNER_TIMEOUT 60
)
target_compile_definitions(net_034 PRIVATE
	WIFI_SSID="$ENV{WIFI_SSID}"
	WIFI_PASSWORD="$ENV{WIFI_PASSWORD}"
)

# net_url_t: parsing, writing, escaping, and resolving RFC 3986's examples -
# pure logic, so it runs on every platform - see net_035/main.c
picofuse_test(net_035
	net_035/main.c
	LIBRARIES picofuse-net
)

# HTTP heads written to and read from string streams, whole and a few bytes at
# a time - pure logic, so it runs on every platform - see net_036/main.c
picofuse_test(net_036
	net_036/main.c
	LIBRARIES picofuse-net
)
