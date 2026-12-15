APP_NAME := browser
APP_PXI  := browser.pxi
PXE_RING := 3
SDK_DIR  ?= ../../sdk

# The v3 browser is C++20 with LLVM libc++; build it with Clang/LLD even when
# the surrounding kernel uses other defaults. Command-line/root overrides win.
# Use makefile defaults rather than `?=` so a stray environment CC/LD cannot
# silently compile the C++/libc++ engine with the host compiler or link with
# GNU ld (which lacks --icf).  Explicit make command-line overrides still win.
CC  := clang
CXX := clang++
LD  := ld.lld
AR  := ar

MBEDTLS_DIR := third_party/mbedtls
MINIZ_DIR   := third_party/miniz
BROTLI_DIR  := third_party/brotli

# Mbed TLS 3.6.8 (Apache-2.0) client stack for compat/browser_mbedtls_config.h.
# Only library sources for the enabled modules are compiled. Entropy and
# CTR_DRBG were added for libcurl's Mbed TLS backend; file/socket layers remain
# supplied by the PXE POSIX runtime and browser_net.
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

RENDERER_C := renderer/tab_thread.c renderer/doc.c renderer/display_list.c renderer/font_service.c renderer/image_cache.c renderer/scroll.c renderer/svg.c
RENDERER_CPP := renderer/renderer.cpp renderer/lh_builder.cpp renderer/neko_container.cpp renderer/forms.cpp renderer/hit_test.cpp renderer/url_util.cpp renderer/woff2_bridge.cpp
LITEHTML_CPP := $(wildcard third_party/litehtml/src/*.cpp)
PLUTOVG_C := $(wildcard third_party/plutovg/source/*.c)
PLUTOSVG_C := third_party/plutosvg/source/plutosvg.c
WEBP_C := $(filter-out $(wildcard third_party/libwebp/src/dsp/cost*.c third_party/libwebp/src/dsp/enc*.c third_party/libwebp/src/dsp/lossless_enc*.c),$(wildcard third_party/libwebp/src/dec/*.c third_party/libwebp/src/dsp/*.c third_party/libwebp/src/utils/*.c))
UNIBREAK_C := $(filter-out %/tests.c,$(wildcard third_party/libunibreak/src/*.c))
WOFF2_CPP := third_party/woff2/src/woff2_dec.cc third_party/woff2/src/woff2_common.cc third_party/woff2/src/table_tags.cc third_party/woff2/src/variable_length.cc third_party/woff2/src/transform.cc third_party/woff2/src/woff2_out.cc third_party/woff2/src/font.cc third_party/woff2/src/glyph.cc third_party/woff2/src/normalize.cc
LEXBOR_C := $(shell find third_party/lexbor/source/lexbor -name "*.c" ! -path "*/ports/*") third_party/lexbor/source/lexbor/ports/posix/lexbor/core/memory.c

JS_C := js/qjs_host.c js/event_loop.c js/module_loader.c js/bytecode_cache.c js/events.c \
        js/dom_core.c js/dom_bindings.c js/html_bindings.c js/document_bindings.c \
        js/url_encoding.c js/web_apis.c js/fetch_xhr.c js/observers.c js/script_loader.c \
        js/bindings_core.c js/bindings/neko_bindings_generated.c js/runtime/neko_runtime_source.c
QUICKJS_C := third_party/quickjs/quickjs.c third_party/quickjs/libregexp.c third_party/quickjs/libunicode.c third_party/quickjs/dtoa.c
QUICKJS_EXTRA_SRCS := $(JS_C) $(QUICKJS_C)
CURL_C := $(wildcard third_party/curl/lib/*.c third_party/curl/lib/curlx/*.c third_party/curl/lib/vauth/*.c third_party/curl/lib/vdns/*.c third_party/curl/lib/vtls/*.c third_party/curl/lib/vquic/*.c third_party/curl/lib/vssh/*.c)
NGHTTP2_C := $(wildcard third_party/nghttp2/lib/*.c)
CURL_EXTRA_SRCS := $(CURL_C) $(NGHTTP2_C) third_party/curl/curl_zlib_miniz.c net/transport_curl.c
MBEDTLS_SRCS += third_party/mbedtls/library/entropy.c third_party/mbedtls/library/ctr_drbg.c

MINIZ_SRCS  := $(MINIZ_DIR)/miniz.c
BROTLI_SRCS := $(wildcard $(BROTLI_DIR)/c/common/*.c) $(wildcard $(BROTLI_DIR)/c/dec/*.c)

APP_SRCS := shell/browser_v3.c shell/renderer_platform.c \
            ui/browser_shell.c ui/shell_input.c ui/shell_render.c ui/shell_queue.c \
            ui/bsettings.c ui/urlbar.c ui/shell_store.c \
            net/platform.c net/url.c net/netutil.c net/proxy.c net/tls.c net/psl_min.c \
            net/http_date.c net/policy.c net/cors.c net/hsts.c net/cookie.c net/cache.c \
            net/storage.c net/transport.c net/http.c net/download.c \
            compat/alloc.c compat/sysutil.c \
            $(RENDERER_C) $(LEXBOR_C) $(PLUTOVG_C) $(PLUTOSVG_C) $(WEBP_C) $(UNIBREAK_C) $(QUICKJS_EXTRA_SRCS) $(CURL_EXTRA_SRCS) $(MBEDTLS_SRCS) $(MINIZ_SRCS) $(BROTLI_SRCS)

EXTRA_CFLAGS := -idirafter compat -I. \
                -I$(MBEDTLS_DIR)/include \
                -I$(MINIZ_DIR) \
                -I$(BROTLI_DIR)/c/include \
                -Ithird_party/stb \
                -Ithird_party/lexbor/source \
                -Ithird_party/plutovg/include -Ithird_party/plutosvg/source \
                -Ithird_party/libwebp -Ithird_party/libwebp/src \
                -Ithird_party/woff2/include -Ithird_party/woff2/src \
                -Ithird_party/libunibreak/include -Ithird_party/libunibreak/src \
                -DPLUTOVG_BUILD_STATIC -DPLUTOSVG_BUILD_STATIC -DPLUTOVG_DISABLE_FONT_FACE_CACHE_LOAD -DLITEHTML_NO_THREADS \
                -DSTBI_NO_THREAD_LOCALS -DLXB_STATIC -DNEKO_TARGET_PXE -DCLOCK_MONOTONIC=4 -Os -ffunction-sections -fdata-sections \
                -DMBEDTLS_CONFIG_FILE='"browser_mbedtls_config.h"'
$(OBJ_DIR)/third_party/%.o: EXTRA_CFLAGS += -w
$(OBJ_DIR)/third_party/quickjs/%.o: EXTRA_CFLAGS += -Ijs -Ithird_party/quickjs -Ithird_party/lexbor/source -Oz
$(OBJ_DIR)/third_party/litehtml/%.o: EXTRA_CXXFLAGS += -Ithird_party/litehtml/include -Ithird_party/litehtml/include/litehtml
$(OBJ_DIR)/renderer/%.o: EXTRA_CXXFLAGS += -Ithird_party/litehtml/include -Ithird_party/litehtml/include/litehtml
$(OBJ_DIR)/js/%.o: EXTRA_CFLAGS += -Ijs -Ijs/bindings -Ithird_party/quickjs -Ithird_party/lexbor/source
$(OBJ_DIR)/third_party/curl/%.o: EXTRA_CFLAGS += -DHAVE_CONFIG_H -DBUILDING_LIBCURL -DCURL_STATICLIB -DZLIB_CONST -I. -Inet -Ithird_party/curl/include -Ithird_party/curl/lib -Ithird_party/curl/pxe_include -Ithird_party/nghttp2/lib/includes -Ithird_party/nghttp2/lib -Ithird_party/brotli/c/include -Ithird_party/mbedtls/include -Ithird_party/miniz
$(OBJ_DIR)/third_party/nghttp2/%.o: EXTRA_CFLAGS += -DNGHTTP2_STATICLIB -DHAVE_ARPA_INET_H=1 -DHAVE_NETINET_IN_H=1 -Ithird_party/curl/include -Ithird_party/nghttp2/lib/includes -Ithird_party/nghttp2/lib -Ithird_party/mbedtls/include
$(OBJ_DIR)/third_party/miniz/%.o: EXTRA_CFLAGS += -w -DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DMINIZ_NO_ARCHIVE_APIS

EXTRA_CXXFLAGS := $(EXTRA_CFLAGS)
$(OBJ_DIR)/net/transport_curl.o: EXTRA_CFLAGS += -DCURL_STATICLIB -Ithird_party/curl/include -Ithird_party/nghttp2/lib/includes
PXE_RUNTIME := posix
PXE_RTTI := 0
PXE_ALLOC := mimalloc
APP_CXX_SRCS := $(RENDERER_CPP) $(LITEHTML_CPP) $(WOFF2_CPP)
include $(SDK_DIR)/pxe_app.mk
PXE_LDFLAGS += --gc-sections --icf=safe
