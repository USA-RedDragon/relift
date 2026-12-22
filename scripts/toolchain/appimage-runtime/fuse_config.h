/* Linux musl (x86_64 and aarch64), static libfuse 3.15.0.
 * Equivalent to the relevant upstream Meson feature checks for these targets.
 */
#define PACKAGE_VERSION "3.15.0"
#define HAVE_FORK 1
#define HAVE_FSTATAT 1
#define HAVE_OPENAT 1
#define HAVE_READLINKAT 1
#define HAVE_PIPE2 1
#define HAVE_SPLICE 1
#define HAVE_VMSPLICE 1
#define HAVE_POSIX_FALLOCATE 1
#define HAVE_FDATASYNC 1
#define HAVE_UTIMENSAT 1
#define HAVE_COPY_FILE_RANGE 1
#define HAVE_FALLOCATE 1
#define HAVE_SETXATTR 1
#define HAVE_ICONV 1
#define HAVE_STRUCT_STAT_ST_ATIM 1
