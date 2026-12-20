#ifndef _PXE_THEME_H
#define _PXE_THEME_H

#include "abi.h"

/*
 * Pixel Neko OS — Ring 3 theme (.pth) library (Phase 4, Neko Crystal plan §5)
 *
 * UTF-8 INI theme files are parsed and serialized entirely in userland; the
 * kernel only ever receives validated binary pxe_theme_desc_t descriptors.
 *
 * The constants below are owned by <pxe/abi.h>.  The guarded fallbacks keep
 * this header self-contained while the ABI additions land; when abi.h already
 * defines them the identical values are used and the fallbacks vanish.
 */
#ifndef PXE_SOUND_WAV
#define PXE_SOUND_WAV              PXE_THEME_SOUND_WAV
#define PXE_SOUND_BEEPER           PXE_THEME_SOUND_BEEPER
#define PXE_SOUND_SILENT           PXE_THEME_SOUND_SILENT
#endif

#ifndef PXE_FONT_AA_BITMAP
#define PXE_FONT_AA_BITMAP         0u
#define PXE_FONT_AA_GRAYSCALE      1u
#define PXE_FONT_AA_CLEARTYPE_RGB  2u
#define PXE_FONT_AA_CLEARTYPE_BGR  3u
#endif

#ifndef PXE_DESKTOP_MODE_COLOR
#define PXE_DESKTOP_MODE_COLOR     PXE_THEME_DESKTOP_COLOR
#define PXE_DESKTOP_MODE_WALLPAPER PXE_THEME_DESKTOP_WALLPAPER
#endif

#ifndef PXE_THEME_PREVIEW_BEGIN
#define PXE_THEME_PREVIEW_BEGIN    0u
#define PXE_THEME_PREVIEW_SET      1u
#define PXE_THEME_COMMIT           2u
#define PXE_THEME_REVERT           3u
#define PXE_THEME_APPLY            4u
#define PXE_THEME_GET_CURRENT      5u
#endif

#ifndef PXE_THEME_RC_OK
#define PXE_THEME_RC_OK                  0
#define PXE_THEME_RC_CRYSTAL_UNAVAILABLE 1
#define PXE_THEME_RC_READONLY_FALLBACK   2
#define PXE_THEME_RC_ERR_BUSY           -1
#define PXE_THEME_RC_ERR_INVALID        -2
#define PXE_THEME_RC_ERR_NO_SESSION     -3
#define PXE_THEME_RC_ERR_SHUTDOWN       -4
#endif

/* Kernel theme session ABI (also declared in <pxe/sys.h>). */
int pxe_theme_ctl(uint32_t op, const pxe_theme_desc_t* desc, const char* theme_path);
int pxe_theme_get_current(pxe_theme_desc_t* out_desc, char* out_path, uint32_t out_path_cap);

/* ---------------------------------------------------------------------- */
/* Limits (Neko Crystal plan §5.2 / §5.3 / §5.6)                           */
/* ---------------------------------------------------------------------- */
#define PXE_THEME_FILE_MAX     16384u  /* .pth files larger than 16 KiB are rejected */
#define PXE_THEME_LINE_MAX     320     /* max bytes per INI line */
#define PXE_THEME_SCAN_MAX     64      /* max entries listed by the scanner */
#define PXE_THEME_NAME_CHARS   48      /* max Unicode code points in a theme name */
#define PXE_THEME_NAME_BYTES   159     /* max UTF-8 bytes in a theme name */
#define PXE_THEME_PATH_MAX     256
#define PXE_THEME_BUILTIN_COUNT 3u

/* Return codes for parse / validate / name helpers. */
#define PXE_THEME_OK               0
#define PXE_THEME_ERR_IO          -1   /* file missing / read error */
#define PXE_THEME_ERR_TOO_LARGE   -2   /* file exceeds PXE_THEME_FILE_MAX */
#define PXE_THEME_ERR_SYNTAX      -3   /* malformed INI line */
#define PXE_THEME_ERR_FORMAT      -4   /* unsupported format version */
#define PXE_THEME_ERR_VALUE       -5   /* invalid value / enum / colour */
#define PXE_THEME_ERR_NAME        -6   /* invalid theme name */
#define PXE_THEME_ERR_DESC        -7   /* binary descriptor failed validation */

/* Theme-name validation codes. */
#define PXE_THEME_NAME_OK          0
#define PXE_THEME_NAME_EMPTY      -1
#define PXE_THEME_NAME_TOO_LONG   -2
#define PXE_THEME_NAME_BAD_CHAR   -3

/* Scan item kinds. */
#define PXE_THEME_ITEM_BUILTIN  0u  /* one of the three built-in themes (read-only) */
#define PXE_THEME_ITEM_USER     1u  /* parsed user theme */
#define PXE_THEME_ITEM_BROKEN   2u  /* unreadable / invalid .pth (gray error entry) */

typedef struct {
    int  line;                    /* 1-based line number, 0 = file-level error */
    char message[112];            /* human readable reason (UTF-8, ASCII text) */
} pxe_theme_error_t;

typedef struct {
    char  name[PXE_THEME_NAME_BYTES + 1]; /* display name (desc.theme_name or fallback) */
    char  path[PXE_THEME_PATH_MAX];       /* full path X:\system\themes\<file>.pth */
    uint8_t kind;                         /* PXE_THEME_ITEM_* */
    uint8_t builtin;                      /* 1 = built-in file name (read-only) */
    uint8_t valid;                        /* 1 = desc populated (valid parsed theme) */
    uint8_t reserved;
    pxe_theme_desc_t desc;                /* parsed descriptor for valid items */
    pxe_theme_error_t err;                /* reason for broken items */
} pxe_theme_entry_t;

/* ---------------------------------------------------------------------- */
/* Defaults & built-in themes (§5.4)                                       */
/* ---------------------------------------------------------------------- */
/* Fills `desc` with the Neko Basic defaults (all missing keys resolve here);
 * %SYSTEM% paths are expanded for `drive` (0 -> 'C'). */
void pxe_theme_desc_default(char drive, pxe_theme_desc_t* desc);
/* Built-in descriptor by scan index: 0 = Neko Crystal, 1 = Neko Basic, 2 = Classic. */
int  pxe_theme_builtin_desc(int index, char drive, pxe_theme_desc_t* out);
const char* pxe_theme_builtin_filename(int index); /* "Neko Crystal.pth" ... */
const char* pxe_theme_builtin_name(int index, int zh); /* localized display name */

/* ---------------------------------------------------------------------- */
/* Paths & names                                                           */
/* ---------------------------------------------------------------------- */
/* Expands %SYSTEM% (case-insensitive) to "<drive>:\system" and normalizes
 * '/' to '\'.  Returns 0 on success, <0 if the result does not fit. */
int  pxe_theme_path_expand(const char* in, char drive, char* out, size_t cap);
/* Builds "<drive>:\system\themes". */
void pxe_theme_dir(char drive, char* out, size_t cap);
/* Builds "<drive>:\system\themes\<name>.pth". */
int  pxe_theme_path_for_name(char drive, const char* name, char* out, size_t cap);
/* 1 if `path` is directly inside "<drive>:\system\themes" (any drive if 0). */
int  pxe_theme_path_in_themes_dir(const char* path, char drive);
/* 1 if the file name matches one of the three built-in .pth file names. */
int  pxe_theme_name_is_builtin_file(const char* filename);
/* Validates a theme name: 1..48 Unicode chars, <= 159 UTF-8 bytes, must not
 * contain \ / : * ? " < > | and must be valid UTF-8, no control chars. */
int  pxe_theme_name_validate(const char* name, int* out_chars, int* out_bytes);
const char* pxe_theme_name_error_text(int code, int zh);
/* Compress/format a colour as "#RRGGBB" (returns out). */
const char* pxe_theme_color_to_hex(uint32_t rgb, char* out, size_t cap);
/* Parses "#RRGGBB" / "RRGGBB" / "0xRRGGBB" into 0x00RRGGBB. 0 = ok, <0 = bad. */
int  pxe_theme_hex_to_color(const char* text, uint32_t* out);

/* ---------------------------------------------------------------------- */
/* Parse / serialize / validate                                            */
/* ---------------------------------------------------------------------- */
int pxe_theme_parse_buf(const char* data, size_t len, char drive,
                        pxe_theme_desc_t* out, pxe_theme_error_t* err);
int pxe_theme_parse_file(const char* path, char drive,
                         pxe_theme_desc_t* out, pxe_theme_error_t* err);
/* Serializes `desc` into `out` (UTF-8 INI). Returns bytes written (excluding
 * NUL) or <0 if `cap` is too small. `drive` controls %SYSTEM% compression. */
int pxe_theme_serialize(const pxe_theme_desc_t* desc, char drive,
                        char* out, size_t cap);
/* Validates a binary descriptor (size/version/enums/strings). 0 = ok. */
int pxe_theme_desc_validate(const pxe_theme_desc_t* desc);

/* ---------------------------------------------------------------------- */
/* File persistence                                                        */
/* ---------------------------------------------------------------------- */
/* Writes `desc` to `path` via "<path>.tmp" + rename (atomic on filesystems
 * that support it, direct overwrite fallback on protected system folders).
 * Returns 0 on success, <0 on failure. */
int pxe_theme_save_file(const char* path, const pxe_theme_desc_t* desc, char drive);
int pxe_theme_delete_file(const char* path);

/* ---------------------------------------------------------------------- */
/* Directory scan                                                          */
/* ---------------------------------------------------------------------- */
/* Scans "<drive>:\system\themes\*.pth".  Built-in themes (Neko Crystal,
 * Neko Basic, Classic) are always listed first using the on-disk file when
 * readable and the in-memory read-only descriptor otherwise (LiveCD /
 * read-only media).  Remaining user themes are sorted by name; broken files
 * are listed as PXE_THEME_ITEM_BROKEN.  Returns the entry count (>= 0). */
int pxe_theme_scan(char drive, pxe_theme_entry_t* out, int max_entries);
int pxe_theme_is_builtin_name(const char* theme_name);
int pxe_theme_builtin_index_of_file(const char* filename); /* 0..2 or -1 */

/* ---------------------------------------------------------------------- */
/* Labels                                                                  */
/* ---------------------------------------------------------------------- */
const char* pxe_theme_tier_label(uint8_t tier, int zh);
const char* pxe_theme_aa_label(uint8_t font_aa, int zh);
const char* pxe_theme_sound_label(uint8_t scheme, int zh);
const char* pxe_theme_wp_mode_label(uint8_t mode, int zh);
const char* pxe_theme_rc_text(int rc, int zh); /* Crystal unavailable etc. */

#endif /* _PXE_THEME_H */
