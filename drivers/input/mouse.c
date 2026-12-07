#include "mouse.h"
#include "apic.h"
#include "keyboard.h"
#include "input.h"
#include "device.h"
#include "boot_framebuffer.h"
#include "idt.h"
#include "port.h"
#include "log.h"
#include "string.h"

extern int screen_w;
extern int screen_h;

#define PS2_DATA_PORT    0x60
#define PS2_STATUS_PORT  0x64
#define PS2_COMMAND_PORT 0x64

static uint8_t g_packet[4];
static uint32_t g_packet_index = 0;
static uint32_t g_packet_size = 3;
static uint32_t g_sync_fail_count = 0;
static int g_mouse_x = 0;
static int g_mouse_y = 0;
static uint32_t g_buttons = 0;
static int g_mouse_speed = 2;
static bool g_mouse_ready = false;
static bool g_controller_ready = false;
static bool g_wheel_enabled = false;
static volatile bool g_ps2_mouse_polling = false;
static mouse_button_event_t g_legacy_events[32];
static volatile uint32_t g_legacy_head = 0;
static volatile uint32_t g_legacy_tail = 0;

static bool ps2_wait_write(void) {
    for (uint32_t i = 0; i < 100000; i++) {
        if ((inb(PS2_STATUS_PORT) & 0x02u) == 0) return true;
    }
    return false;
}

static bool ps2_wait_read(void) {
    for (uint32_t i = 0; i < 100000; i++) {
        if (inb(PS2_STATUS_PORT) & 0x01u) return true;
    }
    return false;
}

static void ps2_drain(void) {
    for (uint32_t i = 0; i < 64; i++) {
        if (!(inb(PS2_STATUS_PORT) & 0x01u)) break;
        (void)inb(PS2_DATA_PORT);
    }
}

static bool ps2_command(uint8_t command) {
    if (!ps2_wait_write()) return false;
    outb(PS2_COMMAND_PORT, command);
    return true;
}

static bool ps2_write_data(uint8_t value) {
    if (!ps2_wait_write()) return false;
    outb(PS2_DATA_PORT, value);
    return true;
}

static bool ps2_read_data(uint8_t* value) {
    if (!value || !ps2_wait_read()) return false;
    *value = inb(PS2_DATA_PORT);
    return true;
}

static bool ps2_mouse_command(uint8_t command) {
    uint8_t response = 0;
    if (!ps2_command(0xD4) || !ps2_write_data(command) ||
        !ps2_read_data(&response)) {
        return false;
    }
    return response == 0xFA;
}

static bool ps2_mouse_set_rate(uint8_t rate) {
    uint8_t response = 0;
    if (!ps2_command(0xD4) || !ps2_write_data(0xF3) ||
        !ps2_read_data(&response) || response != 0xFA) {
        return false;
    }
    if (!ps2_command(0xD4) || !ps2_write_data(rate) ||
        !ps2_read_data(&response)) {
        return false;
    }
    return response == 0xFA;
}

static bool ps2_mouse_identify(uint8_t* device_id) {
    uint8_t response = 0;
    if (!device_id || !ps2_command(0xD4) || !ps2_write_data(0xF2) ||
        !ps2_read_data(&response) || response != 0xFA ||
        !ps2_read_data(device_id)) {
        return false;
    }
    return true;
}

static void legacy_push_button(uint32_t old_buttons, uint32_t new_buttons) {
    uint32_t difference = old_buttons ^ new_buttons;
    if (!difference) return;
    uint32_t next = (g_legacy_head + 1u) % 32u;
    if (next == g_legacy_tail) return;
    mouse_button_event_t* event = &g_legacy_events[g_legacy_head];
    event->x = g_mouse_x;
    event->y = g_mouse_y;
    event->buttons = (int)new_buttons;
    event->pressed = (int)(difference & new_buttons);
    event->released = (int)(difference & old_buttons);
    event->tick = 0;
    g_legacy_head = next;
}

void mouse_init(void) {
    g_mouse_x = (int)g_main_surface.width / 2;
    g_mouse_y = (int)g_main_surface.height / 2;
    g_packet_index = 0;
    g_packet_size = 3;
    g_sync_fail_count = 0;
    g_buttons = 0;
    g_wheel_enabled = false;
    g_ps2_mouse_polling = false;
    g_mouse_speed = 2;

    ps2_drain();
    uint8_t config = 0;
    if (!ps2_command(0x20) || !ps2_read_data(&config)) {
        log_printf("[PS2 ] Controller command byte unavailable; preserving firmware mapping.\n");
        g_controller_ready = false;
        return;
    }

    if (config & 0x20u) {
        (void)ps2_command(0xA8);
    }

    uint8_t wanted = (uint8_t)((config | 0x43u) & ~0x30u);
    if (!ps2_command(0x60) || !ps2_write_data(wanted)) {
        log_printf("[PS2 ] Failed to enable IRQ1/IRQ12; using current mapping.\n");
        g_controller_ready = false;
        return;
    }

    if (ps2_mouse_command(0xF6)) {
        uint8_t device_id = 0;
        if (ps2_mouse_set_rate(200) &&
            ps2_mouse_set_rate(100) &&
            ps2_mouse_set_rate(80) &&
            ps2_mouse_identify(&device_id) &&
            (device_id == 0x03u || device_id == 0x04u)) {
            g_wheel_enabled = true;
            g_packet_size = 4;
        }
        if (!ps2_mouse_command(0xF4)) {
            log_printf("[PS2 ] Mouse rejected streaming enable.\n");
        } else {
            g_mouse_ready = true;
        }
    } else {
        log_printf("[PS2 ] Mouse did not acknowledge sample-rate command.\n");
    }

    g_controller_ready = true;
    log_printf("[PS2 ] Controller ready: IRQ1 keyboard, IRQ12 mouse, wheel=%s, translation=%s.\n",
               g_wheel_enabled ? "on" : "off",
               (wanted & 0x40u) ? "on" : "off");
}

void mouse_handle_byte(uint8_t byte) {
    if (g_packet_index == 0 && ((byte & 0x08u) == 0 ||
                                (byte & 0xC0u) != 0)) {
        g_sync_fail_count++;
        if (g_wheel_enabled && g_sync_fail_count >= 8u) {
            /* Fall back to standard 3-byte PS/2 packets if firmware/SMM reset IntelliMouse mode */
            g_wheel_enabled = false;
            g_packet_size = 3;
            g_packet_index = 0;
            g_sync_fail_count = 0;
        }
        return;
    }

    g_packet[g_packet_index++] = byte;
    if (g_packet_index < g_packet_size) return;
    g_packet_index = 0;
    g_sync_fail_count = 0;

    uint32_t old_buttons = g_buttons;
    g_buttons = g_packet[0] & 0x07u;
    int dx = g_packet[1];
    int dy = g_packet[2];
    int wheel = 0;
    if (g_packet[0] & 0x10u) dx -= 256;
    if (g_packet[0] & 0x20u) dy -= 256;
    if (g_wheel_enabled) wheel = -(int)(int8_t)g_packet[3];

    dx = dx * g_mouse_speed / 2;
    dy = -(dy * g_mouse_speed / 2);
    g_mouse_x += dx;
    g_mouse_y += dy;
    if (g_mouse_x < 0) g_mouse_x = 0;
    if (g_mouse_y < 0) g_mouse_y = 0;
    int max_w = (screen_w > 0) ? screen_w : (int)g_main_surface.width;
    int max_h = (screen_h > 0) ? screen_h : (int)g_main_surface.height;
    if (max_w < 1) max_w = 1;
    if (max_h < 1) max_h = 1;
    if (g_mouse_x >= max_w) g_mouse_x = max_w - 1;
    if (g_mouse_y >= max_h) g_mouse_y = max_h - 1;

    input_emit_mouse_move(dx, dy, g_buttons, wheel);
    if (old_buttons != g_buttons) {
        input_emit_mouse_button(g_buttons);
        legacy_push_button(old_buttons, g_buttons);
    }
}

void ps2_irq_handler(void) {
    for (uint32_t budget = 0; budget < 32; budget++) {
        uint8_t status = inb(PS2_STATUS_PORT);
        if (!(status & 0x01u)) break;
        uint8_t data = inb(PS2_DATA_PORT);
        if (status & 0x20u) {
            mouse_handle_byte(data);
        } else {
            keyboard_handle_byte(data);
        }
    }
}

static void irq1_handler(trap_frame_t* frame) {
    (void)frame;
    ps2_irq_handler();
}

static void ps2_disable_aux_irq(void) {
    ps2_drain();
    uint8_t config = 0;
    if (ps2_command(0x20) && ps2_read_data(&config)) {
        uint8_t updated = (uint8_t)(config & ~0x02u);
        if (ps2_command(0x60)) {
            (void)ps2_write_data(updated);
        }
    }
    ps2_drain();
    g_packet_index = 0;
}

static void irq12_handler(trap_frame_t* frame) {
    (void)frame;
    static uint64_t s_last_tick = 0;
    static uint32_t s_tick_irqs = 0;
    uint64_t now = apic_get_ticks();
    if (now != s_last_tick) {
        s_last_tick = now;
        s_tick_irqs = 0;
    }
    s_tick_irqs++;
    ps2_irq_handler();
    if (s_tick_irqs >= 128u && !g_ps2_mouse_polling) {
        apic_mask_isa_irq(12);
        ps2_disable_aux_irq();
        g_ps2_mouse_polling = true;
    }
}

void ps2_poll(void) {
    if (!g_ps2_mouse_polling) return;
    uint64_t flags = 0;
    __asm__ volatile ("pushfq; pop %0; cli" : "=r"(flags) : : "memory");
    ps2_irq_handler();
    if (flags & (1ULL << 9)) {
        __asm__ volatile ("sti" : : : "memory");
    }
}

static bool ps2_driver_match(const device_t* device) {
    return device && strcmp(device->name, "i8042") == 0;
}

static int ps2_driver_probe(device_t* device) {
    (void)device;
    mouse_init();
    ps2_drain();
    g_packet_index = 0;
    if (!g_mouse_ready && !g_controller_ready) {
        log_printf("[PS2 ] Running in conservative firmware-emulation mode.\n");
    }
    irq_install_handler(1, irq1_handler);
    irq_install_handler(12, irq12_handler);
    apic_unmask_isa_irq(1);
    if (!g_ps2_mouse_polling) {
        apic_unmask_isa_irq(12);
    }
    return 0;
}

static device_driver_t g_ps2_driver = {
    .name = "ps2-i8042",
    .bus_type = BUS_TYPE_ISA,
    .match = ps2_driver_match,
    .probe = ps2_driver_probe
};

void ps2_input_init(void) {
    keyboard_init();
    g_controller_ready = false;
    g_mouse_ready = false;

    bus_t* isa = bus_find(BUS_TYPE_ISA);
    if (!isa) isa = bus_register("isa", BUS_TYPE_ISA);
    device_t* controller = device_register(isa, "i8042", 0x0000, 0x0000,
                                           0x09, 0x00, NULL);
    if (controller) {
        device_add_resource(controller, DEVICE_RESOURCE_IO, 0x60, 1, false);
        device_add_resource(controller, DEVICE_RESOURCE_IO, 0x64, 1, false);
        device_add_resource(controller, DEVICE_RESOURCE_IRQ, 1, 1, true);
        device_add_resource(controller, DEVICE_RESOURCE_IRQ, 12, 1, true);
    }
    device_driver_register(&g_ps2_driver);
}

void mouse_get(int* x, int* y, int* buttons) {
    if (x) *x = g_mouse_x;
    if (y) *y = g_mouse_y;
    if (buttons) *buttons = (int)g_buttons;
}

int mouse_take_button_event(mouse_button_event_t* event) {
    if (!event || g_legacy_head == g_legacy_tail) return 0;
    *event = g_legacy_events[g_legacy_tail];
    g_legacy_tail = (g_legacy_tail + 1u) % 32u;
    return 1;
}

int mouse_get_speed(void) {
    return g_mouse_speed;
}

void mouse_set_speed(int speed) {
    if (speed >= 1 && speed <= 5) g_mouse_speed = speed;
}
