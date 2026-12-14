/* Browser-side form submission helpers built on the engine form model. */
#ifndef BUI_FORMS_H
#define BUI_FORMS_H

#include <stddef.h>
#include "../browser_engine.h"

typedef struct uiform_request {
    char method[8];                  /* "GET" or "POST" */
    char url[BENGINE_URL_MAX];       /* navigation URL (GET: includes ?query) */
    char* body;                      /* POST body (malloc'ed) or NULL */
    size_t body_len;
    char content_type[64];
} uiform_request_t;

/* Build a navigation request from a form + optional submitter.  Returns 0 on
 * success; free with uiform_request_free(). */
int  uiform_build_request(bengine_doc_t* doc, bnode_t* form, bnode_t* submitter,
                          uiform_request_t* out);
void uiform_request_free(uiform_request_t* req);
int  uiform_is_valid_request(const uiform_request_t* req);

#endif /* BUI_FORMS_H */
