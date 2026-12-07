#ifndef BROWSER_WEB_H
#define BROWSER_WEB_H

#include <stddef.h>
#include <stdint.h>

#define WEB_URL_CAP 384
#define WEB_MAX_LINKS 64
#define WEB_MAX_RUNS 1536
#define WEB_TEXT_CAP 24576

typedef struct {
    char host[254];
    char target[WEB_URL_CAP];
    uint16_t port;
    uint32_t ip; /* Numeric host, or 0 if DNS is required. */
} web_url_t;

typedef struct {
    const char* body;
    size_t length;
    int status;
    int html;
    char location[WEB_URL_CAP];
} web_response_t;

enum { WEB_OK, WEB_INVALID, WEB_UNSUPPORTED, WEB_REDIRECT, WEB_INCOMPLETE };
int web_url_parse(const char* address, web_url_t* out);
int web_follow(const web_url_t* current, const char* ref, char out[WEB_URL_CAP]);
int web_http_parse(char* buffer, size_t size, int closed, web_response_t* out);

#define WEB_STYLE_HEADING 1u
#define WEB_STYLE_MONO 2u

typedef struct {
    uint16_t offset, length;
    uint16_t line, column;
    uint8_t link; /* 0 = no link; otherwise 1-based. */
    uint8_t style;
} web_run_t;

typedef struct {
    char title[80];
    char text[WEB_TEXT_CAP];
    char links[WEB_MAX_LINKS][WEB_URL_CAP];
    web_run_t runs[WEB_MAX_RUNS];
    unsigned text_used, run_count, link_count, lines;
    int clipped;
} web_page_t;

void web_layout(const char* data, size_t length, int html, unsigned columns, web_page_t* out);

#endif
