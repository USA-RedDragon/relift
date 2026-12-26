/**
 * @file sys_a_cred.c
 * @brief The credential calls as xnu's kern_prot.c answers them, the permission rule computed here from the process's
 * real, effective and saved ids and the change applied to the host process: setuid, seteuid, setgid, setegid,
 * setreuid, setregid (-1 keeps an id; the saved id follows xnu's rule), setgroups and initgroups (more than NGROUPS 16
 * is EINVAL before anything is read; root only), setlogin (root only; the session's login name getlogin answers),
 * chroot (root only), setprivexec (the old flag back) and gethostuuid (the host's platform UUID; a missing timeout
 * is EFAULT). A host that has no Unix credentials (Windows) keeps them for the process, starting as the Mac's first
 * user (uid 501, gid 20).
 */
#include "mhost.h"
#include "mhost_a.h"
#include "sys_a.h"

#include <string.h>

enum {
    E_PERM = 1,
    E_FAULT = 14,
    E_INVAL = 22,
    NGROUPS = 16,
    MAXLOGNAME = 255,
    NONE = -1,
};

static struct {
    bool login_set;
    char login[MAXLOGNAME + 1];
    bool privexec;
} C;

static int ids(mh_identity *id)
{
    int64_t rc = mh_ids(id);
    if (rc == 0)
        return 0;
    return mh_cred_get(id) == 0 ? 0 : (int)-rc;
}

bool mac_login_name(char *buf, size_t n)
{
    if (!C.login_set || strlen(C.login) >= n)
        return false;
    memcpy(buf, C.login, strlen(C.login) + 1);
    return true;
}

static int apply(bool gid, int64_t r, int64_t e, int64_t s)
{
    int64_t rc = mh_setres(gid, r, e, s);
    return rc < 0 ? (int)-rc : 0;
}

static int do_setuid(uint32_t nr, uint32_t want)
{
    mh_identity id;
    int err = ids(&id);
    if (err)
        return err;
    bool root = id.euid == 0;
    bool gid = nr == 181 || nr == 182;
    uint32_t real = gid ? id.rgid : id.ruid, saved = gid ? id.sgid : id.suid;
    if (want != real && want != saved && !root)
        return E_PERM;
    if (nr == 183 || nr == 182)
        return apply(gid, NONE, want, NONE);
    return root ? apply(gid, want, want, want) : apply(gid, NONE, want, NONE);
}

static int do_setre(uint32_t nr, uint32_t r, uint32_t e)
{
    mh_identity id;
    int err = ids(&id);
    if (err)
        return err;
    bool gid = nr == 127;
    int64_t wr = r == 0xffffffffu ? (int64_t)NONE : (int64_t)r, we = e == 0xffffffffu ? (int64_t)NONE : (int64_t)e;
    uint32_t cr = gid ? id.rgid : id.ruid, ce = gid ? id.egid : id.euid, cs = gid ? id.sgid : id.suid;
    bool ok = (wr == NONE || wr == cr || wr == ce || wr == cs) && (we == NONE || we == ce || we == cr || we == cs);
    if (!ok && id.euid != 0)
        return E_PERM;
    int64_t ne = we != NONE ? we : ce;
    int64_t ns = NONE;
    if ((int64_t)cs != wr && (int64_t)cs != we)
        ns = ne;
    return apply(gid, wr, we, ns);
}

static int do_setgroups(uint32_t n, uint64_t at)
{
    uint32_t g[NGROUPS];
    if (n > NGROUPS)
        return E_INVAL;
    if (n && !mac_copyin(g, at, 4ull * n))
        return E_FAULT;
    mh_identity id;
    int err = ids(&id);
    if (err)
        return err;
    if (id.euid != 0)
        return E_PERM;
    int64_t rc = mh_setgroups(g, n);
    return rc < 0 ? (int)-rc : 0;
}

static int do_setlogin(uint64_t at)
{
    mh_identity id;
    int err = ids(&id);
    if (err)
        return err;
    if (id.euid != 0)
        return E_PERM;
    char name[MAXLOGNAME + 1];
    memset(name, 0, sizeof name);
    size_t k = 0;
    while (k < MAXLOGNAME - 1) {
        if (!mac_copyin(&name[k], at + k, 1))
            return E_FAULT;
        if (!name[k++])
            break;
    }
    memcpy(C.login, name, sizeof C.login);
    C.login_set = true;
    return name[k - 1] ? E_INVAL : 0;
}

static int do_chroot(uint64_t at)
{
    mh_identity id;
    int err = ids(&id);
    if (err)
        return err;
    if (id.euid != 0)
        return E_PERM;
    char path[1024], hp[1024];
    if (!mac_get_str(path, at, sizeof path))
        return E_FAULT;
    int64_t rc = mh_chroot(mac_host_path(path, hp, sizeof hp));
    return rc < 0 ? (int)-rc : 0;
}

static int do_hostuuid(uint64_t buf, uint64_t timeout)
{
    int64_t ts[2];
    if (!mac_copyin(ts, timeout, sizeof ts))
        return E_FAULT;
    uint8_t u[16];
    int64_t rc = mh_host_uuid(u);
    if (rc < 0)
        return 35;
    return mac_copyout(buf, u, sizeof u) ? 0 : E_FAULT;
}

int mac_sys_a_cred(uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    r[0] = 0;
    switch (nr) {
    case 23:
    case 181:
    case 182:
    case 183:
        return do_setuid(nr, (uint32_t)a[0]);
    case 126:
    case 127:
        return do_setre(nr, (uint32_t)a[0], (uint32_t)a[1]);
    case 80:
    case 243:
        return do_setgroups((uint32_t)a[0], a[1]);
    case 50:
        return do_setlogin(a[0]);
    case 61:
        return do_chroot(a[0]);
    case 152:
        r[0] = C.privexec;
        C.privexec = (uint32_t)a[0] != 0;
        return 0;
    case 142:
        return do_hostuuid(a[0], a[1]);
    default:
        return E_INVAL;
    }
}
