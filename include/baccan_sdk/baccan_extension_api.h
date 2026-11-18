#ifndef BACCAN_EXTENSION_API_H
#define BACCAN_EXTENSION_API_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// NOLINTBEGIN(modernize-use-using,modernize-redundant-void-arg)

/**
 * Stable C ABI version for Baccan Studio third-party extensions (SPEC §11 EX-1..EX-5).
 * Never break binary compatibility without incrementing this constant (AGENTS.md invariant #5).
 */
#define BACCAN_EXT_API_VERSION 1U

typedef void (*BaccanActionCallback)(void* user_data);
typedef void (*BaccanPanelRenderCallback)(void* imgui_ctx, void* user_data);

typedef struct BaccanHostApi {
    uint32_t api_version;

    void (*register_action)(
        const char*          action_id,
        const char*          label,
        BaccanActionCallback callback,
        void*                user_data);

    void (*register_custom_panel)(
        const char*               panel_id,
        const char*               title,
        BaccanPanelRenderCallback render_cb,
        void*                     user_data);

    bool (*dispatch_json_command)(
        const char* json_cmd,
        char*       response_buf,
        size_t      buf_size);
} BaccanHostApi;

typedef bool (*BaccanExtensionInitFn)(const BaccanHostApi* host);
typedef void (*BaccanExtensionShutdownFn)(void);

bool baccan_extension_init(const BaccanHostApi* host);
void baccan_extension_shutdown(void);

// NOLINTEND(modernize-use-using,modernize-redundant-void-arg)

#ifdef __cplusplus
}
#endif

#endif /* BACCAN_EXTENSION_API_H */
