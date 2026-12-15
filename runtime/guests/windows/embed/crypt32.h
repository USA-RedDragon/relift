/* Store and message handles are per-instance. The pointed-to certificate and
 * CMSG_SIGNER_INFO records are guest copies, never native pointers. */
enum { WIN_STORE = 1, WIN_MESSAGE, WIN_CONTEXT, WIN_CRYPTO_BASE = 0x7ff70000 };
static struct win_crypto_slot *crypto_lookup(rl_ctx *c, uint64_t handle, unsigned kind)
{
    embed_image *im = c->thread->image;
    for (unsigned i = 0; i < COUNT(im->crypto); ++i) {
        struct win_crypto_slot *s = &im->crypto[i];
        if (s->kind == kind && s->context == handle)
            return s;
    }
    return NULL;
}
static uint64_t crypto_handle(rl_ctx *c, const struct win_record *r, unsigned kind, uint64_t context,
                              uint64_t store, unsigned cert)
{
    embed_image *im = c->thread->image;
    for (unsigned i = 0; i < COUNT(im->crypto); ++i) {
        if (im->crypto[i].kind)
            continue;
        if (!context)
            context = WIN_CRYPTO_BASE + i;
        im->crypto[i] = (struct win_crypto_slot){r, context, store, kind, cert};
        return context;
    }
    return 0;
}
static void crypto_copy(uint8_t *mem, uint64_t dst, const struct win_buffer *b)
{
    memcpy(mem + dst, b->data, b->size);
    for (const unsigned *p = b->fixups; *p != UINT32_MAX; ++p)
        rl_st64(mem, dst + *p, dst + rl_ld32(mem, dst + *p));
}
static void crypto_close(rl_ctx *c, uint8_t *mem, unsigned kind)
{
    struct win_crypto_slot *s = crypto_lookup(c, A(0), kind);
    RET(0);
    if (!s || (kind == WIN_STORE && A(1))) {
        set_error(c, mem, 87);
        return;
    }
    if (kind == WIN_CONTEXT)
        heap_free(c, s->context);
    memset(s, 0, sizeof *s);
    RET(1);
}
SVC(svc_crypt32_CryptMsgClose) { crypto_close(c, mem, WIN_MESSAGE); }
SVC(svc_crypt32_CertCloseStore) { crypto_close(c, mem, WIN_STORE); }
SVC(svc_crypt32_CertFreeCertificateContext) { crypto_close(c, mem, WIN_CONTEXT); }
SVC(svc_crypt32_CryptQueryObject)
{
    RET(0);
    set_error(c, mem, 0x80092009u);
#ifdef EMBED_TRUSTED_IMAGES
    if ((uint32_t)A(0) != 1 || !(A(2) & 1024) || !(A(3) & 2) || (uint32_t)A(4) || A(10))
        return;
    uint64_t out[5] = {A(5), A(6), A(7), A(8), A(9)};
    if (c->pend.kind != RL_PEND_NONE)
        return;
    for (unsigned i = 0; i < 5; ++i)
        if (out[i]) {
            size_t width = i < 3 ? 4 : 8;
            CHECK(out[i], width, 1);
        }
    int fd = win_path(c, mem, A(1), NULL);
    if (fd < 0)
        return;
    const struct win_record *r = NULL;
    uint32_t status = win_verified_file(fd, &r);
    close(fd);
    if (status) {
        set_error(c, mem, status);
        return;
    }
    uint64_t store = out[3] ? crypto_handle(c, r, WIN_STORE, 0, 0, 0) : 0;
    if (out[3] && !store)
        return;
    uint64_t msg = out[4] ? crypto_handle(c, r, WIN_MESSAGE, 0, store, 0) : 0;
    if (out[4] && !msg) {
        if (store)
            crypto_lookup(c, store, WIN_STORE)->kind = 0;
        return;
    }
    if (out[0]) rl_st32(mem, out[0], 0x10001);
    if (out[1]) rl_st32(mem, out[1], 10);
    if (out[2]) rl_st32(mem, out[2], 1);
    if (out[3]) rl_st64(mem, out[3], store);
    if (out[4]) rl_st64(mem, out[4], msg);
    set_error(c, mem, 0);
    RET(1);
#endif
}
SVC(svc_crypt32_CryptMsgGetParam)
{
    struct win_crypto_slot *s = crypto_lookup(c, A(0), WIN_MESSAGE);
    uint64_t dst = A(3), size = A(4);
    RET(0);
    if (!s || (uint32_t)A(1) != 6 || (uint32_t)A(2) || !size) {
        set_error(c, mem, 87);
        return;
    }
    const struct win_record *r = s->record;
    CHECK(size, 4, 1);
    unsigned cap = rl_ld32(mem, size);
    rl_st32(mem, size, r->signer.size);
    if (dst) {
        if (cap < r->signer.size) {
            set_error(c, mem, 234);
            return;
        }
        CHECK(dst, r->signer.size, 1);
        crypto_copy(mem, dst, &r->signer);
    }
    RET(1);
}
static uint64_t crypto_cert(rl_ctx *c, uint8_t *mem, const struct win_record *r, uint64_t store, unsigned i)
{
    const struct win_buffer *b = &r->certs[i].context;
    uint64_t dst = heap_zeroed(c, b->size);
    if (!dst)
        return 0;
    if (!crypto_handle(c, r, WIN_CONTEXT, dst, store, i)) {
        heap_free(c, dst);
        return 0;
    }
    crypto_copy(mem, dst, b);
    rl_st64(mem, dst + 32, store);
    set_error(c, mem, 0);
    return dst;
}
static int crypto_matches(rl_ctx *c, uint8_t *mem, uint64_t guest, const struct win_buffer *b, size_t at)
{
    unsigned n = rl_ld32(mem, guest);
    uint64_t p = rl_ld64(mem, guest + 8);
    uint32_t len, pos;
    memcpy(&len, b->data + at, 4);
    memcpy(&pos, b->data + at + 8, 4);
    return n == len && n && embed_access(c, p, n, 0, 1) && !memcmp(mem + p, b->data + pos, n);
}
SVC(svc_crypt32_CertFindCertificateInStore)
{
    struct win_crypto_slot *s = crypto_lookup(c, A(0), WIN_STORE);
    uint64_t info = A(4);
    RET(0);
    set_error(c, mem, 0x80092004u);
    if (!s || !(A(1) & 1) || (uint32_t)A(2) || (uint32_t)A(3) != 0xb0000 || !info || A(5))
        return;
    CHECK(info, 64, 0);
    const struct win_record *r = s->record;
    if (crypto_matches(c, mem, info + 8, &r->signer, 24) && crypto_matches(c, mem, info + 48, &r->signer, 8))
        RET(crypto_cert(c, mem, r, s->context, 0));
}
SVC(svc_crypt32_CertGetNameStringA)
{
    struct win_crypto_slot *s = crypto_lookup(c, A(0), WIN_CONTEXT);
    uint64_t dst = A(4);
    unsigned cap = (unsigned)A(5);
    RET(0);
    if (!s || (uint32_t)A(1) != 4 || (uint32_t)A(2) || A(3))
        return;
    const struct win_record *r = s->record;
    const char *name = r->certs[s->cert].name;
    size_t len = strlen(name) + 1;
    if (dst && cap) {
        if (len > cap) len = cap;
        CHECK(dst, len, 1);
        memcpy(mem + dst, name, len - 1);
        mem[dst + len - 1] = 0;
    }
    RET(len);
}
SVC(svc_crypt32_CertGetIssuerCertificateFromStore)
{
    struct win_crypto_slot *s = crypto_lookup(c, A(1), WIN_CONTEXT);
    uint64_t flags = A(3);
    RET(0);
    set_error(c, mem, 0x80092004u);
    if (!s || A(2) || !flags || !crypto_lookup(c, A(0), WIN_STORE) || A(0) != s->store)
        return;
    CHECK(flags, 4, 1);
    const struct win_record *r = s->record;
    if (!rl_ld32(mem, flags) && r->certs[s->cert + 1].name)
        RET(crypto_cert(c, mem, r, s->store, s->cert + 1));
}

static int crypto_der(const uint8_t **p, size_t *size, unsigned tag, const uint8_t **value, size_t *len)
{
    if (*size < 2 || (*p)[0] != tag)
        return 0;
    unsigned n = (*p)[1];
    *p += 2;
    *size -= 2;
    if (n >= 128) {
        unsigned count = n & 127;
        if (!count || count > 4 || count > *size || !**p)
            return 0;
        n = 0;
        *size -= count;
        while (count--) n = n * 256 + *(*p)++;
        if (n < 128) return 0;
    }
    if (n > *size) return 0;
    *value = *p;
    *len = n;
    *size -= n;
    *p += n;
    return 1;
}
static int crypto_time(const uint8_t *src, size_t n, uint64_t *ticks)
{
    const uint8_t *v;
    size_t len;
    if (!n || (*src != 23 && *src != 24)) return 0;
    unsigned tag = *src;
    if (!crypto_der(&src, &n, tag, &v, &len) || n || len != (tag == 23 ? 13 : 15) || v[len-1] != 'Z')
        return 0;
    unsigned a[7] = {0};
    for (unsigned i = tag == 23; i < 7; ++i, v += 2) {
        if (v[0] < '0' || v[0] > '9' || v[1] < '0' || v[1] > '9') return 0;
        a[i] = 10 * (v[0] - '0') + v[1] - '0';
    }
    if (tag == 23) a[0] = a[1] >= 50 ? 19 : 20;
    unsigned year = a[0] * 100 + a[1];
    if (year < 1601 || !a[2] || a[2] > 12 || !a[3] || a[4] > 23 || a[5] > 59 || a[6] > 59) return 0;
    static const unsigned days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    unsigned y = year - 1;
    unsigned leap = !(year % 4) && (year % 100 || !(year % 400));
    if (a[3] > days[a[2]-1] + (a[2] == 2 && leap)) return 0;
    uint64_t d = (year-1601)*365 + y/4-y/100+y/400 - (1600/4-1600/100+1600/400) + a[3]-1;
    for (unsigned i = 1; i < a[2]; ++i) d += days[i-1] + (i == 2 && leap);
    *ticks = (((d*24 + a[4])*60 + a[5])*60 + a[6])*10000000;
    return 1;
}
SVC(svc_crypt32_CryptDecodeObjectEx)
{
    uint64_t type = A(1), src = A(2), dst = A(6), size = A(7);
    size_t n = (unsigned)A(3);
    RET(0);
    set_error(c, mem, 0x8009310bu);
    if (!(A(0) & 0x10001) || !size || !src || !n || n > (1u << 24) || A(5)) return;
    CHECK(size, 4, 1);
    CHECK(src, n, 0);
    if (type >= 65536 && !(unsigned)A(4)) {
        static const char signing[] = "1.2.840.113549.1.9.5";
        CHECK(type, sizeof signing, 0);
        uint64_t ticks;
        if (memcmp(mem + type, signing, sizeof signing) || !crypto_time(mem + src, n, &ticks)) return;
        unsigned cap = rl_ld32(mem, size);
        rl_st32(mem, size, 8);
        if (dst) {
            if (cap < 8) { set_error(c, mem, 234); return; }
            CHECK(dst, 8, 1);
            rl_st64(mem, dst, ticks);
        }
    } else if (type == 33 && (unsigned)A(4) == 0x8000 && dst) {
        static const unsigned char signed_data[] = {42,134,72,134,247,13,1,7,2};
        static const char id[] = "1.2.840.113549.1.7.2";
        const uint8_t *p = mem + src, *seq, *oid, *value;
        size_t len, olen, vlen;
        if (!crypto_der(&p,&n,48,&seq,&len) || n || !crypto_der(&seq,&len,6,&oid,&olen) ||
            olen != sizeof signed_data || memcmp(oid,signed_data,olen) ||
            !crypto_der(&seq,&len,160,&value,&vlen) || len) return;
        CHECK(dst, 8, 1);
        size_t total = 24 + sizeof id + vlen;
        uint64_t out = heap_zeroed(c, total);
        if (!out) return;
        rl_st64(mem, out, out + 24);
        rl_st32(mem, out + 8, vlen);
        rl_st64(mem, out + 16, out + 24 + sizeof id);
        memcpy(mem + out + 24, id, sizeof id);
        memcpy(mem + out + 24 + sizeof id, value, vlen);
        rl_st64(mem, dst, out);
        rl_st32(mem, size, total);
    } else return;
    set_error(c, mem, 0);
    RET(1);
}
