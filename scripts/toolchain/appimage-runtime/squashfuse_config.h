/* Fixed squashfuse 0.5.2 configure results for both Linux musl targets.
 * Relift's AppImages only use gzip or zstd; libfuse API 3.2 is upstream's choice.
 */
#ifndef SQFS_CONFIG_H
#define SQFS_CONFIG_H
#define FUSE_USE_VERSION 32
#define HAVE_ASM_BYTEORDER_H 1
#define HAVE_DECL_FUSE_ADD_DIRENTRY 1
#define HAVE_DECL_FUSE_CMDLINE_HELP 1
#define HAVE_DECL_FUSE_DAEMONIZE 1
#define HAVE_DECL_FUSE_SESSION_REMOVE_CHAN 0
#define HAVE_ENDIAN_H 1
#define HAVE_FUSE_LL_FORGET_OP_64T 1
#define HAVE_LINUX_TYPES_LE16 1
#define HAVE_NEW_FUSE_UNMOUNT 1
#define HAVE_SYS_SYSMACROS_H 1
#define HAVE_ZLIB_H 1
#define HAVE_ZSTD_H 1
#define PACKAGE_NAME "squashfuse"
#define PACKAGE_STRING "squashfuse 0.5.2"
#define PACKAGE_VERSION "0.5.2"
#define SQFS_MULTITHREADED 1
#endif
