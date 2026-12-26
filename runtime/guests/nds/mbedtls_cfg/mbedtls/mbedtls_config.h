/**
 * @file mbedtls_config.h
 * @brief The Mbed TLS configuration of the DS runtime: the big-number and
 * SHA-1 code (and the platform layer the library requires on Windows) of the DSi BIOS's RSA and SHA-1 calls (bios_dsi.c) and nothing
 * else. It stands in for the library's own mbedtls/mbedtls_config.h through
 * the include order (guests/nds/mbedtls_cfg comes first).
 */
#ifndef RELIFT_NDS_MBEDTLS_CONFIG_H
#define RELIFT_NDS_MBEDTLS_CONFIG_H

#define MBEDTLS_PLATFORM_C
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_SHA1_C

#endif
