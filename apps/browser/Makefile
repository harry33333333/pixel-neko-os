APP_NAME := browser
APP_PXI  := browser.pxi
PXE_RING := 3
SDK_DIR  ?= ../../sdk

MBEDTLS_DIR := third_party/mbedtls
MINIZ_DIR   := third_party/miniz
BROTLI_DIR  := third_party/brotli

COMPAT_SRCS := compat/libc_shim.c \
               compat/alloc.c \
               compat/math.c \
               compat/time.c \
               compat/sysutil.c \
               compat/compiler_rt.c

NET_SRCS := net/netutil.c \
            net/proxy.c \
            net/tls.c \
            net/cookie.c \
            net/http.c \
            net/download.c

ENGINE_SRCS := engine/dom.c \
               engine/style.c \
               engine/font.c \
               engine/img.c \
               engine/forms.c \
               engine/layout.c \
               engine/paint.c \
               engine/engine.c

JS_SRCS := js/js_runtime.c \
           js/js_dom.c

# Mbed TLS 3.6.8 (Apache-2.0) client stack for compat/browser_mbedtls_config.h.
# Only library sources for the enabled modules are compiled; tests, programs,
# server/TLS1.2-server code and net_sockets/entropy/DRBG/file-I/O modules are
# intentionally omitted.
MBEDTLS_SRCS := \
            $(MBEDTLS_DIR)/library/platform.c \
            $(MBEDTLS_DIR)/library/platform_util.c \
            $(MBEDTLS_DIR)/library/error.c \
            $(MBEDTLS_DIR)/library/threading.c \
            $(MBEDTLS_DIR)/library/constant_time.c \
            $(MBEDTLS_DIR)/library/bignum.c \
            $(MBEDTLS_DIR)/library/bignum_core.c \
            $(MBEDTLS_DIR)/library/bignum_mod.c \
            $(MBEDTLS_DIR)/library/bignum_mod_raw.c \
            $(MBEDTLS_DIR)/library/aes.c \
            $(MBEDTLS_DIR)/library/gcm.c \
            $(MBEDTLS_DIR)/library/ccm.c \
            $(MBEDTLS_DIR)/library/chacha20.c \
            $(MBEDTLS_DIR)/library/chachapoly.c \
            $(MBEDTLS_DIR)/library/poly1305.c \
            $(MBEDTLS_DIR)/library/cipher.c \
            $(MBEDTLS_DIR)/library/cipher_wrap.c \
            $(MBEDTLS_DIR)/library/md.c \
            $(MBEDTLS_DIR)/library/sha1.c \
            $(MBEDTLS_DIR)/library/sha256.c \
            $(MBEDTLS_DIR)/library/sha512.c \
            $(MBEDTLS_DIR)/library/hkdf.c \
            $(MBEDTLS_DIR)/library/pk.c \
            $(MBEDTLS_DIR)/library/pk_wrap.c \
            $(MBEDTLS_DIR)/library/pkparse.c \
            $(MBEDTLS_DIR)/library/pk_ecc.c \
            $(MBEDTLS_DIR)/library/rsa.c \
            $(MBEDTLS_DIR)/library/rsa_alt_helpers.c \
            $(MBEDTLS_DIR)/library/ecdsa.c \
            $(MBEDTLS_DIR)/library/ecdh.c \
            $(MBEDTLS_DIR)/library/ecp.c \
            $(MBEDTLS_DIR)/library/ecp_curves.c \
            $(MBEDTLS_DIR)/library/asn1parse.c \
            $(MBEDTLS_DIR)/library/asn1write.c \
            $(MBEDTLS_DIR)/library/oid.c \
            $(MBEDTLS_DIR)/library/base64.c \
            $(MBEDTLS_DIR)/library/pem.c \
            $(MBEDTLS_DIR)/library/x509.c \
            $(MBEDTLS_DIR)/library/x509_crt.c \
            $(MBEDTLS_DIR)/library/ssl_tls.c \
            $(MBEDTLS_DIR)/library/ssl_msg.c \
            $(MBEDTLS_DIR)/library/ssl_client.c \
            $(MBEDTLS_DIR)/library/ssl_tls12_client.c \
            $(MBEDTLS_DIR)/library/ssl_tls13_client.c \
            $(MBEDTLS_DIR)/library/ssl_tls13_generic.c \
            $(MBEDTLS_DIR)/library/ssl_tls13_keys.c \
            $(MBEDTLS_DIR)/library/ssl_ciphersuites.c \
            $(MBEDTLS_DIR)/library/psa_crypto.c \
            $(MBEDTLS_DIR)/library/psa_crypto_client.c \
            $(MBEDTLS_DIR)/library/psa_crypto_aead.c \
            $(MBEDTLS_DIR)/library/psa_crypto_cipher.c \
            $(MBEDTLS_DIR)/library/psa_crypto_ecp.c \
            $(MBEDTLS_DIR)/library/psa_crypto_ffdh.c \
            $(MBEDTLS_DIR)/library/psa_crypto_hash.c \
            $(MBEDTLS_DIR)/library/psa_crypto_mac.c \
            $(MBEDTLS_DIR)/library/psa_crypto_rsa.c \
            $(MBEDTLS_DIR)/library/psa_crypto_slot_management.c \
            $(MBEDTLS_DIR)/library/psa_crypto_random.c \
            $(MBEDTLS_DIR)/library/psa_crypto_driver_wrappers_no_static.c \
            $(MBEDTLS_DIR)/library/psa_util.c

MINIZ_SRCS  := $(MINIZ_DIR)/miniz.c
BROTLI_SRCS := $(wildcard $(BROTLI_DIR)/c/common/*.c) $(wildcard $(BROTLI_DIR)/c/dec/*.c)

APP_SRCS := browser.c \
            $(COMPAT_SRCS) \
            $(NET_SRCS) \
            $(ENGINE_SRCS) \
            $(JS_SRCS) \
            $(MBEDTLS_SRCS) \
            $(MINIZ_SRCS) \
            $(BROTLI_SRCS)

EXTRA_CFLAGS := -isystem compat -I. \
                -I$(MBEDTLS_DIR)/include \
                -I$(MINIZ_DIR) \
                -I$(BROTLI_DIR)/c/include \
                -Ithird_party/stb \
                -DSTBI_NO_THREAD_LOCALS \
                -DBENGINE_USE_STBTRUETYPE \
                -DMBEDTLS_CONFIG_FILE='"browser_mbedtls_config.h"'

# Vendored third-party code is compiled as-is; keep its warnings out of the
# build log (our own compat/net code and the old browser.c stay at -Wall -Wextra).
$(OBJ_DIR)/third_party/%.o: EXTRA_CFLAGS += -w
# Only miniz's tinfl inflate API is used (HTTP content decoding); disable its
# stdio/archive/crc writer features so no platform file/time APIs are pulled in.
$(OBJ_DIR)/third_party/miniz/%.o: EXTRA_CFLAGS += -w -DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DMINIZ_NO_ARCHIVE_APIS

include $(SDK_DIR)/pxe_app.mk

$(APP_OBJS): browser_net.h browser_engine.h
