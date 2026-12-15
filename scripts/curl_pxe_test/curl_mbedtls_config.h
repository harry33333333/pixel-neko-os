#ifndef NEKO_CURL_HOST_MBEDTLS_CONFIG_H
#define NEKO_CURL_HOST_MBEDTLS_CONFIG_H

/*
 * Host-only Mbed TLS 3.6.8 configuration used by scripts/build_browser_curl_host.sh
 * to verify the vendored libcurl + nghttp2 + Brotli + miniz-zlib integration with
 * curl's Mbed TLS backend on a POSIX host.
 *
 * This mirrors the *target* browser_mbedtls_config.h module set plus the three
 * additions curl's vtls/mbedtls.c requires (see README_curl_build.md):
 *   MBEDTLS_ENTROPY_C, MBEDTLS_CTR_DRBG_C, MBEDTLS_SSL_SESSION_TICKETS
 * and TLS 1.3 PSK key exchange modes for ticket-based resumption.
 * Host-only conveniences: default entropy source (no hardware_poll ALT),
 * no custom allocator/time hooks, no threading layer (single network thread).
 */

#define MBEDTLS_HAVE_ASM
#define MBEDTLS_HAVE_TIME
#define MBEDTLS_HAVE_TIME_DATE
#define MBEDTLS_PLATFORM_C

/* X.509 + parsing */
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_X509_RSASSA_PSS_SUPPORT
#define MBEDTLS_PEM_PARSE_C
#define MBEDTLS_BASE64_C
#define MBEDTLS_OID_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C

/* Public key / signatures */
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_PKCS1_V21
#define MBEDTLS_RSA_C
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECP_C
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_ECP_DP_SECP521R1_ENABLED
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED
#define MBEDTLS_ECP_NIST_OPTIM

/* Symmetric crypto / hashes */
#define MBEDTLS_AES_C
#define MBEDTLS_GCM_C
#define MBEDTLS_CCM_C
#define MBEDTLS_CHACHA20_C
#define MBEDTLS_CHACHAPOLY_C
#define MBEDTLS_POLY1305_C
#define MBEDTLS_CIPHER_C
#define MBEDTLS_MD_C
#define MBEDTLS_SHA1_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA384_C
#define MBEDTLS_SHA512_C
#define MBEDTLS_HKDF_C
#define MBEDTLS_ERROR_C

/* TLS 1.2 + TLS 1.3 client */
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_PROTO_TLS1_3
#define MBEDTLS_SSL_TLS1_3_COMPATIBILITY_MODE
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ENABLED
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL_ENABLED
#define MBEDTLS_SSL_KEEP_PEER_CERTIFICATE
#define MBEDTLS_SSL_ENCRYPT_THEN_MAC
#define MBEDTLS_SSL_EXTENDED_MASTER_SECRET
#define MBEDTLS_SSL_ALPN
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_SESSION_TICKETS
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED

/* curl's vtls/mbedtls.c requires CTR_DRBG_C (and its seed entropy source) for
 * its process-wide RNG in Mbed TLS 3.x. */
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_CTR_DRBG_C

/* PSA crypto required by the TLS 1.3 key schedule. */
#define MBEDTLS_PSA_CRYPTO_C

#endif

/* PXE test config (spike): hardware entropy via pxe_getrandom (mbedtls_hardware_poll in transport_curl.c). */
#define MBEDTLS_ENTROPY_HARDWARE_ALT
#define MBEDTLS_NO_PLATFORM_ENTROPY


/* Spike test: mbedtls_ms_time() is provided by pxe_main.c (the browser
 * compat config uses MBEDTLS_PLATFORM_MS_TIME_ALT + net/tls.c's implementation). */
#define MBEDTLS_PLATFORM_MS_TIME_ALT

