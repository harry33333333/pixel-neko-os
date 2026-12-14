/* Form request helper for Neko Browse v2. */
#include "forms.h"
#include <stdlib.h>
#include <string.h>

int uiform_build_request(bengine_doc_t* doc, bnode_t* form, bnode_t* submitter,
                         uiform_request_t* out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!doc) return -1;
    bengine_submit_t sub;
    if (bengine_form_submit(doc, form, submitter, &sub) != 0) return -1;
    size_t ml = strlen(sub.method);
    if (ml >= sizeof(out->method)) ml = sizeof(out->method) - 1;
    memcpy(out->method, sub.method, ml);
    out->method[ml] = 0;
    strncpy(out->content_type, sub.content_type, sizeof(out->content_type) - 1);
    out->content_type[sizeof(out->content_type) - 1] = 0;
    if (strcmp(sub.method, "POST") == 0) {
        strncpy(out->url, sub.action, sizeof(out->url) - 1);
        out->url[sizeof(out->url) - 1] = 0;
        out->body = sub.data;
        out->body_len = sub.data_len;
        sub.data = NULL;
    } else {
        strncpy(out->url, sub.url, sizeof(out->url) - 1);
        out->url[sizeof(out->url) - 1] = 0;
        out->body = NULL;
        out->body_len = 0;
    }
    bengine_submit_free(&sub);
    return 0;
}

void uiform_request_free(uiform_request_t* req) {
    if (!req) return;
    free(req->body);
    memset(req, 0, sizeof(*req));
}

int uiform_is_valid_request(const uiform_request_t* req) {
    return req && req->url[0] && req->method[0];
}
