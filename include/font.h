#ifndef FONT_H
#define FONT_H

#include <stdint.h>
#include <stddef.h>

#define NKFT_MAGIC   0x54464B4Eu /* "NKFT" */
#define NKFT_VERSION 1u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t flags;
    uint32_t glyph_count;
    uint32_t cp_offset;
    uint32_t g16_offset;
    uint32_t g12_offset;
    uint32_t total_size;
    uint32_t reserved;
} __attribute__((packed)) nkft_header_t;

extern unsigned char font_small[128][7];
extern unsigned char font_8x16[128][16];

void font_cjk_init(void);
const void* font_cjk_get_table(void);
uint64_t font_cjk_get_phys(void);
size_t font_cjk_get_pages(void);

int font_text_width(const char* text);
int font_text_width_small(const char* text);

void font_draw_char(unsigned char* vga, int x, int y, char c, unsigned char fg);
void font_draw_codepoint(unsigned char* vga, int x, int y, uint32_t cp, unsigned char fg);
void font_draw_text(unsigned char* vga, int x, int y, const char* text, unsigned char fg);
void font_draw_text_small(unsigned char* vga, int x, int y, const char* text, unsigned char fg);

/* TrueType ClearType smooth font engine (Phase 1, FreeType 2 FTL pure-integer) */
#define FONT_FLAG_NONE       0u
#define FONT_FLAG_BOLD       (1u << 0)
#define FONT_FLAG_MONO       (1u << 1)
#define FONT_FLAG_CLEARTYPE  (1u << 2)
#define FONT_FLAG_GLOW       (1u << 3)
#define FONT_FLAG_GRAYSCALE  (1u << 4)
#define FONT_FLAG_BGR        (1u << 5)

typedef enum {
    FONT_AA_BITMAP        = 0,
    FONT_AA_GRAYSCALE     = 1,
    FONT_AA_CLEARTYPE_RGB = 2,
    FONT_AA_CLEARTYPE_BGR = 3,
} font_aa_mode_t;

void font_ttf_init(void);
int  font_ttf_is_ready(void);
void font_ttf_set_aa_mode(font_aa_mode_t mode);
font_aa_mode_t font_ttf_get_aa_mode(void);
void font_ttf_set_legacy_override(int enable_ttf_for_legacy);
int  font_ttf_get_legacy_override(void);

uint64_t    font_ttf_get_shm_phys(void);
size_t      font_ttf_get_shm_pages(void);
size_t      font_ttf_get_shm_size(void);
const void* font_ttf_get_shm_ptr(void);

void font_draw_text_ttf(unsigned char* vga, int x, int y, const char* text,
                        uint32_t rgb32_fg, int size_px, uint32_t flags);
int  font_measure_text_ttf(const char* text, int size_px, uint32_t flags);

/* Kernel-side helper for rendering TrueType directly onto an RGB32/PAL8 PXE surface */
void font_draw_text_ttf_surface(void* pixels, int width, int height, int pitch,
                                uint32_t format, int x, int y, const char* text,
                                uint32_t rgb32_fg, int size_px, uint32_t flags);

#endif
