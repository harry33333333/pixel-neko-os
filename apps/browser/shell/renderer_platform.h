/* Platform hooks between renderer tab threads and the browser network layer.
 * Implemented by shell/renderer_platform.c. */
#ifndef NEKO_BROWSER_RENDERER_PLATFORM_H
#define NEKO_BROWSER_RENDERER_PLATFORM_H

#include <stdint.h>
#include "ui/shell_ipc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Installs the neko_tab_platform hooks (network fetch, font files, clock).
 * Call once before creating any renderer tab thread. */
void browser_renderer_platform_init(void);

/* Register the shell out_q of a tab before its renderer thread is created so
 * synchronous resource fetches can post BMSG_NET / BMSG_ERROR / BMSG_CERT_WARNING
 * records for that tab. Unregister after the thread has been destroyed. */
void browser_renderer_platform_tab_register(uint32_t tab_id, bqueue_t* out_q);
void browser_renderer_platform_tab_unregister(uint32_t tab_id);

/* Set the per-tab allow_insecure flag used for the next document fetch
 * ("Continue anyway" on a certificate warning). Reset on new navigations. */
void browser_renderer_platform_tab_set_insecure(uint32_t tab_id, int allow_insecure);

/* Mark that the next document fetch of this tab is a view-source request: the
 * response is reported as text/plain so the renderer shows the raw markup. */
void browser_renderer_platform_tab_view_source(uint32_t tab_id, int on);

#ifdef __cplusplus
}
#endif

#endif /* NEKO_BROWSER_RENDERER_PLATFORM_H */
