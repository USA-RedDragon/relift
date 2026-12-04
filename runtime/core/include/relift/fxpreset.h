/**
 * @file fxpreset.h
 * @brief The first stage of importing a shader preset: reading a ReShade-style INI preset into the list of techniques it
 * turns on and each effect file's uniform values. Reading is all this does. Compiling the effect files (`.fx`) and
 * running them as passes over the picture is not built, so a parsed preset is only listed, never applied.
 *
 * Format: lines of `key=value`; `[name.fx]` starts the values of one effect file; before the first section, `Techniques`
 * is a comma separated list of `Technique@file.fx` and `TechniqueSorting` the order they run in; `#` and `;` start a
 * comment. A value is kept as text, with a float vector (`a,b,c,d`) readable by rl_fx_floats.
 */
#ifndef RELIFT_FXPRESET_H
#define RELIFT_FXPRESET_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Longest name or value kept (bytes, with the terminator). */
#define RL_FX_TEXT 128

/** @brief One technique a preset turns on. */
typedef struct rl_fx_technique {
    /** @brief The technique's name. */
    char name[RL_FX_TEXT];
    /** @brief The effect file it is in (`Name.fx`). */
    char file[RL_FX_TEXT];
    /** @brief Its place in TechniqueSorting (the order they run in), or the order listed when not sorted. */
    size_t order;
} rl_fx_technique;

/** @brief One uniform value of an effect file. */
typedef struct rl_fx_value {
    /** @brief The effect file's section. */
    char file[RL_FX_TEXT];
    /** @brief The uniform's name. */
    char key[RL_FX_TEXT];
    /** @brief Its value as text. */
    char text[RL_FX_TEXT];
} rl_fx_value;

/** @brief A parsed preset (malloc'd lists; free with rl_fx_preset_free). */
typedef struct rl_fx_preset {
    rl_fx_technique *techniques;
    size_t ntechniques;
    rl_fx_value *values;
    size_t nvalues;
} rl_fx_preset;

/** @brief Parses text. False (preset empty) on memory failure; unknown lines are skipped. Techniques come out in run order. */
RL_RUNTIME_API bool rl_fx_preset_parse(const char *text, rl_fx_preset *out);

/** @brief The value text of key in file's section, or NULL. */
RL_RUNTIME_API const char *rl_fx_preset_get(const rl_fx_preset *p, const char *file, const char *key);

/** @brief Reads up to max comma separated floats from text; returns how many. */
RL_RUNTIME_API size_t rl_fx_floats(const char *text, float *out, size_t max);

/** @brief Frees the lists. */
RL_RUNTIME_API void rl_fx_preset_free(rl_fx_preset *p);

#ifdef __cplusplus
}
#endif

#endif
