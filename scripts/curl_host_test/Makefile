# Host verification build for the Neko Browse v3 curl transport spike.
#
# Builds the vendored third-party code with the SAME hand-maintained
# curl_config.h used for the PXE target (apps/browser/net/curl_config.h):
# libcurl 8.24.0 (Mbed TLS 3.6.8 backend, nghttp2 1.71.0, Brotli, miniz-zlib
# wrapper) and a host test harness for apps/browser/net/transport_curl.c.
#
# POSIX host only (MSYS2/Linux). Run via scripts/build_browser_curl_host.sh.
#
#   make -C scripts/curl_host_test all        # libs + test binaries
#   make -C scripts/curl_host_test clean

ROOT ?= $(abspath ../..)
CC   ?= gcc
AR   ?= ar
BUILD ?= $(ROOT)/build/curl_host
OBJ   := $(BUILD)/obj

THIRD := $(ROOT)/apps/browser/third_party
CURL_DIR := $(THIRD)/curl
NGH2_DIR := $(THIRD)/nghttp2
MBED_DIR := $(THIRD)/mbedtls
BROTLI_DIR := $(THIRD)/brotli
MINIZ_DIR := $(THIRD)/miniz
NET_DIR := $(ROOT)/apps/browser/net

# ---------------------------------------------------------------------------
# Common flags
# ---------------------------------------------------------------------------
HOST_CFLAGS := -O2 -g -Wall -Wno-unused-parameter -Wno-sign-compare \
               -Wno-missing-field-initializers
INC_CURL := -I$(ROOT)/apps/browser -I$(NET_DIR) -I$(CURL_DIR)/include -I$(CURL_DIR)/lib \
            -I$(CURL_DIR)/pxe_include
INC_NGH2 := -I$(NGH2_DIR)/lib/includes -I$(NGH2_DIR)/lib
INC_MBED := -I$(MBED_DIR)/include -I$(ROOT)/scripts/curl_host_test \
            -DMBEDTLS_CONFIG_FILE='"host_mbedtls_config.h"'
INC_BROTLI := -I$(BROTLI_DIR)/c/include
INC_MINIZ := -I$(MINIZ_DIR)

CURL_CFLAGS := $(HOST_CFLAGS) -DHAVE_CONFIG_H -DBUILDING_LIBCURL \
               -DCURL_STATICLIB $(INC_CURL) $(INC_NGH2) $(INC_MBED) \
               $(INC_BROTLI)
NGH2_CFLAGS := $(HOST_CFLAGS) -DNGHTTP2_STATICLIB $(INC_NGH2) \
               -DHAVE_ARPA_INET_H=1 -DHAVE_NETINET_IN_H=1
MBED_CFLAGS := $(HOST_CFLAGS) -w $(INC_MBED)
BROTLI_CFLAGS := $(HOST_CFLAGS) -w $(INC_BROTLI)
MINIZ_CFLAGS := $(HOST_CFLAGS) -w $(INC_MINIZ) -DMINIZ_NO_STDIO -DMINIZ_NO_TIME \
                -DMINIZ_NO_ARCHIVE_APIS

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------
# All of libcurl's lib/ tree (disabled protocols/TLS backends compile empty).
CURL_SRCS := $(wildcard $(CURL_DIR)/lib/*.c) \
             $(wildcard $(CURL_DIR)/lib/*/*.c)
NGH2_SRCS := $(wildcard $(NGH2_DIR)/lib/*.c)
BROTLI_SRCS := $(wildcard $(BROTLI_DIR)/c/common/*.c) \
               $(wildcard $(BROTLI_DIR)/c/dec/*.c)
MINIZ_SRCS := $(MINIZ_DIR)/miniz.c $(CURL_DIR)/curl_zlib_miniz.c

# Same module selection as apps/browser/Makefile MBEDTLS_SRCS plus the three
# sources curl's vtls/mbedtls.c needs (entropy.c, ctr_drbg.c, entropy_poll.c).
MBED_LIB := $(MBED_DIR)/library
MBED_SRCS := \
    $(MBED_LIB)/platform.c $(MBED_LIB)/platform_util.c $(MBED_LIB)/error.c \
    $(MBED_LIB)/threading.c $(MBED_LIB)/constant_time.c \
    $(MBED_LIB)/bignum.c $(MBED_LIB)/bignum_core.c $(MBED_LIB)/bignum_mod.c \
    $(MBED_LIB)/bignum_mod_raw.c $(MBED_LIB)/aes.c $(MBED_LIB)/gcm.c \
    $(MBED_LIB)/ccm.c $(MBED_LIB)/chacha20.c $(MBED_LIB)/chachapoly.c \
    $(MBED_LIB)/poly1305.c $(MBED_LIB)/cipher.c $(MBED_LIB)/cipher_wrap.c \
    $(MBED_LIB)/md.c $(MBED_LIB)/sha1.c $(MBED_LIB)/sha256.c \
    $(MBED_LIB)/sha512.c $(MBED_LIB)/hkdf.c $(MBED_LIB)/pk.c \
    $(MBED_LIB)/pk_wrap.c $(MBED_LIB)/pkparse.c $(MBED_LIB)/pk_ecc.c \
    $(MBED_LIB)/rsa.c $(MBED_LIB)/rsa_alt_helpers.c $(MBED_LIB)/ecdsa.c \
    $(MBED_LIB)/ecdh.c $(MBED_LIB)/ecp.c $(MBED_LIB)/ecp_curves.c \
    $(MBED_LIB)/asn1parse.c $(MBED_LIB)/asn1write.c $(MBED_LIB)/oid.c \
    $(MBED_LIB)/base64.c $(MBED_LIB)/pem.c $(MBED_LIB)/x509.c \
    $(MBED_LIB)/x509_crt.c $(MBED_LIB)/ssl_tls.c $(MBED_LIB)/ssl_msg.c \
    $(MBED_LIB)/ssl_client.c $(MBED_LIB)/ssl_tls12_client.c \
    $(MBED_LIB)/ssl_tls13_client.c $(MBED_LIB)/ssl_tls13_generic.c \
    $(MBED_LIB)/ssl_tls13_keys.c $(MBED_LIB)/ssl_ciphersuites.c \
    $(MBED_LIB)/psa_crypto.c $(MBED_LIB)/psa_crypto_client.c \
    $(MBED_LIB)/psa_crypto_aead.c $(MBED_LIB)/psa_crypto_cipher.c \
    $(MBED_LIB)/psa_crypto_ecp.c $(MBED_LIB)/psa_crypto_ffdh.c \
    $(MBED_LIB)/psa_crypto_hash.c $(MBED_LIB)/psa_crypto_mac.c \
    $(MBED_LIB)/psa_crypto_rsa.c $(MBED_LIB)/psa_crypto_slot_management.c \
    $(MBED_LIB)/psa_crypto_random.c \
    $(MBED_LIB)/psa_crypto_driver_wrappers_no_static.c \
    $(MBED_LIB)/psa_util.c \
    $(MBED_LIB)/entropy.c $(MBED_LIB)/entropy_poll.c $(MBED_LIB)/ctr_drbg.c

# ---------------------------------------------------------------------------
# Object lists (paths mirror the source tree)
# ---------------------------------------------------------------------------
CURL_OBJS := $(patsubst $(CURL_DIR)/lib/%.c,$(OBJ)/curl/%.o,$(CURL_SRCS))
NGH2_OBJS := $(patsubst $(NGH2_DIR)/lib/%.c,$(OBJ)/nghttp2/%.o,$(NGH2_SRCS))
MBED_OBJS := $(patsubst $(MBED_LIB)/%.c,$(OBJ)/mbedtls/%.o,$(MBED_SRCS))
BROTLI_OBJS := $(patsubst $(BROTLI_DIR)/c/%.c,$(OBJ)/brotli/%.o,$(BROTLI_SRCS))
MINIZ_OBJS := $(OBJ)/miniz/miniz.o $(OBJ)/curl_zlib_miniz.o

LIBS := $(BUILD)/libcurl_neko.a $(BUILD)/libnghttp2_neko.a \
        $(BUILD)/libmbedtls_neko.a $(BUILD)/libbrotli_neko.a \
        $(BUILD)/libminiz_neko.a

# ---------------------------------------------------------------------------
# Rules
# ---------------------------------------------------------------------------
.PHONY: all libs clean

all: libs $(BUILD)/test_transport_curl

libs: $(LIBS)

$(BUILD)/libcurl_neko.a: $(CURL_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(BUILD)/libnghttp2_neko.a: $(NGH2_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(BUILD)/libmbedtls_neko.a: $(MBED_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(BUILD)/libbrotli_neko.a: $(BROTLI_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(BUILD)/libminiz_neko.a: $(MINIZ_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(OBJ)/curl/%.o: $(CURL_DIR)/lib/%.c $(NET_DIR)/curl_config.h $(NET_DIR)/transport_curl.h
	@mkdir -p $(dir $@)
	$(CC) $(CURL_CFLAGS) -c $< -o $@

$(OBJ)/nghttp2/%.o: $(NGH2_DIR)/lib/%.c
	@mkdir -p $(dir $@)
	$(CC) $(NGH2_CFLAGS) -c $< -o $@

$(OBJ)/mbedtls/%.o: $(MBED_LIB)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(MBED_CFLAGS) -c $< -o $@

$(OBJ)/brotli/%.o: $(BROTLI_DIR)/c/%.c
	@mkdir -p $(dir $@)
	$(CC) $(BROTLI_CFLAGS) -c $< -o $@

$(OBJ)/miniz/miniz.o: $(MINIZ_DIR)/miniz.c
	@mkdir -p $(dir $@)
	$(CC) $(MINIZ_CFLAGS) -c $< -o $@

$(OBJ)/curl_zlib_miniz.o: $(CURL_DIR)/curl_zlib_miniz.c
	@mkdir -p $(dir $@)
	$(CC) $(HOST_CFLAGS) -DZLIB_CONST $(INC_CURL) $(INC_MINIZ) -w -c $< -o $@

# Host harness + transport (added below once transport_curl.c exists).
TRANSPORT_CFLAGS := $(HOST_CFLAGS) -DBNET_TRANSPORT_HOST_TEST \
                    -DHAVE_CONFIG_H -DCURL_STATICLIB $(INC_CURL) $(INC_MBED)
HOST_TEST_OBJS := $(BUILD)/host_main.o $(BUILD)/transport_curl.o \
                  $(BUILD)/bnet_transport.o

$(BUILD)/transport_curl.o: $(NET_DIR)/transport_curl.c $(NET_DIR)/transport_curl.h $(NET_DIR)/curl_config.h
	@mkdir -p $(dir $@)
	$(CC) $(TRANSPORT_CFLAGS) -c $< -o $@

$(BUILD)/host_main.o: $(ROOT)/scripts/curl_host_test/host_main.c
	@mkdir -p $(dir $@)
	$(CC) $(TRANSPORT_CFLAGS) -I$(ROOT)/scripts/curl_host_test -c $< -o $@

$(BUILD)/bnet_transport.o: $(NET_DIR)/transport.c $(NET_DIR)/transport.h $(ROOT)/apps/browser/browser_net.h
	@mkdir -p $(dir $@)
	$(CC) $(HOST_CFLAGS) -I$(ROOT)/apps/browser -I$(NET_DIR) -c $< -o $@

$(BUILD)/test_transport_curl: $(HOST_TEST_OBJS) $(LIBS)
	$(CC) $(HOST_CFLAGS) -o $@ $(HOST_TEST_OBJS) \
	    -Wl,--start-group $(LIBS) -Wl,--end-group -lpthread

clean:
	rm -rf $(BUILD)
