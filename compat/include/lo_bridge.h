#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*lo_fiber_entry_fn)(uintptr_t user);

typedef struct lo_pad_state {
    uint16_t buttons;  // XINPUT_GAMEPAD_* layout
    uint8_t left_trigger;
    uint8_t right_trigger;
    int16_t lx;
    int16_t ly;
    int16_t rx;
    int16_t ry;
} lo_pad_state_t;

typedef struct lo_host_callbacks {
    uintptr_t title_base;
    uint32_t title_image_size;
    uint32_t title_timestamp;
    const char *mod_dir;
    const char *data_dir;
    const char *built_dir;
    const char *places_path;
    const char *state_path;
    const char *edition;

    void (*log)(uint8_t level, const char *msg, size_t len);
    bool (*native_exists)(uint64_t hash);
    bool (*native_invoke)(
        uint64_t hash,
        const uint64_t *args,
        size_t arg_count,
        uint64_t *out,
        size_t out_cap);
    bool (*mem_is_readable)(uintptr_t addr, size_t len);
    bool (*mem_read)(uintptr_t addr, uint8_t *out, size_t len);
    bool (*mem_call_win64)(
        uintptr_t func,
        const uint64_t *args,
        size_t arg_count,
        uint64_t *out_rax,
        uint32_t *out_signal);
    uintptr_t (*title_tls_block)(void);
    bool (*original_bytes)(uintptr_t target, uint8_t *out, size_t len);
    bool (*virtual_query)(
        uintptr_t addr,
        uintptr_t *out_base,
        uintptr_t *out_alloc_base,
        uint32_t *out_alloc_prot,
        size_t *out_region_size,
        uint32_t *out_state,
        uint32_t *out_prot,
        uint32_t *out_type);
    uintptr_t (*alloc_near_stub)(const uint8_t *code, size_t len);
    uint64_t (*story_root)(void);
    bool (*story_invoke_and_pin)(
        uint64_t hash,
        const uint64_t *args,
        size_t argc,
        uint64_t pin_rva,
        uint64_t out_holder[4],
        uint64_t *out_task);

    // Input & gamepad
    bool (*menu_open)(void);
    bool (*is_key_down)(uint8_t vk);
    uint32_t (*mouse_buttons)(void);
    bool (*is_window_focused)(void);
    void (*block_input)(uint32_t mask);
    void (*block_key)(uint8_t vk);
    bool (*pad_state)(lo_pad_state_t *out);
    int32_t (*pad_kind)(void);

    // Fibers
    uint64_t (*fiber_spawn)(lo_fiber_entry_fn entry, uintptr_t user);
    bool (*fiber_cancel)(uint64_t handle);
    bool (*fiber_wait)(double ms);

    // Chained detours, staged patches, pause menu
    uint64_t (*detour_install)(
        uintptr_t target,
        const uint8_t *expected,
        size_t expected_len,
        uintptr_t detour,
        uintptr_t *out_original,
        uint32_t *out_status);
    void (*detour_remove)(uint64_t handle);
    bool (*detour_set_enabled)(uint64_t handle, bool enabled);
    bool (*stage_patch)(
        uintptr_t addr,
        const uint8_t *expected,
        size_t expected_len,
        const uint8_t *new_bytes,
        size_t new_len);

    // 2D Overlay (UiKit)
    void (*ui_frame_commit)(void);
    void (*ui_get_size)(int32_t *out_w, int32_t *out_h);
    float (*ui_measure_text)(const char *utf8, float size);
    int32_t (*ui_create_texture)(const char *path);
    void (*ui_free_texture)(int32_t tex);
    void (*ui_draw_rect)(float x, float y, float w, float h, float radius, uint32_t rgba);
    void (*ui_draw_outline)(
        float x, float y, float w, float h, float radius, float thickness, uint32_t rgba);
    void (*ui_draw_gradient)(
        float x, float y, float w, float h, uint32_t from_rgba, uint32_t to_rgba, float angle_deg);
    void (*ui_draw_circle)(float cx, float cy, float radius, float thickness, uint32_t rgba);
    void (*ui_draw_line)(float x1, float y1, float x2, float y2, float thickness, uint32_t rgba);
    void (*ui_draw_text)(
        const char *utf8, float x, float y, float size, uint32_t rgba, int32_t align);
    void (*ui_draw_image)(int32_t tex, float x, float y, float w, float h, float opacity);
    void (*ui_push_clip)(float x, float y, float w, float h);
    void (*ui_pop_clip)(void);
} lo_host_callbacks_t;

bool lo_runtime_init(const lo_host_callbacks_t *cb);
bool lo_worldoutfits_start(void);
void lo_worldoutfits_stop(void);
bool lo_studio_start(bool enable_pause_row);
void lo_studio_stop(void);
void lo_studio_on_key(uint8_t vk, bool down);
void lo_studio_trigger_choicebox(void);
bool lo_studio_is_open(void);

#ifdef __cplusplus
}
#endif
