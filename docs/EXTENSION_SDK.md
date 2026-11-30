# Baccan Extension SDK

> Normative requirements: [SPEC.md §11](../SPEC.md#11-extension-sdk).

Besides audio plugins (CLAP/VST3), Baccan Studio lets third-party developers build **DAW Extensions** that add actions, UI panels and automations without recompiling the core.

## Principles

- **Pure, versioned C ABI** — usable from any language that can export C symbols.
- **Same primitives as the AI** — `dispatch_json_command` shares the MCP command engine: an extension can do everything an agent can (tracks, Sends, MIDI, mixer, plugins), always through the `CommandBus`.
- **Never on the audio thread** — extensions run on the UI thread.

## Header: `include/baccan_sdk/baccan_extension_api.h`

```c
#ifndef BACCAN_EXTENSION_API_H
#define BACCAN_EXTENSION_API_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BACCAN_EXT_API_VERSION 1

typedef struct BaccanHostApi {
    uint32_t api_version;
    void (*register_action)(const char* action_id, const char* label,
                            void (*callback)(void* user_data), void* user_data);
    void (*register_custom_panel)(const char* panel_id, const char* title,
                                  void (*render_cb)(void* imgui_ctx, void* user_data),
                                  void* user_data);
    bool (*dispatch_json_command)(const char* json_cmd, char* response_buf, size_t buf_size);
} BaccanHostApi;

// Symbols exported by every extension .so in ~/.config/baccan-studio/extensions/
bool baccan_extension_init(const BaccanHostApi* host);
void baccan_extension_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif // BACCAN_EXTENSION_API_H
```

## Lifecycle

1. On startup `ExtensionManager` scans `~/.config/baccan-studio/extensions/*.so`.
2. `dlopen` + `dlsym("baccan_extension_init")`.
3. The extension checks `host->api_version`; if incompatible it must return `false`.
4. The extension registers actions and panels.
5. On exit: `baccan_extension_shutdown()` and `dlclose`.

## Versioning rules

- Appending fields **at the end** of `BaccanHostApi` is compatible (extensions check `api_version`).
- Removing/reordering fields or changing signatures requires bumping `BACCAN_EXT_API_VERSION`.

## Open points before M5

- `render_cb` receives `void* imgui_ctx`: the extension must link the **same** Dear ImGui version and call `ImGui::SetCurrentContext`. Decide whether to document the supported ImGui version or provide an independent C drawing API. See [D-004](DECISIONS.md#d-004--drawing-api-for-extension-panels).
- Handling of insufficient `buf_size` in `dispatch_json_command` (return the required size?).
- Unregister callbacks (`unregister_action/panel`) for hot-reloadable extensions.
- Licensing of the SDK header for non-GPL extensions. See [D-005](DECISIONS.md#d-005--extension-sdk-licensing).

## Example: `hello_baccan_ext` (M5)

Example extension built in-tree that registers a custom "Hello Baccan" panel in the DAW.
