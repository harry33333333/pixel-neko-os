# Host-side unit tests for the Neko Browse v3 network services (Phase B).
# Run from the repository root or via `make -C tests/browser run`.
# Requirements: host gcc with pthreads (no OS/kernel dependencies).

CC      ?= gcc
ROOT    := ../..
NET     := $(ROOT)/apps/browser/net
BUILD   ?= $(ROOT)/.build-tmp/hosttests

CFLAGS  ?= -std=c11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
           -Wno-format-truncation
CPPFLAGS := -DBNET_HOST_TEST -I$(ROOT)/apps/browser -I$(ROOT)/apps/browser/net -Isupport
LDFLAGS ?= -pthread

SUPPORT := support/bnet_host_test.c
BASE    := $(NET)/url.c $(NET)/psl_min.c $(NET)/http_date.c
POLICY  := $(NET)/policy.c

TESTS := test_url test_cookie test_security test_storage test_cache test_backend
BINS  := $(addprefix $(BUILD)/,$(TESTS))

.PHONY: all run clean
all: $(BINS)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/test_url: url/test_url.c $(BASE) $(SUPPORT) | $(BUILD)
	$(CC) $(CFLAGS) $(CPPFLAGS) $^ $(LDFLAGS) -o $@

$(BUILD)/test_cookie: cookie/test_cookie.c $(NET)/cookie.c $(BASE) $(POLICY) $(SUPPORT) | $(BUILD)
	$(CC) $(CFLAGS) $(CPPFLAGS) $^ $(LDFLAGS) -o $@

$(BUILD)/test_security: security/test_security.c $(NET)/cors.c $(NET)/hsts.c \
		$(NET)/transport.c $(BASE) $(POLICY) $(SUPPORT) | $(BUILD)
	$(CC) $(CFLAGS) $(CPPFLAGS) $^ $(LDFLAGS) -o $@

$(BUILD)/test_storage: storage/test_storage.c $(NET)/storage.c $(BASE) $(POLICY) $(SUPPORT) | $(BUILD)
	$(CC) $(CFLAGS) $(CPPFLAGS) $^ $(LDFLAGS) -o $@

$(BUILD)/test_cache: cache/test_cache.c $(NET)/cache.c $(BASE) $(SUPPORT) | $(BUILD)
	$(CC) $(CFLAGS) $(CPPFLAGS) $^ $(LDFLAGS) -o $@

# Mock bnet_transport_ops_t backend: compiles the real net/http.c against
# host stubs for the legacy socket/TLS/decompress dependencies.
$(BUILD)/test_backend: transport/test_backend.c $(NET)/http.c $(NET)/transport.c \
		$(NET)/cache.c $(NET)/cookie.c $(NET)/cors.c $(NET)/hsts.c $(BASE) $(POLICY) \
		$(SUPPORT) support/stub_legacy.c | $(BUILD)
	$(CC) $(CFLAGS) $(CPPFLAGS) -D_POSIX_C_SOURCE=200809L -Isupport/stubs $^ $(LDFLAGS) -o $@

run: all
	cd $(ROOT) && ./.build-tmp/hosttests/test_url && ./.build-tmp/hosttests/test_cookie && \
		./.build-tmp/hosttests/test_security && ./.build-tmp/hosttests/test_storage && \
		./.build-tmp/hosttests/test_cache && ./.build-tmp/hosttests/test_backend

clean:
	rm -rf $(BUILD) $(ROOT)/.build-tmp/hosttest-work $(ROOT)/build-host-tmp
