#include "services.h"

/* Android has no desktop file handlers, volume list or session-wide idle
 * time. Every request answers undefined, so the portable entry reports each
 * capability as false and each valid request as unsupported. */

static ZxValue call(ZxRuntime *r, void *data, ZxValue request) {
  (void)r;
  (void)data;
  (void)request;
  return zx_void();
}

void zx_desktop_prepare(ZxRuntime *r, void *platform) {
  (void)platform;
  zx_register_value_service(r, "desktop", call, NULL, NULL);
}
