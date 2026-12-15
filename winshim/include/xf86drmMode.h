/* Windows shim for libdrm xf86drmMode.h (display/KMS is not available; stubs only so Mesa compiles) */
#pragma once
#include <stdint.h>
#include "xf86drm.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum { DRM_MODE_CONNECTED = 1, DRM_MODE_DISCONNECTED = 2, DRM_MODE_UNKNOWNCONNECTION = 3 } drmModeConnection;
typedef struct _drmModeRes { int count_fbs; uint32_t *fbs; int count_crtcs; uint32_t *crtcs; int count_connectors; uint32_t *connectors; int count_encoders; uint32_t *encoders; uint32_t min_width, max_width, min_height, max_height; } drmModeRes, *drmModeResPtr;
typedef struct _drmModeConnector { uint32_t connector_id; uint32_t encoder_id; uint32_t connector_type; uint32_t connector_type_id; drmModeConnection connection; uint32_t mmWidth, mmHeight; int count_modes; void *modes; int count_props; uint32_t *props; uint64_t *prop_values; int count_encoders; uint32_t *encoders; } drmModeConnector, *drmModeConnectorPtr;
drmModeResPtr drmModeGetResources(int fd);
void drmModeFreeResources(drmModeResPtr ptr);
drmModeConnectorPtr drmModeGetConnector(int fd, uint32_t connectorId);
void drmModeFreeConnector(drmModeConnectorPtr ptr);
#ifdef __cplusplus
}
#endif
