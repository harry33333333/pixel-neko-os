#include "usb_ehci.h"
#include "usb_core.h"
#include "usb_compat.h"
#include "apic.h"
#include "dma.h"
#include "log.h"
#include "string.h"
#include "spinlock.h"

#define EHCI_MAX_CONTROLLERS 4
#define EHCI_MAX_INTR_SLOTS  12

/*
 * Per Intel EHCI Specification 1.0 Appendix B (64-bit Data Structures):
 * When HCCPARAMS.AC64 == 1 (e.g. Intel 5 Series / H55 Express 8086:3b34 & 3b3c),
 * hardware unconditionally accesses the 5 extended buffer pointer dwords
 * (offsets 0x20..0x33 in qTD and offsets 0x30..0x43 in QH).
 * Including ext_buffer[5] and aligning to 64 bytes is valid for both 32-bit
 * (AC64 == 0) and 64-bit (AC64 == 1) EHCI controllers and prevents setup_qtd's
 * extended pointers from overlapping data_qtd!
 */
typedef struct {
    volatile uint32_t next;
    volatile uint32_t alt_next;
    volatile uint32_t token;
    volatile uint32_t buffer[5];
    volatile uint32_t ext_buffer[5];
    uint32_t pad[3];
} __attribute__((aligned(64))) ehci_qtd_t;

typedef struct {
    volatile uint32_t head;
    volatile uint32_t epchar;
    volatile uint32_t epcap;
    volatile uint32_t current_qtd;
    volatile uint32_t next_qtd;
    volatile uint32_t alt_qtd;
    volatile uint32_t token;
    volatile uint32_t buffer[5];
    volatile uint32_t ext_buffer[5];
    uint32_t pad[5];
} __attribute__((aligned(64))) ehci_qh_t;

typedef struct {
    bool used;
    usb_device_t* device;
    usb_endpoint_t* endpoint;
    int transfer_length;
    ehci_qh_t qh;
    ehci_qtd_t qtd;
    ehci_qtd_t dummy;
    uint8_t buffer[64] __attribute__((aligned(32)));
} ehci_intr_t;

#define EHCI_MAX_ASYNC_URBS 16

typedef struct {
    usb_urb_t* urb;
    ehci_qh_t qh;
    ehci_qtd_t qtd;
    ehci_qtd_t dummy;
} ehci_async_urb_t;

typedef struct {
    uint32_t periodic[1024] __attribute__((aligned(4096)));
    ehci_qh_t async_qh;
    ehci_qh_t control_qh;
    ehci_qtd_t setup_qtd;
    ehci_qtd_t data_qtd;
    ehci_qtd_t status_qtd;
    ehci_qh_t bulk_qh;
    ehci_qtd_t bulk_qtd;
    ehci_qtd_t bulk_dummy;
    uint8_t setup_buffer[8] __attribute__((aligned(32)));
    uint8_t data_buffer[16384] __attribute__((aligned(4096)));
    ehci_intr_t interrupts[EHCI_MAX_INTR_SLOTS];
    ehci_async_urb_t async_urbs[EHCI_MAX_ASYNC_URBS];
} ehci_dma_t;

typedef struct {
    volatile uint8_t* mmio;
    const pci_device_t* pci;
    dma_buffer_t dma;
    ehci_dma_t* mem;
    usb_hci_t hci;
    uint32_t operational;
    uint8_t ports;
    uint32_t ports_seen;
    uint64_t retry_tick[16];
    uint64_t next_port_poll_tick;
    bool companion_present;
    spinlock_t async_lock;
} ehci_controller_t;

static ehci_controller_t g_ehci[EHCI_MAX_CONTROLLERS];
static uint32_t g_ehci_count = 0;

static void ehci_release(usb_hci_t* hci, usb_device_t* device);

#define EHCI_CMD_RUN       (1u << 0)
#define EHCI_CMD_RESET     (1u << 1)
#define EHCI_CMD_PERIODIC  (1u << 4)
#define EHCI_CMD_ASYNC     (1u << 5)
#define EHCI_CMD_IAAD      (1u << 6)
#define EHCI_STS_HALTED    (1u << 12)
#define EHCI_STS_IAAD      (1u << 5)

#define EHCI_PORT_CONNECT   (1u << 0)
#define EHCI_PORT_CSC       (1u << 1)
#define EHCI_PORT_ENABLED   (1u << 2)
#define EHCI_PORT_PEC       (1u << 3)
#define EHCI_PORT_OVER      (1u << 5)
#define EHCI_PORT_RESET     (1u << 8)
#define EHCI_PORT_LINE_MASK (3u << 10)
#define EHCI_PORT_LINE_LOW  (1u << 10)
#define EHCI_PORT_POWER     (1u << 12)
#define EHCI_PORT_OWNER     (1u << 13)
#define EHCI_PORT_RWC       (EHCI_PORT_CSC | EHCI_PORT_PEC | EHCI_PORT_OVER)

#define EHCI_QTD_ACTIVE     (1u << 7)
#define EHCI_QTD_HALTED     (1u << 6)
#define EHCI_QTD_PID_OUT    0u
#define EHCI_QTD_PID_IN     1u
#define EHCI_QTD_PID_SETUP  2u

static uint32_t ehci_reg_read(ehci_controller_t* c, uint32_t offset) {
    return *(volatile uint32_t*)(c->mmio + offset);
}

static void ehci_reg_write(ehci_controller_t* c, uint32_t offset, uint32_t value) {
    *(volatile uint32_t*)(c->mmio + offset) = value;
}

static uint32_t ehci_phys(ehci_controller_t* c, const void* pointer) {
    return (uint32_t)(c->dma.phys_addr +
                      ((const uint8_t*)pointer - (uint8_t*)c->mem));
}

static uint32_t ehci_qh_link(ehci_controller_t* c, ehci_qh_t* qh) {
    return ehci_phys(c, qh) | 2u;
}

static void ehci_qtd_init_phys(ehci_controller_t* c, ehci_qtd_t* qtd,
                               uint32_t pid, uint32_t first_phys, int length,
                               bool toggle) {
    (void)c;
    memset((void*)qtd, 0, sizeof(*qtd));
    qtd->next = 1;
    qtd->alt_next = 1;
    qtd->token = EHCI_QTD_ACTIVE | (3u << 10) | (pid << 8) |
                 ((uint32_t)length << 16) |
                 (toggle ? (1u << 31) : 0);
    if (length > 0 && first_phys) {
        uint32_t first = first_phys;
        uint32_t last = first + (uint32_t)length - 1u;
        qtd->buffer[0] = first;
        uint32_t page = (first & 0xFFFFF000u) + 0x1000u;
        uint32_t last_page = last & 0xFFFFF000u;
        for (int idx = 1; idx < 5 && page <= last_page; idx++, page += 0x1000u) {
            qtd->buffer[idx] = page;
        }
    }
}

static void ehci_qtd_init(ehci_controller_t* c, ehci_qtd_t* qtd,
                          uint32_t pid, const void* buffer, int length,
                          bool toggle) {
    ehci_qtd_init_phys(c, qtd, pid,
                       (length > 0 && buffer) ? ehci_phys(c, buffer) : 0,
                       length, toggle);
}

static int ehci_qtd_complete(const ehci_qtd_t* qtd) {
    return !(qtd->token & EHCI_QTD_ACTIVE) &&
           !(qtd->token & EHCI_QTD_HALTED);
}

static void ehci_program_qh_caps(ehci_qh_t* qh, usb_device_t* device,
                                 uint8_t ep_num, uint16_t max_pkt,
                                 bool is_control, bool is_intr) {
    uint32_t speed = device->speed == USB_SPEED_HIGH ? 2u :
                     (device->speed == USB_SPEED_LOW ? 1u : 0u);
    uint32_t c_flag = (device->speed != USB_SPEED_HIGH && is_control)
                          ? (1u << 27)
                          : 0u;
    uint32_t rl = is_intr ? 0u : (8u << 28);
    /* Bit 14 (DTC): use data toggle from qTD */
    qh->epchar = (device->address & 0x7Fu) |
                 ((uint32_t)(ep_num & 0x0Fu) << 8) |
                 (speed << 12) |
                 (1u << 14) |
                 ((uint32_t)(max_pkt & 0x7FFu) << 16) |
                 c_flag | rl;

    if (device->speed == USB_SPEED_HIGH) {
        qh->epcap = (1u << 30) | (is_intr ? 0x01u : 0x00u);
    } else {
        uint8_t hub_addr = device->hs_hub_address ? device->hs_hub_address
                                                  : device->parent_hub_address;
        uint8_t port_num = device->hs_port_number ? device->hs_port_number
                                                  : device->parent_port;
        uint32_t split = ((uint32_t)(hub_addr & 0x7Fu) << 16) |
                         ((uint32_t)(port_num & 0x7Fu) << 23);
        if (is_intr) {
            qh->epcap = (1u << 30) | split | (0x1Cu << 8) | 0x01u;
        } else {
            qh->epcap = (1u << 30) | split;
        }
    }
}

static void ehci_rebuild_periodic(ehci_controller_t* c) {
    ehci_qh_t* first = NULL;
    ehci_qh_t* previous = NULL;
    for (int i = 0; i < EHCI_MAX_INTR_SLOTS; i++) {
        ehci_intr_t* slot = &c->mem->interrupts[i];
        if (!slot->used) continue;
        slot->qh.head = 1;
        if (previous) previous->head = ehci_qh_link(c, &slot->qh);
        else first = &slot->qh;
        previous = &slot->qh;
    }
    uint32_t head = first ? ehci_qh_link(c, first) : 1;
    for (int i = 0; i < 1024; i++) c->mem->periodic[i] = head;
    dma_sync_for_device(&c->dma);
}

static void ehci_doorbell_wait(ehci_controller_t* c) {
    uint32_t cmd = ehci_reg_read(c, c->operational);
    ehci_reg_write(c, c->operational, cmd | EHCI_CMD_IAAD);
    for (int spin = 0; spin < 4000; spin++) {
        if (ehci_reg_read(c, c->operational + 0x04) & EHCI_STS_IAAD) {
            ehci_reg_write(c, c->operational + 0x04, EHCI_STS_IAAD);
            return;
        }
        __asm__ volatile ("pause");
    }
    for (int timeout = 0; timeout < 20; timeout++) {
        if (ehci_reg_read(c, c->operational + 0x04) & EHCI_STS_IAAD) {
            ehci_reg_write(c, c->operational + 0x04, EHCI_STS_IAAD);
            break;
        }
        usb_delay_ms(1);
    }
}

/* Insert a QH at the head of the asynchronous schedule, preserving any
 * other QHs already linked (control, bulk and async URBs). */
static void ehci_async_insert(ehci_controller_t* c, ehci_qh_t* qh) {
    uint64_t flags = spin_lock_irqsave(&c->async_lock);
    qh->head = c->mem->async_qh.head;
    dma_sync_for_device(&c->dma);
    c->mem->async_qh.head = ehci_qh_link(c, qh);
    dma_sync_for_device(&c->dma);
    spin_unlock_irqrestore(&c->async_lock, flags);
    ehci_doorbell_wait(c);
}

/* Unlink a QH from the asynchronous schedule without disturbing others. */
static void ehci_async_unlink(ehci_controller_t* c, ehci_qh_t* qh) {
    if (!c || !qh) return;
    uint64_t flags = spin_lock_irqsave(&c->async_lock);
    uint32_t target = ehci_phys(c, qh);
    uint32_t base_phys = (uint32_t)c->dma.phys_addr;
    volatile uint32_t* prev_link = &c->mem->async_qh.head;
    for (int i = 0; i < 96; i++) {
        uint32_t link = *prev_link;
        if (link & 1u) break;
        uint32_t addr = link & ~0x1Fu;
        if (addr == target) {
            *prev_link = qh->head;
            break;
        }
        if (addr < base_phys) break;
        uint32_t off = addr - base_phys;
        if (off + sizeof(ehci_qh_t) > c->dma.size) break;
        ehci_qh_t* node = (ehci_qh_t*)((uint8_t*)c->mem + off);
        prev_link = &node->head;
    }
    dma_sync_for_device(&c->dma);
    spin_unlock_irqrestore(&c->async_lock, flags);
    ehci_doorbell_wait(c);
}

static int ehci_control(usb_hci_t* hci, usb_device_t* device,
                        const usb_setup_packet_t* setup, void* data,
                        int length, int direction) {
    ehci_controller_t* c = hci->priv;
    if (!c || !device || !setup || length < 0 || length > 1024) return -1;
    memcpy(c->mem->setup_buffer, setup, 8);
    if (length && direction == USB_DIR_OUT && data) {
        memcpy(c->mem->data_buffer, data, (size_t)length);
    }

    ehci_qtd_init(c, &c->mem->setup_qtd, EHCI_QTD_PID_SETUP,
                  c->mem->setup_buffer, 8, false);
    if (length > 0) {
        ehci_qtd_init(c, &c->mem->data_qtd,
                      direction == USB_DIR_IN ? EHCI_QTD_PID_IN : EHCI_QTD_PID_OUT,
                      c->mem->data_buffer, length, true);
        c->mem->setup_qtd.next = ehci_phys(c, &c->mem->data_qtd);
        c->mem->data_qtd.next = ehci_phys(c, &c->mem->status_qtd);
        c->mem->data_qtd.alt_next = ehci_phys(c, &c->mem->status_qtd);
    } else {
        c->mem->setup_qtd.next = ehci_phys(c, &c->mem->status_qtd);
    }
    ehci_qtd_init(c, &c->mem->status_qtd,
                  (length > 0 && direction == USB_DIR_IN) ? EHCI_QTD_PID_OUT : EHCI_QTD_PID_IN,
                  NULL, 0, true);

    ehci_qh_t* qh = &c->mem->control_qh;
    memset(qh, 0, sizeof(*qh));
    ehci_program_qh_caps(qh, device, 0,
                         device->max_packet0 ? device->max_packet0 : 8,
                         true, false);
    qh->next_qtd = ehci_phys(c, &c->mem->setup_qtd);
    qh->alt_qtd = 1;
    qh->token = 0;
    ehci_async_insert(c, qh);

    int result = -1;
    bool halted = false;
    for (int spin = 0; spin < 8000; spin++) {
        dma_sync_for_cpu(&c->dma);
        if ((c->mem->setup_qtd.token & EHCI_QTD_HALTED) ||
            (length > 0 && (c->mem->data_qtd.token & EHCI_QTD_HALTED)) ||
            (c->mem->status_qtd.token & EHCI_QTD_HALTED)) {
            halted = true;
            break;
        }
        if (ehci_qtd_complete(&c->mem->status_qtd)) {
            result = 0;
            break;
        }
        __asm__ volatile ("pause");
    }
    for (int timeout = 0; result != 0 && !halted && timeout < 500; timeout++) {
        dma_sync_for_cpu(&c->dma);
        if ((c->mem->setup_qtd.token & EHCI_QTD_HALTED) ||
            (length > 0 && (c->mem->data_qtd.token & EHCI_QTD_HALTED)) ||
            (c->mem->status_qtd.token & EHCI_QTD_HALTED)) {
            break;
        }
        if (ehci_qtd_complete(&c->mem->status_qtd)) {
            result = 0;
            break;
        }
        usb_delay_ms(1);
    }

    ehci_async_unlink(c, qh);

    if (result != 0) {
        log_printf("[EHCI] control failed setup=0x%08x data=0x%08x status=0x%08x\n",
                   c->mem->setup_qtd.token, c->mem->data_qtd.token,
                   c->mem->status_qtd.token);
        return -1;
    }
    if (length > 0 && direction == USB_DIR_IN && data) {
        int remaining =
            (int)((c->mem->data_qtd.token >> 16) & 0x7FFF);
        int actual = length - remaining;
        if (actual < 0 || actual > length) actual = length;
        memset(data, 0, (size_t)length);
        memcpy(data, c->mem->data_buffer, (size_t)actual);
        return actual;
    }
    return length;
}

static int ehci_intr_in(usb_hci_t* hci, usb_device_t* device,
                        usb_endpoint_t* endpoint, void* data, int length) {
    ehci_controller_t* c = hci->priv;
    if (!c || !device || !endpoint || !data || length <= 0) return -1;
    int transfer_length = length > 64 ? 64 : length;
    if (endpoint->max_packet > 0 && transfer_length > (int)endpoint->max_packet) {
        transfer_length = (int)endpoint->max_packet;
    }

    ehci_intr_t* slot = endpoint->hcd_priv;
    if (!slot || !slot->used) {
        for (int i = 0; i < EHCI_MAX_INTR_SLOTS; i++) {
            if (!c->mem->interrupts[i].used) {
                slot = &c->mem->interrupts[i];
                break;
            }
        }
        if (!slot) return -1;
        memset(slot, 0, sizeof(*slot));
        slot->used = true;
        slot->device = device;
        slot->endpoint = endpoint;
        slot->transfer_length = transfer_length;
        endpoint->hcd_priv = slot;

        ehci_program_qh_caps(&slot->qh, device, endpoint->number,
                             endpoint->max_packet ? endpoint->max_packet : 8,
                             false, true);
        memset(&slot->dummy, 0, sizeof(slot->dummy));
        slot->dummy.next = 1;
        slot->dummy.alt_next = 1;
        ehci_qtd_init(c, &slot->qtd, EHCI_QTD_PID_IN, slot->buffer,
                      transfer_length, endpoint->toggle != 0);
        slot->qtd.next = ehci_phys(c, &slot->dummy);
        slot->qh.next_qtd = ehci_phys(c, &slot->qtd);
        slot->qh.alt_qtd = 1;
        slot->qh.token = 0;
        ehci_rebuild_periodic(c);
        return 0;
    }

    dma_sync_for_cpu(&c->dma);
    if (slot->qtd.token & EHCI_QTD_ACTIVE) return 0;
    if (slot->qtd.token & EHCI_QTD_HALTED) {
        endpoint->hcd_priv = NULL;
        slot->used = false;
        ehci_rebuild_periodic(c);
        return -1;
    }
    int remaining = (int)((slot->qtd.token >> 16) & 0x7FFF);
    int actual = slot->transfer_length - remaining;
    if (actual < 0) actual = 0;
    if (actual > length) actual = length;
    if (actual > 64) actual = 64;
    if (actual > 0) memcpy(data, slot->buffer, (size_t)actual);
    endpoint->toggle ^= 1;

    memset(&slot->dummy, 0, sizeof(slot->dummy));
    slot->dummy.next = 1;
    slot->dummy.alt_next = 1;
    ehci_qtd_init(c, &slot->qtd, EHCI_QTD_PID_IN, slot->buffer,
                  slot->transfer_length, endpoint->toggle != 0);
    slot->qtd.next = ehci_phys(c, &slot->dummy);
    slot->qh.next_qtd = ehci_phys(c, &slot->qtd);
    slot->qh.alt_qtd = 1;
    slot->qh.token = 0;
    dma_sync_for_device(&c->dma);
    return actual;
}

static int ehci_bulk(usb_hci_t* hci, usb_device_t* device,
                     usb_endpoint_t* endpoint, void* data, int length,
                     int direction) {
    ehci_controller_t* c = hci->priv;
    if (!c || !device || !endpoint || !data || length <= 0 ||
        length > (int)sizeof(c->mem->data_buffer)) {
        return -1;
    }
    if (direction == USB_DIR_OUT) {
        memcpy(c->mem->data_buffer, data, (size_t)length);
    }
    ehci_qtd_init(c, &c->mem->bulk_qtd,
                  direction == USB_DIR_IN ? EHCI_QTD_PID_IN :
                                            EHCI_QTD_PID_OUT,
                  c->mem->data_buffer, length, endpoint->toggle != 0);
    memset(&c->mem->bulk_dummy, 0, sizeof(c->mem->bulk_dummy));
    c->mem->bulk_dummy.next = 1;
    c->mem->bulk_dummy.alt_next = 1;
    c->mem->bulk_qtd.next = ehci_phys(c, &c->mem->bulk_dummy);

    ehci_qh_t* qh = &c->mem->bulk_qh;
    memset(qh, 0, sizeof(*qh));
    ehci_program_qh_caps(qh, device, endpoint->number,
                         endpoint->max_packet ? endpoint->max_packet : 64,
                         false, false);
    qh->next_qtd = ehci_phys(c, &c->mem->bulk_qtd);
    qh->alt_qtd = 1;
    ehci_async_insert(c, qh);

    int result = -1;
    for (int timeout = 0; timeout < 500; timeout++) {
        dma_sync_for_cpu(&c->dma);
        if (c->mem->bulk_qtd.token & EHCI_QTD_HALTED) break;
        if (ehci_qtd_complete(&c->mem->bulk_qtd)) {
            result = 0;
            break;
        }
        usb_delay_ms(1);
    }
    ehci_async_unlink(c, qh);

    if (result != 0) return -1;
    {
        /* Bulk transfers may carry several packets. The data toggle advances
         * once per transmitted packet, not once per URB. */
        int transferred = length;
        if (direction == USB_DIR_IN) {
            int remaining = (int)((c->mem->bulk_qtd.token >> 16) & 0x7FFF);
            transferred = length - remaining;
            if (transferred < 0) transferred = 0;
            if (transferred > length) transferred = length;
        }
        int max_packet = endpoint->max_packet ? (int)endpoint->max_packet : 64;
        int packets = (transferred + max_packet - 1) / max_packet;
        if (transferred > 0 && packets <= 0) packets = 1;
        if (packets & 1) endpoint->toggle ^= 1;
    }
    if (direction == USB_DIR_IN) {
        int remaining = (int)((c->mem->bulk_qtd.token >> 16) & 0x7FFF);
        int actual = length - remaining;
        if (actual < 0 || actual > length) actual = length;
        memcpy(data, c->mem->data_buffer, (size_t)actual);
        return actual;
    }
    return length;
}

/* ------------------------------------------------------------------ */
/* Asynchronous bulk URB support                                      */
/* ------------------------------------------------------------------ */
static ehci_async_urb_t* ehci_find_async_urb(ehci_controller_t* c,
                                             usb_urb_t* urb) {
    if (!c || !urb) return NULL;
    for (int i = 0; i < EHCI_MAX_ASYNC_URBS; i++) {
        if (c->mem->async_urbs[i].urb == urb) return &c->mem->async_urbs[i];
    }
    return NULL;
}

static int ehci_submit_urb(usb_hci_t* hci, usb_urb_t* urb) {
    ehci_controller_t* c = hci ? hci->priv : NULL;
    if (!c || !urb || !urb->dev || !urb->endpoint || !urb->dma_phys ||
        urb->length == 0 || urb->length > 20480) {
        return -1;
    }
    if (urb->dev->speed != USB_SPEED_HIGH) return -1;
    if (urb->dma_phys > 0xFFFFFFFFULL) return -1;
    if (ehci_find_async_urb(c, urb)) return -1;
    ehci_async_urb_t* slot = NULL;
    for (int i = 0; i < EHCI_MAX_ASYNC_URBS; i++) {
        if (!c->mem->async_urbs[i].urb) { slot = &c->mem->async_urbs[i]; break; }
    }
    if (!slot) return -1;
    memset(&slot->qh, 0, sizeof(slot->qh));
    memset(&slot->dummy, 0, sizeof(slot->dummy));
    slot->dummy.next = 1;
    slot->dummy.alt_next = 1;
    uint8_t ep_num = urb->endpoint->number & 0x0F;
    uint16_t max_pkt = urb->endpoint->max_packet ? urb->endpoint->max_packet : 64;
    ehci_program_qh_caps(&slot->qh, urb->dev, ep_num, max_pkt, false, false);
    ehci_qtd_init_phys(c, &slot->qtd,
                       urb->direction == USB_DIR_IN ? EHCI_QTD_PID_IN
                                                    : EHCI_QTD_PID_OUT,
                       (uint32_t)urb->dma_phys, (int)urb->length,
                       urb->endpoint->toggle != 0);
    slot->qtd.next = ehci_phys(c, &slot->dummy);
    slot->qh.next_qtd = ehci_phys(c, &slot->qtd);
    slot->qh.alt_qtd = 1;
    slot->qh.token = 0;
    slot->urb = urb;
    dma_sync_for_device(&c->dma);
    ehci_async_insert(c, &slot->qh);
    return 0;
}

static int ehci_poll_urb(usb_hci_t* hci, usb_urb_t* urb) {
    ehci_controller_t* c = hci ? hci->priv : NULL;
    if (!c || !urb) return -1;
    ehci_async_urb_t* slot = ehci_find_async_urb(c, urb);
    if (!slot) return -1;
    dma_sync_for_cpu(&c->dma);
    uint32_t token = slot->qtd.token;
    if (token & EHCI_QTD_ACTIVE) return 0;
    int halted = (token & EHCI_QTD_HALTED) != 0;
    ehci_async_unlink(c, &slot->qh);
    int length = (int)urb->length;
    if (halted) {
        slot->urb = NULL;
        memset(&slot->qh, 0, sizeof(slot->qh));
        urb->status = -1;
        urb->actual_length = 0;
        return 1;
    }
    int remaining = (int)((token >> 16) & 0x7FFF);
    int actual = length - remaining;
    if (actual < 0) actual = 0;
    if (actual > length) actual = length;
    /* Data toggle advances once per packet.  A short/zero-length IN packet
     * still toggles once, matching the EHCI DTC semantics. */
    int mps = urb->endpoint->max_packet ? (int)urb->endpoint->max_packet : 64;
    int packets;
    if (urb->direction == USB_DIR_IN) {
        packets = actual > 0 ? (actual + mps - 1) / mps : (length > 0 ? 1 : 0);
    } else {
        packets = (length + mps - 1) / mps;
    }
    if (packets & 1) urb->endpoint->toggle ^= 1;
    urb->actual_length = (size_t)actual;
    urb->status = 0;
    slot->urb = NULL;
    memset(&slot->qh, 0, sizeof(slot->qh));
    return 1;
}

static int ehci_cancel_urb(usb_hci_t* hci, usb_urb_t* urb) {
    ehci_controller_t* c = hci ? hci->priv : NULL;
    if (!c || !urb) return -1;
    ehci_async_urb_t* slot = ehci_find_async_urb(c, urb);
    if (!slot) return 0;
    ehci_async_unlink(c, &slot->qh);
    memset(&slot->qh, 0, sizeof(slot->qh));
    memset(&slot->qtd, 0, sizeof(slot->qtd));
    slot->urb = NULL;
    return 0;
}

static void ehci_release(usb_hci_t* hci, usb_device_t* device) {
    ehci_controller_t* c = hci->priv;
    if (!c || !device) return;
    for (int i = 0; i < EHCI_MAX_ASYNC_URBS; i++) {
        ehci_async_urb_t* slot = &c->mem->async_urbs[i];
        if (slot->urb && slot->urb->dev == device) {
            ehci_async_unlink(c, &slot->qh);
            memset(&slot->qh, 0, sizeof(slot->qh));
            slot->urb = NULL;
        }
    }
    for (int i = 0; i < EHCI_MAX_INTR_SLOTS; i++) {
        if (c->mem->interrupts[i].used &&
            c->mem->interrupts[i].device == device) {
            if (c->mem->interrupts[i].endpoint) {
                c->mem->interrupts[i].endpoint->hcd_priv = NULL;
            }
            memset(&c->mem->interrupts[i], 0,
                   sizeof(c->mem->interrupts[i]));
        }
    }
    ehci_rebuild_periodic(c);
    ehci_doorbell_wait(c);
}

static void ehci_write_portsc(ehci_controller_t* c, uint32_t reg,
                              uint32_t value, uint32_t clear_changes) {
    uint32_t write_value = (value & ~EHCI_PORT_RWC) | clear_changes;
    ehci_reg_write(c, reg, write_value);
}

static int ehci_port_reset(usb_hci_t* hci, uint8_t port) {
    ehci_controller_t* c = hci->priv;
    if (!c || port == 0 || port > c->ports) return USB_SPEED_UNKNOWN;
    uint32_t reg = c->operational + 0x44 + 4u * (port - 1);
    uint32_t value = ehci_reg_read(c, reg);
    if (!(value & EHCI_PORT_CONNECT) || (value & EHCI_PORT_OWNER)) {
        return USB_SPEED_UNKNOWN;
    }
    /* FreeBSD ehci.c: Low-Speed K-state check before reset */
    if ((value & EHCI_PORT_LINE_MASK) == EHCI_PORT_LINE_LOW &&
        c->companion_present) {
        return USB_SPEED_UNKNOWN;
    }
    ehci_write_portsc(c, reg,
                      (value & ~EHCI_PORT_ENABLED) | EHCI_PORT_POWER | EHCI_PORT_RESET,
                      value & EHCI_PORT_RWC);
    usb_delay_ms(50);
    value = ehci_reg_read(c, reg);
    ehci_write_portsc(c, reg, (value & ~EHCI_PORT_RESET) | EHCI_PORT_POWER,
                      value & EHCI_PORT_RWC);
    for (int i = 0; i < 100; i++) {
        value = ehci_reg_read(c, reg);
        if (!(value & EHCI_PORT_RESET)) break;
        usb_delay_ms(1);
    }
    usb_delay_ms(20);
    value = ehci_reg_read(c, reg);
    ehci_write_portsc(c, reg, value | EHCI_PORT_POWER, value & EHCI_PORT_RWC);
    return (value & EHCI_PORT_ENABLED) ? USB_SPEED_HIGH : USB_SPEED_UNKNOWN;
}

static void ehci_poll(usb_hci_t* hci) {
    ehci_controller_t* c = hci->priv;
    if (!c) return;
    /* Allow the initial boot probes before the APIC ticks are running. */
    uint64_t now = apic_get_ticks();
    if (now && now < c->next_port_poll_tick) return;
    c->next_port_poll_tick = now + 5u;
    for (uint8_t port = 1; port <= c->ports; port++) {
        uint32_t reg = c->operational + 0x44 + 4u * (port - 1);
        uint32_t bit = 1u << (port - 1);
        uint32_t value = ehci_reg_read(c, reg);
        if (value & EHCI_PORT_OWNER) {
            /* Port owned by physical companion controller (UHCI/OHCI); never write PORTSC */
            if (c->ports_seen & bit) {
                usb_disconnect_port(hci, port);
                c->ports_seen &= ~bit;
            }
            c->retry_tick[port - 1] = 0;
            continue;
        }
        if (value & EHCI_PORT_RWC) {
            ehci_write_portsc(c, reg, value | EHCI_PORT_POWER, value & EHCI_PORT_RWC);
        }
        bool connected = (value & EHCI_PORT_CONNECT) != 0;
        if (!connected) {
            if (c->ports_seen & bit) {
                usb_disconnect_port(hci, port);
                c->ports_seen &= ~bit;
            }
            c->retry_tick[port - 1] = 0;
            continue;
        }
        if (c->ports_seen & bit) continue;
        if (c->retry_tick[port - 1] > apic_get_ticks()) continue;
        uint8_t speed = (uint8_t)ehci_port_reset(hci, port);
        if (speed == USB_SPEED_HIGH) {
            log_printf("[EHCI] root port %u High-Speed connected\n", port);
            if (usb_enumerate(hci, port, speed) == 0) {
                c->ports_seen |= bit;
                c->retry_tick[port - 1] = 0;
            } else {
                c->retry_tick[port - 1] = apic_get_ticks() + 10;
            }
        } else if (c->companion_present) {
            value = ehci_reg_read(c, reg);
            if (value & EHCI_PORT_CONNECT) {
                ehci_write_portsc(c, reg, value | EHCI_PORT_POWER |
                                  EHCI_PORT_OWNER,
                                  value & EHCI_PORT_RWC);
                log_printf("[EHCI] root port %u routed to physical companion\n",
                           port);
            }
        } else {
            c->retry_tick[port - 1] = apic_get_ticks() + 10;
        }
    }
}

static bool ehci_companion_exists(void) {
    int count = pci_get_device_count();
    for (int i = 0; i < count; i++) {
        const pci_device_t* pci = pci_get_device(i);
        if (pci && pci->class_code == 0x0C && pci->subclass == 0x03 &&
            (pci->prog_if == 0x00 || pci->prog_if == 0x10)) {
            return true;
        }
    }
    return false;
}

int ehci_probe(const pci_device_t* device) {
    if (!device || g_ehci_count >= EHCI_MAX_CONTROLLERS) return -1;
    int bar = -1;
    for (int i = 0; i < PCI_BAR_COUNT; i++) {
        if (device->bar[i].valid && !device->bar[i].is_io) {
            bar = i;
            break;
        }
    }
    if (bar < 0 || device->bar[bar].address > UINT32_MAX) return -1;
    if (usb_legacy_handoff(device) != 0) {
        log_printf("[EHCI] BIOS ownership still active; controller skipped\n");
        return -1;
    }

    ehci_controller_t* c = &g_ehci[g_ehci_count];
    memset(c, 0, sizeof(*c));
    spin_lock_init(&c->async_lock);
    c->pci = device;
    c->mmio = usb_map_mmio(device->bar[bar].address, 0x1000);
    if (!c->mmio) return -1;
    pci_enable_memory(device);
    pci_enable_bus_master(device);
    uint8_t cap_length = c->mmio[0];
    c->operational = cap_length;
    uint32_t hcsparams = ehci_reg_read(c, 0x04);
    c->ports = hcsparams & 0x0F;
    if (!c->ports) return -1;
    /* Check HCSPARAMS N_CC (bits 15:12): Intel H55 RMH has N_CC == 0 */
    uint32_t n_cc = (hcsparams >> 12) & 0x0Fu;
    c->companion_present = (n_cc > 0) && ehci_companion_exists();
    if (usb_dma_alloc_zero(sizeof(ehci_dma_t), UINT32_MAX, PAGE_SIZE,
                           &c->dma) != 0) {
        return -1;
    }
    c->mem = (ehci_dma_t*)c->dma.virt_addr;
    memset(c->mem, 0, sizeof(*c->mem));

    ehci_reg_write(c, c->operational + 0x08, 0);
    uint32_t command = ehci_reg_read(c, c->operational);
    ehci_reg_write(c, c->operational, command & ~EHCI_CMD_RUN);
    for (int i = 0; i < 20; i++) {
        if (ehci_reg_read(c, c->operational + 0x04) & EHCI_STS_HALTED) break;
        usb_delay_ms(1);
    }
    ehci_reg_write(c, c->operational, EHCI_CMD_RESET);
    for (int i = 0; i < 100; i++) {
        if (!(ehci_reg_read(c, c->operational) & EHCI_CMD_RESET)) break;
        usb_delay_ms(1);
    }
    if (ehci_reg_read(c, c->operational) & EHCI_CMD_RESET) return -1;
    ehci_reg_write(c, c->operational + 0x10, 0); /* CTRLDSSEGMENT = 0 */
    ehci_reg_write(c, c->operational + 0x04, 0x3F);
    ehci_reg_write(c, c->operational + 0x08, 0);
    ehci_reg_write(c, c->operational + 0x0C, 0);

    uint32_t periodic_phys = ehci_phys(c, c->mem->periodic);
    if (periodic_phys & 0xFFF) return -1;
    for (int i = 0; i < 1024; i++) c->mem->periodic[i] = 1;
    ehci_reg_write(c, c->operational + 0x14, periodic_phys);

    memset(&c->mem->async_qh, 0, sizeof(c->mem->async_qh));
    c->mem->async_qh.head =
        ehci_qh_link(c, &c->mem->async_qh);
    c->mem->async_qh.epchar = (1u << 15);
    c->mem->async_qh.next_qtd = 1;
    c->mem->async_qh.alt_qtd = 1;
    c->mem->async_qh.token = EHCI_QTD_HALTED;
    dma_sync_for_device(&c->dma);

    ehci_reg_write(c, c->operational + 0x18,
                   ehci_phys(c, &c->mem->async_qh));
    ehci_reg_write(c, c->operational + 0x40, 1);
    ehci_reg_write(c, c->operational,
                   (8u << 16) | EHCI_CMD_RUN | EHCI_CMD_PERIODIC | EHCI_CMD_ASYNC);
    usb_delay_ms(20);

    for (uint8_t port = 1; port <= c->ports; port++) {
        uint32_t reg = c->operational + 0x44 + 4u * (port - 1);
        uint32_t value = ehci_reg_read(c, reg);
        ehci_write_portsc(c, reg, (value & ~EHCI_PORT_OWNER) | EHCI_PORT_POWER,
                          value & EHCI_PORT_RWC);
    }
    /* Wait 150ms for root ports and integrated Rate Matching Hub (RMH) to power up */
    usb_delay_ms(150);

    c->hci.name = "EHCI 2.0";
    c->hci.kind = USB_HCI_KIND_EHCI;
    c->hci.priv = c;
    c->hci.root_ports = c->ports;
    c->hci.supports_hubs = true;
    c->hci.control = ehci_control;
    c->hci.bulk = ehci_bulk;
    c->hci.intr_in = ehci_intr_in;
    c->hci.port_reset = ehci_port_reset;
    c->hci.device_release = ehci_release;
    c->hci.poll = ehci_poll;
    c->hci.submit_urb = ehci_submit_urb;
    c->hci.poll_urb = ehci_poll_urb;
    c->hci.cancel_urb = ehci_cancel_urb;
    usb_register_hci(&c->hci);
    g_ehci_count++;
    ehci_poll(&c->hci);
    return 0;
}
