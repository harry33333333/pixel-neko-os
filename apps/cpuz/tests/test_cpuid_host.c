/*
 * Host-side regression test for the libcpuid Intel recognition fix.
 *
 * Not part of the PXE build; compiled on the host with a system C compiler:
 *   gcc -std=gnu11 -O1 -Wall -Wextra -I apps/cpuz/libcpuid \
 *       apps/cpuz/tests/test_cpuid_host.c apps/cpuz/libcpuid/libcpuid_util.c \
 *       apps/cpuz/libcpuid/recog_intel.c apps/cpuz/libcpuid/recog_amd.c \
 *       apps/cpuz/libcpuid/recog_centaur.c -o /tmp/test_cpuid_host
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libcpuid.h"
#include "libcpuid_util.h"
#include "libcpuid_internal.h"
#include "recog_intel.h"
#include "recog_amd.h"
#include "recog_centaur.h"

/* Defined next to the CPU database tables (kept out of the headers because
 * cpuid_main.c includes recog_*.h without libcpuid_util.h). */
extern const struct match_entry_t cpudb_intel[];
extern const struct match_entry_t cpudb_amd[];
extern const struct match_entry_t cpudb_centaur[];
extern const int cpudb_intel_count;
extern const int cpudb_amd_count;
extern const int cpudb_centaur_count;

/* Stubs for symbols normally provided by cpuid_main.c (not needed here). */
static int s_last_err = ERR_OK;
int cpuid_set_error(cpu_error_t err) { s_last_err = (int)err; return (int)err; }
int cpuid_get_error(void) { return s_last_err; }
const char* cpu_feature_level_str(cpu_feature_level_t level) { (void)level; return "stub-level"; }
const char* cpu_feature_str(cpu_feature_t feature) { (void)feature; return "stub-feature"; }
int cpu_identify(struct cpu_raw_data_t* raw, struct cpu_id_t* data) { (void)raw; (void)data; return ERR_OK; }
const char* cpuid_error(void) { return "stub-error"; }
void cpu_exec_cpuid_ext(uint32_t* regs) { (void)regs; }

typedef struct {
    const char* label;
    int family, model, stepping, ext_family, ext_model;
    int cores, l2, l3;
    const char* brand;
    const char* expect_codename;
    const char* expect_tech;
} case_t;

static const case_t k_cases[] = {
    /* 13th/14th gen Raptor Lake engineering sample: the reported bug. */
    { "Raptor Lake ES 4c", 6, 7, 0, 6, 183, 4, 2048, -1,
      "Genuine Intel(R) 0000", "Raptor Lake", "Intel 7" },
    { "Raptor Lake ES 2c", 6, 7, 0, 6, 183, 2, 2048, -1,
      "Genuine Intel(R) 0000", "Raptor Lake", "Intel 7" },
    { "Raptor Lake ES 6c", 6, 7, 0, 6, 183, 6, 2048, -1,
      "Genuine Intel(R) 0000", "Raptor Lake", "Intel 7" },
    { "Alder Lake ES 4c", 6, 7, 0, 6, 151, 4, 1280, -1,
      "Genuine Intel(R) 0000", "Alder Lake", "Intel 7" },
    { "Meteor Lake ES", 6, 10, 0, 6, 170, 4, 2048, -1,
      "Genuine Intel(R) 0000", "Meteor Lake", "Intel 4" },
    { "Arrow Lake-S ES", 6, 6, 0, 6, 198, 4, 3072, -1,
      "Genuine Intel(R) 0000", "Arrow Lake-S", "TSMC N3B" },
    { "Arrow Lake-H ES", 6, 5, 0, 6, 197, 16, 3072, -1,
      "Genuine Intel(R) 0000", "Arrow Lake-H/HX", "TSMC N3B" },
    { "Skylake ES", 6, 14, 0, 6, 94, 4, 1024, -1,
      "Genuine Intel(R) 0000", "Skylake", "14 nm" },
    { "Coffee Lake ES 6c", 6, 14, 0, 6, 158, 6, 1536, -1,
      "Genuine Intel(R) 0000", "Kaby Lake / Coffee Lake", "14++ nm" },
    { "Rocket Lake ES", 6, 7, 0, 6, 167, 8, 2048, -1,
      "Genuine Intel(R) 0000", "Rocket Lake", "14++ nm" },

    /* Real retail CPUs must still resolve to their exact product rows. */
    { "Core i9-13900K", 6, 7, 1, 6, 183, 24, 2048, 36864,
      "13th Gen Intel(R) Core(TM) i9-13900K", "Core i9 (Raptor Lake-S)", "Intel 7" },
    { "Core i7-13700K", 6, 7, 1, 6, 183, 16, 2048, 30720,
      "13th Gen Intel(R) Core(TM) i7-13700K", "Core i7 (Raptor Lake-S)", "Intel 7" },
    { "Core i9-14900K", 6, 7, 1, 6, 183, 24, 2048, 36864,
      "Intel(R) Core(TM) i9-14900K", "Core i9 (Raptor Lake-S)", "Intel 7" },
    { "Core i7-12700K", 6, 7, 2, 6, 151, 12, 1280, 25600,
      "12th Gen Intel(R) Core(TM) i7-12700K", "Core i7 (Alder Lake-S)", "Intel 7" },
    { "Core i5-1240P", 6, 10, 3, 6, 154, 12, 1280, 12288,
      "12th Gen Intel(R) Core(TM) i5-1240P", "Core i5 (Alder Lake-P)", "Intel 7" },
    { "Core Ultra 7 155H", 6, 10, 3, 6, 170, 16, 2048, 24576,
      "Intel(R) Core(TM) Ultra 7 155H", "Core Ultra 7 (Meteor Lake-H)", "Intel 4" },
    { "Core Ultra 7 258V", 6, 13, 1, 6, 189, 8, 2560, 12288,
      "Intel(R) Core(TM) Ultra 7 258V", "Core Ultra 7 (Lunar Lake-V)", "TSMC N3B" },
    { "Core Ultra 9 285K", 6, 6, 0, 6, 198, 24, 3072, 36864,
      "Intel(R) Core(TM) Ultra 9 285K", "Core Ultra 9 (Arrow Lake-S)", "TSMC N3B" },
    { "Core Ultra 7 265H", 6, 5, 0, 6, 197, 16, 3072, 24576,
      "Intel(R) Core(TM) Ultra 7 265H", "Core Ultra 7 (Arrow Lake-H)", "TSMC N3B" },
    { "Core Ultra 7 255U", 6, 5, 0, 6, 181, 12, 2048, 12288,
      "Intel(R) Core(TM) Ultra 7 255U", "Core Ultra 7 (Arrow Lake-U)", "TSMC N3B" },
    { "Core i9-11900K", 6, 7, 1, 6, 167, 8, 2048, 16384,
      "11th Gen Intel(R) Core(TM) i9-11900K @ 3.50GHz", "Core i9 (Rocket Lake-S)", "14++ nm" },
    { "Core i7-10700", 6, 5, 5, 6, 165, 8, 2048, 16384,
      "Intel(R) Core(TM) i7-10700 CPU @ 2.90GHz", "Core i7 (Comet Lake-S)", "14++ nm" },
    { "Core i7-8700", 6, 14, 10, 6, 158, 6, 1536, 12288,
      "Intel(R) Core(TM) i7-8700 CPU @ 3.20GHz", "Core i7 (Coffee Lake-S)", "14++ nm" },
    { "Core i7-7700", 6, 14, 9, 6, 158, 4, 1024, 8192,
      "Intel(R) Core(TM) i7-7700 CPU @ 3.60GHz", "Core i7 (Kaby Lake)", "14+ nm" },
    { "Core i5-8250U", 6, 14, 10, 6, 142, 4, 1024, 6144,
      "Intel(R) Core(TM) i5-8250U CPU @ 1.60GHz", "Core i5 (Kaby Lake-R)", "14+ nm" },
    { "Core i7-6700K", 6, 14, 3, 6, 94, 4, 1024, 8192,
      "Intel(R) Core(TM) i7-6700K CPU @ 4.00GHz", "Core i7 (Skylake)", "14 nm" },
    { "Core i7-4770", 6, 12, 3, 6, 60, 4, 1024, 8192,
      "Intel(R) Core(TM) i7-4770 CPU @ 3.40GHz", "Core i7 (Haswell)", "22 nm" },
    { "Core i7-2600", 6, 10, 7, 6, 42, 4, 1024, 8192,
      "Intel(R) Core(TM) i7-2600 CPU @ 3.40GHz", "Core i7 (Sandy Bridge)", "32 nm" },
    { "Core i7-1165G7", 6, 12, 1, 6, 140, 4, 5120, 12288,
      "11th Gen Intel(R) Core(TM) i7-1165G7 @ 2.80GHz", "Core i7 (Tiger Lake-UP3)", "10SF" },
    { "Core i7-1065G7", 6, 14, 5, 6, 126, 4, 2048, 8192,
      "Intel(R) Core(TM) i7-1065G7 CPU @ 1.30GHz", "Core i7 (Ice Lake)", "10 nm" },
    { "Core i7-6560U Iris", 6, 14, 3, 6, 78, 2, 512, 4096,
      "Intel(R) Core(TM) i7-6560U CPU @ 2.20GHz", "Skylake-U", "14 nm" },

    /* Old CPUs that used to be (and must stay) correctly identified. */
    { "Core 2 Quad Q9450", 6, 7, 6, 6, 23, 4, 3072, -1,
      "Intel(R) Core(TM)2 Quad CPU Q9450 @ 2.66GHz", "Core 2 Quad (Yorkfield)", "45 nm" },
    { "Core 2 Quad Q6600", 6, 15, 7, 6, 15, 4, 4096, -1,
      "Intel(R) Core(TM)2 Quad CPU Q6600 @ 2.40GHz", "Core 2 Quad (Kentsfield)", "65 nm" },
    { "Core 2 Duo E8400", 6, 7, 6, 6, 23, 2, 6144, -1,
      "Intel(R) Core(TM)2 Duo CPU E8400 @ 3.00GHz", "Core 2 Duo (Wolfdale)", "45 nm" },
    { "Pentium III 600", 6, 7, 3, 6, 7, 1, -1, -1,
      "Intel(R) Pentium(R) III CPU family 600MHz", "Pentium III (Katmai)", "0.25 µm" },
    { "Pentium 4 2.40", 15, 2, 7, 15, 2, 1, 512, -1,
      "Intel(R) Pentium(R) 4 CPU 2.40GHz", "Pentium 4 (Northwood)", "0.13 µm" },
    { "Celeron J4125", 6, 10, 8, 6, 122, 4, 4096, -1,
      "Intel(R) Celeron(R) J4125 CPU @ 2.00GHz", "Celeron (Gemini Lake)", "14 nm" },
    { "Celereon J1900", 6, 7, 3, 6, 55, 4, 1024, -1,
      "Intel(R) Celeron(R) CPU J1900 @ 1.99GHz", "Celeron (Bay Trail-D)", "22 nm" },
    { "Xeon Gold 6430", 6, 15, 8, 6, 143, 32, 2048, 61440,
      "Intel(R) Xeon(R) Gold 6430", "Xeon Gold (Sapphire Rapids-SP)", "Intel 7" },
    /* Engineering-sample Core 2 part (unknown brand, Penryn signature). */
    { "Penryn ES 4c", 6, 7, 0, 6, 23, 4, 2048, -1,
      "Genuine Intel(R) 0000", "Core 2 (Penryn)", "45 nm" },
};

static void fill(struct cpu_id_t* id, const case_t* c) {
    memset(id, 0, sizeof(*id));
    id->x86.family = c->family;
    id->x86.model = c->model;
    id->x86.stepping = c->stepping;
    id->x86.ext_family = c->ext_family;
    id->x86.ext_model = c->ext_model;
    id->num_cores = c->cores;
    id->num_logical_cpus = c->cores;
    id->l2_cache = c->l2;
    id->l3_cache = c->l3;
    strncpy(id->brand_str, c->brand, sizeof(id->brand_str) - 1);
}

int main(void) {
    int failures = 0;
    size_t n = sizeof(k_cases) / sizeof(k_cases[0]);
    for (size_t i = 0; i < n; i++) {
        const case_t* c = &k_cases[i];
        struct cpu_id_t id;
        fill(&id, c);
        match_cpu_codename_ex(cpudb_intel, cpudb_intel_count, &id, 1);
        int ok_name = (strcmp(id.cpu_codename, c->expect_codename) == 0);
        int ok_tech = (strcmp(id.technology_node, c->expect_tech) == 0);
        if (!ok_name || !ok_tech) {
            printf("FAIL %-22s -> codename=\"%s\" (want \"%s\"), tech=\"%s\" (want \"%s\")\n",
                   c->label, id.cpu_codename, c->expect_codename,
                   id.technology_node, c->expect_tech);
            failures++;
        } else {
            printf("PASS %-22s -> %s / %s\n", c->label, id.cpu_codename, id.technology_node);
        }
    }
    /* AMD and Centaur tables still use the lenient matcher; verify a Zen 3
       part and a Zhaoxin part are recognised exactly as before. */
    {
        struct cpu_id_t id;
        memset(&id, 0, sizeof(id));
        id.x86.family = 15;
        id.x86.model = 1;
        id.x86.stepping = 0;
        id.x86.ext_family = 23;
        id.x86.ext_model = 33;
        id.num_cores = 16;
        id.num_logical_cpus = 32;
        id.l2_cache = 512;
        id.l3_cache = 32768;
        strncpy(id.brand_str, "AMD Ryzen 9 5950X 16-Core Processor", sizeof(id.brand_str) - 1);
        match_cpu_codename(cpudb_amd, cpudb_amd_count, &id);
        if (!strstr(id.cpu_codename, "Vermeer") && !strstr(id.cpu_codename, "Ryzen 9")) {
            printf("FAIL AMD Ryzen 9 5950X -> \"%s\"\n", id.cpu_codename);
            failures++;
        } else {
            printf("PASS AMD Ryzen 9 5950X   -> %s / %s\n", id.cpu_codename, id.technology_node);
        }
    }
    {
        struct cpu_id_t id;
        memset(&id, 0, sizeof(id));
        id.x86.family = 7;
        id.x86.model = 59;
        id.x86.stepping = 0;
        id.x86.ext_family = 7;
        id.x86.ext_model = 59;
        id.num_cores = 8;
        id.num_logical_cpus = 16;
        strncpy(id.brand_str, "ZHAOXIN KaiXian KX-6000", sizeof(id.brand_str) - 1);
        match_cpu_codename(cpudb_centaur, cpudb_centaur_count, &id);
        if (!strstr(id.cpu_codename, "Zhaoxin") && !strstr(id.cpu_codename, "ZHAOXIN")) {
            printf("FAIL Zhaoxin KX-6000 -> \"%s\"\n", id.cpu_codename);
            failures++;
        } else {
            printf("PASS Zhaoxin KX-6000     -> %s / %s\n", id.cpu_codename, id.technology_node);
        }
    }
    if (failures) {
        printf("test_cpuid_host: %d FAILURE(S)\n", failures);
        return 1;
    }
    printf("test_cpuid_host: all %zu checks passed\n", n + 2);
    return 0;
}
