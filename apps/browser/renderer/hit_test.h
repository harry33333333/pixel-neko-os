#ifndef NEKO_HIT_TEST_H
#define NEKO_HIT_TEST_H

#include "renderer_internal.h"

/* Client coordinates are CSS layout px (after zoom): client = css / zoom. */
litehtml::element::ptr neko_lh_element_at(neko_renderer *r, int client_x, int client_y);
void neko_hit_fill(neko_renderer *r, litehtml::element *over, neko_hit_result *out);
litehtml::element *neko_lh_element_for_node(neko_renderer *r, lxb_dom_node_t *node);
lxb_dom_node_t *neko_lh_node_for_element(neko_renderer *r, const litehtml::element *el);

#endif
