/*
 * Pixel Neko OS — Trimmed FreeType 2 configuration options (FTL).
 * Pure-integer fixed-point, v40 ClearType Subpixel Hinting, 3x LCD + 5-tap FIR.
 */

#ifndef FTOPTION_H_
#define FTOPTION_H_

#include <ft2build.h>

FT_BEGIN_HEADER

/* No environment variables (getenv) in freestanding kernel / PXE */
#undef FT_CONFIG_OPTION_ENVIRONMENT_PROPERTIES

/* Enable 3x LCD subpixel rendering + 5-tap FIR filter (FT_Library_SetLcdFilter) */
#define FT_CONFIG_OPTION_SUBPIXEL_RENDERING

/* Memory-face only (FT_New_Memory_Face); no stdio FILE streams */
#define FT_CONFIG_OPTION_DISABLE_STREAM_SUPPORT

/* Pure C fixed-point math (safe under -mgeneral-regs-only) */
#define FT_CONFIG_OPTION_NO_ASSEMBLER

/* Keep smooth rasterizer stack pool compact for Ring 0 kernel stack safety */
#define FT_RENDER_POOL_SIZE  4096L

/* Maximum number of modules */
#define FT_MAX_MODULES  16

/* TrueType SFNT names, bytecode interpreter, and v40 ClearType Subpixel Hinting */
#define TT_CONFIG_OPTION_SFNT_NAMES
#define TT_CONFIG_OPTION_BYTECODE_INTERPRETER
#define TT_CONFIG_OPTION_SUBPIXEL_HINTING

/* Keep SFNT cmap formats */
#define TT_CONFIG_CMAP_FORMAT_0
#define TT_CONFIG_CMAP_FORMAT_2
#define TT_CONFIG_CMAP_FORMAT_4
#define TT_CONFIG_CMAP_FORMAT_6
#define TT_CONFIG_CMAP_FORMAT_8
#define TT_CONFIG_CMAP_FORMAT_10
#define TT_CONFIG_CMAP_FORMAT_12
#define TT_CONFIG_CMAP_FORMAT_13
#define TT_CONFIG_CMAP_FORMAT_14

/* Auto-fitter CJK & Latin support (and default stem darkening parameters used by afmodule.c) */
#define AF_CONFIG_OPTION_CJK
#define AF_CONFIG_OPTION_INDIC

#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_X1   500
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_Y1   400
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_X2  1000
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_Y2   275
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_X3  1667
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_Y3   275
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_X4  2333
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_Y4     0

/* Disable unneeded formats, compression, bitmap color, and variable font bloat */
#undef FT_CONFIG_OPTION_USE_LZW
#undef FT_CONFIG_OPTION_USE_ZLIB
#undef FT_CONFIG_OPTION_USE_BZIP2
#undef FT_CONFIG_OPTION_USE_PNG
#undef FT_CONFIG_OPTION_USE_HARFBUZZ
#undef FT_CONFIG_OPTION_USE_BROTLI
#undef FT_CONFIG_OPTION_POSTSCRIPT_NAMES
#undef FT_CONFIG_OPTION_ADOBE_GLYPH_LIST
#undef FT_CONFIG_OPTION_MAC_FONTS
#undef FT_CONFIG_OPTION_GUESSING_EMBEDDED_RFORK
#undef FT_CONFIG_OPTION_INCREMENTAL
#undef FT_CONFIG_OPTION_SVG
#undef TT_CONFIG_OPTION_EMBEDDED_BITMAPS
#undef TT_CONFIG_OPTION_COLOR_LAYERS
#undef TT_CONFIG_OPTION_POSTSCRIPT_NAMES
#undef TT_CONFIG_OPTION_GX_VAR_SUPPORT
#undef TT_CONFIG_OPTION_BDF

#define TT_CONFIG_OPTION_MAX_RUNNABLE_OPCODES  1000000L

/* Required by internal/psaux.h included from ftobjs.c */
#define T1_MAX_DICT_DEPTH             5
#define T1_MAX_SUBRS_CALLS            16
#define T1_MAX_CHARSTRINGS_OPERANDS   256

/* Disable debug / trace (also guarantees zero (double) expressions in FT_TRACE) */
#undef FT_DEBUG_LEVEL_ERROR
#undef FT_DEBUG_LEVEL_TRACE
#undef FT_DEBUG_MEMORY

/* Derived TrueType bytecode & v40 subpixel hinting macros required by src/truetype/ */
#ifdef TT_CONFIG_OPTION_BYTECODE_INTERPRETER
#define TT_USE_BYTECODE_INTERPRETER
#ifdef TT_CONFIG_OPTION_SUBPIXEL_HINTING
#define TT_SUPPORT_SUBPIXEL_HINTING_MINIMAL
#endif
#endif

FT_END_HEADER

#endif /* FTOPTION_H_ */
