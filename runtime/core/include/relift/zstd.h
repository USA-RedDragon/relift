/**
 * @file zstd.h
 * @brief The host's zstd decoder for bundled mods: a mod replaces a game's own zstd decode (lifted, so slow on a loaded
 * core) with the host's, and keeps the game's data structures as the game's code writes them. Provided by guest
 * layers that link a zstd decoder (the Switch layer).
 *
 * A dictionary is described by the game's own memory: its content and size, its dictionary id, whether it has entropy
 * tables and `ident`, bytes of the game's dictionary object that change when the game makes another dictionary at the
 * same place. rl_zstd_dict_get keeps a host dictionary for it and finds it again by the key (the game object's guest
 * address), the content, the size, the id and the ident bytes.
 */
#ifndef RELIFT_ZSTD_H
#define RELIFT_ZSTD_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A host dictionary taken for a game's (refcounted). */
typedef struct rl_zstd_dict rl_zstd_dict;
/** @brief A decode of one frame in pieces. */
typedef struct rl_zstd_stream rl_zstd_stream;

/** @brief Whether r, a result of the calls below that return a size, is an error. */
RL_RUNTIME_API bool rl_zstd_is_error(size_t r);
/** @brief Whether the error r says the output room ran out. */
RL_RUNTIME_API bool rl_zstd_room_error(size_t r);

/**
 * @brief The host dictionary for a game's, a reference taken; NULL when the host's decoder does not take it as the
 * game's (a different id). The content stays the game's (not copied): it must outlive the dictionary.
 */
RL_RUNTIME_API rl_zstd_dict *rl_zstd_dict_get(uint64_t key, const void *content, size_t size, uint32_t id, bool entropy,
                                              const void *ident, size_t ident_size);
/** @brief Gives a reference back (NULL is nothing). */
RL_RUNTIME_API void rl_zstd_dict_put(rl_zstd_dict *d);

/**
 * @brief Decodes the zstd frames at src (n bytes), skippable ones skipped, one after the other, into dst (room
 * bytes), with dictionary d or none: the content size, or an error (rl_zstd_is_error).
 */
RL_RUNTIME_API size_t rl_zstd_decode_frames(void *dst, size_t room, const void *src, size_t n, rl_zstd_dict *d);

/** @brief What a frame's header says (rl_zstd_frame_info). */
enum { RL_ZSTD_FRAME_OK = 0, RL_ZSTD_FRAME_BAD = 1, RL_ZSTD_FRAME_UNKNOWN_SIZE = 2 };
/**
 * @brief Reads the header of the frame at src (n bytes). *content gets the frame's content size (0 for a skippable
 * frame). Returns RL_ZSTD_FRAME_OK, or BAD for a header that is wrong or not all there, or UNKNOWN_SIZE.
 */
RL_RUNTIME_API int rl_zstd_frame_info(const void *src, size_t n, uint64_t *content);

/** @brief Starts decoding a frame with dictionary d (NULL: none; a reference is taken). NULL when it cannot. */
RL_RUNTIME_API rl_zstd_stream *rl_zstd_stream_begin(rl_zstd_dict *d);
/** @brief How many bytes the next piece is (0: the frame is done). */
RL_RUNTIME_API size_t rl_zstd_stream_want(rl_zstd_stream *s);
/** @brief Decodes the piece of want bytes at src into dst (room bytes): the bytes written, or an error. */
RL_RUNTIME_API size_t rl_zstd_stream_piece(rl_zstd_stream *s, void *dst, size_t room, const void *src, size_t n);
/** @brief Ends the stream and gives its dictionary back. */
RL_RUNTIME_API void rl_zstd_stream_end(rl_zstd_stream *s);

#ifdef __cplusplus
}
#endif

#endif
