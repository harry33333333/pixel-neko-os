#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NEKO_SYMTAB_HOST_TEST 1
#include "symtab.h"

static size_t build_test_table(uint8_t* buf, size_t cap) {
    static const char* names[] = { "kentry", "kmain", "panic_show_exception", "vfs_init" };
    static const uint64_t addrs[] = {
        0xFFFFFFFF80000000ULL,
        0xFFFFFFFF80001000ULL,
        0xFFFFFFFF80002400ULL,
        0xFFFFFFFF80005000ULL
    };
    static const uint32_t sizes[] = { 0x100U, 0x1400U, 0x800U, 0x600U };

    char strtab[256];
    uint32_t str_pos = 0;
    strtab[str_pos++] = '\0';

    neko_symtab_entry_t entries[4];
    for (int i = 0; i < 4; i++) {
        entries[i].addr = addrs[i];
        entries[i].name_off = str_pos;
        entries[i].size = sizes[i];
        size_t len = strlen(names[i]);
        memcpy(strtab + str_pos, names[i], len + 1);
        str_pos += (uint32_t)(len + 1);
    }

    neko_symtab_hdr_t hdr;
    hdr.magic = NEKO_SYMTAB_MAGIC;
    hdr.version = NEKO_SYMTAB_VERSION;
    hdr.flags = 0;
    hdr.entry_count = 4;
    hdr.strtab_size = str_pos;

    size_t total = sizeof(hdr) + sizeof(entries) + str_pos;
    assert(total <= cap);
    memcpy(buf, &hdr, sizeof(hdr));
    memcpy(buf + sizeof(hdr), entries, sizeof(entries));
    memcpy(buf + sizeof(hdr) + sizeof(entries), strtab, str_pos);
    return total;
}

int main(void) {
    uint8_t blob[1024];
    size_t sz = build_test_table(blob, sizeof(blob));

    /* Reject malformed / truncated inputs. */
    assert(!symtab_init_from_buffer(NULL, 0));
    assert(!symtab_init_from_buffer(blob, sizeof(neko_symtab_hdr_t) - 1));
    assert(!symtab_init_from_buffer(blob, sz - 1));

    blob[0] ^= 0xFF;
    assert(!symtab_init_from_buffer(blob, sz));
    blob[0] ^= 0xFF;

    /* Valid load. */
    assert(symtab_init_from_buffer(blob, sz));
    assert(symtab_is_loaded());
    assert(symtab_get_count() == 4);

    sym_result_t r;
    char fmt[128];

    /* Exact match */
    assert(symtab_resolve(0xFFFFFFFF80001000ULL, NULL, &r));
    assert(r.found && r.kind == SYM_KIND_KERNEL && r.offset == 0);
    assert(strcmp(r.symbol, "kmain") == 0);
    symtab_format(&r, fmt, sizeof(fmt));
    assert(strcmp(fmt, "kmain") == 0);

    /* Mid-function match */
    assert(symtab_resolve(0xFFFFFFFF80002438ULL, NULL, &r));
    assert(r.found && r.offset == 0x38ULL);
    assert(strcmp(r.symbol, "panic_show_exception") == 0);
    symtab_format(&r, fmt, sizeof(fmt));
    assert(strcmp(fmt, "panic_show_exception+0x38") == 0);

    /* Boundary last entry */
    assert(symtab_resolve(0xFFFFFFFF800055FFULL, NULL, &r));
    assert(r.found && strcmp(r.symbol, "vfs_init") == 0 && r.offset == 0x5FFULL);

    /* Beyond symbol range falls back cleanly to kernel+offset */
    assert(symtab_resolve(0xFFFFFFFF80050000ULL, NULL, &r));
    assert(!r.found && r.kind == SYM_KIND_KERNEL);
    symtab_format(&r, fmt, sizeof(fmt));
    assert(strcmp(fmt, "kernel+0x50000") == 0);

    /* Ring 3 relative address */
    assert(symtab_resolve(0x0000000000401234ULL, "pvz.pxe", &r));
    assert(r.found && r.kind == SYM_KIND_USER && r.offset == 0x1234ULL);
    symtab_format(&r, fmt, sizeof(fmt));
    assert(strcmp(fmt, "pvz.pxe+0x1234") == 0);

    /* Invalid low address */
    assert(!symtab_resolve(0x1000ULL, NULL, &r));

    printf("test_symtab: PASS\n");
    return 0;
}

