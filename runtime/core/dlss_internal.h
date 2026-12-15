/**
 * @file dlss_internal.h
 * @brief Private NGX dispatch and state shared by DLSS and its recording fixture.
 */
#ifndef RELIFT_DLSS_INTERNAL_H
#define RELIFT_DLSS_INTERNAL_H

#include "dlss.h"

/** @brief The parameter object: a pointer to its table of virtual functions. */
typedef struct ngx_params {
    void **vtable;
} ngx_params;

/**
 * @brief Slots of the parameter object's virtual functions. The Itanium C++ ABI lays them out in declaration order:
 * Set for unsigned long long, float, double, unsigned int, int, two Direct3D resources and void *, then Get for the
 * same types, then Reset.
 */
enum { SET_F = 1, SET_UI = 3, SET_I = 4, SET_PTR = 7, GET_UI = 11, GET_I = 12 };

/** @brief A feature instance NGX made. */
typedef struct ngx_handle ngx_handle;

/** @brief The NGX core entry points relift calls. */
typedef struct ngx_fns {
    uint32_t (*init)(unsigned long long, const wchar_t *, uint64_t, uint64_t, uint64_t, void *, void *, uint32_t,
                     const ngx_params *);
    uint32_t (*capability)(ngx_params **);
    uint32_t (*allocate)(ngx_params **);
    uint32_t (*destroy)(ngx_params *);
    uint32_t (*create)(uint64_t, uint64_t, int32_t, ngx_params *, ngx_handle **);
    uint32_t (*evaluate)(uint64_t, const ngx_handle *, const ngx_params *, void *);
    uint32_t (*release)(ngx_handle *);
    uint32_t (*required)(uint32_t *, const char ***, uint32_t *, const char ***);
} ngx_fns;

struct rl_dlss {
    void *lib;
    ngx_fns f;
    uint64_t device;
    ngx_params *params;
    ngx_handle *feature;
    /** @brief The feature's render and display sizes and flags; a change makes a new feature. */
    uint32_t made[4];
    int32_t made_flags;
    /** @brief The preset (model) the feature was made with. */
    uint32_t made_preset, model, generation;
    /** @brief The frame of the last evaluation, and failed evaluations in a row. */
    uint64_t last_frame;
    uint32_t failures;
    bool pending, first;
    char data_dir[1024];
    wchar_t *wdata_dir;
};

#endif
