#ifndef _INPUT_H
#define _INPUT_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define INPUT_QUEUE_SIZE 256

#define INPUT_CODE_ESCAPE      0x1B
#define INPUT_CODE_BACKSPACE   0x08
#define INPUT_CODE_TAB         0x09
#define INPUT_CODE_ENTER       0x0D
#define INPUT_CODE_UP          0x1000
#define INPUT_CODE_DOWN        0x1001
#define INPUT_CODE_LEFT        0x1002
#define INPUT_CODE_RIGHT       0x1003
#define INPUT_CODE_HOME        0x1004
#define INPUT_CODE_END         0x1005
#define INPUT_CODE_PAGE_UP     0x1006
#define INPUT_CODE_PAGE_DOWN   0x1007
#define INPUT_CODE_DELETE      0x1008
#define INPUT_CODE_F2          0x1009
#define INPUT_CODE_F5          0x100A
#define INPUT_CODE_F10         0x100B
#define INPUT_CODE_F11         0x100C

#define INPUT_MOUSE_LEFT      0x01
#define INPUT_MOUSE_RIGHT     0x02
#define INPUT_MOUSE_MIDDLE    0x04

typedef enum {
    INPUT_KEY_DOWN = 0,
    INPUT_KEY_UP,
    INPUT_MOUSE_MOVE,
    INPUT_MOUSE_BUTTON,
    INPUT_MOUSE_SCROLL
} input_event_type_t;

typedef struct {
    input_event_type_t type;
    uint32_t code;
    int32_t dx;
    int32_t dy;
    int32_t abs_x;
    int32_t abs_y;
    bool is_absolute;
    uint32_t buttons;
    int32_t wheel;
    uint64_t timestamp;
} input_event_t;

void input_manager_init(void);
bool input_push_event(const input_event_t* event);
bool input_poll_event(input_event_t* event);
size_t input_get_queue_depth(void);
uint64_t input_get_event_count(void);
uint64_t input_get_dropped_count(void);

void input_emit_key(uint32_t code, bool pressed);
void input_emit_mouse_move(int32_t dx, int32_t dy,
                           uint32_t buttons, int32_t wheel);
void input_emit_mouse_abs(int32_t abs_x, int32_t abs_y,
                          int32_t dx, int32_t dy,
                          uint32_t buttons, int32_t wheel);
void input_emit_mouse_button(uint32_t buttons);

void ps2_input_init(void);

#endif /* _INPUT_H */
