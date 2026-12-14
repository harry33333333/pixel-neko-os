#include "usb_core.h"
#include "usb_hid.h"
#include "usb_hub.h"
#include "usb_storage.h"
#include "usb_uhci.h"
#include "usb_ohci.h"
#include "usb_ehci.h"
#include "usb_xhci.h"
#include "device.h"
#include "port.h"
#include "log.h"
#include "string.h"
#include "dma.h"
#include "spinlock.h"

/* Dynamic USB driver registry. */
#define USB_MAX_DRIVERS 16
static usb_driver_t* g_usb_drivers[USB_MAX_DRIVERS];
static int g_usb_driver_count = 0;

/* Async URB engine. */
#define USB_URB_FLAG_CANCELLED 0x1u
static spinlock_t g_urb_lock = SPINLOCK_INIT;
static usb_urb_t* g_urb_pending_head = NULL;
static usb_urb_t* g_urb_pending_tail = NULL;
static usb_urb_t* g_urb_active_head = NULL;
static volatile int g_urb_busy = 0;
static uint32_t g_urb_next_id = 1;

static usb_hci_t* g_hcis[USB_MAX_HCIS];
static uint32_t g_hci_count = 0;
static uint32_t g_controller_kinds = 0;
static usb_device_t g_devices[USB_MAX_DEVICES];
static uint32_t g_device_count = 0;
static uint8_t g_next_address = 1;
static uint64_t g_tsc_per_ms = 0;

#define PIT_INPUT_HZ 1193182ULL

static inline uint64_t read_tsc(void) {
    uint32_t low = 0;
    uint32_t high = 0;
    __asm__ volatile ("rdtsc" : "=a"(low), "=d"(high));
    return ((uint64_t)high << 32) | low;
}

static bool calibrate_tsc_with_pit(void) {
    const uint32_t sample_ms = 10;
    uint16_t divisor =
        (uint16_t)((PIT_INPUT_HZ * sample_ms + 500) / 1000);
    uint8_t gate = inb(0x61);

    outb(0x61, (uint8_t)(gate & ~1u));
    outb(0x43, 0xB0); /* Channel 2, mode 0, binary count. */
    outb(0x42, (uint8_t)(divisor & 0xFF));
    outb(0x42, (uint8_t)(divisor >> 8));
    uint64_t start = read_tsc();
    outb(0x61, (uint8_t)(gate | 1u));

    bool elapsed = false;
    for (uint32_t spin = 0; spin < 5000000u; spin++) {
        if (inb(0x61) & 0x20u) {
            elapsed = true;
            break;
        }
        __asm__ volatile ("pause");
    }
    uint64_t end = read_tsc();
    outb(0x61, (uint8_t)(gate & ~1u));
    if (!elapsed || end <= start) return false;

    g_tsc_per_ms = (end - start) / sample_ms;
    return g_tsc_per_ms > 1000;
}

extern void boot_screen_tick(void);
static uint64_t g_last_progress_tsc = 0;

static void pit_delay_fallback(uint32_t milliseconds) {
    uint8_t gate = inb(0x61);
    while (milliseconds) {
        uint32_t chunk = milliseconds > 25 ? 25 : milliseconds;
        uint16_t divisor =
            (uint16_t)((PIT_INPUT_HZ * chunk + 500) / 1000);
        outb(0x61, (uint8_t)(gate & ~1u));
        outb(0x43, 0xB0);
        outb(0x42, (uint8_t)(divisor & 0xFF));
        outb(0x42, (uint8_t)(divisor >> 8));
        outb(0x61, (uint8_t)(gate | 1u));
        for (uint32_t spin = 0; spin < 5000000u; spin++) {
            if (inb(0x61) & 0x20u) break;
            __asm__ volatile ("pause");
        }
        outb(0x61, (uint8_t)(gate & ~1u));
        boot_screen_tick();
        milliseconds -= chunk;
    }
}

void usb_memset(void* destination, uint8_t value, size_t length) {
    memset(destination, value, length);
}

void usb_memcpy(void* destination, const void* source, size_t length) {
    memcpy(destination, source, length);
}

void usb_delay_ms(uint32_t milliseconds) {
    if (!milliseconds) return;
    if (!g_tsc_per_ms && !calibrate_tsc_with_pit()) {
        pit_delay_fallback(milliseconds);
        return;
    }
    if (milliseconds > UINT64_MAX / g_tsc_per_ms) {
        pit_delay_fallback(milliseconds);
        return;
    }

    uint64_t step_tsc = g_tsc_per_ms * 25; // 25ms per marquee frame tick (~40 FPS)
    uint64_t target = read_tsc() + (uint64_t)milliseconds * g_tsc_per_ms;
    while ((int64_t)(read_tsc() - target) < 0) {
        uint64_t now = read_tsc();
        if (g_tsc_per_ms && (now - g_last_progress_tsc >= step_tsc)) {
            g_last_progress_tsc = now;
            boot_screen_tick();
        }
        __asm__ volatile ("pause");
    }

    uint64_t now = read_tsc();
    if (g_tsc_per_ms && (now - g_last_progress_tsc >= step_tsc)) {
        g_last_progress_tsc = now;
        boot_screen_tick();
    }
}

void usb_register_hci(usb_hci_t* hci) {
    if (!hci || g_hci_count >= USB_MAX_HCIS) return;
    g_hcis[g_hci_count++] = hci;
    g_controller_kinds |= hci->kind;
    log_printf("[USB ] Registered %s: root_ports=%u\n",
               hci->name ? hci->name : "HCI", hci->root_ports);
}

uint32_t usb_get_hci_count(void) {
    return g_hci_count;
}

uint32_t usb_get_device_count(void) {
    return g_device_count;
}

uint32_t usb_get_controller_kinds(void) {
    return g_controller_kinds;
}

/* ------------------------------------------------------------------ */
/* Dynamic driver registry                                            */
/* ------------------------------------------------------------------ */
int usb_register_driver(usb_driver_t* driver) {
    if (!driver || !driver->name || !driver->id_table) return -1;
    for (int i = 0; i < g_usb_driver_count; i++) {
        if (g_usb_drivers[i] == driver) return 0;
    }
    if (g_usb_driver_count >= USB_MAX_DRIVERS) return -1;
    driver->next = NULL;
    g_usb_drivers[g_usb_driver_count++] = driver;
    log_printf("[USB ] Registered driver %s\n", driver->name);
    return 0;
}

void usb_unregister_driver(usb_driver_t* driver) {
    for (int i = 0; i < g_usb_driver_count; i++) {
        if (g_usb_drivers[i] != driver) continue;
        for (int j = i; j < g_usb_driver_count - 1; j++) {
            g_usb_drivers[j] = g_usb_drivers[j + 1];
        }
        g_usb_driver_count--;
        g_usb_drivers[g_usb_driver_count] = NULL;
        return;
    }
}

static int usb_id_matches(const usb_device_t* dev, const usb_id_t* id) {
    if (!dev || !id || id->match_flags == 0) return 0;
    if ((id->match_flags & USB_ID_MATCH_VENDOR) && dev->vendor != id->vendor)
        return 0;
    if ((id->match_flags & USB_ID_MATCH_PRODUCT) && dev->product != id->product)
        return 0;
    if (id->match_flags & USB_ID_MATCH_DEVICE_CLASS) {
        if (id->device_class != 0xff && dev->class_code != id->device_class)
            return 0;
        if (id->device_subclass != 0xff && dev->subclass != id->device_subclass)
            return 0;
        if (id->device_protocol != 0xff && dev->protocol != id->device_protocol)
            return 0;
    }
    if (id->match_flags & USB_ID_MATCH_INTERFACE_CLASS) {
        if (id->interface_class != 0xff && dev->class_code != id->interface_class)
            return 0;
        if (id->interface_subclass != 0xff &&
            dev->interface_subclass != id->interface_subclass) return 0;
        if (id->interface_protocol != 0xff &&
            dev->interface_protocol != id->interface_protocol) return 0;
    }
    return 1;
}

usb_driver_t* usb_match_driver(usb_device_t* dev) {
    if (!dev) return NULL;
    for (int i = 0; i < g_usb_driver_count; i++) {
        usb_driver_t* driver = g_usb_drivers[i];
        if (!driver || !driver->id_table) continue;
        for (int j = 0; j < 64; j++) {
            const usb_id_t* id = &driver->id_table[j];
            if (id->match_flags == 0) break;
            if (usb_id_matches(dev, id)) return driver;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Async URB engine                                                   */
/* ------------------------------------------------------------------ */
int usb_urb_init(usb_urb_t* urb, usb_device_t* dev, usb_endpoint_t* endpoint,
                 int direction, size_t length,
                 usb_urb_complete_t complete, void* context) {
    if (!urb || !dev || !endpoint || length == 0) return -1;
    memset(urb, 0, sizeof(*urb));
    dma_buffer_t dma;
    memset(&dma, 0, sizeof(dma));
    if (dma_alloc(length, DMA_BIT_MASK(32), PAGE_SIZE, &dma) != 0) return -1;
    urb->dev = dev;
    urb->endpoint = endpoint;
    urb->direction = (uint8_t)(direction == USB_DIR_IN ? USB_DIR_IN : USB_DIR_OUT);
    urb->type = USB_URB_TYPE_BULK;
    urb->state = USB_URB_STATE_FREE;
    urb->buffer = (uint8_t*)dma.virt_addr;
    urb->dma_virt = (void*)dma.virt_addr;
    urb->dma_phys = (uint64_t)dma.phys_addr;
    urb->dma_size = length;
    urb->length = length;
    urb->complete = complete;
    urb->context = context;
    urb->id = g_urb_next_id++;
    return 0;
}

void usb_urb_destroy(usb_urb_t* urb) {
    if (!urb) return;
    if (urb->buffer) {
        usb_cancel_urb(urb);
        dma_buffer_t dma;
        memset(&dma, 0, sizeof(dma));
        dma.virt_addr = (virt_addr_t)(uintptr_t)urb->buffer;
        dma.phys_addr = (phys_addr_t)urb->dma_phys;
        dma.dma_addr = (dma_addr_t)urb->dma_phys;
        dma.size = urb->dma_size ? urb->dma_size : urb->length;
        dma_free(&dma);
    }
    memset(urb, 0, sizeof(*urb));
}

static void urb_remove_locked(usb_urb_t** head, usb_urb_t* urb) {
    usb_urb_t** pp = head;
    while (*pp) {
        if (*pp == urb) {
            *pp = urb->next;
            if (head == &g_urb_pending_head && g_urb_pending_tail == urb) {
                g_urb_pending_tail = NULL;
                if (*head) {
                    usb_urb_t* t = *head;
                    while (t->next) t = t->next;
                    g_urb_pending_tail = t;
                }
            }
            urb->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

int usb_submit_urb(usb_urb_t* urb) {
    if (!urb || !urb->dev || !urb->endpoint || !urb->buffer || !urb->length)
        return -1;
    uint64_t flags = spin_lock_irqsave(&g_urb_lock);
    if (urb->state != USB_URB_STATE_FREE) {
        spin_unlock_irqrestore(&g_urb_lock, flags);
        return -1;
    }
    urb->state = USB_URB_STATE_QUEUED;
    urb->status = 0;
    urb->actual_length = 0;
    urb->flags = 0;
    urb->next = NULL;
    if (g_urb_pending_tail) g_urb_pending_tail->next = urb;
    else g_urb_pending_head = urb;
    g_urb_pending_tail = urb;
    spin_unlock_irqrestore(&g_urb_lock, flags);
    return 0;
}

int usb_cancel_urb(usb_urb_t* urb) {
    if (!urb) return -1;
    usb_hci_t* hci = NULL;
    int was_active = 0;
    uint64_t flags = spin_lock_irqsave(&g_urb_lock);
    if (urb->state == USB_URB_STATE_QUEUED) {
        urb_remove_locked(&g_urb_pending_head, urb);
        urb->state = USB_URB_STATE_FREE;
        urb->flags |= USB_URB_FLAG_CANCELLED;
        spin_unlock_irqrestore(&g_urb_lock, flags);
        return 0;
    }
    if (urb->state == USB_URB_STATE_ACTIVE) {
        urb_remove_locked(&g_urb_active_head, urb);
        urb->flags |= USB_URB_FLAG_CANCELLED;
        urb->state = USB_URB_STATE_FREE;
        was_active = 1;
        hci = urb->dev ? urb->dev->hci : NULL;
    }
    spin_unlock_irqrestore(&g_urb_lock, flags);
    if (was_active && hci && hci->cancel_urb) {
        (void)hci->cancel_urb(hci, urb);
    }
    return 0;
}

void usb_urb_cancel_device(usb_device_t* dev) {
    if (!dev) return;
    usb_urb_t* found[64];
    int count = 0;
    uint64_t flags = spin_lock_irqsave(&g_urb_lock);
    for (usb_urb_t* p = g_urb_pending_head; p && count < 64; p = p->next) {
        if (p->dev == dev) found[count++] = p;
    }
    for (usb_urb_t* p = g_urb_active_head; p && count < 64; p = p->next) {
        if (p->dev == dev) found[count++] = p;
    }
    spin_unlock_irqrestore(&g_urb_lock, flags);
    for (int i = 0; i < count; i++) (void)usb_cancel_urb(found[i]);
}

size_t usb_urb_pending_count(void) {
    size_t n = 0;
    uint64_t flags = spin_lock_irqsave(&g_urb_lock);
    for (usb_urb_t* p = g_urb_pending_head; p; p = p->next) n++;
    for (usb_urb_t* p = g_urb_active_head; p; p = p->next) n++;
    spin_unlock_irqrestore(&g_urb_lock, flags);
    return n;
}

static void usb_urb_submit_phase(void) {
    for (int guard = 0; guard < 64; guard++) {
        usb_urb_t* candidate = NULL;
        uint64_t flags = spin_lock_irqsave(&g_urb_lock);
        for (usb_urb_t* p = g_urb_pending_head; p; p = p->next) {
            int conflict = 0;
            for (usb_urb_t* a = g_urb_active_head; a; a = a->next) {
                if (a->dev == p->dev && a->endpoint == p->endpoint) {
                    conflict = 1;
                    break;
                }
            }
            if (!conflict) { candidate = p; break; }
        }
        if (candidate) {
            urb_remove_locked(&g_urb_pending_head, candidate);
            candidate->state = USB_URB_STATE_ACTIVE;
            candidate->next = g_urb_active_head;
            g_urb_active_head = candidate;
        }
        spin_unlock_irqrestore(&g_urb_lock, flags);
        if (!candidate) break;
        usb_hci_t* hci = candidate->dev ? candidate->dev->hci : NULL;
        int rc = -1;
        if (hci && hci->submit_urb) rc = hci->submit_urb(hci, candidate);
        if (rc != 0) {
            int cancelled;
            flags = spin_lock_irqsave(&g_urb_lock);
            urb_remove_locked(&g_urb_active_head, candidate);
            candidate->state = USB_URB_STATE_FREE;
            cancelled = (candidate->flags & USB_URB_FLAG_CANCELLED) != 0;
            candidate->status = rc < 0 ? rc : -1;
            candidate->actual_length = 0;
            spin_unlock_irqrestore(&g_urb_lock, flags);
            if (!cancelled && candidate->complete) {
                candidate->complete(candidate, candidate->status, 0);
            }
        }
    }
}

static void usb_urb_poll_phase(void) {
    usb_urb_t* snapshot[32];
    int count = 0;
    uint64_t flags = spin_lock_irqsave(&g_urb_lock);
    for (usb_urb_t* p = g_urb_active_head; p && count < 32; p = p->next) {
        snapshot[count++] = p;
    }
    spin_unlock_irqrestore(&g_urb_lock, flags);
    for (int i = 0; i < count; i++) {
        usb_urb_t* urb = snapshot[i];
        flags = spin_lock_irqsave(&g_urb_lock);
        int active = urb->state == USB_URB_STATE_ACTIVE;
        spin_unlock_irqrestore(&g_urb_lock, flags);
        if (!active) continue;
        usb_hci_t* hci = urb->dev ? urb->dev->hci : NULL;
        if (!hci || !hci->poll_urb) {
            flags = spin_lock_irqsave(&g_urb_lock);
            urb_remove_locked(&g_urb_active_head, urb);
            urb->state = USB_URB_STATE_FREE;
            spin_unlock_irqrestore(&g_urb_lock, flags);
            if (urb->complete) {
                urb->status = -1;
                urb->actual_length = 0;
                urb->complete(urb, -1, 0);
            }
            continue;
        }
        int rc = hci->poll_urb(hci, urb);
        if (rc == 0) continue;
        int cancelled;
        flags = spin_lock_irqsave(&g_urb_lock);
        urb_remove_locked(&g_urb_active_head, urb);
        urb->state = USB_URB_STATE_FREE;
        cancelled = (urb->flags & USB_URB_FLAG_CANCELLED) != 0;
        spin_unlock_irqrestore(&g_urb_lock, flags);
        if (rc < 0) {
            if (urb->status == 0) urb->status = rc;
            urb->actual_length = 0;
        }
        if (!cancelled && urb->complete) {
            urb->complete(urb, urb->status, (int)urb->actual_length);
        }
    }
}

void usb_urb_poll(void) {
    if (__atomic_exchange_n(&g_urb_busy, 1, __ATOMIC_ACQ_REL)) return;
    usb_urb_submit_phase();
    usb_urb_poll_phase();
    usb_urb_submit_phase();
    __atomic_store_n(&g_urb_busy, 0, __ATOMIC_RELEASE);
}

void usb_release_device(usb_device_t* dev) {
    if (!dev) return;
    uint8_t parent_address = dev->address;
    usb_hci_t* hci = dev->hci;
    if (parent_address && hci) {
        bool removed;
        do {
            removed = false;
            for (uint32_t i = 0; i < USB_MAX_DEVICES; i++) {
                if (g_devices[i].hci == hci &&
                    g_devices[i].parent_hub_address == parent_address) {
                    usb_release_device(&g_devices[i]);
                    removed = true;
                    break;
                }
            }
        } while (removed);
    }
    /* Notify a dynamically bound driver first so it can unregister its
     * networking interface and cancel outstanding URBs while the HCD slot
     * and device descriptor are still valid. */
    usb_driver_t* bound_driver = dev->driver;
    dev->driver = NULL;
    if (bound_driver && bound_driver->disconnect) {
        bound_driver->disconnect(dev);
    }
    usb_urb_cancel_device(dev);
    dev->driver_data = NULL;
    if (dev->hci && dev->hci->device_release) {
        dev->hci->device_release(dev->hci, dev);
    }
    usb_hid_detach(dev);
    usb_hub_detach(dev);
    usb_storage_detach(dev);
    memset(dev, 0, sizeof(*dev));
    if (g_device_count) g_device_count--;
}

usb_device_t* usb_alloc_device(void) {
    for (uint32_t i = 0; i < USB_MAX_DEVICES; i++) {
        if (!g_devices[i].hci) {
            memset(&g_devices[i], 0, sizeof(g_devices[i]));
            g_device_count++;
            return &g_devices[i];
        }
    }
    return NULL;
}

usb_device_t* usb_find_device_by_address(uint8_t address) {
    if (address == 0) return NULL;
    for (uint32_t i = 0; i < USB_MAX_DEVICES; i++) {
        if (g_devices[i].hci && g_devices[i].address == address) {
            return &g_devices[i];
        }
    }
    return NULL;
}

usb_device_t* usb_find_child(usb_device_t* hub, uint8_t port) {
    if (!hub || !hub->address) return NULL;
    for (uint32_t i = 0; i < USB_MAX_DEVICES; i++) {
        if (g_devices[i].hci == hub->hci &&
            g_devices[i].parent_hub_address == hub->address &&
            g_devices[i].parent_port == port) {
            return &g_devices[i];
        }
    }
    return NULL;
}

static uint8_t allocate_address(void) {
    for (uint32_t attempts = 0; attempts < 126; attempts++) {
        uint8_t candidate = g_next_address++;
        if (g_next_address >= 127) g_next_address = 1;
        if (!usb_find_device_by_address(candidate)) return candidate;
    }
    return 0;
}

int usb_control_msg(usb_device_t* dev, int direction, uint8_t request,
                    uint16_t value, uint16_t index, void* data, int length) {
    if (!dev || !dev->hci || !dev->hci->control || length < 0) return -1;
    usb_setup_packet_t setup = {
        .bmRequestType = (uint8_t)direction,
        .bRequest = request,
        .wValue = value,
        .wIndex = index,
        .wLength = (uint16_t)length
    };
    return dev->hci->control(dev->hci, dev, &setup, data, length,
                             (direction & USB_DIR_IN) ? USB_DIR_IN : USB_DIR_OUT);
}

static void parse_configuration(usb_device_t* dev, const uint8_t* buffer,
                                int length) {
    int offset = 0;
    int selected_score = -1;
    uint8_t device_class = dev->class_code;
    uint8_t device_subclass = dev->subclass;
    uint8_t device_protocol = dev->protocol;

    uint8_t cur_if_num = 0;
    uint8_t cur_if_alt = 0;
    uint8_t cur_if_class = device_class;
    uint8_t cur_if_subclass = device_subclass;
    uint8_t cur_if_proto = device_protocol;
    uint16_t cur_hid_report_len = 0;
    bool have_interface = false;
    usb_endpoint_t* current_endpoint = NULL;

    while (offset + 2 <= length) {
        uint8_t item_length = buffer[offset];
        uint8_t item_type = buffer[offset + 1];
        if (item_length < 2 || offset + item_length > length) break;

        if (item_type == USB_DT_INTERFACE && item_length >= 9) {
            const usb_interface_desc_t* interface =
                (const usb_interface_desc_t*)(buffer + offset);
            cur_if_num = interface->bInterfaceNumber;
            cur_if_alt = interface->bAlternateSetting;
            cur_if_class = interface->bInterfaceClass;
            cur_if_subclass = interface->bInterfaceSubClass;
            cur_if_proto = interface->bInterfaceProtocol;
            cur_hid_report_len = 0;
            have_interface = true;
            current_endpoint = NULL;

            if (cur_if_class == 0 && device_class) {
                cur_if_class = device_class;
                cur_if_subclass = device_subclass;
                cur_if_proto = device_protocol;
            }
            if (cur_if_alt == 0) {
                int score = 1;
                if (cur_if_class == USB_CLASS_HID) {
                    if (cur_if_proto == USB_HID_PROTOCOL_MOUSE) score = 5;
                    else if (cur_if_proto == USB_HID_PROTOCOL_KBD) score = 4;
                    else score = 3;
                } else if (cur_if_class == USB_CLASS_HUB) {
                    score = 2;
                }
                if (score > selected_score) {
                    selected_score = score;
                    dev->class_code = cur_if_class;
                    dev->subclass = cur_if_subclass;
                    dev->protocol = cur_if_proto;
                    dev->interface_number = cur_if_num;
                    dev->interface_subclass = cur_if_subclass;
                    dev->interface_protocol = cur_if_proto;
                }
            }
        } else if (item_type == USB_DT_HID && item_length >= 9 &&
                   have_interface && cur_if_alt == 0) {
            if (buffer[offset + 6] == USB_DT_REPORT) {
                cur_hid_report_len = (uint16_t)buffer[offset + 7] |
                                     ((uint16_t)buffer[offset + 8] << 8);
                /* Update any endpoints already parsed for this interface */
                for (uint8_t ep = 0; ep < dev->endpoint_count; ep++) {
                    if (dev->endpoints[ep].interface_number == cur_if_num &&
                        dev->endpoints[ep].hid_report_desc_len == 0) {
                        dev->endpoints[ep].hid_report_desc_len = cur_hid_report_len;
                    }
                }
            }
        } else if (item_type == USB_DT_ENDPOINT && item_length >= 7 &&
                   have_interface && cur_if_alt == 0 &&
                   dev->endpoint_count < USB_MAX_ENDPOINTS) {
            const usb_endpoint_desc_t* descriptor =
                (const usb_endpoint_desc_t*)(buffer + offset);
            usb_endpoint_t* endpoint =
                &dev->endpoints[dev->endpoint_count++];
            memset(endpoint, 0, sizeof(*endpoint));
            endpoint->address = descriptor->bEndpointAddress;
            endpoint->number = descriptor->bEndpointAddress & 0x0F;
            endpoint->direction = (descriptor->bEndpointAddress & USB_DIR_IN)
                                      ? USB_DIR_IN
                                      : USB_DIR_OUT;
            endpoint->type = descriptor->bmAttributes & 0x03;
            endpoint->interval = descriptor->bInterval;
            endpoint->max_packet = descriptor->wMaxPacketSize & 0x07FFu;
            endpoint->interface_number = cur_if_num;
            endpoint->interface_class = cur_if_class;
            endpoint->interface_subclass = cur_if_subclass;
            endpoint->interface_protocol = cur_if_proto;
            endpoint->hid_report_desc_len = cur_hid_report_len;
            current_endpoint = endpoint;
        } else if (item_type == USB_DT_SS_ENDPOINT_COMPANION &&
                   item_length >= 6 && current_endpoint) {
            current_endpoint->max_burst = buffer[offset + 2] & 0x0Fu;
            current_endpoint->bytes_per_interval =
                (uint16_t)buffer[offset + 4] |
                ((uint16_t)buffer[offset + 5] << 8);
        }
        offset += item_length;
    }
}

static void register_usb_device_model(usb_device_t* dev) {
    bus_t* usb_bus = bus_find(BUS_TYPE_USB);
    if (!usb_bus) return;
    char name[32];
    strcpy(name, "usb-");
    uint8_t address = dev->address;
    static const char hex[] = "0123456789abcdef";
    name[4] = hex[address >> 4];
    name[5] = hex[address & 0x0F];
    name[6] = '\0';
    device_t* model = device_register(usb_bus, name, dev->vendor, dev->product,
                                      dev->class_code, dev->subclass, dev);
    if (model) {
        model->irq = dev->hci ? (dev->hci->kind == USB_HCI_KIND_UHCI ? 1 : 0) : 0;
    }
}

static int enumerate_device(usb_hci_t* hci, usb_device_t* parent_hub,
                            uint8_t port, uint8_t speed) {
    usb_device_t* dev = usb_alloc_device();
    if (!dev) {
        log_printf("[USB ] Device table exhausted\n");
        return -1;
    }

    dev->hci = hci;
    dev->speed = speed;
    dev->port = port;
    dev->max_packet0 = (speed == USB_SPEED_SUPER) ? 512 :
                       (speed == USB_SPEED_HIGH) ? 64 : 8;
    if (parent_hub) {
        dev->parent_hub_address = parent_hub->address;
        dev->parent_port = port;
        dev->hub_depth = (uint8_t)(parent_hub->hub_depth + 1);
        uint32_t route_shift =
            (uint32_t)(parent_hub->hub_depth > 4 ? 4 :
                       parent_hub->hub_depth) * 4u;
        dev->route = parent_hub->route |
                     ((uint32_t)(port & 0x0Fu) << route_shift);
        if (speed < USB_SPEED_HIGH) {
            if (parent_hub->speed == USB_SPEED_HIGH) {
                dev->hs_hub_address = parent_hub->address;
                dev->hs_port_number = port;
            } else {
                dev->hs_hub_address = parent_hub->hs_hub_address;
                dev->hs_port_number = parent_hub->hs_port_number;
            }
        }
    }

    usb_device_desc_t descriptor;
    int result = -1;
    for (int attempt = 0; attempt < 3; attempt++) {
        memset(&descriptor, 0, sizeof(descriptor));
        result = usb_control_msg(
            dev,
            USB_DIR_IN | USB_RT_STANDARD | USB_RT_DEVICE,
            USB_REQ_GET_DESCRIPTOR, USB_DT_DEVICE << 8, 0,
            &descriptor, 8);
        if (result >= 8 &&
            descriptor.bLength >= 8 &&
            descriptor.bDescriptorType == USB_DT_DEVICE &&
            descriptor.bMaxPacketSize0 != 0) {
            break;
        }
        result = -1;
        usb_delay_ms(10);
    }
    if (result < 8) {
        log_printf("[USB ] Initial device descriptor failed on port %u "
                   "(%d) head=%02x %02x %02x %02x %02x %02x %02x %02x\n",
                   port, result,
                   descriptor.bLength, descriptor.bDescriptorType,
                   (unsigned)(descriptor.bcdUSB & 0xFF),
                   (unsigned)(descriptor.bcdUSB >> 8),
                   descriptor.bDeviceClass, descriptor.bDeviceSubClass,
                   descriptor.bDeviceProtocol, descriptor.bMaxPacketSize0);
        usb_release_device(dev);
        return -1;
    }

    if (speed == USB_SPEED_SUPER) {
        /*
         * USB3 encodes bMaxPacketSize0 as a power-of-two exponent (9).
         * xHCI Slot/Endpoint Contexts always require the decoded 512-byte
         * packet size for SuperSpeed EP0.
         */
        dev->max_packet0 = 512;
    } else if (speed == USB_SPEED_LOW) {
        dev->max_packet0 = 8;
    } else if (descriptor.bMaxPacketSize0 == 8 ||
               descriptor.bMaxPacketSize0 == 16 ||
               descriptor.bMaxPacketSize0 == 32 ||
               descriptor.bMaxPacketSize0 == 64) {
        dev->max_packet0 = descriptor.bMaxPacketSize0;
    } else if (speed == USB_SPEED_HIGH) {
        dev->max_packet0 = 64;
    } else {
        dev->max_packet0 = 8;
    }

    uint8_t address = allocate_address();
    if (!address) {
        usb_release_device(dev);
        return -1;
    }
    if (!hci->skips_set_address) {
        result = usb_control_msg(
            dev,
            USB_DIR_OUT | USB_RT_STANDARD | USB_RT_DEVICE,
            USB_REQ_SET_ADDRESS, address, 0, NULL, 0);
        if (result < 0) {
            log_printf("[USB ] SET_ADDRESS %u failed (%d)\n", address, result);
            usb_release_device(dev);
            return -1;
        }
        usb_delay_ms(10);
    }
    dev->address = address;

    memset(&descriptor, 0, sizeof(descriptor));
    result = usb_control_msg(
        dev,
        USB_DIR_IN | USB_RT_STANDARD | USB_RT_DEVICE,
        USB_REQ_GET_DESCRIPTOR, USB_DT_DEVICE << 8, 0,
        &descriptor, sizeof(descriptor));
    if (result < (int)sizeof(descriptor) ||
        descriptor.bLength < sizeof(descriptor) ||
        descriptor.bDescriptorType != USB_DT_DEVICE) {
        log_printf("[USB ] Malformed device descriptor on port %u (%d)\n",
                   port, result);
        usb_release_device(dev);
        return -1;
    }
    dev->vendor = descriptor.idVendor;
    dev->product = descriptor.idProduct;
    dev->class_code = descriptor.bDeviceClass;
    dev->subclass = descriptor.bDeviceSubClass;
    dev->protocol = descriptor.bDeviceProtocol;

    uint8_t config_buffer[1024];
    memset(config_buffer, 0, sizeof(config_buffer));
    bool configuration_valid = false;
    result = usb_control_msg(
        dev,
        USB_DIR_IN | USB_RT_STANDARD | USB_RT_DEVICE,
        USB_REQ_GET_DESCRIPTOR, USB_DT_CONFIG << 8, 0,
        config_buffer, 9);
    if (result >= 9 &&
        config_buffer[0] >= 9 &&
        config_buffer[1] == USB_DT_CONFIG) {
        usb_config_desc_t* config = (usb_config_desc_t*)config_buffer;
        uint16_t total = config->wTotalLength;
        if (total >= 9 && config->bConfigurationValue != 0) {
            if (total > sizeof(config_buffer)) total = sizeof(config_buffer);
            dev->configuration_value = config->bConfigurationValue;
            result = usb_control_msg(
                dev,
                USB_DIR_IN | USB_RT_STANDARD | USB_RT_DEVICE,
                USB_REQ_GET_DESCRIPTOR, USB_DT_CONFIG << 8, 0,
                config_buffer, total);
            if (result >= 9 &&
                config_buffer[0] >= 9 &&
                config_buffer[1] == USB_DT_CONFIG) {
                parse_configuration(dev, config_buffer, result);
                configuration_valid = true;
            }
        }
    }

    if (!configuration_valid) {
        log_printf("[USB ] Configuration descriptor unavailable on port %u "
                   "(%d, total=%u)\n", port, result,
                   (unsigned)((uint16_t)config_buffer[2] |
                              ((uint16_t)config_buffer[3] << 8)));
        usb_release_device(dev);
        return -1;
    }
    result = usb_control_msg(
        dev,
        USB_DIR_OUT | USB_RT_STANDARD | USB_RT_DEVICE,
        USB_REQ_SET_CONFIGURATION, dev->configuration_value, 0, NULL, 0);
    if (result < 0) {
        log_printf("[USB ] SET_CONFIGURATION failed for address %u\n",
                   dev->address);
        usb_release_device(dev);
        return -1;
    }
    usb_delay_ms(10);
    dev->configuration = dev->configuration_value;

    log_printf("[USB ] Device %u %s port=%u VID:PID=%04x:%04x class=%02x:%02x endpoints=%u\n",
               dev->address, usb_speed_name(dev->speed), port,
               dev->vendor, dev->product, dev->class_code, dev->subclass,
               dev->endpoint_count);
    register_usb_device_model(dev);

    /* Dynamic VID/PID/class driver dispatch. */
    usb_driver_t* matched = usb_match_driver(dev);
    if (matched) {
        dev->driver = matched;
        dev->driver_data = NULL;
        int probe_rc = matched->probe ? matched->probe(dev) : 0;
        if (probe_rc != 0) {
            log_printf("[USB ] driver %s probe failed for %04x:%04x (%d)\n",
                       matched->name, dev->vendor, dev->product, probe_rc);
            usb_driver_t* failed = dev->driver;
            dev->driver = NULL;
            if (failed && failed->disconnect) failed->disconnect(dev);
            matched = NULL;
        } else {
            log_printf("[USB ] Bound driver %s to device %u\n", matched->name,
                       dev->address);
        }
    }

    if (dev->class_code == USB_CLASS_HUB) {
        dev->is_hub = true;
        if (usb_hub_attach(dev) != 0) {
            log_printf("[USB ] Hub attach failed for device %u\n", dev->address);
        }
    } else if (dev->class_code == USB_CLASS_HID) {
        if (usb_hid_attach(dev) != 0) {
            log_printf("[USB ] HID attach failed for device %u\n", dev->address);
        }
    } else if (dev->class_code == USB_CLASS_MASS_STORAGE &&
               dev->protocol != 0x62 && !dev->driver) {
        /* USB Attached SCSI (0x62) uses a different transport; BOT devices
         * across SCSI-transparent/vendor subclasses can still use bulk-only. */
        if (usb_storage_attach(dev) != 0) {
            log_printf("[USB ] USB Mass Storage attach failed for device %u\n",
                       dev->address);
        }
    } else if (!dev->driver) {
        for (uint8_t ep = 0; ep < dev->endpoint_count; ep++) {
            if (dev->endpoints[ep].interface_class == USB_CLASS_MASS_STORAGE &&
                dev->endpoints[ep].interface_protocol != 0x62) {
                dev->interface_number = dev->endpoints[ep].interface_number;
                dev->interface_subclass = dev->endpoints[ep].interface_subclass;
                dev->interface_protocol = dev->endpoints[ep].interface_protocol;
                if (usb_storage_attach(dev) != 0) {
                    log_printf("[USB ] Composite Mass Storage attach failed for device %u\n",
                               dev->address);
                }
                break;
            }
        }
    }
    return 0;
}

int usb_enumerate(usb_hci_t* hci, uint8_t port, uint8_t speed) {
    return enumerate_device(hci, NULL, port, speed);
}

int usb_enumerate_hub(usb_hci_t* hci, usb_device_t* hub,
                      uint8_t port, uint8_t speed) {
    return enumerate_device(hci, hub, port, speed);
}

void usb_disconnect_child(usb_device_t* hub, uint8_t port) {
    if (!hub || port > USB_MAX_HUB_PORTS) return;
    uint8_t child_address = hub->child_address[port];
    usb_device_t* child = usb_find_device_by_address(child_address);
    if (child) {
        log_printf("[USB ] Hotplug disconnect hub=%u port=%u address=%u\n",
                   hub->address, port, child_address);
        usb_release_device(child);
    }
    hub->child_address[port] = 0;
    hub->hub_ports_seen &= (uint16_t)~(1u << port);
}

void usb_disconnect_port(usb_hci_t* hci, uint8_t root_port) {
    for (uint32_t i = 0; i < USB_MAX_DEVICES; i++) {
        usb_device_t* dev = &g_devices[i];
        if (!dev->hci || dev->hci != hci || dev->parent_hub_address != 0 ||
            dev->port != root_port) {
            continue;
        }
        uint8_t address = dev->address;
        log_printf("[USBHOT] Root port %u disconnected address %u\n",
                   root_port, address);
        usb_release_device(dev);
        for (uint32_t j = 0; j < USB_MAX_DEVICES; j++) {
            if (g_devices[j].hci == hci &&
                g_devices[j].parent_hub_address == address) {
                usb_release_device(&g_devices[j]);
            }
        }
    }
}

const char* usb_speed_name(uint8_t speed) {
    switch (speed) {
        case USB_SPEED_LOW: return "Low-Speed";
        case USB_SPEED_FULL: return "Full-Speed";
        case USB_SPEED_HIGH: return "High-Speed";
        case USB_SPEED_SUPER: return "SuperSpeed";
        default: return "Unknown-Speed";
    }
}

const char* usb_host_controller_summary(void) {
    if (!g_hci_count) return "No native USB controller";
    if ((g_controller_kinds & USB_HCI_KIND_XHCI) &&
        (g_controller_kinds & USB_HCI_KIND_EHCI)) {
        return "xHCI 3.0 + EHCI 2.0";
    }
    if (g_controller_kinds & USB_HCI_KIND_XHCI) return "xHCI 3.0";
    if (g_controller_kinds & USB_HCI_KIND_EHCI) return "EHCI 2.0";
    if ((g_controller_kinds & USB_HCI_KIND_UHCI) &&
        (g_controller_kinds & USB_HCI_KIND_OHCI)) {
        return "UHCI + OHCI 1.1";
    }
    if (g_controller_kinds & USB_HCI_KIND_UHCI) return "UHCI 1.1";
    if (g_controller_kinds & USB_HCI_KIND_OHCI) return "OHCI 1.1";
    return "USB controller active";
}

void usb_init(void) {
    g_hci_count = 0;
    g_controller_kinds = 0;
    g_device_count = 0;
    g_next_address = 1;
    memset(g_devices, 0, sizeof(g_devices));
    (void)usb_hid_selftest();

    /* Register built-in dynamic drivers before any controller starts
     * enumerating devices (xHCI/EHCI probes enumerate synchronously). */
    extern void rtl8187l_usb_init(void);
    rtl8187l_usb_init();

    if (!bus_find(BUS_TYPE_USB)) bus_register("usb", BUS_TYPE_USB);

    int pci_devices = pci_get_device_count();
    for (int pass = 0; pass < 4; pass++) {
        uint8_t wanted_prog_if = pass == 0 ? 0x30 :
                                 pass == 1 ? 0x20 :
                                 pass == 2 ? 0x10 : 0x00;
        for (int i = 0; i < pci_devices; i++) {
            const pci_device_t* pci = pci_get_device(i);
            if (!pci || pci->class_code != 0x0C ||
                pci->subclass != 0x03 || pci->prog_if != wanted_prog_if) {
                continue;
            }
            const char* type = pass == 0 ? "xHCI" :
                               pass == 1 ? "EHCI" :
                               pass == 2 ? "OHCI" : "UHCI";
            log_printf("[USB ] Probing %s controller %04x:%04x at %02x:%02x.%x\n",
                       type, pci->vendor, pci->device, pci->bus,
                       pci->slot, pci->function);
            if (pass == 0) xhci_probe(pci);
            else if (pass == 1) ehci_probe(pci);
            else if (pass == 2) ohci_probe(pci);
            else uhci_probe(pci);
        }
    }

    log_printf("[USB ] Initialization complete: controllers=%u devices=%u summary=%s\n",
               g_hci_count, g_device_count, usb_host_controller_summary());
}

void usb_poll(void) {
    for (uint32_t i = 0; i < g_hci_count; i++) {
        if (g_hcis[i] && g_hcis[i]->poll) g_hcis[i]->poll(g_hcis[i]);
    }
    usb_hub_poll();
    /* Driver deferred-work hooks (fast, non-blocking).  Async URBs are
     * serviced by the driver worker thread through usb_urb_poll(). */
    for (int i = 0; i < g_usb_driver_count; i++) {
        usb_driver_t* driver = g_usb_drivers[i];
        if (driver && driver->poll) driver->poll();
    }
}

void usb_poll_hid_only(void) {
    usb_hid_poll();
}

int usb_clear_halt(usb_device_t* dev, usb_endpoint_t* endpoint) {
    if (!dev || !endpoint) return -1;
    int result = usb_control_msg(
        dev, USB_DIR_OUT | USB_RT_STANDARD | USB_RT_ENDPOINT,
        USB_REQ_CLEAR_FEATURE, 0, endpoint->address, NULL, 0);
    endpoint->toggle = 0;
    if (dev->hci && dev->hci->clear_halt) {
        (void)dev->hci->clear_halt(dev->hci, dev, endpoint);
    }
    return result;
}
