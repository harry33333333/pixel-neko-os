#include "idt.h"
#include "gdt.h"
#include "panic.h"
#include "crash_dump.h"
#include "symtab.h"
#include "log.h"
#include "string.h"
#include "syscall.h"
#include "scheduler.h"
#include "percpu.h"
#include "process.h"
#include "vm.h"
#include "wm.h"

// External assembly ISR declarations (0..31)
extern void isr0(void);
extern void isr1(void);
extern void isr2(void);
extern void isr3(void);
extern void isr4(void);
extern void isr5(void);
extern void isr6(void);
extern void isr7(void);
extern void isr8(void);
extern void isr9(void);
extern void isr10(void);
extern void isr11(void);
extern void isr12(void);
extern void isr13(void);
extern void isr14(void);
extern void isr15(void);
extern void isr16(void);
extern void isr17(void);
extern void isr18(void);
extern void isr19(void);
extern void isr20(void);
extern void isr21(void);
extern void isr22(void);
extern void isr23(void);
extern void isr24(void);
extern void isr25(void);
extern void isr26(void);
extern void isr27(void);
extern void isr28(void);
extern void isr29(void);
extern void isr30(void);
extern void isr31(void);

// External assembly IRQ declarations (32..47)
extern void irq0(void);
extern void irq1(void);
extern void irq2(void);
extern void irq3(void);
extern void irq4(void);
extern void irq5(void);
extern void irq6(void);
extern void irq7(void);
extern void irq8(void);
extern void irq9(void);
extern void irq10(void);
extern void irq11(void);
extern void irq12(void);
extern void irq13(void);
extern void irq14(void);
extern void irq15(void);
extern void irq16(void);
extern void irq17(void);
extern void irq18(void);
extern void irq19(void);
extern void irq20(void);
extern void irq21(void);
extern void irq22(void);
extern void irq23(void);
extern void irq24(void);
extern void irq25(void);
extern void irq26(void);
extern void irq27(void);
extern void irq28(void);
extern void irq29(void);
extern void irq30(void);
extern void irq31(void);
extern void irq32(void);
extern void irq33(void);
extern void irq34(void);
extern void irq35(void);
extern void irq36(void);
extern void irq37(void);
extern void irq38(void);
extern void irq39(void);
extern void isr_kernel_yield(void);
extern void isr_spurious(void);
extern void isr_ipi_resched(void);
extern void isr_ipi_tlb(void);
extern void isr_ipi_panic(void);
extern void vmm_handle_tlb_shootdown_ipi(void);

// 256-entry 64-bit IDT
__attribute__((aligned(16)))
static idt_entry_t g_idt[256];
static idt_ptr_t g_idt_ptr;

static irq_handler_t g_irq_handlers[16] = {0};

#define PCI_IRQ_MAX_SLOTS 4
#define PCI_IRQ_NUM_LINES 24
typedef struct {
    pci_irq_handler_t handler;
    void*             ctx;
} pci_irq_slot_t;

static pci_irq_slot_t g_pci_irq_slots[PCI_IRQ_NUM_LINES][PCI_IRQ_MAX_SLOTS];
#define MSI_VECTOR_BASE 0x90u
#define MSI_VECTOR_COUNT 16u
static pci_irq_slot_t g_msi_slots[MSI_VECTOR_COUNT];

// Forward declaration of LAPIC EOI & IOAPIC PCI enable
extern void lapic_eoi(void);
extern void apic_enable_pci_irq(uint8_t irq_line);
extern void apic_enable_pci_gsi(uint8_t gsi, uint16_t flags);

static const char* exception_names[32] = {
    "#DE: Divide-by-Zero Error",
    "#DB: Debug Exception",
    "NMI: Non-Maskable Interrupt",
    "#BP: Breakpoint Trap",
    "#OF: Overflow Trap",
    "#BR: BOUND Range Exceeded",
    "#UD: Invalid / Undefined Opcode",
    "#NM: Device Not Available (No Math)",
    "#DF: Double Fault Encountered",
    "Coprocessor Segment Overrun",
    "#TS: Invalid TSS Segment",
    "#NP: Segment Not Present",
    "#SS: Stack-Segment Fault",
    "#GP: General Protection Fault",
    "#PF: Page Fault Encountered",
    "Reserved Exception (#15)",
    "#MF: x87 FPU Floating-Point Error",
    "#AC: Alignment Check Fault",
    "#MC: Machine Check Exception",
    "#XM: SIMD Floating-Point Exception",
    "#VE: Virtualization Exception",
    "#CP: Control Protection Exception",
    "Reserved Exception (#22)",
    "Reserved Exception (#23)",
    "Reserved Exception (#24)",
    "Reserved Exception (#25)",
    "Reserved Exception (#26)",
    "Reserved Exception (#27)",
    "#HV: Hypervisor Injection Exception",
    "#VC: VMM Communication Exception",
    "#SX: Security Exception",
    "Reserved Exception (#31)"
};

void idt_set_gate(uint8_t num, uint64_t handler, uint16_t sel, uint8_t flags, uint8_t ist) {
    g_idt[num].offset_low  = (uint16_t)(handler & 0xFFFF);
    g_idt[num].selector    = sel;
    g_idt[num].ist         = ist & 0x07;
    g_idt[num].type_attr   = flags;
    g_idt[num].offset_mid  = (uint16_t)((handler >> 16) & 0xFFFF);
    g_idt[num].offset_high = (uint32_t)((handler >> 32) & 0xFFFFFFFF);
    g_idt[num].reserved    = 0;
}

void irq_install_handler(int irq, irq_handler_t handler) {
    if (irq >= 0 && irq < 16) {
        g_irq_handlers[irq] = handler;
    }
}

void irq_uninstall_handler(int irq) {
    if (irq >= 0 && irq < 16) {
        g_irq_handlers[irq] = NULL;
    }
}

static int irq_register_pci_slot(uint8_t slot, pci_irq_handler_t handler, void* ctx) {
    if (slot >= PCI_IRQ_NUM_LINES || !handler) return -1;

    for (int i = 0; i < PCI_IRQ_MAX_SLOTS; i++) {
        if (g_pci_irq_slots[slot][i].handler == handler &&
            g_pci_irq_slots[slot][i].ctx == ctx) {
            return 0;
        }
    }

    for (int i = 0; i < PCI_IRQ_MAX_SLOTS; i++) {
        if (!g_pci_irq_slots[slot][i].handler) {
            g_pci_irq_slots[slot][i].handler = handler;
            g_pci_irq_slots[slot][i].ctx = ctx;
            return 0;
        }
    }

    return -1;
}

int irq_register_pci_handler(uint8_t irq, pci_irq_handler_t handler, void* ctx) {
    if (irq >= 16 || irq_register_pci_slot(irq, handler, ctx) != 0) return -1;
    apic_enable_pci_irq(irq);
    return 0;
}

int irq_register_pci_gsi(uint8_t gsi, uint16_t flags, pci_irq_handler_t handler, void* ctx) {
    if (gsi >= PCI_IRQ_NUM_LINES || irq_register_pci_slot(gsi, handler, ctx) != 0) return -1;
    apic_enable_pci_gsi(gsi, flags);
    return 0;
}

int irq_register_msi_vector(uint8_t vector, pci_irq_handler_t handler, void* ctx) {
    if (vector < MSI_VECTOR_BASE || vector >= MSI_VECTOR_BASE + MSI_VECTOR_COUNT ||
        !handler) return -1;
    pci_irq_slot_t* slot = &g_msi_slots[vector - MSI_VECTOR_BASE];
    slot->handler = handler;
    slot->ctx = ctx;
    return 0;
}

void irq_unregister_msi_vector(uint8_t vector) {
    if (vector < MSI_VECTOR_BASE || vector >= MSI_VECTOR_BASE + MSI_VECTOR_COUNT) return;
    g_msi_slots[vector - MSI_VECTOR_BASE].handler = NULL;
    g_msi_slots[vector - MSI_VECTOR_BASE].ctx = NULL;
}

// C-level exception dispatcher called from common_isr_stub
trap_frame_t* c_exception_handler(trap_frame_t* frame) {
    const char* name = "Unknown Exception";
    if (frame && frame->int_no < 32) {
        name = exception_names[frame->int_no];
    }

    /* Phase A2: resolve lazy anonymous VM faults and retry the instruction. */
    if (frame && frame->int_no == 14) {
        uint64_t cr2 = 0;
        __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
        process_t* fault_proc = process_current();
        if (fault_proc && process_vm_fault(fault_proc, cr2, frame->err_code)) {
            return frame;
        }
    }

    if (frame && (frame->cs & 3) == 3 &&
        frame->int_no != 8 && frame->int_no != 18) {
        uint64_t cr2 = 0;
        if (frame->int_no == 14) {
            __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
        }
        process_t* proc = process_current();
        thread_t* thr = process_current_thread();
        uint32_t pid = proc ? proc->pid : 0;
        uint64_t tid = thr ? thr->tid : 0;
        char app_name[32];
        memset(app_name, 0, sizeof(app_name));
        if (proc && proc->name[0]) {
            strncpy(app_name, proc->name, sizeof(app_name) - 1);
        } else {
            strcpy(app_name, "user");
        }
        char pf_dec[64];
        pf_dec[0] = '\0';
        if (frame->int_no == 14) {
            crash_decode_pf_error(frame->err_code, pf_dec, sizeof(pf_dec));
        }
        log_printf("[TRAP ] Ring 3 fault in PID %u TID %llu (%s): %s (#%llu err=0x%llx %s RIP=0x%016llx RSP=0x%016llx RBP=0x%016llx CR2=0x%016llx)\n",
                   pid, (unsigned long long)tid, app_name, name,
                   (unsigned long long)frame->int_no,
                   (unsigned long long)frame->err_code,
                   pf_dec,
                   (unsigned long long)frame->rip,
                   (unsigned long long)frame->rsp,
                   (unsigned long long)frame->rbp,
                   (unsigned long long)cr2);

        uint64_t bt_addrs[NEKO_SYMTAB_MAX_BACKTRACE];
        int bt_count = 0;
        if (proc && proc->pml4) {
            bt_count = panic_unwind_frames(frame->rip, frame->rbp, frame->rsp,
                                           proc->pml4, true,
                                           bt_addrs, NEKO_SYMTAB_MAX_BACKTRACE);
            for (int i = 0; i < bt_count; i++) {
                sym_result_t sr;
                char sbuf[128];
                symtab_resolve(bt_addrs[i], app_name, &sr);
                symtab_format(&sr, sbuf, sizeof(sbuf));
                log_printf("[TRAP ]   #%02d  0x%016llx  %s\n",
                           i, (unsigned long long)bt_addrs[i], sbuf);
            }
        }
        char dump_path[112];
        if (crash_dump_write_user_fault(frame, name, pid, tid, app_name,
                                        proc ? proc->exe_path : "",
                                        cr2, bt_addrs, bt_count,
                                        dump_path, sizeof(dump_path))) {
            log_printf("[TRAP ] Ring 3 crash dump saved: %s\n", dump_path);
        }

        process_exit_current(-128 - (int)frame->int_no);
        wm_notify_app_crash(pid, app_name, name, frame->rip, cr2);
        return scheduler_reschedule_from_syscall(frame);
    }

    panic_show_exception(frame, name);
    return frame;
}

// C-level cooperative kernel yield/sleep/exit dispatcher (int 0x81, DPL 0)
trap_frame_t* c_kernel_yield_handler(trap_frame_t* frame) {
    if (!frame) return frame;
    return scheduler_reschedule_from_syscall(frame);
}

// C-level IPI handlers (SMP)
trap_frame_t* c_ipi_resched_handler(trap_frame_t* frame) {
    lapic_eoi();
    return scheduler_handle_ipi_resched(frame);
}

trap_frame_t* c_ipi_tlb_handler(trap_frame_t* frame) {
    vmm_handle_tlb_shootdown_ipi();
    lapic_eoi();
    return frame;
}

void c_ipi_panic_handler(void) {
    for (;;) {
        __asm__ volatile ("cli; hlt");
    }
}

void idt_load_ap(void) {
    __asm__ volatile ("lidt %0" : : "m"(g_idt_ptr));
}

// C-level IRQ dispatcher called from common_irq_stub
trap_frame_t* c_irq_handler(trap_frame_t* frame) {
    if (!frame) return frame;
    int irq = (int)frame->int_no - 32;

    if (irq >= 0 && irq < 16 && g_irq_handlers[irq]) {
        g_irq_handlers[irq](frame);
    }
    if (irq >= 0 && irq < PCI_IRQ_NUM_LINES) {
        for (int i = 0; i < PCI_IRQ_MAX_SLOTS; i++) {
            if (g_pci_irq_slots[irq][i].handler) {
                g_pci_irq_slots[irq][i].handler(g_pci_irq_slots[irq][i].ctx);
            }
        }
    }
    if (frame->int_no >= MSI_VECTOR_BASE &&
        frame->int_no < MSI_VECTOR_BASE + MSI_VECTOR_COUNT) {
        pci_irq_slot_t* slot = &g_msi_slots[frame->int_no - MSI_VECTOR_BASE];
        if (slot->handler) slot->handler(slot->ctx);
    }

    // Acknowledge before a possible address-space/context switch.
    lapic_eoi();
    return scheduler_handle_irq(frame);
}

void idt_init(void) {
    memset(g_idt, 0, sizeof(g_idt));

    // Initialize all 256 gates with isr_spurious to safely handle spurious or unhandled vectors
    for (int i = 0; i < 256; i++) {
        idt_set_gate(i, (uint64_t)isr_spurious, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    }

    // 0x8E = 64-bit Interrupt Gate, DPL 0, Present
    // Vector 8 (#DF) uses IST 1 (Dedicated Double Fault stack in TSS)!
    idt_set_gate(0,  (uint64_t)isr0,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(1,  (uint64_t)isr1,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(2,  (uint64_t)nmi_entry, GDT_KERNEL_CODE_SEL, 0x8E, 2);
    idt_set_gate(3,  (uint64_t)isr3,  GDT_KERNEL_CODE_SEL, 0xEE, 0); // User-callable breakpoint
    idt_set_gate(4,  (uint64_t)isr4,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(5,  (uint64_t)isr5,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(6,  (uint64_t)isr6,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(7,  (uint64_t)isr7,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(8,  (uint64_t)isr8,  GDT_KERNEL_CODE_SEL, 0x8E, 1); // IST 1 for #DF
    idt_set_gate(9,  (uint64_t)isr9,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(10, (uint64_t)isr10, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(11, (uint64_t)isr11, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(12, (uint64_t)isr12, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(13, (uint64_t)isr13, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(14, (uint64_t)isr14, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(15, (uint64_t)isr15, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(16, (uint64_t)isr16, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(17, (uint64_t)isr17, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(18, (uint64_t)isr18, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(19, (uint64_t)isr19, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(20, (uint64_t)isr20, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(21, (uint64_t)isr21, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(22, (uint64_t)isr22, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(23, (uint64_t)isr23, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(24, (uint64_t)isr24, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(25, (uint64_t)isr25, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(26, (uint64_t)isr26, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(27, (uint64_t)isr27, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(28, (uint64_t)isr28, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(29, (uint64_t)isr29, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(30, (uint64_t)isr30, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(31, (uint64_t)isr31, GDT_KERNEL_CODE_SEL, 0x8E, 0);

    // Hardware IRQs (32..47)
    idt_set_gate(32, (uint64_t)irq0,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(33, (uint64_t)irq1,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(34, (uint64_t)irq2,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(35, (uint64_t)irq3,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(36, (uint64_t)irq4,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(37, (uint64_t)irq5,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(38, (uint64_t)irq6,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(39, (uint64_t)irq7,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(40, (uint64_t)irq8,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(41, (uint64_t)irq9,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(42, (uint64_t)irq10, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(43, (uint64_t)irq11, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(44, (uint64_t)irq12, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(45, (uint64_t)irq13, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(46, (uint64_t)irq14, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(47, (uint64_t)irq15, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(48, (uint64_t)irq16, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(49, (uint64_t)irq17, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(50, (uint64_t)irq18, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(51, (uint64_t)irq19, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(52, (uint64_t)irq20, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(53, (uint64_t)irq21, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(54, (uint64_t)irq22, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(55, (uint64_t)irq23, GDT_KERNEL_CODE_SEL, 0x8E, 0);

    // MSI / MSI-X dynamic device vectors (0x90..0x9F)
    idt_set_gate(0x90, (uint64_t)irq24, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x91, (uint64_t)irq25, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x92, (uint64_t)irq26, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x93, (uint64_t)irq27, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x94, (uint64_t)irq28, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x95, (uint64_t)irq29, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x96, (uint64_t)irq30, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x97, (uint64_t)irq31, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x98, (uint64_t)irq32, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x99, (uint64_t)irq33, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x9A, (uint64_t)irq34, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x9B, (uint64_t)irq35, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x9C, (uint64_t)irq36, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x9D, (uint64_t)irq37, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x9E, (uint64_t)irq38, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0x9F, (uint64_t)irq39, GDT_KERNEL_CODE_SEL, 0x8E, 0);

    // Kernel thread cooperative reschedule gate (DPL 0 only)
    idt_set_gate(0x81, (uint64_t)isr_kernel_yield, GDT_KERNEL_CODE_SEL, 0x8E, 0);

    // SMP Inter-Processor Interrupt (IPI) vectors
    idt_set_gate(0xF0, (uint64_t)isr_ipi_resched, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0xF1, (uint64_t)isr_ipi_tlb,     GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_gate(0xF2, (uint64_t)isr_ipi_panic,   GDT_KERNEL_CODE_SEL, 0x8E, 0);

    g_idt_ptr.limit = sizeof(g_idt) - 1;
    g_idt_ptr.base = (uint64_t)&g_idt;

    // Load IDT into CPU IDTR
    __asm__ volatile ("lidt %0" : : "m"(g_idt_ptr));

    log_printf("[IDT] 64-bit IDT loaded (256 vectors active, Double Fault on IST1).\n");
}
