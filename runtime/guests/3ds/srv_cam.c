#include "ctrsvc.h"
#include "services.h"

#include <string.h>

#define CAM_INVALID_ENUM 0xE0E053EDu

typedef struct cam_port {
    bool trimming;
    uint16_t rect[4];
} cam_port;

typedef struct cam_context {
    uint8_t size, format;
} cam_context;

typedef enum cam_setting {
    CAM_WHITE_BALANCE, CAM_FRAME_RATE, CAM_PHOTO_MODE, CAM_CONTRAST, CAM_LENS_CORRECTION,
    CAM_NOISE_FILTER, CAM_SETTING_COUNT,
} cam_setting;

typedef struct cam_auto_control {
    uint8_t written, enabled;
} cam_auto_control;

static struct {
    uint64_t boot;
    cam_port port[2];
    cam_context context[3][2];
    cam_auto_control automatic[3];
    uint8_t settings[3][CAM_SETTING_COUNT];
    bool initialized;
} C;

static int driver_lifecycle(ctr_call *k)
{
    bool initialize = k->r.id == 0x0039;
    if (k->cmd[0] != ctr_ipc_header(k->r.id, 0, 0))
        return ctr_unsupported(k, "camera driver lifecycle takes no arguments");
    if (initialize == C.initialized)
        return ctr_unsupported(k, initialize ? "camera driver already initialized" : "camera driver not initialized");
    if (initialize) {
        memset(C.port, 0, sizeof C.port);
        memset(C.automatic, 0, sizeof C.automatic);
        memset(C.settings, 0, sizeof C.settings);
        for (unsigned i = 0; i < 3; i++) {
            C.context[i][0] = (cam_context){ .size = 5 };
            C.context[i][1] = (cam_context){0};
        }
    }
    C.initialized = initialize;
    return ctr_reply(k, CTR_OK, 1);
}

static bool single_port(uint8_t mask) { return mask == 1 || mask == 2; }

/// coverage: 3ds/ipc cam:u:0x0003
static int is_busy(ctr_call *k)
{
    if (k->cmd[0] != 0x00030040u || !C.initialized || k->cmd[1] > 3)
        return ctr_unsupported(k, "expected an initialized camera and a valid port mask");
    k->cmd[2] = k->cmd[1] == 0;
    return ctr_reply(k, CTR_OK, 2);
}

static int set_trimming(ctr_call *k)
{
    if (k->cmd[0] != 0x000E0080u)
        return ctr_unsupported(k, "expected a port mask and a trimming flag");
    uint8_t mask = (uint8_t)k->cmd[1];
    if (mask > 3)
        return ctr_reply(k, CAM_INVALID_ENUM, 1);
    for (unsigned i = 0; i < 2; i++)
        if (mask & (1u << i))
            C.port[i].trimming = (uint8_t)k->cmd[2] != 0;
    return ctr_reply(k, CTR_OK, 1);
}

static int get_trimming(ctr_call *k)
{
    if (k->cmd[0] != 0x000F0040u)
        return ctr_unsupported(k, "expected one port selector");
    uint8_t mask = (uint8_t)k->cmd[1];
    k->cmd[2] = 0;
    if (!single_port(mask))
        return ctr_reply(k, CAM_INVALID_ENUM, 2);
    k->cmd[2] = C.port[mask - 1].trimming;
    return ctr_reply(k, CTR_OK, 2);
}

static int set_rectangle(ctr_call *k)
{
    bool center = k->r.id == 0x0012;
    if (k->cmd[0] != (center ? 0x00120140u : 0x00100140u))
        return ctr_unsupported(k, "expected a port mask and four 16-bit fields");
    uint8_t mask = (uint8_t)k->cmd[1];
    if (mask > 3)
        return ctr_reply(k, CAM_INVALID_ENUM, 1);
    uint16_t fields[] = { (uint16_t)k->cmd[2], (uint16_t)k->cmd[3], (uint16_t)k->cmd[4], (uint16_t)k->cmd[5] };
    if (center) {
        for (unsigned i = 0; i < 4; i++)
            if (fields[i] > INT16_MAX)
                return ctr_unsupported(k, "negative camera trimming dimensions");
        int32_t x = ((int32_t)fields[2] - fields[0]) / 2;
        int32_t y = ((int32_t)fields[3] - fields[1]) / 2;
        fields[2] = (uint16_t)(x + fields[0]);
        fields[3] = (uint16_t)(y + fields[1]);
        fields[0] = (uint16_t)x;
        fields[1] = (uint16_t)y;
    }
    for (unsigned i = 0; i < 2; i++)
        if (mask & (1u << i))
            memcpy(C.port[i].rect, fields, sizeof fields);
    return ctr_reply(k, CTR_OK, 1);
}

static int get_rectangle(ctr_call *k)
{
    if (k->cmd[0] != 0x00110040u)
        return ctr_unsupported(k, "expected one port selector");
    uint8_t mask = (uint8_t)k->cmd[1];
    for (unsigned i = 0; i < 4; i++)
        k->cmd[2 + i] = single_port(mask) ? C.port[mask - 1].rect[i] : 0;
    return ctr_reply(k, single_port(mask) ? CTR_OK : CAM_INVALID_ENUM, 5);
}

static int set_context_format(ctr_call *k)
{
    bool set_size = k->r.id == 0x001F;
    if (k->cmd[0] != ctr_ipc_header(k->r.id, 3, 0) || !C.initialized)
        return ctr_unsupported(k, "expected an initialized camera context setter");
    uint32_t cameras = k->cmd[1], value = k->cmd[2], contexts = k->cmd[3];
    if ((cameras | contexts) > UINT8_MAX)
        return ctr_unsupported(k, "unsupported upper bits in camera context selection");
    if (cameras > 7 || contexts > 3)
        return ctr_reply(k, CAM_INVALID_ENUM, 1);
    if (!cameras || !contexts || value > (set_size ? 7u : 1u))
        return ctr_unsupported(k, "unsupported camera context selection or value");
    for (unsigned i = 0; i < 3; i++)
        for (unsigned j = 0; j < 2; j++)
            if ((cameras & (1u << i)) && (contexts & (1u << j))) {
                cam_context *config = &C.context[i][j];
                if (set_size)
                    config->size = (uint8_t)value;
                else
                    config->format = (uint8_t)value;
            }
    return ctr_reply(k, CTR_OK, 1);
}

/// coverage: 3ds/ipc cam:u:0x0019 cam:u:0x001A cam:u:0x001B cam:u:0x001C
static int auto_control(ctr_call *k)
{
    bool set = (k->r.id & 1u) != 0;
    if (k->cmd[0] != ctr_ipc_header(k->r.id, set ? 2 : 1, 0) || !C.initialized)
        return ctr_unsupported(k, "expected initialized camera auto-control IPC");
    uint32_t camera = k->cmd[1];
    if (camera != 1 && camera != 2 && camera != 4)
        return ctr_unsupported(k, "expected one camera selection bit");
    cam_auto_control *state = &C.automatic[camera == 1 ? 0 : camera == 2 ? 1 : 2];
    uint8_t bit = k->r.id <= 0x001A ? 1u : 2u;
    if (set) {
        if (k->cmd[2] > 1u)
            return ctr_unsupported(k, "undocumented camera auto-control encoding");
        state->written |= bit;
        if (k->cmd[2])
            state->enabled |= bit;
        else
            state->enabled &= (uint8_t)~bit;
        return ctr_reply(k, CTR_OK, 1);
    }
    if (!(state->written & bit))
        return ctr_unsupported(k, "default camera auto-control value");
    k->cmd[2] = (state->enabled & bit) != 0;
    return ctr_reply(k, CTR_OK, 2);
}

static int get_max_bytes(ctr_call *k)
{
    uint32_t width = k->cmd[1], height = k->cmd[2];
    if (k->cmd[0] != 0x000D0080u || !C.initialized || !width || width >= 640 || !height || height >= 480)
        return ctr_unsupported(k, "expected initialized camera and supported positive dimensions below 640 by 480");
    uint32_t frame_bytes = 2u * width * height;
    if (frame_bytes % 256u != 0)
        return ctr_unsupported(k, "camera frame size is not a multiple of 256 bytes");
    uint32_t limit = 2560u;
    while (frame_bytes % limit != 0)
        limit -= 256u;
    k->cmd[2] = limit;
    return ctr_reply(k, CTR_OK, 2);
}

/// coverage: 3ds/ipc cam:u:* cam:u:0x001F cam:u:0x0025 cam:u:0x000D cam:u:0x000E cam:u:0x000F cam:u:0x0010 cam:u:0x0011 cam:u:0x0012 cam:u:0x0039 cam:u:0x003A
/// coverage: 3ds/ipc cam:u:0x0016 cam:u:0x0020 cam:u:0x0021 cam:u:0x0023 cam:u:0x0024 cam:u:0x0028
static int set_camera_scalar(ctr_call *k)
{
    static const struct { uint16_t id; cam_setting setting; uint8_t max; } specs[] = {
        { 0x0016, CAM_WHITE_BALANCE, 5 },
        { 0x0020, CAM_FRAME_RATE, 12 },
        { 0x0021, CAM_PHOTO_MODE, 4 },
        { 0x0023, CAM_CONTRAST, 10 },
        { 0x0024, CAM_LENS_CORRECTION, 2 },
        { 0x0028, CAM_NOISE_FILTER, 1 },
    };
    if (k->cmd[0] != ctr_ipc_header(k->r.id, 2, 0) || !C.initialized)
        return ctr_unsupported(k, "expected initialized camera scalar setup IPC");
    uint32_t mask = k->cmd[1], value = k->cmd[2];
    if (mask != 1 && mask != 2 && mask != 4)
        return ctr_unsupported(k, "expected one camera selection bit");
    for (unsigned i = 0; i < sizeof specs / sizeof specs[0]; i++) {
        if (specs[i].id != k->r.id)
            continue;
        if (value > specs[i].max)
            return ctr_unsupported(k, "undocumented camera scalar value");
        C.settings[mask == 1 ? 0 : mask == 2 ? 1 : 2][specs[i].setting] = (uint8_t)value;
        return ctr_reply(k, CTR_OK, 1);
    }
    return ctr_unsupported(k, "unknown camera scalar selector");
}

static const ctr_cmd cam_cmds[] = {
    { 0x0001, "StartCapture", NULL },
    { 0x0002, "StopCapture", NULL },
    { 0x0003, "IsBusy", is_busy },
    { 0x0004, "ClearBuffer", NULL },
    { 0x0005, "GetVsyncInterruptEvent", NULL },
    { 0x0006, "GetBufferErrorInterruptEvent", NULL },
    { 0x0007, "SetReceiving", NULL },
    { 0x0008, "IsFinishedReceiving", NULL },
    { 0x000D, "GetMaxBytes", get_max_bytes },
    { 0x000E, "SetTrimming", set_trimming },
    { 0x000F, "IsTrimming", get_trimming },
    { 0x0010, "SetTrimmingParams", set_rectangle },
    { 0x0011, "GetTrimmingParams", get_rectangle },
    { 0x0012, "SetTrimmingParamsCenter", set_rectangle },
    { 0x0016, "SetWhiteBalance", set_camera_scalar },
    { 0x0019, "SetAutoExposure", auto_control },
    { 0x001A, "IsAutoExposure", auto_control },
    { 0x001B, "SetAutoWhiteBalance", auto_control },
    { 0x001C, "IsAutoWhiteBalance", auto_control },
    { 0x001F, "SetSize", set_context_format },
    { 0x0020, "SetFrameRate", set_camera_scalar },
    { 0x0021, "SetPhotoMode", set_camera_scalar },
    { 0x0023, "SetContrast", set_camera_scalar },
    { 0x0024, "SetLensCorrection", set_camera_scalar },
    { 0x0025, "SetOutputFormat", set_context_format },
    { 0x0028, "SetNoiseFilter", set_camera_scalar },
    { 0x0039, "DriverInitialize", driver_lifecycle },
    { 0x003A, "DriverFinalize", driver_lifecycle },
};

static int cam_handle(rl_ctx *c, ctr_session *s, uint32_t *cmd)
{
    if (C.boot != ctr_p.boot_ns) {
        memset(&C, 0, sizeof C);
        C.boot = ctr_p.boot_ns;
    }
    return ctr_dispatch(c, s, cmd, cam_cmds, sizeof cam_cmds / sizeof cam_cmds[0]);
}

static const char *cam_name(uint32_t id)
{
    return ctr_cmd_name(cam_cmds, sizeof cam_cmds / sizeof cam_cmds[0], id);
}

const ctr_service ctr_srv_cam_u = { "cam:u", cam_handle, cam_name };
