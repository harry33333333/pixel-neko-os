#ifndef _PXE_FILE_DIALOG_H
#define _PXE_FILE_DIALOG_H

#include "abi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PXE_FDLG_OPEN 0
#define PXE_FDLG_SAVE 1

typedef struct {
    int         mode;          /* PXE_FDLG_OPEN or PXE_FDLG_SAVE */
    const char* title;         /* Optional window title (NULL -> default) */
    const char* initial_path;  /* Optional starting file or directory path */
    const char* default_name;  /* Optional default filename for Save mode */
    const char* filter_label;  /* Optional filter label, e.g. "BMP/PNG/JPG" */
    const char* filter_exts;   /* Semicolon-separated extensions without '.', e.g. "bmp;png;jpg" */
    int         zh;            /* 1 = Chinese, 0 = English */
} pxe_file_dialog_opts_t;

/* Opens a dedicated modal Windows-style file manager window for choosing a
 * file to open or a destination path to save.
 * Returns 1 on selection (path written to out_path), 0 if cancelled, <0 on error. */
int pxe_file_dialog_run(const pxe_file_dialog_opts_t* opts,
                        char* out_path, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* _PXE_FILE_DIALOG_H */
