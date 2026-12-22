#ifndef RL_TEST_GL_FLUSH_H
#define RL_TEST_GL_FLUSH_H

static int invalid_map_flush(void)
{
    enum { array = 0x8892, static_draw = 0x88e4, map_read = 1,
           buffer_map_pointer = 0x88bd, invalid_operation = 0x0502 };
    const unsigned char initial = 0x53;
    gaddr name = galloc(4), bytes = galloc(1);
    memcpy(gp(bytes), &initial, 1);
    GLC("glGenBuffers", FLUSH_ARG(1), FLUSH_ARG(name));
    uint32_t buffer;
    memcpy(&buffer, gp(name), sizeof buffer);
    GLC("glBindBuffer", FLUSH_ARG(array), FLUSH_ARG(buffer));
    GLC("glBufferData", FLUSH_ARG(array), FLUSH_ARG(1), FLUSH_ARG(bytes), FLUSH_ARG(static_draw));
    gaddr shadow = GLC("glMapBufferRange", FLUSH_ARG(array), FLUSH_ARG(0), FLUSH_ARG(1), FLUSH_ARG(map_read));
    void *host = NULL;
    void (*get_pointer)(unsigned, unsigned, void **) = FLUSH_HOST_GET;
    get_pointer(array, buffer_map_pointer, &host);
    if (!shadow || !host || GL0("glGetError")) {
        fprintf(stderr, "could not set up read-only buffer map\n");
        return 1;
    }
    memcpy(gp(shadow), &(const unsigned char){0xa4}, 1);
    GLC("glFlushMappedBufferRange", FLUSH_ARG(array), FLUSH_ARG(0), FLUSH_ARG(1));
    unsigned error = GL0("glGetError");
    unsigned byte = *(const unsigned char *)host;
    GLC("glUnmapBuffer", FLUSH_ARG(array));
    printf("invalid flush: GL error %#x, original host byte %#x\n", error, byte);
    return error != invalid_operation || byte != initial;
}

#endif