#include "usb_uhci.h"
#include "usb_core.h"
#include "usb_compat.h"
#include "apic.h"
#include "cpu.h"
#include "dma.h"
#include "log.h"
#include "port.h"
#include "string.h"

#define UHCI_MAX_CONTROLLERS 4
#define UHCI_MAX_INTR_SLOTS  12
#define UHCI_MAX_DATA_TDS    64
#define UHCI_INTR_TD_COUNT   8
#define UHCI_PERIODIC_LEVELS 4  /* 1, 2, 4 and 8 ms */

#define UHCI_CMD_RUN      0x0001
#define UHCI_CMD_RESET    0x0002
#define UHCI_CMD_GRESET   0x0004
#define UHCI_CMD_CF       0x0040
#define UHCI_CMD_MAXPACK  0x0080
#define UHCI_CMD_ACTIVE   (UHCI_CMD_RUN | UHCI_CMD_CF | UHCI_CMD_MAXPACK)
#define UHCI_STS_HALTED   0x0020

#define UHCI_PORT_CONNECT  0x0001
#define UHCI_PORT_CONN_CHG 0x0002
#define UHCI_PORT_ENABLED  0x0004
#define UHCI_PORT_EN_CHG   0x0008
#define UHCI_PORT_RESUME   0x0040
#define UHCI_PORT_LOW      0x0100
#define UHCI_PORT_RESET    0x0200
#define UHCI_PORT_SUSPEND  0x1000
#define UHCI_PORT_CHANGES  (UHCI_PORT_CONN_CHG | UHCI_PORT_EN_CHG)

#define UHCI_TD_ACTIVE  (1u << 23)
#define UHCI_TD_STALLED (1u << 22)
#define UHCI_TD_DBUFFER (1u << 21)
#define UHCI_TD_BABBLE  (1u << 20)
#define UHCI_TD_NAK     (1u << 19)
#define UHCI_TD_CRCTO   (1u << 18)
#define UHCI_TD_BITSTUFF (1u << 17)
#define UHCI_TD_ERROR   (UHCI_TD_STALLED | UHCI_TD_DBUFFER | UHCI_TD_BABBLE | UHCI_TD_CRCTO | UHCI_TD_BITSTUFF)

typedef struct {
    volatile uint32_t link;
    volatile uint32_t control;
    volatile uint32_t token;
    volatile uint32_t buffer;
    uint32_t reserved[4];
} __attribute__((aligned(16))) uhci_td_t;

typedef struct {
    volatile uint32_t head;
    volatile uint32_t element;
    uint32_t reserved[6];
} __attribute__((aligned(16))) uhci_qh_t;

typedef struct {
    bool used;
    usb_device_t* device;
    usb_endpoint_t* endpoint;
    int req_length;
    uint64_t reusable_at_ns;
    uint8_t head;
    uint8_t period_level;
    uhci_qh_t qh;
    uhci_td_t tds[UHCI_INTR_TD_COUNT];
    uint8_t buffers[UHCI_INTR_TD_COUNT][64] __attribute__((aligned(16)));
} uhci_intr_t;

_Static_assert(UHCI_INTR_TD_COUNT % 2 == 0, "UHCI TD queue uses alternating data toggles");

typedef struct {
    uint32_t frame_list[1024] __attribute__((aligned(4096)));
    uhci_qh_t periodic_qhs[UHCI_PERIODIC_LEVELS];
    uhci_qh_t control_qh;
    uhci_td_t setup_td;
    uhci_td_t data_tds[UHCI_MAX_DATA_TDS];
    uhci_td_t status_td;
    uint8_t setup_buffer[8] __attribute__((aligned(16)));
    uint8_t data_buffer[1024] __attribute__((aligned(16)));
    uhci_intr_t interrupts[UHCI_MAX_INTR_SLOTS];
} uhci_dma_t;

typedef struct {
    usb_hci_t hci;
    const pci_device_t* pci;
    uint16_t io_base;
    dma_buffer_t dma;
    uhci_dma_t* mem;
    uint32_t ports_seen;
    uint64_t retry_tick[2];
    uint64_t next_port_poll_tick;
    uint64_t last_diag_tick;
} uhci_controller_t;

static uhci_controller_t g_uhci[UHCI_MAX_CONTROLLERS];
static uint32_t g_uhci_count = 0;

static uint32_t uhci_phys(uhci_controller_t* c, const void* pointer) {
    return (uint32_t)(c->dma.phys_addr +
                      ((const uint8_t*)pointer - (uint8_t*)c->mem));
}

static uint32_t uhci_link_qh(uhci_controller_t* c, uhci_qh_t* qh) {
    return (uhci_phys(c, qh) & ~0x0Fu) | 2u;
}

static uint32_t uhci_length(int length) {
    if (length <= 0) return 0x7FFu;
    return (uint32_t)(length - 1);
}

static bool uhci_stop(uhci_controller_t* c, uint16_t* saved_command) {
    uint16_t command = inw(c->io_base);
    *saved_command = command;
    if (!(command & UHCI_CMD_RUN)) return false;
    outw(c->io_base, (uint16_t)(command & ~UHCI_CMD_RUN));
    for (int timeout = 0; timeout < 20; timeout++) {
        if (inw(c->io_base + 0x02) & UHCI_STS_HALTED) break;
        usb_delay_ms(1);
    }
    return true;
}

static void uhci_diag_log(uhci_controller_t* c, const char* msg,
                          uint8_t port, uint16_t cmd, uint16_t sts,
                          uint16_t portsc) {
    uint64_t now = apic_get_ticks() + 1u;
    if (c->last_diag_tick != 0 && (now - c->last_diag_tick) < 100u) return;
    c->last_diag_tick = now;
    if (port) {
        log_printf("[UHCI] %s port=%u io=0x%04x cmd=0x%04x sts=0x%04x portsc=0x%04x\n",
                   msg, port, c->io_base, cmd, sts, portsc);
    } else {
        log_printf("[UHCI] %s io=0x%04x cmd=0x%04x sts=0x%04x p1=0x%04x p2=0x%04x\n",
                   msg, c->io_base, cmd, sts,
                   inw(c->io_base + 0x10), inw(c->io_base + 0x12));
    }
}

static void uhci_rebuild(uhci_controller_t* c) {
    /* Each periodic tier leads into the next faster tier and then the async
       QH. The frame list stays fixed; only horizontal links are updated. */
    uint32_t next_link = uhci_link_qh(c, &c->mem->control_qh);
    for (int level = 0; level < UHCI_PERIODIC_LEVELS; level++) {
        for (int i = UHCI_MAX_INTR_SLOTS - 1; i >= 0; i--) {
            uhci_intr_t* slot = &c->mem->interrupts[i];
            if (!slot->used || slot->period_level != level) continue;
            slot->qh.head = next_link;
            next_link = uhci_link_qh(c, &slot->qh);
        }
        c->mem->periodic_qhs[level].head = next_link;
        next_link = uhci_link_qh(c, &c->mem->periodic_qhs[level]);
    }
    /* Keep RUN set so low-speed devices continue seeing USB Keep-Alive. */
    dma_sync_for_device(&c->dma);
}

static uint8_t uhci_period_level(unsigned int interval) {
    uint8_t level = 0;
    while (level + 1 < UHCI_PERIODIC_LEVELS && (2u << level) <= interval) {
        level++;
    }
    return level;
}

static void uhci_init_schedule(uhci_controller_t* c) {
    c->mem->control_qh.head = 1;
    c->mem->control_qh.element = 1;
    for (int i = 0; i < UHCI_PERIODIC_LEVELS; i++) {
        c->mem->periodic_qhs[i].element = 1;
    }
    for (unsigned int i = 0; i < 1024; i++) {
        uint8_t level = 0;
        while (level + 1 < UHCI_PERIODIC_LEVELS && !(i & ((2u << level) - 1u))) {
            level++;
        }
        c->mem->frame_list[i] = uhci_link_qh(c, &c->mem->periodic_qhs[level]);
    }
    uhci_rebuild(c);
}

static void uhci_ensure_running(uhci_controller_t* c, bool force_kick) {
    uint16_t sts = inw(c->io_base + 0x02);
    if (sts & 0x003Eu) {
        outw(c->io_base + 0x02, (uint16_t)(sts & 0x003Eu));
    }
    uint16_t cmd = inw(c->io_base);
    if (force_kick || (sts & UHCI_STS_HALTED) || !(cmd & UHCI_CMD_RUN)) {
        uhci_diag_log(c, force_kick ? "kick" : "halted/stopped recover",
                      0, cmd, sts, 0);
        uint16_t saved = 0;
        (void)uhci_stop(c, &saved);
        outw(c->io_base + 0x02, 0x003Eu);
        outl(c->io_base + 0x08, uhci_phys(c, c->mem->frame_list));
        outw(c->io_base + 0x06, (uint16_t)(inw(c->io_base + 0x06) & 0x03FFu));
        dma_sync_for_device(&c->dma);
        outw(c->io_base, UHCI_CMD_ACTIVE);
    } else if ((cmd & 0x0018u) || (cmd & UHCI_CMD_ACTIVE) != UHCI_CMD_ACTIVE) {
        uhci_diag_log(c, "normalize USBCMD", 0, cmd, sts, 0);
        outw(c->io_base, (uint16_t)((cmd & ~0x0018u) | UHCI_CMD_ACTIVE));
    }
}

static void uhci_program_td(uhci_controller_t* c, uhci_td_t* td,
                            uint8_t pid, uint8_t address, uint8_t endpoint,
                            bool toggle, bool low_speed, bool spd,
                            uint32_t data_phys, int length) {
    memset((void*)td, 0, sizeof(*td));
    td->control = UHCI_TD_ACTIVE | (3u << 27) |
                  (spd ? (1u << 29) : 0u) |
                  (low_speed ? (1u << 26) : 0u);
    td->token = pid | ((uint32_t)(address & 0x7F) << 8) |
                ((uint32_t)(endpoint & 0x0F) << 15) |
                ((toggle ? 1u : 0u) << 19) |
                (uhci_length(length) << 21);
    td->buffer = data_phys;
    (void)c;
}

static void uhci_release_intr_slot(uhci_controller_t* c, uhci_intr_t* slot) {
    /* Leave descriptors intact for two USB frames after unlinking: the
       controller may still be walking the old schedule. Do not sleep here. */
    slot->endpoint->hcd_priv = NULL;
    slot->used = false;
    uhci_rebuild(c);
    slot->reusable_at_ns = cpu_monotonic_ns() + 2000000ULL;
}

static int uhci_control(usb_hci_t* hci, usb_device_t* device,
                        const usb_setup_packet_t* setup, void* data,
                        int length, int direction) {
    uhci_controller_t* c = hci->priv;
    if (!c || !device || !setup || length < 0 || length > 1024) return -1;
    dma_sync_for_device(&c->dma);

    memcpy(c->mem->setup_buffer, setup, 8);
    if (length > 0 && data && direction == USB_DIR_OUT) {
        memcpy(c->mem->data_buffer, data, (size_t)length);
    }

    bool low = device->speed == USB_SPEED_LOW;
    int max_pkt = device->max_packet0 ? (int)device->max_packet0 : (low ? 8 : 64);
    if (max_pkt < 8) max_pkt = 8;
    if (max_pkt > 64) max_pkt = 64;

    uhci_program_td(c, &c->mem->setup_td, 0x2D, device->address, 0,
                    false, low, false, uhci_phys(c, c->mem->setup_buffer), 8);

    int num_data_tds = 0;
    if (length > 0) {
        uint8_t pid = direction == USB_DIR_IN ? 0x69 : 0xE1;
        bool toggle = true;
        int offset = 0;
        while (offset < length && num_data_tds < UHCI_MAX_DATA_TDS) {
            int chunk = length - offset;
            if (chunk > max_pkt) chunk = max_pkt;
            uhci_td_t* td = &c->mem->data_tds[num_data_tds];
            uhci_program_td(c, td, pid, device->address, 0,
                            toggle, low, direction == USB_DIR_IN,
                            uhci_phys(c, c->mem->data_buffer + offset), chunk);
            if (num_data_tds > 0) {
                c->mem->data_tds[num_data_tds - 1].link =
                    (uhci_phys(c, td) & ~0x0Fu) | 4u;
            }
            toggle = !toggle;
            offset += chunk;
            num_data_tds++;
        }
        c->mem->setup_td.link = (uhci_phys(c, &c->mem->data_tds[0]) & ~0x0Fu) | 4u;
        c->mem->data_tds[num_data_tds - 1].link =
            (uhci_phys(c, &c->mem->status_td) & ~0x0Fu) | 4u;
    } else {
        c->mem->setup_td.link = (uhci_phys(c, &c->mem->status_td) & ~0x0Fu) | 4u;
    }

    uhci_program_td(c, &c->mem->status_td,
                    (length > 0 && direction == USB_DIR_IN) ? 0xE1 : 0x69,
                    device->address, 0, true, low, false, 0, 0);
    c->mem->status_td.link = 1;
    c->mem->control_qh.element = uhci_phys(c, &c->mem->setup_td) & ~0x0Fu;
    dma_sync_for_device(&c->dma);

    uhci_ensure_running(c, false);
    int result = -1;
    bool failed = false;
    for (int timeout = 0; timeout < 500; timeout++) {
        dma_sync_for_cpu(&c->dma);
        uint32_t setup_ctrl = c->mem->setup_td.control;
        if (setup_ctrl & UHCI_TD_ERROR) {
            failed = true;
            break;
        }
        /* Wake idle UHCI schedule walker (e.g. VMware virtual UHCI) if TD untouched */
        if ((timeout == 5 || timeout == 25) &&
            (setup_ctrl & UHCI_TD_ACTIVE) &&
            (setup_ctrl & 0x007F0000u) == 0) {
            c->mem->control_qh.element = uhci_phys(c, &c->mem->setup_td) & ~0x0Fu;
            uhci_ensure_running(c, true);
        }
        for (int k = 0; k < num_data_tds; k++) {
            uint32_t ctrl = c->mem->data_tds[k].control;
            if (ctrl & UHCI_TD_ERROR) {
                failed = true;
                break;
            }
            if (!(ctrl & UHCI_TD_ACTIVE)) {
                int act = (int)((ctrl + 1u) & 0x7FFu);
                int expected = (k == num_data_tds - 1)
                                   ? (length - k * max_pkt)
                                   : max_pkt;
                if (act < expected &&
                    (c->mem->status_td.control & UHCI_TD_ACTIVE)) {
                    /* Short packet: jump QH directly to status stage */
                    c->mem->control_qh.element =
                        uhci_phys(c, &c->mem->status_td) & ~0x0Fu;
                    dma_sync_for_device(&c->dma);
                    break;
                }
            } else {
                break;
            }
        }
        if (failed) break;
        if (c->mem->status_td.control & UHCI_TD_ERROR) {
            failed = true;
            break;
        }
        if (!(c->mem->status_td.control & UHCI_TD_ACTIVE)) {
            result = 0;
            break;
        }
        usb_delay_ms(1);
    }
    c->mem->control_qh.element = 1;
    dma_sync_for_cpu(&c->dma);
    if (result < 0) {
        uint32_t d_ctrl = num_data_tds > 0 ? c->mem->data_tds[0].control : 0;
        for (int k = 0; k < num_data_tds; k++) {
            if (c->mem->data_tds[k].control & UHCI_TD_ERROR) {
                d_ctrl = c->mem->data_tds[k].control;
                break;
            }
        }
        log_printf("[UHCI] control failed setup=0x%08x data=0x%08x status=0x%08x\n",
                   c->mem->setup_td.control, d_ctrl,
                   c->mem->status_td.control);
        return -1;
    }

    if (length > 0 && direction == USB_DIR_IN && data) {
        int total_actual = 0;
        for (int k = 0; k < num_data_tds; k++) {
            uint32_t ctrl = c->mem->data_tds[k].control;
            if (ctrl & UHCI_TD_ACTIVE) break;
            int act = (int)((ctrl + 1u) & 0x7FFu);
            int expected = (k == num_data_tds - 1)
                               ? (length - k * max_pkt)
                               : max_pkt;
            if (act > expected) act = expected;
            total_actual += act;
            if (act < expected) break;
        }
        if (total_actual > length) total_actual = length;
        memcpy(data, c->mem->data_buffer, (size_t)total_actual);
        result = total_actual;
    } else {
        result = length;
    }
    return result;
}

static uint32_t uhci_intr_td_ptr(uhci_controller_t* c, uhci_intr_t* slot,
                                 unsigned int index) {
    /* Breadth-first link: visit each interrupt endpoint once per frame. */
    return uhci_phys(c, &slot->tds[index]);
}

static void uhci_arm_intr_td(uhci_controller_t* c, uhci_intr_t* slot,
                             unsigned int index, bool toggle, uint32_t link) {
    usb_device_t* dev = slot->device;
    uhci_td_t* td = &slot->tds[index];
    /* Each TD is a separate report. A short packet must advance the QH. */
    uhci_program_td(c, td, 0x69, dev->address, slot->endpoint->number,
                    toggle, dev->speed == USB_SPEED_LOW, false,
                    uhci_phys(c, slot->buffers[index]), slot->req_length);
    td->link = link;
}

static void uhci_resume_intr_queue(uhci_controller_t* c, uhci_intr_t* slot) {
    if (!(slot->qh.element & 1u)) return;
    /* The HC may have already fetched the old tail's terminator when
       software appended a TD. Restart at the first unconsumed active TD. */
    for (unsigned int k = 0; k < UHCI_INTR_TD_COUNT; k++) {
        unsigned int index = (slot->head + k) % UHCI_INTR_TD_COUNT;
        uint32_t status = slot->tds[index].control;
        if (status & UHCI_TD_ACTIVE) {
            slot->qh.element = uhci_intr_td_ptr(c, slot, index);
            dma_sync_for_device(&c->dma);
            break;
        }
        if (status & UHCI_TD_ERROR) break;
    }
}

static int uhci_intr_in(usb_hci_t* hci, usb_device_t* device,
                        usb_endpoint_t* endpoint, void* data, int length) {
    uhci_controller_t* c = hci->priv;
    if (!c || !device || !endpoint || !data || length <= 0) return -1;

    uhci_intr_t* slot = endpoint->hcd_priv;
    if (!slot) {
        uint64_t now = cpu_monotonic_ns();
        for (int i = 0; i < UHCI_MAX_INTR_SLOTS; i++) {
            uhci_intr_t* candidate = &c->mem->interrupts[i];
            if (!candidate->used && now >= candidate->reusable_at_ns) {
                slot = candidate;
                break;
            }
        }
        if (!slot) return -1;
        bool low_speed = device->speed == USB_SPEED_LOW;
        int xfer_len = length > 64 ? 64 : length;
        if (endpoint->max_packet && xfer_len > (int)endpoint->max_packet) {
            xfer_len = (int)endpoint->max_packet;
        }
        memset(slot, 0, sizeof(*slot));
        slot->used = true;
        slot->device = device;
        slot->endpoint = endpoint;
        slot->req_length = xfer_len;
        slot->period_level = uhci_period_level(endpoint->interval ? endpoint->interval :
                                              (low_speed ? 8u : 1u));
        endpoint->hcd_priv = slot;
        for (unsigned int i = 0; i < UHCI_INTR_TD_COUNT; i++) {
            uint32_t link = i + 1 < UHCI_INTR_TD_COUNT ?
                            uhci_intr_td_ptr(c, slot, i + 1) : 1u;
            uhci_arm_intr_td(c, slot, i, endpoint->toggle ^ (i & 1u), link);
        }
        slot->qh.element = uhci_intr_td_ptr(c, slot, 0);
        dma_sync_for_device(&c->dma);
        uhci_rebuild(c);
        return 0;
    }

    dma_sync_for_cpu(&c->dma);
    unsigned int head = slot->head;
    uhci_td_t* td = &slot->tds[head];
    uint32_t status = td->control;
    if (status & UHCI_TD_ACTIVE) {
        uhci_resume_intr_queue(c, slot);
        return 0;
    }
    if (status & UHCI_TD_ERROR) {
        if (status & UHCI_TD_STALLED) {
            if (log_is_full_mode()) {
                uhci_diag_log(c, "interrupt endpoint stalled", 0,
                              inw(c->io_base), inw(c->io_base + 0x02), 0);
            }
            uhci_release_intr_slot(c, slot);
            return -1;
        }
        /* A failed transaction leaves the QH at this TD and does not
           consume its toggle. Retry it in place; preserve all later TDs. */
        td->control = UHCI_TD_ACTIVE | (3u << 27) | (status & (1u << 26));
        dma_sync_for_device(&c->dma);
        uhci_resume_intr_queue(c, slot);
        return 0;
    }

    /* The HC writes TD status before advancing the QH element. Wait for
       both before recycling a descriptor into the back of the queue. */
    if ((slot->qh.element & ~0x0Fu) == uhci_intr_td_ptr(c, slot, head)) return 0;
    int actual = (int)((status + 1u) & 0x7FFu);
    if (actual > slot->req_length) actual = slot->req_length;
    if (actual > length) actual = length;
    if (actual > 0) memcpy(data, slot->buffers[head], (size_t)actual);

    unsigned int tail = (head + UHCI_INTR_TD_COUNT - 1u) % UHCI_INTR_TD_COUNT;
    endpoint->toggle ^= 1u;
    uhci_arm_intr_td(c, slot, head,
                     endpoint->toggle ^ ((UHCI_INTR_TD_COUNT - 1u) & 1u), 1u);
    dma_sync_for_device(&c->dma);
    slot->tds[tail].link = uhci_intr_td_ptr(c, slot, head);
    slot->head = (head + 1u) % UHCI_INTR_TD_COUNT;
    dma_sync_for_device(&c->dma);
    uhci_resume_intr_queue(c, slot);
    return actual;
}

static int uhci_bulk(usb_hci_t* hci, usb_device_t* device,
                     usb_endpoint_t* endpoint, void* data, int length,
                     int direction) {
    uhci_controller_t* c = hci->priv;
    if (!c || !device || !endpoint || !data || length <= 0 ||
        length > (int)sizeof(c->mem->data_buffer)) {
        return -1;
    }
    if (direction == USB_DIR_OUT) {
        memcpy(c->mem->data_buffer, data, (size_t)length);
    }
    int max_pkt = endpoint->max_packet ? (int)endpoint->max_packet : 64;
    if (max_pkt < 8) max_pkt = 8;
    if (max_pkt > 64) max_pkt = 64;

    uint8_t pid = direction == USB_DIR_IN ? 0x69 : 0xE1;
    int num_tds = 0;
    int offset = 0;
    uint8_t toggle = endpoint->toggle;
    while (offset < length && num_tds < UHCI_MAX_DATA_TDS) {
        int chunk = length - offset;
        if (chunk > max_pkt) chunk = max_pkt;
        uhci_td_t* td = &c->mem->data_tds[num_tds];
        uhci_program_td(c, td, pid, device->address, endpoint->number,
                        toggle != 0, device->speed == USB_SPEED_LOW,
                        direction == USB_DIR_IN,
                        uhci_phys(c, c->mem->data_buffer + offset), chunk);
        if (num_tds > 0) {
            c->mem->data_tds[num_tds - 1].link =
                (uhci_phys(c, td) & ~0x0Fu) | 4u;
        }
        toggle ^= 1;
        offset += chunk;
        num_tds++;
    }
    c->mem->data_tds[num_tds - 1].link = 1;
    c->mem->control_qh.element =
        uhci_phys(c, &c->mem->data_tds[0]) & ~0x0Fu;
    dma_sync_for_device(&c->dma);
    uhci_ensure_running(c, false);

    int result = -1;
    bool failed = false;
    for (int timeout = 0; timeout < 500; timeout++) {
        dma_sync_for_cpu(&c->dma);
        if ((timeout == 5 || timeout == 25) &&
            (c->mem->data_tds[0].control & UHCI_TD_ACTIVE) &&
            (c->mem->data_tds[0].control & 0x007F0000u) == 0) {
            c->mem->control_qh.element =
                uhci_phys(c, &c->mem->data_tds[0]) & ~0x0Fu;
            uhci_ensure_running(c, true);
        }
        bool all_done = true;
        for (int k = 0; k < num_tds; k++) {
            uint32_t ctrl = c->mem->data_tds[k].control;
            if (ctrl & UHCI_TD_ERROR) {
                failed = true;
                break;
            }
            if (ctrl & UHCI_TD_ACTIVE) {
                all_done = false;
                break;
            }
            int act = (int)((ctrl + 1u) & 0x7FFu);
            int expected = (k == num_tds - 1) ? (length - k * max_pkt) : max_pkt;
            if (act < expected) {
                all_done = true;
                break;
            }
        }
        if (failed) break;
        if (all_done) {
            result = 0;
            break;
        }
        usb_delay_ms(1);
    }
    c->mem->control_qh.element = 1;
    dma_sync_for_cpu(&c->dma);
    if (result != 0) return -1;

    int total_actual = 0;
    for (int k = 0; k < num_tds; k++) {
        uint32_t ctrl = c->mem->data_tds[k].control;
        if (ctrl & UHCI_TD_ACTIVE) break;
        endpoint->toggle ^= 1;
        int act = (int)((ctrl + 1u) & 0x7FFu);
        int expected = (k == num_tds - 1) ? (length - k * max_pkt) : max_pkt;
        if (act > expected) act = expected;
        total_actual += act;
        if (act < expected) break;
    }
    if (direction == USB_DIR_IN) {
        if (total_actual > length) total_actual = length;
        memcpy(data, c->mem->data_buffer, (size_t)total_actual);
        return total_actual;
    }
    return length;
}

static void uhci_device_release(usb_hci_t* hci, usb_device_t* device) {
    uhci_controller_t* c = hci->priv;
    if (!c || !device) return;
    for (int i = 0; i < UHCI_MAX_INTR_SLOTS; i++) {
        uhci_intr_t* slot = &c->mem->interrupts[i];
        if (slot->used && slot->device == device) {
            uhci_release_intr_slot(c, slot);
        }
    }
}

static int uhci_port_reset(usb_hci_t* hci, uint8_t port) {
    uhci_controller_t* c = hci->priv;
    if (!c || port < 1 || port > 2) return USB_SPEED_UNKNOWN;
    uint16_t reg = c->io_base + (port == 1 ? 0x10 : 0x12);
    uint16_t status = inw(reg);
    if (!(status & UHCI_PORT_CONNECT)) return USB_SPEED_UNKNOWN;

    /* FreeBSD uhci.c port reset sequence (RWC bits masked properly) */
    outw(reg, (uint16_t)(UHCI_PORT_RESET));
    usb_delay_ms(50);
    outw(reg, (uint16_t)0);
    usb_delay_ms(10);

    for (int i = 0; i < 10; i++) {
        outw(reg, (uint16_t)(UHCI_PORT_ENABLED | UHCI_PORT_CHANGES));
        usb_delay_ms(5);
        status = inw(reg);
        if (!(status & UHCI_PORT_CONNECT)) return USB_SPEED_UNKNOWN;
        if (status & UHCI_PORT_ENABLED) break;
    }
    if (status & UHCI_PORT_CHANGES) {
        outw(reg, (uint16_t)((status & ~UHCI_PORT_SUSPEND) | UHCI_PORT_CHANGES));
    }
    usb_delay_ms(10);
    status = inw(reg);
    if (!(status & UHCI_PORT_CONNECT) || !(status & UHCI_PORT_ENABLED)) {
        return USB_SPEED_UNKNOWN;
    }
    return (status & UHCI_PORT_LOW) ? USB_SPEED_LOW : USB_SPEED_FULL;
}

static void uhci_poll(usb_hci_t* hci) {
    uhci_controller_t* c = hci->priv;
    if (!c) return;
    uhci_ensure_running(c, false);
    /* Allow the initial boot probes before the APIC ticks are running. */
    uint64_t now = apic_get_ticks();
    if (now && now < c->next_port_poll_tick) return;
    c->next_port_poll_tick = now + 5u;
    for (uint8_t port = 1; port <= 2; port++) {
        uint16_t reg = c->io_base + (port == 1 ? 0x10 : 0x12);
        uint32_t bit = 1u << (port - 1);
        uint16_t status = inw(reg);
        if (status & UHCI_PORT_CHANGES) {
            outw(reg, status);
            status = inw(reg);
        }
        if (!(status & UHCI_PORT_CONNECT)) {
            if (c->ports_seen & bit) {
                usb_disconnect_port(hci, port);
                c->ports_seen &= ~bit;
            }
            c->retry_tick[port - 1] = 0;
            continue;
        }
        if (c->ports_seen & bit) {
            if (status & UHCI_PORT_SUSPEND) {
                uhci_diag_log(c, "port suspended", port,
                              inw(c->io_base), inw(c->io_base + 0x02), status);
                /* Force exit suspend: drive Resume for 20ms then clear Resume/Suspend */
                outw(reg, (uint16_t)((status & ~UHCI_PORT_CHANGES) | UHCI_PORT_RESUME));
                usb_delay_ms(20);
                outw(reg, (uint16_t)((status & ~(UHCI_PORT_SUSPEND | UHCI_PORT_RESUME | UHCI_PORT_CHANGES)) | UHCI_PORT_ENABLED));
                usb_delay_ms(2);
                if (!(inw(reg) & UHCI_PORT_ENABLED)) {
                    usb_disconnect_port(hci, port);
                    c->ports_seen &= ~bit;
                }
            } else if (!(status & UHCI_PORT_ENABLED)) {
                uhci_diag_log(c, "port disabled", port,
                              inw(c->io_base), inw(c->io_base + 0x02), status);
                /* Port unexpectedly disabled: re-enable; re-enumerate if failed */
                outw(reg, (uint16_t)((status & ~(UHCI_PORT_SUSPEND | UHCI_PORT_CHANGES)) | UHCI_PORT_ENABLED));
                usb_delay_ms(2);
                if (!(inw(reg) & UHCI_PORT_ENABLED)) {
                    usb_disconnect_port(hci, port);
                    c->ports_seen &= ~bit;
                }
            }
            continue;
        }
        if (c->retry_tick[port - 1] > apic_get_ticks()) continue;
        uint8_t speed = (uint8_t)uhci_port_reset(hci, port);
        if (speed) {
            log_printf("[UHCI] root port %u %s connected\n",
                       port, usb_speed_name(speed));
            if (usb_enumerate(hci, port, speed) == 0) {
                c->ports_seen |= bit;
                c->retry_tick[port - 1] = 0;
            } else {
                c->retry_tick[port - 1] = apic_get_ticks() + 10;
            }
        } else {
            c->retry_tick[port - 1] = apic_get_ticks() + 10;
        }
    }
}

int uhci_probe(const pci_device_t* device) {
    if (!device || g_uhci_count >= UHCI_MAX_CONTROLLERS) return -1;
    int io_bar = -1;
    for (int i = 0; i < PCI_BAR_COUNT; i++) {
        if (device->bar[i].valid && device->bar[i].is_io) {
            io_bar = i;
            break;
        }
    }
    if (io_bar < 0 || device->bar[io_bar].address > 0xFFFF) return -1;
    if (usb_legacy_handoff(device) != 0) {
        log_printf("[UHCI] Legacy ownership not released; PS/2 fallback remains active\n");
        return -1;
    }

    /* FreeBSD uhci_pci.c: Disable UHCI Legacy Support SMI at PCI reg 0xC0 */
    uint32_t legsup = pci_config_read(device->bus, device->slot,
                                      device->function, 0xC0);
    pci_config_write(device->bus, device->slot, device->function,
                     0xC0, (legsup & 0xFFFF0000u) | 0x8F00u);

    uhci_controller_t* c = &g_uhci[g_uhci_count];
    memset(c, 0, sizeof(*c));
    c->pci = device;
    c->io_base = (uint16_t)(device->bar[io_bar].address & ~0x1Fu);
    if (!c->io_base) return -1;
    if (usb_dma_alloc_zero(sizeof(uhci_dma_t), UINT32_MAX, PAGE_SIZE,
                           &c->dma) != 0) {
        return -1;
    }
    c->mem = (uhci_dma_t*)c->dma.virt_addr;
    pci_enable_io(device);
    pci_enable_bus_master(device);

    /* FreeBSD uhci_init: Global reset followed by Host Controller Reset */
    outw(c->io_base, UHCI_CMD_GRESET);
    usb_delay_ms(20);
    outw(c->io_base, 0);
    usb_delay_ms(10);

    outw(c->io_base, UHCI_CMD_RESET);
    for (int i = 0; i < 100 && (inw(c->io_base) & UHCI_CMD_RESET); i++) {
        usb_delay_ms(1);
    }
    outw(c->io_base, 0);
    outw(c->io_base + 0x02, 0x003F);
    outw(c->io_base + 0x04, 0);
    outb(c->io_base + 0x0C, 0x40);

    memset(c->mem, 0, sizeof(*c->mem));
    uhci_init_schedule(c);
    uint32_t frame_phys = uhci_phys(c, c->mem->frame_list);
    if (frame_phys & 0xFFF) {
        log_printf("[UHCI] Frame list is not 4KB aligned\n");
        return -1;
    }
    outl(c->io_base + 0x08, frame_phys);
    outw(c->io_base + 0x06, 0);
    outw(c->io_base, UHCI_CMD_ACTIVE);
    usb_delay_ms(10);
    if (inw(c->io_base + 0x02) & UHCI_STS_HALTED) {
        log_printf("[UHCI] Controller remained halted\n");
        return -1;
    }

    c->hci.name = "UHCI 1.1";
    c->hci.kind = USB_HCI_KIND_UHCI;
    c->hci.priv = c;
    c->hci.root_ports = 2;
    c->hci.supports_hubs = true;
    c->hci.control = uhci_control;
    c->hci.bulk = uhci_bulk;
    c->hci.intr_in = uhci_intr_in;
    c->hci.port_reset = uhci_port_reset;
    c->hci.device_release = uhci_device_release;
    c->hci.poll = uhci_poll;
    usb_register_hci(&c->hci);
    g_uhci_count++;
    uhci_poll(&c->hci);
    return 0;
}
