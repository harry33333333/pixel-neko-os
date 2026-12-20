#include <pxe/gfx.h>
#include <pxe/str.h>
#include <pxe/sys.h>

extern const void* __pxe_get_cjk_font_table(void);

extern int __pxe_ttf_metrics_active;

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
} __attribute__((packed)) pxe_nkft_header_t;

static const uint8_t s_vga16[16][3] = {
    {0, 0, 0},       {0, 0, 128},     {0, 128, 0},     {0, 128, 128},
    {128, 0, 0},     {128, 0, 128},   {128, 64, 0},    {192, 192, 192},
    {128, 128, 128}, {0, 0, 255},     {0, 255, 0},     {0, 255, 255},
    {255, 0, 0},     {255, 0, 255},   {255, 255, 0},   {255, 255, 255}
};

static const uint8_t s_font_small[128][7] = {
    [32]={0x00,0x00,0x00,0x00,0x00,0x00,0x00},
    [33]={0x40,0x40,0x40,0x40,0x00,0x40,0x00},
    [34]={0xA0,0xA0,0x00,0x00,0x00,0x00,0x00},
    [35]={0x50,0xF8,0x50,0xF8,0x50,0x00,0x00},
    [36]={0x40,0xF0,0xC0,0x70,0xF0,0x40,0x00},
    [37]={0x90,0x20,0x40,0x80,0x90,0x00,0x00},
    [38]={0x60,0x90,0x60,0xA0,0x90,0x68,0x00},
    [39]={0x40,0x40,0x00,0x00,0x00,0x00,0x00},
    [40]={0x20,0x40,0x40,0x40,0x40,0x20,0x00},
    [41]={0x40,0x20,0x20,0x20,0x20,0x40,0x00},
    [42]={0x00,0x50,0x20,0xF8,0x20,0x50,0x00},
    [43]={0x00,0x40,0xE0,0x40,0x00,0x00,0x00},
    [44]={0x00,0x00,0x00,0x00,0x40,0x40,0x80},
    [45]={0x00,0x00,0x00,0xF0,0x00,0x00,0x00},
    [46]={0x00,0x00,0x00,0x00,0x00,0x40,0x00},
    [47]={0x10,0x20,0x40,0x80,0x00,0x00,0x00},
    [48]={0x60,0x90,0x90,0x90,0x90,0x60,0x00},
    [49]={0x40,0xC0,0x40,0x40,0x40,0xE0,0x00},
    [50]={0xE0,0x10,0x20,0x40,0x80,0xF0,0x00},
    [51]={0xE0,0x10,0x60,0x10,0x10,0xE0,0x00},
    [52]={0x20,0x60,0xA0,0xF0,0x20,0x20,0x00},
    [53]={0xF0,0x80,0xE0,0x10,0x10,0xE0,0x00},
    [54]={0x60,0x80,0xE0,0x90,0x90,0xE0,0x00},
    [55]={0xF0,0x10,0x20,0x40,0x40,0x40,0x00},
    [56]={0x60,0x90,0x90,0x60,0x90,0x60,0x00},
    [57]={0xE0,0x90,0x90,0xF0,0x10,0xE0,0x00},
    [58]={0x00,0x40,0x00,0x00,0x40,0x00,0x00},
    [59]={0x00,0x40,0x00,0x00,0x40,0x80,0x00},
    [60]={0x20,0x40,0x80,0x40,0x20,0x00,0x00},
    [61]={0x00,0xF0,0x00,0xF0,0x00,0x00,0x00},
    [62]={0x80,0x40,0x20,0x40,0x80,0x00,0x00},
    [63]={0xE0,0x10,0x60,0x40,0x00,0x40,0x00},
    [64]={0x60,0x90,0xB0,0xB0,0x80,0x60,0x00},
    [65]={0x60,0x90,0x90,0xF0,0x90,0x90,0x00},
    [66]={0xE0,0x90,0xE0,0x90,0x90,0xE0,0x00},
    [67]={0x60,0x90,0x80,0x80,0x90,0x60,0x00},
    [68]={0xE0,0x90,0x90,0x90,0x90,0xE0,0x00},
    [69]={0xF0,0x80,0xE0,0x80,0x80,0xF0,0x00},
    [70]={0xF0,0x80,0xE0,0x80,0x80,0x80,0x00},
    [71]={0x60,0x90,0x80,0xB0,0x90,0x60,0x00},
    [72]={0x90,0x90,0xF0,0x90,0x90,0x90,0x00},
    [73]={0xE0,0x40,0x40,0x40,0x40,0xE0,0x00},
    [74]={0x30,0x20,0x20,0x20,0xA0,0x40,0x00},
    [75]={0x90,0xA0,0xC0,0xA0,0x90,0x90,0x00},
    [76]={0x80,0x80,0x80,0x80,0x80,0xF0,0x00},
    [77]={0x90,0xF0,0xF0,0x90,0x90,0x90,0x00},
    [78]={0x90,0xD0,0xB0,0x90,0x90,0x90,0x00},
    [79]={0x60,0x90,0x90,0x90,0x90,0x60,0x00},
    [80]={0xE0,0x90,0x90,0xE0,0x80,0x80,0x00},
    [81]={0x60,0x90,0x90,0x90,0xA0,0x50,0x00},
    [82]={0xE0,0x90,0x90,0xE0,0xA0,0x90,0x00},
    [83]={0x60,0x90,0x40,0x20,0x90,0x60,0x00},
    [84]={0xF0,0x40,0x40,0x40,0x40,0x40,0x00},
    [85]={0x90,0x90,0x90,0x90,0x90,0x60,0x00},
    [86]={0x90,0x90,0x90,0x90,0x60,0x60,0x00},
    [87]={0x90,0x90,0x90,0xF0,0xF0,0x90,0x00},
    [88]={0x90,0x90,0x60,0x60,0x90,0x90,0x00},
    [89]={0x90,0x90,0x60,0x40,0x40,0x40,0x00},
    [90]={0xF0,0x10,0x20,0x40,0x80,0xF0,0x00},
    [91]={0x60,0x40,0x40,0x40,0x40,0x60,0x00},
    [92]={0x80,0x40,0x20,0x10,0x00,0x00,0x00},
    [93]={0x60,0x20,0x20,0x20,0x20,0x60,0x00},
    [94]={0x40,0xA0,0x00,0x00,0x00,0x00,0x00},
    [95]={0x00,0x00,0x00,0x00,0x00,0xF0,0x00},
    [96]={0x40,0x20,0x00,0x00,0x00,0x00,0x00},
    [97]={0x00,0x60,0x10,0x70,0x90,0x70,0x00},
    [98]={0x80,0x80,0xE0,0x90,0x90,0xE0,0x00},
    [99]={0x00,0x60,0x90,0x80,0x90,0x60,0x00},
    [100]={0x10,0x10,0x70,0x90,0x90,0x70,0x00},
    [101]={0x00,0x60,0x90,0xE0,0x80,0x60,0x00},
    [102]={0x30,0x40,0xE0,0x40,0x40,0x40,0x00},
    [103]={0x00,0x70,0x90,0x90,0x70,0x10,0x60},
    [104]={0x80,0x80,0xE0,0x90,0x90,0x90,0x00},
    [105]={0x40,0x00,0xC0,0x40,0x40,0xE0,0x00},
    [106]={0x20,0x00,0x20,0x20,0x20,0xA0,0x40},
    [107]={0x80,0x90,0xA0,0xC0,0xA0,0x90,0x00},
    [108]={0xC0,0x40,0x40,0x40,0x40,0xE0,0x00},
    [109]={0x00,0xD0,0xA8,0xA8,0x88,0x88,0x00},
    [110]={0x00,0xE0,0x90,0x90,0x90,0x90,0x00},
    [111]={0x00,0x60,0x90,0x90,0x90,0x60,0x00},
    [112]={0x00,0xE0,0x90,0x90,0xE0,0x80,0x80},
    [113]={0x00,0x70,0x90,0x90,0x70,0x10,0x10},
    [114]={0x00,0xB0,0xC8,0x80,0x80,0x80,0x00},
    [115]={0x00,0x70,0x80,0x60,0x10,0xE0,0x00},
    [116]={0x40,0xE0,0x40,0x40,0x40,0x30,0x00},
    [117]={0x00,0x90,0x90,0x90,0x90,0x70,0x00},
    [118]={0x00,0x90,0x90,0x90,0x60,0x60,0x00},
    [119]={0x00,0x90,0x90,0xF0,0xF0,0x90,0x00},
    [120]={0x00,0x90,0x60,0x60,0x60,0x90,0x00},
    [121]={0x00,0x90,0x90,0xF0,0x10,0x60,0x00},
    [122]={0x00,0xF0,0x20,0x40,0x80,0xF0,0x00},
    [123]={0x30,0x40,0xC0,0x40,0x40,0x30,0x00},
    [124]={0x40,0x40,0x40,0x40,0x40,0x40,0x00},
    [125]={0xC0,0x20,0x30,0x20,0x20,0xC0,0x00},
    [126]={0x68,0xB0,0x00,0x00,0x00,0x00,0x00},
};

static const uint8_t s_font_8x16[128][16] = {
    [0]={0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [1]={0x00, 0x00, 0x7e, 0x81, 0xa5, 0x81, 0x81, 0xbd, 0x99, 0x81, 0x81, 0x7e, 0x00, 0x00, 0x00, 0x00},
    [2]={0x00, 0x00, 0x7e, 0xff, 0xdb, 0xff, 0xff, 0xc3, 0xe7, 0xff, 0xff, 0x7e, 0x00, 0x00, 0x00, 0x00},
    [3]={0x00, 0x00, 0x00, 0x00, 0x6c, 0xfe, 0xfe, 0xfe, 0xfe, 0x7c, 0x38, 0x10, 0x00, 0x00, 0x00, 0x00},
    [4]={0x00, 0x00, 0x00, 0x00, 0x10, 0x38, 0x7c, 0xfe, 0x7c, 0x38, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00},
    [5]={0x00, 0x00, 0x00, 0x18, 0x3c, 0x3c, 0xe7, 0xe7, 0xe7, 0x18, 0x18, 0x3c, 0x00, 0x00, 0x00, 0x00},
    [6]={0x00, 0x00, 0x00, 0x18, 0x3c, 0x7e, 0xff, 0xff, 0x7e, 0x18, 0x18, 0x3c, 0x00, 0x00, 0x00, 0x00},
    [7]={0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x3c, 0x3c, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [8]={0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xe7, 0xc3, 0xc3, 0xe7, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
    [9]={0x00, 0x00, 0x00, 0x00, 0x00, 0x3c, 0x66, 0x42, 0x42, 0x66, 0x3c, 0x00, 0x00, 0x00, 0x00, 0x00},
    [10]={0xff, 0xff, 0xff, 0xff, 0xff, 0xc3, 0x99, 0xbd, 0xbd, 0x99, 0xc3, 0xff, 0xff, 0xff, 0xff, 0xff},
    [11]={0x00, 0x00, 0x1e, 0x0e, 0x1a, 0x32, 0x78, 0xcc, 0xcc, 0xcc, 0xcc, 0x78, 0x00, 0x00, 0x00, 0x00},
    [12]={0x00, 0x00, 0x3c, 0x66, 0x66, 0x66, 0x66, 0x3c, 0x18, 0x7e, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00},
    [13]={0x00, 0x00, 0x3f, 0x33, 0x3f, 0x30, 0x30, 0x30, 0x30, 0x70, 0xf0, 0xe0, 0x00, 0x00, 0x00, 0x00},
    [14]={0x00, 0x00, 0x7f, 0x63, 0x7f, 0x63, 0x63, 0x63, 0x63, 0x67, 0xe7, 0xe6, 0xc0, 0x00, 0x00, 0x00},
    [15]={0x00, 0x00, 0x00, 0x18, 0x18, 0xdb, 0x3c, 0xe7, 0x3c, 0xdb, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00},
    [16]={0x00, 0x80, 0xc0, 0xe0, 0xf0, 0xf8, 0xfe, 0xf8, 0xf0, 0xe0, 0xc0, 0x80, 0x00, 0x00, 0x00, 0x00},
    [17]={0x00, 0x02, 0x06, 0x0e, 0x1e, 0x3e, 0xfe, 0x3e, 0x1e, 0x0e, 0x06, 0x02, 0x00, 0x00, 0x00, 0x00},
    [18]={0x00, 0x00, 0x18, 0x3c, 0x7e, 0x18, 0x18, 0x18, 0x7e, 0x3c, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00},
    [19]={0x00, 0x00, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x00, 0x66, 0x66, 0x00, 0x00, 0x00, 0x00},
    [20]={0x00, 0x00, 0x7f, 0xdb, 0xdb, 0xdb, 0x7b, 0x1b, 0x1b, 0x1b, 0x1b, 0x1b, 0x00, 0x00, 0x00, 0x00},
    [21]={0x00, 0x7c, 0xc6, 0x60, 0x38, 0x6c, 0xc6, 0xc6, 0x6c, 0x38, 0x0c, 0xc6, 0x7c, 0x00, 0x00, 0x00},
    [22]={0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfe, 0xfe, 0xfe, 0xfe, 0x00, 0x00, 0x00, 0x00},
    [23]={0x00, 0x00, 0x18, 0x3c, 0x7e, 0x18, 0x18, 0x18, 0x7e, 0x3c, 0x18, 0x7e, 0x00, 0x00, 0x00, 0x00},
    [24]={0x00, 0x00, 0x18, 0x3c, 0x7e, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00},
    [25]={0x00, 0x00, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x7e, 0x3c, 0x18, 0x00, 0x00, 0x00, 0x00},
    [26]={0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x0c, 0xfe, 0x0c, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [27]={0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x60, 0xfe, 0x60, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [28]={0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0xc0, 0xc0, 0xfe, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [29]={0x00, 0x00, 0x00, 0x00, 0x00, 0x28, 0x6c, 0xfe, 0x6c, 0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [30]={0x00, 0x00, 0x00, 0x00, 0x10, 0x38, 0x38, 0x7c, 0x7c, 0xfe, 0xfe, 0x00, 0x00, 0x00, 0x00, 0x00},
    [31]={0x00, 0x00, 0x00, 0x00, 0xfe, 0xfe, 0x7c, 0x7c, 0x38, 0x38, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00},
    [32]={0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [33]={0x00, 0x00, 0x18, 0x3c, 0x3c, 0x3c, 0x18, 0x18, 0x18, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00},
    [34]={0x00, 0x66, 0x66, 0x66, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [35]={0x00, 0x00, 0x00, 0x6c, 0x6c, 0xfe, 0x6c, 0x6c, 0x6c, 0xfe, 0x6c, 0x6c, 0x00, 0x00, 0x00, 0x00},
    [36]={0x18, 0x18, 0x7c, 0xc6, 0xc2, 0xc0, 0x7c, 0x06, 0x06, 0x86, 0xc6, 0x7c, 0x18, 0x18, 0x00, 0x00},
    [37]={0x00, 0x00, 0x00, 0x00, 0xc2, 0xc6, 0x0c, 0x18, 0x30, 0x60, 0xc6, 0x86, 0x00, 0x00, 0x00, 0x00},
    [38]={0x00, 0x00, 0x38, 0x6c, 0x6c, 0x38, 0x76, 0xdc, 0xcc, 0xcc, 0xcc, 0x76, 0x00, 0x00, 0x00, 0x00},
    [39]={0x00, 0x30, 0x30, 0x30, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [40]={0x00, 0x00, 0x0c, 0x18, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x18, 0x0c, 0x00, 0x00, 0x00, 0x00},
    [41]={0x00, 0x00, 0x30, 0x18, 0x0c, 0x0c, 0x0c, 0x0c, 0x0c, 0x0c, 0x18, 0x30, 0x00, 0x00, 0x00, 0x00},
    [42]={0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x3c, 0xff, 0x3c, 0x66, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [43]={0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x7e, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [44]={0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x18, 0x30, 0x00, 0x00, 0x00},
    [45]={0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfe, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [46]={0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00},
    [47]={0x00, 0x00, 0x00, 0x00, 0x02, 0x06, 0x0c, 0x18, 0x30, 0x60, 0xc0, 0x80, 0x00, 0x00, 0x00, 0x00},
    [48]={0x00, 0x00, 0x38, 0x6c, 0xc6, 0xc6, 0xd6, 0xd6, 0xc6, 0xc6, 0x6c, 0x38, 0x00, 0x00, 0x00, 0x00},
    [49]={0x00, 0x00, 0x18, 0x38, 0x78, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x7e, 0x00, 0x00, 0x00, 0x00},
    [50]={0x00, 0x00, 0x7c, 0xc6, 0x06, 0x0c, 0x18, 0x30, 0x60, 0xc0, 0xc6, 0xfe, 0x00, 0x00, 0x00, 0x00},
    [51]={0x00, 0x00, 0x7c, 0xc6, 0x06, 0x06, 0x3c, 0x06, 0x06, 0x06, 0xc6, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [52]={0x00, 0x00, 0x0c, 0x1c, 0x3c, 0x6c, 0xcc, 0xfe, 0x0c, 0x0c, 0x0c, 0x1e, 0x00, 0x00, 0x00, 0x00},
    [53]={0x00, 0x00, 0xfe, 0xc0, 0xc0, 0xc0, 0xfc, 0x06, 0x06, 0x06, 0xc6, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [54]={0x00, 0x00, 0x38, 0x60, 0xc0, 0xc0, 0xfc, 0xc6, 0xc6, 0xc6, 0xc6, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [55]={0x00, 0x00, 0xfe, 0xc6, 0x06, 0x06, 0x0c, 0x18, 0x30, 0x30, 0x30, 0x30, 0x00, 0x00, 0x00, 0x00},
    [56]={0x00, 0x00, 0x7c, 0xc6, 0xc6, 0xc6, 0x7c, 0xc6, 0xc6, 0xc6, 0xc6, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [57]={0x00, 0x00, 0x7c, 0xc6, 0xc6, 0xc6, 0x7e, 0x06, 0x06, 0x06, 0x0c, 0x78, 0x00, 0x00, 0x00, 0x00},
    [58]={0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00},
    [59]={0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x18, 0x18, 0x30, 0x00, 0x00, 0x00, 0x00},
    [60]={0x00, 0x00, 0x00, 0x06, 0x0c, 0x18, 0x30, 0x60, 0x30, 0x18, 0x0c, 0x06, 0x00, 0x00, 0x00, 0x00},
    [61]={0x00, 0x00, 0x00, 0x00, 0x00, 0x7e, 0x00, 0x00, 0x7e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [62]={0x00, 0x00, 0x00, 0x60, 0x30, 0x18, 0x0c, 0x06, 0x0c, 0x18, 0x30, 0x60, 0x00, 0x00, 0x00, 0x00},
    [63]={0x00, 0x00, 0x7c, 0xc6, 0xc6, 0x0c, 0x18, 0x18, 0x18, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00},
    [64]={0x00, 0x00, 0x00, 0x7c, 0xc6, 0xc6, 0xde, 0xde, 0xde, 0xdc, 0xc0, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [65]={0x00, 0x00, 0x10, 0x38, 0x6c, 0xc6, 0xc6, 0xfe, 0xc6, 0xc6, 0xc6, 0xc6, 0x00, 0x00, 0x00, 0x00},
    [66]={0x00, 0x00, 0xfc, 0x66, 0x66, 0x66, 0x7c, 0x66, 0x66, 0x66, 0x66, 0xfc, 0x00, 0x00, 0x00, 0x00},
    [67]={0x00, 0x00, 0x3c, 0x66, 0xc2, 0xc0, 0xc0, 0xc0, 0xc0, 0xc2, 0x66, 0x3c, 0x00, 0x00, 0x00, 0x00},
    [68]={0x00, 0x00, 0xf8, 0x6c, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x6c, 0xf8, 0x00, 0x00, 0x00, 0x00},
    [69]={0x00, 0x00, 0xfe, 0x66, 0x62, 0x68, 0x78, 0x68, 0x60, 0x62, 0x66, 0xfe, 0x00, 0x00, 0x00, 0x00},
    [70]={0x00, 0x00, 0xfe, 0x66, 0x62, 0x68, 0x78, 0x68, 0x60, 0x60, 0x60, 0xf0, 0x00, 0x00, 0x00, 0x00},
    [71]={0x00, 0x00, 0x3c, 0x66, 0xc2, 0xc0, 0xc0, 0xde, 0xc6, 0xc6, 0x66, 0x3a, 0x00, 0x00, 0x00, 0x00},
    [72]={0x00, 0x00, 0xc6, 0xc6, 0xc6, 0xc6, 0xfe, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0x00, 0x00, 0x00, 0x00},
    [73]={0x00, 0x00, 0x3c, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3c, 0x00, 0x00, 0x00, 0x00},
    [74]={0x00, 0x00, 0x1e, 0x0c, 0x0c, 0x0c, 0x0c, 0x0c, 0xcc, 0xcc, 0xcc, 0x78, 0x00, 0x00, 0x00, 0x00},
    [75]={0x00, 0x00, 0xe6, 0x66, 0x66, 0x6c, 0x78, 0x78, 0x6c, 0x66, 0x66, 0xe6, 0x00, 0x00, 0x00, 0x00},
    [76]={0x00, 0x00, 0xf0, 0x60, 0x60, 0x60, 0x60, 0x60, 0x60, 0x62, 0x66, 0xfe, 0x00, 0x00, 0x00, 0x00},
    [77]={0x00, 0x00, 0xc6, 0xee, 0xfe, 0xfe, 0xd6, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0x00, 0x00, 0x00, 0x00},
    [78]={0x00, 0x00, 0xc6, 0xe6, 0xf6, 0xfe, 0xde, 0xce, 0xc6, 0xc6, 0xc6, 0xc6, 0x00, 0x00, 0x00, 0x00},
    [79]={0x00, 0x00, 0x7c, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [80]={0x00, 0x00, 0xfc, 0x66, 0x66, 0x66, 0x7c, 0x60, 0x60, 0x60, 0x60, 0xf0, 0x00, 0x00, 0x00, 0x00},
    [81]={0x00, 0x00, 0x7c, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0xd6, 0xde, 0x7c, 0x0c, 0x0e, 0x00, 0x00},
    [82]={0x00, 0x00, 0xfc, 0x66, 0x66, 0x66, 0x7c, 0x6c, 0x66, 0x66, 0x66, 0xe6, 0x00, 0x00, 0x00, 0x00},
    [83]={0x00, 0x00, 0x7c, 0xc6, 0xc6, 0x60, 0x38, 0x0c, 0x06, 0xc6, 0xc6, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [84]={0x00, 0x00, 0x7e, 0x7e, 0x5a, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3c, 0x00, 0x00, 0x00, 0x00},
    [85]={0x00, 0x00, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [86]={0x00, 0x00, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0x6c, 0x38, 0x10, 0x00, 0x00, 0x00, 0x00},
    [87]={0x00, 0x00, 0xc6, 0xc6, 0xc6, 0xc6, 0xd6, 0xd6, 0xd6, 0xfe, 0xee, 0x6c, 0x00, 0x00, 0x00, 0x00},
    [88]={0x00, 0x00, 0xc6, 0xc6, 0x6c, 0x7c, 0x38, 0x38, 0x7c, 0x6c, 0xc6, 0xc6, 0x00, 0x00, 0x00, 0x00},
    [89]={0x00, 0x00, 0x66, 0x66, 0x66, 0x66, 0x3c, 0x18, 0x18, 0x18, 0x18, 0x3c, 0x00, 0x00, 0x00, 0x00},
    [90]={0x00, 0x00, 0xfe, 0xc6, 0x86, 0x0c, 0x18, 0x30, 0x60, 0xc2, 0xc6, 0xfe, 0x00, 0x00, 0x00, 0x00},
    [91]={0x00, 0x00, 0x3c, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x3c, 0x00, 0x00, 0x00, 0x00},
    [92]={0x00, 0x00, 0x00, 0x80, 0xc0, 0xe0, 0x70, 0x38, 0x1c, 0x0e, 0x06, 0x02, 0x00, 0x00, 0x00, 0x00},
    [93]={0x00, 0x00, 0x3c, 0x0c, 0x0c, 0x0c, 0x0c, 0x0c, 0x0c, 0x0c, 0x0c, 0x3c, 0x00, 0x00, 0x00, 0x00},
    [94]={0x10, 0x38, 0x6c, 0xc6, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [95]={0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00},
    [96]={0x00, 0x30, 0x18, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [97]={0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x0c, 0x7c, 0xcc, 0xcc, 0xcc, 0x76, 0x00, 0x00, 0x00, 0x00},
    [98]={0x00, 0x00, 0xe0, 0x60, 0x60, 0x78, 0x6c, 0x66, 0x66, 0x66, 0x66, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [99]={0x00, 0x00, 0x00, 0x00, 0x00, 0x7c, 0xc6, 0xc0, 0xc0, 0xc0, 0xc6, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [100]={0x00, 0x00, 0x1c, 0x0c, 0x0c, 0x3c, 0x6c, 0xcc, 0xcc, 0xcc, 0xcc, 0x76, 0x00, 0x00, 0x00, 0x00},
    [101]={0x00, 0x00, 0x00, 0x00, 0x00, 0x7c, 0xc6, 0xfe, 0xc0, 0xc0, 0xc6, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [102]={0x00, 0x00, 0x1c, 0x36, 0x32, 0x30, 0x78, 0x30, 0x30, 0x30, 0x30, 0x78, 0x00, 0x00, 0x00, 0x00},
    [103]={0x00, 0x00, 0x00, 0x00, 0x00, 0x76, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x7c, 0x0c, 0xcc, 0x78, 0x00},
    [104]={0x00, 0x00, 0xe0, 0x60, 0x60, 0x6c, 0x76, 0x66, 0x66, 0x66, 0x66, 0xe6, 0x00, 0x00, 0x00, 0x00},
    [105]={0x00, 0x00, 0x18, 0x18, 0x00, 0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3c, 0x00, 0x00, 0x00, 0x00},
    [106]={0x00, 0x00, 0x06, 0x06, 0x00, 0x0e, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x66, 0x66, 0x3c, 0x00},
    [107]={0x00, 0x00, 0xe0, 0x60, 0x60, 0x66, 0x6c, 0x78, 0x78, 0x6c, 0x66, 0xe6, 0x00, 0x00, 0x00, 0x00},
    [108]={0x00, 0x00, 0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3c, 0x00, 0x00, 0x00, 0x00},
    [109]={0x00, 0x00, 0x00, 0x00, 0x00, 0xec, 0xfe, 0xd6, 0xd6, 0xd6, 0xd6, 0xc6, 0x00, 0x00, 0x00, 0x00},
    [110]={0x00, 0x00, 0x00, 0x00, 0x00, 0xdc, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x00, 0x00, 0x00, 0x00},
    [111]={0x00, 0x00, 0x00, 0x00, 0x00, 0x7c, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [112]={0x00, 0x00, 0x00, 0x00, 0x00, 0xdc, 0x66, 0x66, 0x66, 0x66, 0x66, 0x7c, 0x60, 0x60, 0xf0, 0x00},
    [113]={0x00, 0x00, 0x00, 0x00, 0x00, 0x76, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x7c, 0x0c, 0x0c, 0x1e, 0x00},
    [114]={0x00, 0x00, 0x00, 0x00, 0x00, 0xdc, 0x76, 0x66, 0x60, 0x60, 0x60, 0xf0, 0x00, 0x00, 0x00, 0x00},
    [115]={0x00, 0x00, 0x00, 0x00, 0x00, 0x7c, 0xc6, 0x60, 0x38, 0x0c, 0xc6, 0x7c, 0x00, 0x00, 0x00, 0x00},
    [116]={0x00, 0x00, 0x10, 0x30, 0x30, 0xfc, 0x30, 0x30, 0x30, 0x30, 0x36, 0x1c, 0x00, 0x00, 0x00, 0x00},
    [117]={0x00, 0x00, 0x00, 0x00, 0x00, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x76, 0x00, 0x00, 0x00, 0x00},
    [118]={0x00, 0x00, 0x00, 0x00, 0x00, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0x6c, 0x38, 0x00, 0x00, 0x00, 0x00},
    [119]={0x00, 0x00, 0x00, 0x00, 0x00, 0xc6, 0xc6, 0xd6, 0xd6, 0xd6, 0xfe, 0x6c, 0x00, 0x00, 0x00, 0x00},
    [120]={0x00, 0x00, 0x00, 0x00, 0x00, 0xc6, 0x6c, 0x38, 0x38, 0x38, 0x6c, 0xc6, 0x00, 0x00, 0x00, 0x00},
    [121]={0x00, 0x00, 0x00, 0x00, 0x00, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0xc6, 0x7e, 0x06, 0x0c, 0xf8, 0x00},
    [122]={0x00, 0x00, 0x00, 0x00, 0x00, 0xfe, 0xcc, 0x18, 0x30, 0x60, 0xc6, 0xfe, 0x00, 0x00, 0x00, 0x00},
    [123]={0x00, 0x00, 0x0e, 0x18, 0x18, 0x18, 0x70, 0x18, 0x18, 0x18, 0x18, 0x0e, 0x00, 0x00, 0x00, 0x00},
    [124]={0x00, 0x00, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00},
    [125]={0x00, 0x00, 0x70, 0x18, 0x18, 0x18, 0x0e, 0x18, 0x18, 0x18, 0x18, 0x70, 0x00, 0x00, 0x00, 0x00},
    [126]={0x00, 0x76, 0xdc, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    [127]={0x00, 0x00, 0x00, 0x00, 0x10, 0x38, 0x6c, 0xc6, 0xc6, 0xc6, 0xfe, 0x00, 0x00, 0x00, 0x00, 0x00},
};

uint32_t pxe_palette_to_rgb32(uint8_t color_idx) {
    uint32_t r, g, b;
    if (color_idx < 16) {
        r = s_vga16[color_idx][0];
        g = s_vga16[color_idx][1];
        b = s_vga16[color_idx][2];
    } else if (color_idx < 32) {
        r = g = b = (uint32_t)(color_idx - 16) * 17u;
    } else {
        uint32_t v = (uint32_t)(color_idx - 32);
        r = (v % 6u) * 51u;
        g = ((v / 6u) % 6u) * 51u;
        b = ((v / 36u) % 6u) * 51u;
    }
    return (r << 16) | (g << 8) | b;
}

static uint8_t rgb32_to_pal8(uint32_t rgb32) {
    uint32_t r = ((rgb32 >> 16) & 0xFFu) * 5u / 255u;
    uint32_t g = ((rgb32 >> 8) & 0xFFu) * 5u / 255u;
    uint32_t b = (rgb32 & 0xFFu) * 5u / 255u;
    return (uint8_t)(32u + r + g * 6u + b * 36u);
}

void pxe_put_pixel(const pxe_win_surface_t* surf, int x, int y, uint32_t color) {
    if (!surf || !surf->pixels) return;
    if (x < 0 || y < 0 || x >= surf->width || y >= surf->height) return;
    if (color == PXE_COL_TRANSPARENT) return;

    if (surf->format == PXE_CANVAS_RGB32) {
        uint32_t rgb = (color <= 255u) ? pxe_palette_to_rgb32((uint8_t)color) : (color & 0x00FFFFFFu);
        uint32_t* row = (uint32_t*)((uint8_t*)surf->pixels + (size_t)y * (size_t)surf->pitch);
        row[x] = rgb;
    } else {
        uint8_t* row = (uint8_t*)surf->pixels + (size_t)y * (size_t)surf->pitch;
        row[x] = (uint8_t)(color & 0xFFu);
    }
}

void pxe_put_rgb32(const pxe_win_surface_t* surf, int x, int y, uint32_t rgb32) {
    if (!surf || !surf->pixels) return;
    if (x < 0 || y < 0 || x >= surf->width || y >= surf->height) return;

    if (surf->format == PXE_CANVAS_RGB32) {
        uint32_t* row = (uint32_t*)((uint8_t*)surf->pixels + (size_t)y * (size_t)surf->pitch);
        row[x] = rgb32 & 0x00FFFFFFu;
    } else {
        uint8_t* row = (uint8_t*)surf->pixels + (size_t)y * (size_t)surf->pitch;
        row[x] = rgb32_to_pal8(rgb32);
    }
}

void pxe_draw_hline(const pxe_win_surface_t* surf, int x, int y, int w, uint32_t color) {
    if (!surf || !surf->pixels || w <= 0 || color == PXE_COL_TRANSPARENT) return;
    if (y < 0 || y >= surf->height) return;
    if (x < 0) { w += x; x = 0; }
    if (x + w > surf->width) w = surf->width - x;
    if (w <= 0) return;

    if (surf->format == PXE_CANVAS_RGB32) {
        uint32_t rgb = (color <= 255u) ? pxe_palette_to_rgb32((uint8_t)color) : (color & 0x00FFFFFFu);
        uint32_t* row = (uint32_t*)((uint8_t*)surf->pixels + (size_t)y * (size_t)surf->pitch) + x;
        for (int i = 0; i < w; i++) row[i] = rgb;
    } else {
        uint8_t* row = (uint8_t*)surf->pixels + (size_t)y * (size_t)surf->pitch + x;
        memset(row, (int)(color & 0xFFu), (size_t)w);
    }
}

void pxe_draw_vline(const pxe_win_surface_t* surf, int x, int y, int h, uint32_t color) {
    if (!surf || !surf->pixels || h <= 0 || color == PXE_COL_TRANSPARENT) return;
    if (x < 0 || x >= surf->width) return;
    if (y < 0) { h += y; y = 0; }
    if (y + h > surf->height) h = surf->height - y;
    if (h <= 0) return;

    for (int row = 0; row < h; row++) {
        pxe_put_pixel(surf, x, y + row, color);
    }
}

void pxe_fill_rect(const pxe_win_surface_t* surf, int x, int y, int w, int h, uint32_t color) {
    if (!surf || !surf->pixels || w <= 0 || h <= 0 || color == PXE_COL_TRANSPARENT) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > surf->width) w = surf->width - x;
    if (y + h > surf->height) h = surf->height - y;
    if (w <= 0 || h <= 0) return;

    if (surf->format == PXE_CANVAS_RGB32) {
        uint32_t rgb = (color <= 255u) ? pxe_palette_to_rgb32((uint8_t)color) : (color & 0x00FFFFFFu);
        for (int ry = 0; ry < h; ry++) {
            uint32_t* row = (uint32_t*)((uint8_t*)surf->pixels + (size_t)(y + ry) * (size_t)surf->pitch) + x;
            for (int rx = 0; rx < w; rx++) row[rx] = rgb;
        }
    } else {
        uint8_t col8 = (uint8_t)(color & 0xFFu);
        for (int ry = 0; ry < h; ry++) {
            uint8_t* row = (uint8_t*)surf->pixels + (size_t)(y + ry) * (size_t)surf->pitch + x;
            memset(row, col8, (size_t)w);
        }
    }
}

void pxe_draw_rect(const pxe_win_surface_t* surf, int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    pxe_draw_hline(surf, x, y, w, color);
    if (h > 1) pxe_draw_hline(surf, x, y + h - 1, w, color);
    if (h > 2) {
        pxe_draw_vline(surf, x, y + 1, h - 2, color);
        if (w > 1) pxe_draw_vline(surf, x + w - 1, y + 1, h - 2, color);
    }
}

static int pxe_nkft_find_glyph(uint32_t cp) {
    if (cp < 0x80u || cp > 0xFFFFu) return -1;
    const pxe_nkft_header_t* hdr = (const pxe_nkft_header_t*)__pxe_get_cjk_font_table();
    if (!hdr || hdr->magic != NKFT_MAGIC || hdr->version != NKFT_VERSION ||
        hdr->glyph_count == 0u) {
        return -1;
    }
    const uint16_t* cps = (const uint16_t*)((const uint8_t*)hdr + hdr->cp_offset);
    uint32_t lo = 0u;
    uint32_t hi = hdr->glyph_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        uint16_t v = cps[mid];
        if (v == (uint16_t)cp) return (int)mid;
        if (v < (uint16_t)cp) lo = mid + 1u;
        else hi = mid;
    }
    return -1;
}

static void pxe_draw_missing_box(const pxe_win_surface_t* surf, int x, int y,
                                 int w, int h, uint32_t fg) {
    pxe_draw_hline(surf, x + 1, y + 1, w - 2, fg);
    pxe_draw_hline(surf, x + 1, y + h - 2, w - 2, fg);
    if (h > 4) {
        pxe_draw_vline(surf, x + 1, y + 2, h - 4, fg);
        pxe_draw_vline(surf, x + w - 2, y + 2, h - 4, fg);
    }
}

void pxe_draw_char(const pxe_win_surface_t* surf, int x, int y, char c, uint32_t fg) {
    const uint8_t* glyph = s_font_8x16[(unsigned char)c & 0x7Fu];
    for (int row = 0; row < 16; row++) {
        uint8_t line = glyph[row];
        if (!line) continue;
        for (int col = 0; col < 8; col++) {
            if (line & (0x80u >> col)) {
                pxe_put_pixel(surf, x + col, y + row, fg);
            }
        }
    }
}

static void pxe_draw_cjk_16(const pxe_win_surface_t* surf, int x, int y,
                            uint32_t cp, uint32_t fg) {
    int idx = pxe_nkft_find_glyph(cp);
    if (idx < 0) {
        pxe_draw_missing_box(surf, x, y, 16, 16, fg);
        return;
    }
    const pxe_nkft_header_t* hdr = (const pxe_nkft_header_t*)__pxe_get_cjk_font_table();
    const uint8_t* g = (const uint8_t*)hdr + hdr->g16_offset + (size_t)idx * 32u;
    for (int row = 0; row < 16; row++) {
        uint16_t bits = ((uint16_t)g[row * 2] << 8) | (uint16_t)g[row * 2 + 1];
        if (!bits) continue;
        for (int col = 0; col < 16; col++) {
            if (bits & (0x8000u >> col)) {
                pxe_put_pixel(surf, x + col, y + row, fg);
            }
        }
    }
}

static void pxe_draw_cjk_12(const pxe_win_surface_t* surf, int x, int y,
                            uint32_t cp, uint32_t fg) {
    int idx = pxe_nkft_find_glyph(cp);
    if (idx < 0) {
        pxe_draw_missing_box(surf, x, y, 12, 12, fg);
        return;
    }
    const pxe_nkft_header_t* hdr = (const pxe_nkft_header_t*)__pxe_get_cjk_font_table();
    const uint8_t* g = (const uint8_t*)hdr + hdr->g12_offset + (size_t)idx * 24u;
    for (int row = 0; row < 12; row++) {
        uint16_t bits = ((uint16_t)g[row * 2] << 8) | (uint16_t)g[row * 2 + 1];
        if (!bits) continue;
        for (int col = 0; col < 12; col++) {
            if (bits & (0x8000u >> col)) {
                pxe_put_pixel(surf, x + col, y + row, fg);
            }
        }
    }
}

void pxe_draw_codepoint(const pxe_win_surface_t* surf, int x, int y, uint32_t cp, uint32_t fg) {
    if (cp < 0x80u) {
        pxe_draw_char(surf, x, y, (char)cp, fg);
    } else {
        pxe_draw_cjk_16(surf, x, y, cp, fg);
    }
}

void pxe_draw_text(const pxe_win_surface_t* surf, int x, int y, const char* text, uint32_t fg) {
    if (!text) return;
    if (surf && surf->format == PXE_CANVAS_RGB32 && pxe_ttf_available()) {
        uint32_t rgb32 = (fg <= 255u) ? pxe_palette_to_rgb32((uint8_t)fg) : (fg & 0x00FFFFFFu);
        pxe_draw_text_ttf(surf, x, y, text, rgb32, 14, PXE_FONT_FLAG_CLEARTYPE);
        return;
    }
    int cx = x;
    while (*text) {
        uint32_t cp = utf8_decode_next(&text);
        if (cp == 0u) break;
        if (cp == '\n') {
            y += 16;
            cx = x;
            continue;
        }
        if (cp < 0x80u) {
            pxe_draw_char(surf, cx, y, (char)cp, fg);
            cx += 8;
        } else {
            pxe_draw_cjk_16(surf, cx, y, cp, fg);
            cx += 16;
        }
    }
}

static int pxe_line_has_non_ascii(const char* text) {
    if (!text) return 0;
    for (const char* p = text; *p && *p != '\n'; p++) {
        if ((unsigned char)*p >= 0x80u) return 1;
    }
    return 0;
}

void pxe_draw_text_small(const pxe_win_surface_t* surf, int x, int y, const char* text, uint32_t fg) {
    if (!text) return;
    if (surf && surf->format == PXE_CANVAS_RGB32 && pxe_ttf_available()) {
        uint32_t rgb32 = (fg <= 255u) ? pxe_palette_to_rgb32((uint8_t)fg) : (fg & 0x00FFFFFFu);
        pxe_draw_text_ttf(surf, x, y, text, rgb32, 12, PXE_FONT_FLAG_CLEARTYPE);
        return;
    }
    int cx = x;
    int row_cjk = pxe_line_has_non_ascii(text);
    while (*text) {
        uint32_t cp = utf8_decode_next(&text);
        if (cp == 0u) break;
        if (cp == '\n') {
            y += row_cjk ? 14 : 9;
            cx = x;
            row_cjk = pxe_line_has_non_ascii(text);
            continue;
        }
        if (cp < 0x80u) {
            int dy = row_cjk ? (y + 3) : y;
            const uint8_t* glyph = s_font_small[cp];
            for (int row = 0; row < 7; row++) {
                uint8_t line = glyph[row];
                if (!line) continue;
                for (int col = 0; col < 5; col++) {
                    if (line & (0x80u >> col)) {
                        pxe_put_pixel(surf, cx + col, dy + row, fg);
                    }
                }
            }
            cx += 6;
        } else {
            pxe_draw_cjk_12(surf, cx, y, cp, fg);
            cx += 12;
            row_cjk = 1;
        }
    }
}

int pxe_text_width(const char* text) {
    if (!text) return 0;
    if (__pxe_ttf_metrics_active && pxe_ttf_available()) {
        return pxe_text_width_ttf(text, 14, PXE_FONT_FLAG_CLEARTYPE);
    }
    int w = 0;
    while (*text) {
        uint32_t cp = utf8_decode_next(&text);
        if (cp == 0u) break;
        w += (cp < 0x80u) ? 8 : 16;
    }
    return w;
}

int pxe_text_width_small(const char* text) {
    if (!text) return 0;
    if (__pxe_ttf_metrics_active && pxe_ttf_available()) {
        return pxe_text_width_ttf(text, 12, PXE_FONT_FLAG_CLEARTYPE);
    }
    int w = 0;
    while (*text) {
        uint32_t cp = utf8_decode_next(&text);
        if (cp == 0u) break;
        w += (cp < 0x80u) ? 6 : 12;
    }
    return w;
}

/* =========================================================================
 * Neko theme aware Ring 3 controls (Neko Crystal plan §3.6)
 *
 * The active WM theme tier is reported through
 * pxe_basic_sysinfo_t.ui_theme_active.  Issuing a syscall for every single
 * widget would be wasteful, so the tier is cached and refreshed at most once
 * per ~100 ms (or immediately after pxe_ui_theme_invalidate()), which keeps
 * a theme switch made in the control panel visible to running applications.
 *
 * Modern rendering is only used when the active tier is not Classic AND the
 * canvas is truecolour (RGB32, i.e. not PAL8 / 8bpp).  In every other case
 * (Classic tier, PAL8 canvases) the original Mac Platinum widgets below are
 * rendered byte for byte unchanged.
 * All math is integer-only: gfx.c is also linked into Ring 0 applications
 * built with -mgeneral-regs-only.
 * ========================================================================= */

#define PXE_UI_THEME_TTL_TICKS    10u  /* pxe_get_ticks() = 10 ms per tick */
#define PXE_UI_THEME_PROBE_EVERY  8u   /* widget calls between tick probes */

/* Modern widget palette (0x00RRGGBB) */
#define PXE_UI_BTN_TOP            0x00FAFAFCu /* normal face, top row */
#define PXE_UI_BTN_BOTTOM         0x00EAEAF0u /* normal face, bottom row */
#define PXE_UI_BTN_HOVER          0x00EEF4FCu /* hover / highlight face */
#define PXE_UI_BTN_PRESSED        0x00DCE6F4u /* pressed face */
#define PXE_UI_BTN_OFF_TOP        0x00F2F2F5u /* disabled face, top row */
#define PXE_UI_BTN_OFF_BOTTOM     0x00E4E4E9u /* disabled face, bottom row */
#define PXE_UI_BTN_BORDER         0x00B8BCC8u
#define PXE_UI_BTN_BORDER_OFF     0x00CFD2DAu
#define PXE_UI_BTN_TEXT           0x001E1E28u
#define PXE_UI_BTN_TEXT_PRESSED   0x00141C2Au
#define PXE_UI_BTN_TEXT_OFF       0x00A2A5AFu

#define PXE_UI_BEVEL_BORDER       0x00C8CCD6u
#define PXE_UI_BEVEL_SURFACE      0x00F3F4F7u /* raised soft face */
#define PXE_UI_BEVEL_SURFACE_SINK 0x00F7F8FAu /* sunken soft face */
#define PXE_UI_BEVEL_GROOVE       0x00E8EAF0u
#define PXE_UI_BEVEL_GROOVE_SINK  0x00E4E6ECu

#define PXE_UI_SB_TRACK           0x00EEF0F4u
#define PXE_UI_SB_TRACK_BORDER    0x00E2E5EBu
#define PXE_UI_SB_THUMB           0x00C0C6D2u
#define PXE_UI_SB_THUMB_PRESSED   0x0098A2B4u
#define PXE_UI_SB_ARROW           0x006A6E7Au

/* Anti-aliased circular corner coverage (0..255) for 6px, 5px, 4px, and 3px radii.
 * All tables are symmetric in X and Y, so a single table serves all four corners. */
static const uint8_t s_round6_mask[36] = {
    0,   0,   14,  88,  176, 238,
    0,   64,  188, 250, 255, 255,
    14,  188, 255, 255, 255, 255,
    88,  250, 255, 255, 255, 255,
    176, 255, 255, 255, 255, 255,
    238, 255, 255, 255, 255, 255
};

static const uint8_t s_round5_mask[25] = {
    0,   16,  112, 206, 250,
    16,  156, 252, 255, 255,
    112, 252, 255, 255, 255,
    206, 255, 255, 255, 255,
    250, 255, 255, 255, 255
};

static const uint8_t s_round4_mask[16] = {
    0,   51,  176, 246,
    51,  246, 255, 255,
    176, 255, 255, 255,
    246, 255, 255, 255
};

static const uint8_t s_round3_mask[9] = {
    0,   149, 242,
    149, 255, 255,
    242, 255, 255
};

/* ---- cached theme tier probe ------------------------------------------ */

static uint32_t s_ui_theme_active = PXE_THEME_TIER_CLASSIC;
static uint64_t s_ui_theme_tick = 0;           /* pxe_get_ticks() at refresh */
static uint32_t s_ui_theme_calls = 0;          /* calls until next tick probe */
static int      s_ui_theme_valid = 0;

static void pxe_ui_theme_refresh(void) {
    pxe_basic_sysinfo_t info;
    if (pxe_sys_get_basic_info(&info) == 0) {
        s_ui_theme_active = (uint32_t)info.ui_theme_active;
    }
    s_ui_theme_valid = 1;
    s_ui_theme_tick = pxe_get_ticks();
    s_ui_theme_calls = PXE_UI_THEME_PROBE_EVERY;
}

uint32_t pxe_ui_theme_active(void) {
    if (!s_ui_theme_valid) {
        pxe_ui_theme_refresh();
        return s_ui_theme_active;
    }
    if (s_ui_theme_calls > 0u) s_ui_theme_calls--;
    if (s_ui_theme_calls != 0u) return s_ui_theme_active;

    /* Probe the clock only every PROBE_EVERY widget calls; refresh the tier
     * once the TTL elapsed (or immediately when ticks are unavailable). */
    s_ui_theme_calls = PXE_UI_THEME_PROBE_EVERY;
    uint64_t now = pxe_get_ticks();
    if (now == 0u || now < s_ui_theme_tick ||
        (now - s_ui_theme_tick) >= (uint64_t)PXE_UI_THEME_TTL_TICKS) {
        pxe_ui_theme_refresh();
    }
    return s_ui_theme_active;
}

void pxe_ui_theme_invalidate(void) {
    s_ui_theme_valid = 0;
    s_ui_theme_calls = 0;
}

/* Modern widgets: Neko tier on a truecolour canvas.  PAL8 (8bpp) windows and
 * non-RGB32 canvases always keep the classic Platinum look. */
static int pxe_ui_modern_widgets(const pxe_win_surface_t* surf) {
    if (!surf || !surf->pixels) return 0;
    if (surf->format != PXE_CANVAS_RGB32) return 0;
    return pxe_ui_theme_active() != PXE_THEME_TIER_CLASSIC;
}

int pxe_ui_is_modern(const pxe_win_surface_t* surf) {
    return pxe_ui_modern_widgets(surf);
}

int pxe_ui_is_crystal(const pxe_win_surface_t* surf) {
    if (!surf || !surf->pixels || surf->format != PXE_CANVAS_RGB32) return 0;
    return pxe_ui_theme_active() == PXE_THEME_TIER_NEKO_CRYSTAL;
}

uint32_t pxe_ui_window_bg(const pxe_win_surface_t* surf) {
    return pxe_ui_modern_widgets(surf) ? 0x00FFFFFFu : (uint32_t)PXE_COL_LIGHT_GRAY;
}

uint32_t pxe_ui_panel_bg(const pxe_win_surface_t* surf) {
    if (!pxe_ui_modern_widgets(surf)) return (uint32_t)PXE_COL_LIGHT_GRAY;
    return pxe_ui_is_crystal(surf) ? 0x00F4F7FCu : 0x00F6F7FAu;
}

uint32_t pxe_ui_border_col(const pxe_win_surface_t* surf) {
    if (!pxe_ui_modern_widgets(surf)) return (uint32_t)PXE_COL_DARK_GRAY;
    return pxe_ui_is_crystal(surf) ? 0x00C2D0E4u : 0x00D6DAE4u;
}

uint32_t pxe_ui_accent_col(const pxe_win_surface_t* surf) {
    if (!pxe_ui_modern_widgets(surf)) return (uint32_t)PXE_COL_DARK_BLUE;
    return pxe_ui_is_crystal(surf) ? 0x00307AE6u : 0x002B72D6u;
}

/* ---- integer colour / pixel helpers ----------------------------------- */

static inline uint32_t pxe_ui_blend_rgb(uint32_t dst, uint32_t src, uint32_t a) {
    if (a == 0u) return dst & 0x00FFFFFFu;
    if (a >= 255u) return src & 0x00FFFFFFu;
    uint32_t dr = (dst >> 16) & 0xFFu, dg = (dst >> 8) & 0xFFu, db = dst & 0xFFu;
    uint32_t sr = (src >> 16) & 0xFFu, sg = (src >> 8) & 0xFFu, sb = src & 0xFFu;
    uint32_t ia = 255u - a;
    uint32_t r = (sr * a + dr * ia + 127u) / 255u;
    uint32_t g = (sg * a + dg * ia + 127u) / 255u;
    uint32_t b = (sb * a + db * ia + 127u) / 255u;
    return (r << 16) | (g << 8) | b;
}

static void pxe_ui_blend_px(const pxe_win_surface_t* surf, int x, int y,
                            uint32_t rgb, uint32_t a) {
    if (!surf || !surf->pixels || surf->format != PXE_CANVAS_RGB32) return;
    if (x < 0 || y < 0 || x >= surf->width || y >= surf->height || a == 0u) return;
    uint32_t* row = (uint32_t*)((uint8_t*)surf->pixels + (size_t)y * (size_t)surf->pitch);
    row[x] = pxe_ui_blend_rgb(row[x], rgb, a);
}

static uint32_t pxe_ui_grad_color(uint32_t top, uint32_t bottom, int row, int h) {
    if (top == bottom || h <= 1 || row <= 0) return top;
    if (row >= h - 1) return bottom;
    int t = (row * 255) / (h - 1);
    int r0 = (int)((top >> 16) & 0xFFu), r1 = (int)((bottom >> 16) & 0xFFu);
    int g0 = (int)((top >> 8) & 0xFFu),  g1 = (int)((bottom >> 8) & 0xFFu);
    int b0 = (int)(top & 0xFFu),         b1 = (int)(bottom & 0xFFu);
    int r = r0 + ((r1 - r0) * t) / 255;
    int g = g0 + ((g1 - g0) * t) / 255;
    int b = b0 + ((b1 - b0) * t) / 255;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

/* Filled rounded rectangle with an optional vertical gradient.
 * radius: 0 (square), 3, 4, 5, or 6 pixels (anti-aliased corners).
 * round_bottom: 1 to round all four corners, 0 to round top corners only. */
static void pxe_ui_fill_rounded_ex(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                                   int radius, uint32_t c_top, uint32_t c_bottom,
                                   int round_bottom) {
    if (!surf || !surf->pixels || surf->format != PXE_CANVAS_RGB32) return;
    if (w <= 0 || h <= 0) return;
    if (radius > 6) radius = 6;
    if (radius < 3) radius = 0;
    while (radius >= 3 && (w <= radius * 2 || h <= radius + 1)) radius--;
    if (radius < 3) radius = 0;
    const uint8_t* mask = (radius == 6) ? s_round6_mask :
                          (radius == 5) ? s_round5_mask :
                          (radius == 4) ? s_round4_mask : s_round3_mask;

    for (int row = 0; row < h; row++) {
        int py = y + row;
        if (py < 0 || py >= surf->height) continue;
        uint32_t col = pxe_ui_grad_color(c_top, c_bottom, row, h);
        uint32_t* drow = (uint32_t*)((uint8_t*)surf->pixels + (size_t)py * (size_t)surf->pitch);
        int ly = radius;
        if (radius) {
            if (row < radius) ly = row;
            else if (round_bottom && (h - 1 - row) < radius) ly = h - 1 - row;
        }
        for (int cx = 0; cx < w; cx++) {
            int px = x + cx;
            if (px < 0 || px >= surf->width) continue;
            uint32_t cov = 255u;
            if (radius && ly < radius) {
                int lx = cx < radius ? cx : ((w - 1 - cx) < radius ? (w - 1 - cx) : radius);
                if (lx < radius) cov = mask[ly * radius + lx];
                if (cov == 0u) continue;
            }
            if (cov >= 255u) drow[px] = col;
            else drow[px] = pxe_ui_blend_rgb(drow[px], col, cov);
        }
    }
}

static void pxe_ui_fill_rounded(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                                int radius, uint32_t c_top, uint32_t c_bottom) {
    pxe_ui_fill_rounded_ex(surf, x, y, w, h, radius, c_top, c_bottom, 1);
}

/* Rounded box: 1px border (#border_rgb) + inset vertical gradient fill.
 * Falls back to a crisp rectangular box when the rectangle is too small. */
static void pxe_ui_round_border_fill_r(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                                       int outer_r, uint32_t border_rgb,
                                       uint32_t fill_top, uint32_t fill_bottom) {
    if (w < 2 || h < 2) return;
    if (w < 10 || h < 10 || outer_r < 3) {
        pxe_ui_fill_rounded(surf, x, y, w, h, 0, border_rgb, border_rgb);
        if (w > 2 && h > 2) {
            pxe_ui_fill_rounded(surf, x + 1, y + 1, w - 2, h - 2, 0, fill_top, fill_bottom);
        }
        return;
    }
    int r = outer_r;
    if (r > 6) r = 6;
    while (r > 3 && (w <= r * 2 + 2 || h <= r * 2 + 2)) r--;
    pxe_ui_fill_rounded(surf, x, y, w, h, r, border_rgb, border_rgb);
    pxe_ui_fill_rounded(surf, x + 1, y + 1, w - 2, h - 2, r - 1, fill_top, fill_bottom);
}

static void pxe_ui_round_border_fill(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                                     uint32_t border_rgb, uint32_t fill_top, uint32_t fill_bottom) {
    pxe_ui_round_border_fill_r(surf, x, y, w, h, 4, border_rgb, fill_top, fill_bottom);
}

/* 1px soft inner line at row `y`, inset `inset` px on both sides (inside the arcs). */
static void pxe_ui_inner_top_line(const pxe_win_surface_t* surf, int x, int y, int w,
                                  uint32_t rgb, uint32_t alpha) {
    int inset = (w >= 14) ? 5 : 4;
    if (w < inset * 2 + 2) return;
    for (int px = x + inset; px < x + w - inset; px++) {
        pxe_ui_blend_px(surf, px, y, rgb, alpha);
    }
}

/* Subtle glossy crystal upper-half sheen for Neko Crystal buttons. */
static void pxe_ui_crystal_gloss(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                                 uint32_t top_alpha, uint32_t mid_alpha) {
    if (!surf || surf->format != PXE_CANVAS_RGB32 || w < 12 || h < 12) return;
    int half_h = (h - 2) / 2;
    if (half_h < 2) return;
    for (int row = 0; row < half_h; row++) {
        int py = y + 1 + row;
        if (py < 0 || py >= surf->height) continue;
        uint32_t a = top_alpha - ((top_alpha - mid_alpha) * (uint32_t)row) / (uint32_t)half_h;
        int inset = (row == 0) ? 4 : (row == 1 ? 3 : 2);
        if (w <= inset * 2) continue;
        for (int px = x + inset; px < x + w - inset; px++) {
            pxe_ui_blend_px(surf, px, py, 0x00FFFFFFu, a);
        }
    }
}

/* ---- modern button ---------------------------------------------------- */

/* Clip a UTF-8 label to fit within max_px using the active TTF font metrics,
 * appending "..." when truncated.  Guarantees dst is NUL-terminated. */
static const char* pxe_clip_label_ttf(const char* src, int max_px,
                                      int size_px, uint32_t flags,
                                      char* dst, size_t dst_cap) {
    if (!src || !src[0] || !dst || dst_cap == 0u) return src;
    if (max_px <= 0) {
        dst[0] = '\0';
        return dst;
    }
    if (pxe_text_width_ttf(src, size_px, flags) <= max_px) {
        return src;
    }
    int ell_w = pxe_text_width_ttf("...", size_px, flags);
    if (ell_w > max_px || dst_cap <= 4u) {
        dst[0] = '\0';
        return dst;
    }
    size_t best_len = 0u;
    const char* p = src;
    char tmp[160];
    while (*p) {
        const char* prev = p;
        uint32_t cp = utf8_decode_next(&p);
        if (cp == 0u) break;
        size_t nlen = (size_t)(p - src);
        if (nlen + 4u > dst_cap || nlen + 4u > sizeof(tmp)) break;
        memcpy(tmp, src, nlen);
        tmp[nlen] = '.';
        tmp[nlen + 1u] = '.';
        tmp[nlen + 2u] = '.';
        tmp[nlen + 3u] = '\0';
        if (pxe_text_width_ttf(tmp, size_px, flags) > max_px) {
            break;
        }
        best_len = nlen;
        (void)prev;
    }
    if (best_len > 0u) memcpy(dst, src, best_len);
    dst[best_len] = '.';
    dst[best_len + 1u] = '.';
    dst[best_len + 2u] = '.';
    dst[best_len + 3u] = '\0';
    return dst;
}

static void pxe_draw_button_modern(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                                   const char* label, uint32_t state, int enabled) {
    int pressed = (state & PXE_BTN_STATE_PRESSED) != 0u;
    int hover = (state & PXE_BTN_STATE_HOVER) != 0u;
    int crystal = pxe_ui_is_crystal(surf);
    int r = crystal ? 6 : 4;

    uint32_t fill_top, fill_bottom, border, text_rgb;
    if (!enabled) {
        fill_top = PXE_UI_BTN_OFF_TOP;
        fill_bottom = PXE_UI_BTN_OFF_BOTTOM;
        border = PXE_UI_BTN_BORDER_OFF;
        text_rgb = PXE_UI_BTN_TEXT_OFF;
    } else if (pressed) {
        fill_top = crystal ? 0x00D0E2F8u : PXE_UI_BTN_PRESSED;
        fill_bottom = crystal ? 0x00E0EEFCu : PXE_UI_BTN_PRESSED;
        border = crystal ? 0x0078A4DCu : PXE_UI_BTN_BORDER;
        text_rgb = PXE_UI_BTN_TEXT_PRESSED;
    } else if (hover) {
        fill_top = crystal ? 0x00F6FAFFu : PXE_UI_BTN_HOVER;
        fill_bottom = crystal ? 0x00DCEBFCu : PXE_UI_BTN_HOVER;
        border = crystal ? 0x007CA8E4u : PXE_UI_BTN_BORDER;
        text_rgb = PXE_UI_BTN_TEXT;
    } else {
        fill_top = crystal ? 0x00FFFFFFu : PXE_UI_BTN_TOP;
        fill_bottom = crystal ? 0x00E4ECF8u : PXE_UI_BTN_BOTTOM;
        border = crystal ? 0x00A6B8D4u : PXE_UI_BTN_BORDER;
        text_rgb = PXE_UI_BTN_TEXT;
    }

    pxe_ui_round_border_fill_r(surf, x, y, w, h, r, border, fill_top, fill_bottom);

    /* Top 1px soft inner highlight + Crystal upper-half gloss. */
    if (h >= 8) {
        if (!enabled) {
            pxe_ui_inner_top_line(surf, x, y + 1, w, 0x00FFFFFFu, 90u);
        } else if (pressed) {
            pxe_ui_inner_top_line(surf, x, y + 1, w, 0x00000000u, 22u);
        } else {
            if (crystal) {
                pxe_ui_crystal_gloss(surf, x, y, w, h, hover ? 165u : 135u, 24u);
            }
            pxe_ui_inner_top_line(surf, x, y + 1, w, 0x00FFFFFFu, crystal ? 220u : (hover ? 200u : 170u));
        }
    }

    if (!label || !label[0]) return;

    int off = pressed ? 1 : 0;
    int max_w = w - 8;
    if (max_w <= 0) return;
    char clip_buf[160];
    if (__pxe_ttf_metrics_active && pxe_ttf_available()) {
        const int size_px = 14;
        const uint32_t flags = PXE_FONT_FLAG_CLEARTYPE;
        const char* draw_lbl = pxe_clip_label_ttf(label, max_w, size_px, flags,
                                                  clip_buf, sizeof(clip_buf));
        int tw = pxe_text_width_ttf(draw_lbl, size_px, flags);
        int tx = x + (w - tw) / 2 + off;
        if (tx < x + 4) tx = x + 4;
        int ty = y + (h - size_px) / 2 + off;
        pxe_draw_text_ttf(surf, tx, ty, draw_lbl, text_rgb, size_px, flags);
    } else {
        const char* draw_lbl = label;
        int tw = pxe_text_width(draw_lbl);
        if (tw > max_w) {
            utf8_clip_by_pixels(label, max_w, 0, clip_buf, sizeof(clip_buf));
            draw_lbl = clip_buf;
            tw = pxe_text_width(draw_lbl);
        }
        int tx = x + (w - tw) / 2 + off;
        if (tx < x + 4) tx = x + 4;
        int ty = y + (h - 16) / 2 + off;
        pxe_draw_text(surf, tx, ty, draw_lbl, text_rgb);
    }
}

/* ---- modern bevel / panel box ----------------------------------------- */

static uint32_t pxe_ui_bevel_surface(const pxe_win_surface_t* surf, uint32_t fill_col, int sunken) {
    if (fill_col == PXE_COL_TRANSPARENT) {
        return sunken ? 0x00FFFFFFu : (pxe_ui_is_crystal(surf) ? 0x00F6F9FEu : 0x00F7F8FAu);
    }
    uint32_t rgb = (fill_col <= 255u) ? pxe_palette_to_rgb32((uint8_t)fill_col)
                                      : (fill_col & 0x00FFFFFFu);
    /* Soften classic Platinum greys into crisp modern light/white surfaces;
     * explicit custom RGB colours chosen by applications are preserved. */
    if (rgb == 0x00C0C0C0u) {
        return sunken ? 0x00F7F8FAu : (pxe_ui_is_crystal(surf) ? 0x00F4F8FDu : 0x00F5F6F9u);
    }
    if (rgb == 0x00808080u) return sunken ? PXE_UI_BEVEL_GROOVE_SINK : PXE_UI_BEVEL_GROOVE;
    if (rgb == 0x000000FFu) return pxe_ui_accent_col(surf);
    if (rgb == 0x00000080u) return pxe_ui_is_crystal(surf) ? 0x002464C8u : 0x00225DB8u;
    return rgb;
}

static void pxe_draw_bevel_box_modern(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                                      int sunken, uint32_t fill_col) {
    int crystal = pxe_ui_is_crystal(surf);
    uint32_t rgb = pxe_ui_bevel_surface(surf, fill_col, sunken);
    int r = (crystal && !sunken && w >= 20 && h >= 16) ? 6 : 4;
    uint32_t border = crystal ? 0x00B8C6DCu : PXE_UI_BEVEL_BORDER;
    if (!sunken && (fill_col == PXE_COL_BLUE || fill_col == PXE_COL_DARK_BLUE)) {
        border = crystal ? 0x00205BB8u : 0x002058B0u;
        uint32_t top_c = crystal ? 0x005096F2u : rgb;
        uint32_t bot_c = crystal ? 0x00266CD4u : rgb;
        pxe_ui_round_border_fill_r(surf, x, y, w, h, r, border, top_c, bot_c);
        if (crystal) pxe_ui_crystal_gloss(surf, x, y, w, h, 100u, 15u);
        return;
    }
    pxe_ui_round_border_fill_r(surf, x, y, w, h, r, border, rgb, rgb);
    if (w >= 12 && h >= 8) {
        if (sunken) {
            pxe_ui_inner_top_line(surf, x, y + 1, w, 0x00000000u, 16u);
        } else {
            pxe_ui_inner_top_line(surf, x, y + 1, w, 0x00FFFFFFu, 130u);
        }
    }
}

void pxe_draw_tab(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                  const char* label, int active) {
    if (!surf || w < 8 || h < 10) return;
    if (!pxe_ui_modern_widgets(surf)) {
        if (active) {
            pxe_fill_rect(surf, x, y, w, h + 1, PXE_COL_WHITE);
            pxe_draw_hline(surf, x, y, w, PXE_COL_BLACK);
            pxe_draw_vline(surf, x, y, h, PXE_COL_BLACK);
            pxe_draw_vline(surf, x + w - 1, y, h, PXE_COL_BLACK);
        } else {
            pxe_draw_bevel_box(surf, x, y + 2, w, h - 2, 0, PXE_COL_LIGHT_GRAY);
        }
        if (label && label[0]) {
            int tw = pxe_text_width(label);
            int tx = x + (w - tw) / 2;
            int ty = y + (active ? 3 : 4);
            pxe_draw_text(surf, tx, ty, label, active ? PXE_COL_DARK_BLUE : PXE_COL_BLACK);
        }
        return;
    }
    int crystal = pxe_ui_is_crystal(surf);
    int r = crystal ? 6 : 4;
    uint32_t border = pxe_ui_border_col(surf);
    uint32_t accent = pxe_ui_accent_col(surf);
    if (active) {
        pxe_ui_fill_rounded_ex(surf, x, y, w, h + 1, r, border, border, 0);
        pxe_ui_fill_rounded_ex(surf, x + 1, y + 1, w - 2, h, r - 1, 0x00FFFFFFu, 0x00FFFFFFu, 0);
        /* Crisp 2px top accent bar inside rounded active tab */
        if (w > r * 2) {
            pxe_fill_rect(surf, x + r, y + 1, w - r * 2, 2, accent);
        }
    } else {
        uint32_t top_c = crystal ? 0x00EEF3FAu : 0x00EDF0F5u;
        uint32_t bot_c = crystal ? 0x00E2E9F4u : 0x00E6E9F0u;
        pxe_ui_fill_rounded_ex(surf, x, y + 2, w, h - 2, r, border, border, 0);
        pxe_ui_fill_rounded_ex(surf, x + 1, y + 3, w - 2, h - 3, r - 1, top_c, bot_c, 0);
    }
    if (label && label[0]) {
        uint32_t fg = active ? accent : 0x003A3E4Au;
        if (__pxe_ttf_metrics_active && pxe_ttf_available()) {
            uint32_t flags = PXE_FONT_FLAG_CLEARTYPE | (active ? PXE_FONT_FLAG_BOLD : 0u);
            int tw = pxe_text_width_ttf(label, 13, flags);
            int tx = x + (w - tw) / 2;
            int ty = y + (h - 13) / 2 + (active ? 0 : 1);
            pxe_draw_text_ttf(surf, tx, ty, label, fg, 13, flags);
        } else {
            int tw = pxe_text_width(label);
            pxe_draw_text(surf, x + (w - tw) / 2, y + (active ? 3 : 4), label, fg);
        }
    }
}

void pxe_draw_choice_btn(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                         const char* label, int active, int small) {
    if (!surf || w < 4 || h < 4) return;
    if (!pxe_ui_modern_widgets(surf)) {
        pxe_draw_bevel_box(surf, x, y, w, h, 0, active ? PXE_COL_BLUE : PXE_COL_LIGHT_GRAY);
        if (label && label[0] && w > 8) {
            int max_w = w - 8;
            char clip_buf[160];
            const char* draw_lbl = label;
            int tw = small ? pxe_text_width_small(draw_lbl) : pxe_text_width(draw_lbl);
            if (tw > max_w) {
                utf8_clip_by_pixels(label, max_w, small, clip_buf, sizeof(clip_buf));
                draw_lbl = clip_buf;
                tw = small ? pxe_text_width_small(draw_lbl) : pxe_text_width(draw_lbl);
            }
            int th = small ? 12 : 16;
            int tx = x + (w - tw) / 2;
            if (tx < x + 4) tx = x + 4;
            int ty = y + (h - th) / 2;
            if (small) pxe_draw_text_small(surf, tx, ty, draw_lbl, active ? PXE_COL_WHITE : PXE_COL_BLACK);
            else pxe_draw_text(surf, tx, ty, draw_lbl, active ? PXE_COL_WHITE : PXE_COL_BLACK);
        }
        return;
    }
    int crystal = pxe_ui_is_crystal(surf);
    int r = crystal ? 6 : 4;
    if (active) {
        uint32_t border = crystal ? 0x001E5AB8u : 0x00225CB8u;
        uint32_t top_c = crystal ? 0x005298F4u : 0x00347AE0u;
        uint32_t bot_c = crystal ? 0x00266AD2u : 0x002466C8u;
        pxe_ui_round_border_fill_r(surf, x, y, w, h, r, border, top_c, bot_c);
        if (crystal) pxe_ui_crystal_gloss(surf, x, y, w, h, 110u, 18u);
        pxe_ui_inner_top_line(surf, x, y + 1, w, 0x00FFFFFFu, 90u);
    } else {
        uint32_t border = crystal ? 0x00A6B8D4u : PXE_UI_BTN_BORDER;
        uint32_t top_c = crystal ? 0x00FFFFFFu : PXE_UI_BTN_TOP;
        uint32_t bot_c = crystal ? 0x00E6EEF9u : PXE_UI_BTN_BOTTOM;
        pxe_ui_round_border_fill_r(surf, x, y, w, h, r, border, top_c, bot_c);
        if (crystal) pxe_ui_crystal_gloss(surf, x, y, w, h, 130u, 20u);
        pxe_ui_inner_top_line(surf, x, y + 1, w, 0x00FFFFFFu, 190u);
    }
    if (label && label[0] && w > 8) {
        uint32_t fg = active ? 0x00FFFFFFu : PXE_UI_BTN_TEXT;
        int max_w = w - 8;
        char clip_buf[160];
        if (__pxe_ttf_metrics_active && pxe_ttf_available()) {
            int fpx = small ? 12 : 14;
            uint32_t flags = PXE_FONT_FLAG_CLEARTYPE;
            const char* draw_lbl = pxe_clip_label_ttf(label, max_w, fpx, flags,
                                                      clip_buf, sizeof(clip_buf));
            int tw = pxe_text_width_ttf(draw_lbl, fpx, flags);
            int tx = x + (w - tw) / 2;
            if (tx < x + 4) tx = x + 4;
            int ty = y + (h - fpx) / 2;
            pxe_draw_text_ttf(surf, tx, ty, draw_lbl, fg, fpx, flags);
        } else {
            const char* draw_lbl = label;
            int tw = small ? pxe_text_width_small(draw_lbl) : pxe_text_width(draw_lbl);
            if (tw > max_w) {
                utf8_clip_by_pixels(label, max_w, small, clip_buf, sizeof(clip_buf));
                draw_lbl = clip_buf;
                tw = small ? pxe_text_width_small(draw_lbl) : pxe_text_width(draw_lbl);
            }
            int th = small ? 12 : 16;
            int tx = x + (w - tw) / 2;
            if (tx < x + 4) tx = x + 4;
            int ty = y + (h - th) / 2;
            if (small) pxe_draw_text_small(surf, tx, ty, draw_lbl, fg);
            else pxe_draw_text(surf, tx, ty, draw_lbl, fg);
        }
    }
}

/* ---- modern scrollbar -------------------------------------------------- */

static void pxe_draw_scrollbar_modern(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                                      int offset, int visible_rows, int total_rows,
                                      int thumb_pressed) {
    if (!surf || !surf->pixels || surf->format != PXE_CANVAS_RGB32) return;
    if (w < 10 || h < 34) return;

    int btn_h = 14; /* kept identical to the classic geometry for hit-testing */
    int track_y = y + btn_h;
    int track_bot = y + h - btn_h;
    int track_h = track_bot - track_y;
    if (track_h <= 0) return;

    /* Soft track with a faint 1px outline so it stays visible on light faces */
    if (w >= 10 && track_h >= 10) {
        pxe_ui_round_border_fill(surf, x, track_y, w, track_h, PXE_UI_SB_TRACK_BORDER,
                                 PXE_UI_SB_TRACK, PXE_UI_SB_TRACK);
    } else {
        pxe_ui_fill_rounded(surf, x, track_y, w, track_h, 0,
                            PXE_UI_SB_TRACK, PXE_UI_SB_TRACK);
    }

    /* Thin chevron arrow cues */
    int cx = x + w / 2;
    int uy = y + 6;
    for (int i = 0; i < 4; i++) {
        pxe_ui_blend_px(surf, cx - i, uy + i, PXE_UI_SB_ARROW, 255u);
        pxe_ui_blend_px(surf, cx + i, uy + i, PXE_UI_SB_ARROW, 255u);
    }
    int dy = y + h - btn_h + 5;
    for (int i = 0; i < 4; i++) {
        pxe_ui_blend_px(surf, cx - i, dy + 3 - i, PXE_UI_SB_ARROW, 255u);
        pxe_ui_blend_px(surf, cx + i, dy + 3 - i, PXE_UI_SB_ARROW, 255u);
    }

    if (total_rows > visible_rows && visible_rows > 0 && track_h > 12) {
        int thumb_h = (track_h * visible_rows) / total_rows;
        if (thumb_h < 12) thumb_h = 12;
        if (thumb_h > track_h) thumb_h = track_h;
        int max_scroll = total_rows - visible_rows;
        if (offset < 0) offset = 0;
        if (offset > max_scroll) offset = max_scroll;
        int thumb_y = track_y + (offset * (track_h - thumb_h)) / max_scroll;

        uint32_t tc = thumb_pressed ? PXE_UI_SB_THUMB_PRESSED : PXE_UI_SB_THUMB;
        int inset = (w >= 14) ? 2 : 1;
        int tw = w - 2 * inset;
        int tr = (tw > 8 && thumb_h > 8) ? 3 : 0;
        pxe_ui_fill_rounded(surf, x + inset, thumb_y, tw, thumb_h, tr, tc, tc);
        if (tr == 3 && tw >= 10) {
            for (int px = x + inset + 3; px < x + inset + tw - 3; px++) {
                pxe_ui_blend_px(surf, px, thumb_y + 1, 0x00FFFFFFu, 70u);
            }
        }
    }
}

/* ---- public widget entry points --------------------------------------- */

void pxe_draw_bevel_box(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                        int sunken, uint32_t fill_col) {
    if (w < 2 || h < 2) return;
    if (pxe_ui_modern_widgets(surf)) {
        pxe_draw_bevel_box_modern(surf, x, y, w, h, sunken, fill_col);
        return;
    }
    if (fill_col != PXE_COL_TRANSPARENT) {
        pxe_fill_rect(surf, x, y, w, h, fill_col);
    }
    uint32_t tl = sunken ? PXE_COL_DARK_GRAY : PXE_COL_WHITE;
    uint32_t br = sunken ? PXE_COL_WHITE : PXE_COL_BLACK;
    pxe_draw_hline(surf, x, y, w, tl);
    pxe_draw_vline(surf, x, y, h, tl);
    pxe_draw_hline(surf, x, y + h - 1, w, br);
    pxe_draw_vline(surf, x + w - 1, y, h, br);
    if (!sunken && w > 4 && h > 4) {
        pxe_draw_hline(surf, x + 1, y + h - 2, w - 2, PXE_COL_DARK_GRAY);
        pxe_draw_vline(surf, x + w - 2, y + 1, h - 2, PXE_COL_DARK_GRAY);
    }
}

void pxe_draw_button(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                     const char* label, int pressed, int enabled) {
    if (w < 4 || h < 4) return;
    if (pxe_ui_modern_widgets(surf)) {
        pxe_draw_button_modern(surf, x, y, w, h, label,
                               pressed ? PXE_BTN_STATE_PRESSED : PXE_BTN_STATE_NORMAL,
                               enabled);
        return;
    }
    pxe_fill_rect(surf, x, y, w, h, pressed ? PXE_COL_DARK_GRAY : PXE_COL_LIGHT_GRAY);
    if (pressed) {
        pxe_draw_hline(surf, x, y, w, PXE_COL_BLACK);
        pxe_draw_vline(surf, x, y, h, PXE_COL_BLACK);
        pxe_draw_hline(surf, x, y + h - 1, w, PXE_COL_WHITE);
        pxe_draw_vline(surf, x + w - 1, y, h, PXE_COL_WHITE);
    } else {
        pxe_draw_bevel_box(surf, x, y, w, h, 0, PXE_COL_TRANSPARENT);
    }

    if (label && label[0] && w > 8) {
        int max_w = w - 8;
        char clip_buf[160];
        const char* draw_lbl = label;
        int tw = pxe_text_width(draw_lbl);
        if (tw > max_w) {
            utf8_clip_by_pixels(label, max_w, 0, clip_buf, sizeof(clip_buf));
            draw_lbl = clip_buf;
            tw = pxe_text_width(draw_lbl);
        }
        int tx = x + (w - tw) / 2 + (pressed ? 1 : 0);
        if (tx < x + 4) tx = x + 4;
        int ty = y + (h - 16) / 2 + (pressed ? 1 : 0);
        uint32_t fg = !enabled ? PXE_COL_DARK_GRAY : (pressed ? PXE_COL_WHITE : PXE_COL_BLACK);
        pxe_draw_text(surf, tx, ty, draw_lbl, fg);
    }
}

void pxe_draw_button_ex(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                        const char* label, uint32_t state, int enabled) {
    if (w < 4 || h < 4) return;
    if (pxe_ui_modern_widgets(surf)) {
        pxe_draw_button_modern(surf, x, y, w, h, label, state, enabled);
        return;
    }
    pxe_draw_button(surf, x, y, w, h, label,
                    (state & PXE_BTN_STATE_PRESSED) ? 1 : 0, enabled);
}

void pxe_draw_scrollbar(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                        int offset, int visible_rows, int total_rows) {
    if (!surf || w < 10 || h < 34) return;
    if (pxe_ui_modern_widgets(surf)) {
        pxe_draw_scrollbar_modern(surf, x, y, w, h, offset, visible_rows, total_rows, 0);
        return;
    }

    int btn_h = 14;
    int track_y = y + btn_h;
    int track_bot = y + h - btn_h;
    int track_h = track_bot - track_y;

    /* Up button */
    pxe_draw_bevel_box(surf, x, y, w, btn_h, 0, PXE_COL_LIGHT_GRAY);
    int cx = x + w / 2;
    int uy = y + 5;
    pxe_put_pixel(surf, cx, uy, PXE_COL_BLACK);
    pxe_draw_hline(surf, cx - 1, uy + 1, 3, PXE_COL_BLACK);
    pxe_draw_hline(surf, cx - 2, uy + 2, 5, PXE_COL_BLACK);
    pxe_draw_hline(surf, cx - 3, uy + 3, 7, PXE_COL_BLACK);

    /* Down button */
    int dby = y + h - btn_h;
    pxe_draw_bevel_box(surf, x, dby, w, btn_h, 0, PXE_COL_LIGHT_GRAY);
    int dy = dby + 5;
    pxe_draw_hline(surf, cx - 3, dy, 7, PXE_COL_BLACK);
    pxe_draw_hline(surf, cx - 2, dy + 1, 5, PXE_COL_BLACK);
    pxe_draw_hline(surf, cx - 1, dy + 2, 3, PXE_COL_BLACK);
    pxe_put_pixel(surf, cx, dy + 3, PXE_COL_BLACK);

    /* Dithered track */
    for (int py = track_y; py < track_bot; py++) {
        for (int px = x; px < x + w; px++) {
            pxe_put_pixel(surf, px, py, ((px + py) & 1) ? PXE_COL_WHITE : PXE_COL_LIGHT_GRAY);
        }
    }
    pxe_draw_vline(surf, x, track_y, track_h, PXE_COL_DARK_GRAY);
    pxe_draw_vline(surf, x + w - 1, track_y, track_h, PXE_COL_WHITE);

    if (total_rows > visible_rows && visible_rows > 0 && track_h > 12) {
        int thumb_h = (track_h * visible_rows) / total_rows;
        if (thumb_h < 12) thumb_h = 12;
        if (thumb_h > track_h) thumb_h = track_h;
        int max_scroll = total_rows - visible_rows;
        if (offset < 0) offset = 0;
        if (offset > max_scroll) offset = max_scroll;
        int thumb_y = track_y + (offset * (track_h - thumb_h)) / max_scroll;
        pxe_draw_bevel_box(surf, x + 1, thumb_y, w - 2, thumb_h, 0, PXE_COL_LIGHT_GRAY);
    }
}

void pxe_draw_scrollbar_ex(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                           int offset, int visible_rows, int total_rows,
                           int thumb_pressed) {
    if (!surf || w < 10 || h < 34) return;
    if (pxe_ui_modern_widgets(surf)) {
        pxe_draw_scrollbar_modern(surf, x, y, w, h, offset, visible_rows, total_rows,
                                  thumb_pressed);
        return;
    }
    pxe_draw_scrollbar(surf, x, y, w, h, offset, visible_rows, total_rows);
}
