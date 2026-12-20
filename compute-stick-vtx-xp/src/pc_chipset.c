/*
 * pc_chipset.c
 *
 * Complete Portable Virtual PC Chipset for XpVtx Bare-Metal Hypervisor:
 *   - PCI Bus 0: i440FX (00:00.0), PIIX3 ISA (00:01.0), PIIX3 Bus-Master IDE (00:01.1),
 *                PIIX4 ACPI PM (00:01.3, 3.579545 MHz PM_TMR + S5 shutdown),
 *                Bochs/QEMU Standard VGA + VBE LFB (00:02.0)
 *   - Dual 8259A PIC + ELCR, Single-CPU Local APIC (0xFEE00000) & IOAPIC (0xFEC00000)
 *   - 8254 PIT (1.193182 MHz), MC146818 CMOS/RTC (with periodic IRQ8 for NT HAL!)
 *   - i8042 PS/2 Keyboard (IRQ1) + AUX Mouse (IRQ12) + A20/Reset
 *   - Primary ATA Hard Disk (PIO + Multi-sector + LBA28/48 + PIIX3 Bus-Master DMA)
 *     & Secondary ATAPI CD-ROM
 *   - Standard VGA registers, Bochs VBE DISPI (0x1CE/0x1CF), and 4-Plane VGA Latches
 */

#include "../include/pc_machine.h"

static void pc_memset(void *dst, uint8_t v, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) d[i] = v;
}

static void pc_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}

#ifdef XPVTX_FREESTANDING
void *memset(void *dst, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);

void *memset(void *dst, int c, size_t n) {
    pc_memset(dst, (uint8_t)c, n);
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n) {
    pc_memcpy(dst, src, n);
    return dst;
}
#endif

static uint8_t to_bcd(uint8_t v) {
    return (uint8_t)(((v / 10U) << 4) | (v % 10U));
}

/* =========================================================================
 * Interrupt Delivery: Dual 8259A PIC + IOAPIC -> Local APIC
 * ========================================================================= */
static void lapic_set_irr(PC_MACHINE *m, uint8_t vec) {
    if (vec < 16) return;
    uint32_t reg = 0x200U / 4U + ((uint32_t)vec / 32U);
    m->LapicRegs[reg] |= (1U << (vec & 31U));
}

static int lapic_highest_bit(const uint32_t *bitmap8) {
    for (int w = 7; w >= 0; w--) {
        uint32_t v = bitmap8[w];
        if (v != 0) {
            for (int b = 31; b >= 0; b--) {
                if (v & (1U << b)) return w * 32 + b;
            }
        }
    }
    return -1;
}

static void pc_raise_irq(PC_MACHINE *m, uint8_t irq) {
    if (irq >= 16) return;

    /* 1. Route to Dual 8259A PIC */
    if (irq < 8) {
        m->PicMaster.Irr |= (uint8_t)(1U << irq);
    } else {
        m->PicSlave.Irr |= (uint8_t)(1U << (irq - 8U));
        if (!(m->PicSlave.Imr & (1U << (irq - 8U)))) {
            m->PicMaster.Irr |= (1U << 2); /* Cascade via Master IRQ2 */
        }
    }

    /* 2. Route to IOAPIC (ACPI MADT ISO maps ISA IRQ 0 -> IOAPIC GSI 2!) */
    uint8_t gsi = (irq == 0) ? 2U : irq;
    if (gsi < 24) {
        uint64_t redir = m->IoapicRedir[gsi];
        /* Bit 16 = Mask; LAPIC SVR (0xF0) bit 8 = APIC Software Enable */
        if (!(redir & (1ULL << 16)) && (m->LapicRegs[0xF0U / 4U] & 0x100U)) {
            uint8_t vec = (uint8_t)(redir & 0xFFU);
            lapic_set_irr(m, vec);
        }
    }
}

static void pc_lower_irq(PC_MACHINE *m, uint8_t irq) {
    if (irq < 8) {
        m->PicMaster.Irr &= (uint8_t)~(1U << irq);
    } else if (irq < 16) {
        m->PicSlave.Irr &= (uint8_t)~(1U << (irq - 8U));
        if ((m->PicSlave.Irr & ~m->PicSlave.Imr) == 0) {
            m->PicMaster.Irr &= (uint8_t)~(1U << 2);
        }
    }
}

static int pic_best_irq(const PIC8259 *p) {
    uint8_t req = p->Irr & (uint8_t)~p->Imr;
    if (!req) return -1;
    for (int i = 0; i < 8; i++) {
        /* Higher priority bit already in service blocks equal/lower IRQs */
        if (p->Isr & (1U << i)) return -1;
        if (req & (1U << i)) return i;
    }
    return -1;
}

int pc_has_pending_irq(PC_MACHINE *m) {
    /* 1. Check Local APIC IRR vs TPR/ISR */
    if (m->LapicRegs[0xF0U / 4U] & 0x100U) {
        int irr_vec = lapic_highest_bit(&m->LapicRegs[0x200U / 4U]);
        if (irr_vec >= 16) {
            int isr_vec = lapic_highest_bit(&m->LapicRegs[0x100U / 4U]);
            uint8_t tpr_class = (uint8_t)((m->LapicRegs[0x80U / 4U] >> 4) & 0xFU);
            uint8_t isr_class = (isr_vec >= 0) ? (uint8_t)(isr_vec >> 4) : 0;
            uint8_t ppr_class = (tpr_class > isr_class) ? tpr_class : isr_class;
            if ((irr_vec >> 4) > ppr_class) return 1;
        }
    }

    /* 2. Check Dual 8259A PIC */
    if ((m->PicSlave.Irr & ~m->PicSlave.Imr) != 0) {
        m->PicMaster.Irr |= (1U << 2);
    }
    int m_irq = pic_best_irq(&m->PicMaster);
    if (m_irq < 0) return 0;
    if (m_irq == 2) {
        return pic_best_irq(&m->PicSlave) >= 0;
    }
    return 1;
}

static void lapic_sync_ppr(PC_MACHINE *m) {
    int isr_vec = lapic_highest_bit(&m->LapicRegs[0x100U / 4U]);
    uint32_t tpr = m->LapicRegs[0x80U / 4U] & 0xFFU;
    uint32_t isr_p = (isr_vec >= 0) ? ((uint32_t)isr_vec & 0xF0U) : 0U;
    m->LapicRegs[0xA0U / 4U] = (tpr > isr_p) ? tpr : isr_p;
}

uint32_t pc_get_tpr_threshold(const PC_MACHINE *m) {
    if (!(m->LapicRegs[0xF0U / 4U] & 0x100U)) return 0U;
    int irr_vec = lapic_highest_bit(&m->LapicRegs[0x200U / 4U]);
    if (irr_vec < 16) return 0U;
    int isr_vec = lapic_highest_bit(&m->LapicRegs[0x100U / 4U]);
    uint32_t irr_class  = (uint32_t)(irr_vec >> 4) & 0xFU;
    uint32_t isr_class  = (isr_vec >= 0) ? ((uint32_t)(isr_vec >> 4) & 0xFU) : 0U;
    uint32_t vtpr_class = (m->LapicRegs[0x80U / 4U] >> 4) & 0xFU;
    if (irr_class > isr_class && irr_class <= vtpr_class) {
        return irr_class;
    }
    return 0U;
}

int pc_ack_pending_irq(PC_MACHINE *m) {
    /* 1. Check Local APIC first */
    if (m->LapicRegs[0xF0U / 4U] & 0x100U) {
        int irr_vec = lapic_highest_bit(&m->LapicRegs[0x200U / 4U]);
        if (irr_vec >= 16) {
            int isr_vec = lapic_highest_bit(&m->LapicRegs[0x100U / 4U]);
            uint8_t tpr_class = (uint8_t)((m->LapicRegs[0x80U / 4U] >> 4) & 0xFU);
            uint8_t isr_class = (isr_vec >= 0) ? (uint8_t)(isr_vec >> 4) : 0;
            uint8_t ppr_class = (tpr_class > isr_class) ? tpr_class : isr_class;
            if ((irr_vec >> 4) > ppr_class) {
                uint32_t w = (uint32_t)irr_vec / 32U;
                uint32_t b = 1U << (irr_vec & 31U);
                m->LapicRegs[0x200U / 4U + w] &= ~b;
                m->LapicRegs[0x100U / 4U + w] |= b;
                lapic_sync_ppr(m);
                return irr_vec;
            }
        }
    }

    /* 2. Acknowledge Dual 8259A PIC */
    if ((m->PicSlave.Irr & ~m->PicSlave.Imr) != 0) {
        m->PicMaster.Irr |= (1U << 2);
    }
    int m_irq = pic_best_irq(&m->PicMaster);
    if (m_irq < 0) return -1;

    if (m_irq == 2) {
        int s_irq = pic_best_irq(&m->PicSlave);
        if (s_irq < 0) return -1;
        if (!(m->PicSlave.Elcr & (1U << s_irq))) {
            m->PicSlave.Irr &= (uint8_t)~(1U << s_irq);
        }
        if (!m->PicSlave.AutoEoi) m->PicSlave.Isr |= (uint8_t)(1U << s_irq);
        if ((m->PicSlave.Irr & ~m->PicSlave.Imr) == 0) {
            m->PicMaster.Irr &= (uint8_t)~(1U << 2);
        }
        if (!m->PicMaster.AutoEoi) m->PicMaster.Isr |= (1U << 2);
        return (int)(m->PicSlave.VectorBase + (uint8_t)s_irq);
    }

    if (!(m->PicMaster.Elcr & (1U << m_irq))) {
        m->PicMaster.Irr &= (uint8_t)~(1U << m_irq);
    }
    if (!m->PicMaster.AutoEoi) m->PicMaster.Isr |= (uint8_t)(1U << m_irq);
    return (int)(m->PicMaster.VectorBase + (uint8_t)m_irq);
}

static void pic_write(PIC8259 *p, uint16_t offset, uint8_t val) {
    if (offset == 0) {
        if (val & 0x10U) { /* ICW1 */
            p->Icw1    = val;
            p->IcwStep = 1;
            p->Imr     = 0;
            p->Isr     = 0;
            p->Irr     = 0;
            p->ReadIsr = 0;
            p->AutoEoi = 0;
        } else if ((val & 0x18U) == 0x00U) { /* OCW2 (EOI) */
            uint8_t cmd = (val >> 5) & 0x07U;
            if (cmd == 1) { /* Non-specific EOI */
                for (int i = 0; i < 8; i++) {
                    if (p->Isr & (1U << i)) { p->Isr &= (uint8_t)~(1U << i); break; }
                }
            } else if (cmd == 3) { /* Specific EOI */
                p->Isr &= (uint8_t)~(1U << (val & 0x07U));
            }
        } else if ((val & 0x18U) == 0x08U) { /* OCW3 */
            if (val & 0x02U) p->ReadIsr = (val & 0x01U) ? 1 : 0;
        }
    } else {
        if (p->IcwStep == 1) {
            p->VectorBase = val & 0xF8U;
            p->IcwStep = (p->Icw1 & 0x02U) ? ((p->Icw1 & 0x01U) ? 3 : 0) : 2;
        } else if (p->IcwStep == 2) {
            p->Icw3 = val;
            p->IcwStep = (p->Icw1 & 0x01U) ? 3 : 0;
        } else if (p->IcwStep == 3) {
            p->Icw4    = val;
            p->AutoEoi = (val & 0x02U) ? 1 : 0;
            p->IcwStep = 0;
        } else {
            p->Imr = val;
        }
    }
}

static uint8_t pic_read(const PIC8259 *p, uint16_t offset) {
    if (offset == 0) return p->ReadIsr ? p->Isr : p->Irr;
    return p->Imr;
}

/* =========================================================================
 * 8254 PIT + CMOS RTC Periodic Timer Engine
 * ========================================================================= */
static inline uint64_t us_to_pit_ticks(uint64_t us) {
    return (us * 1193182ULL) / 1000000ULL;
}

static uint16_t pit_current_count(const PIT_CHAN *c, uint64_t cur_pit_tick) {
    uint32_t reload = (c->Reload == 0) ? 65536U : (uint32_t)c->Reload;
    uint64_t elapsed = (cur_pit_tick >= c->StartTick1193182) ? (cur_pit_tick - c->StartTick1193182) : 0;
    if (c->Mode == 0 || c->Mode == 1 || c->Mode == 4) {
        if (elapsed >= reload) return 0;
        return (uint16_t)(reload - elapsed);
    }
    uint32_t rem = (uint32_t)(elapsed % reload);
    return (uint16_t)((reload - rem) & 0xFFFFU);
}

static void ps2_update_irq(PC_MACHINE *m);

void pc_tick_timers(PC_MACHINE *m, uint64_t now_us) {
    m->UptimeUs = now_us;
    uint64_t cur_pit = us_to_pit_ticks(now_us);

    /* 1. PIT Channel 0 -> IRQ 0 */
    PIT_CHAN *c0 = &m->Pit[0];
    uint32_t reload0 = (c0->Reload == 0) ? 65536U : (uint32_t)c0->Reload;
    if (c0->Mode == 0) {
        if (m->LastPitCheckTick < c0->StartTick1193182 + reload0 &&
            cur_pit >= c0->StartTick1193182 + reload0) {
            c0->OutPin = 1;
            pc_raise_irq(m, 0);
        }
    } else {
        uint64_t prev_periods = (m->LastPitCheckTick >= c0->StartTick1193182)
                                ? ((m->LastPitCheckTick - c0->StartTick1193182) / reload0) : 0;
        uint64_t cur_periods  = (cur_pit >= c0->StartTick1193182)
                                ? ((cur_pit - c0->StartTick1193182) / reload0) : 0;
        if (cur_periods > prev_periods) {
            c0->OutPin = 1;
            pc_raise_irq(m, 0);
        }
    }

    /* PIT Channel 2 OutPin state for port 0x61 bit 5 delay calibration! */
    PIT_CHAN *c2 = &m->Pit[2];
    uint32_t reload2 = (c2->Reload == 0) ? 65536U : (uint32_t)c2->Reload;
    uint64_t el2 = (cur_pit >= c2->StartTick1193182) ? (cur_pit - c2->StartTick1193182) : 0;
    if (c2->Mode == 0 || c2->Mode == 1) {
        c2->OutPin = (el2 >= reload2) ? 1 : 0;
    } else if (c2->Mode == 3) {
        c2->OutPin = ((el2 % reload2) < (reload2 / 2U)) ? 1 : 0;
    } else {
        c2->OutPin = 1;
    }
    m->LastPitCheckTick = cur_pit;

    /* 2. CMOS RTC Periodic Interrupt (IRQ 8) - Critical for Windows XP HalInitSystem! */
    uint8_t rate = m->Cmos[0x0A] & 0x0FU;
    if (rate >= 3) {
        /* Rate 6 = 1024 Hz (~976 us), Rate 3..15 => period = 1000000 >> (16 - rate) us */
        uint64_t period_us = (1000000ULL >> (16U - rate));
        if (period_us < 122ULL) period_us = 122ULL;
        if (now_us >= m->LastRtcPeriodicUs + period_us) {
            m->LastRtcPeriodicUs = now_us;
            m->Cmos[0x0C] |= 0x40U; /* PF (Periodic Interrupt Flag) */
            if (m->Cmos[0x0B] & 0x40U) { /* PIE (Periodic Interrupt Enable) */
                m->Cmos[0x0C] |= 0x80U;  /* IRQF */
                pc_raise_irq(m, 8);
            }
        }
    }

    /* 2b. Local APIC Timer (0xFEE00320 LVT, 0xFEE00380 InitCnt, 0xFEE003E0 Div, 100 MHz bus) */
    uint32_t lapic_init = m->LapicRegs[0x380U / 4U];
    if (lapic_init > 0 && (m->LapicRegs[0xF0U / 4U] & 0x100U)) {
        uint32_t dcr = m->LapicRegs[0x3E0U / 4U];
        uint32_t dcode = ((dcr & 8U) >> 1) | (dcr & 3U);
        uint32_t shift = (dcode == 7U) ? 0U : (dcode + 1U);
        uint64_t el_us = (now_us >= m->LapicTimerStartUs) ? (now_us - m->LapicTimerStartUs) : 0ULL;
        uint64_t ticks = (el_us * 100ULL) >> shift;
        uint32_t lvt   = m->LapicRegs[0x320U / 4U];
        if (lvt & (1U << 17)) { /* Periodic */
            uint64_t per = ticks / lapic_init;
            if (per > m->LapicTimerLastPeriod) {
                m->LapicTimerLastPeriod = per;
                if (!(lvt & (1U << 16))) lapic_set_irr(m, (uint8_t)(lvt & 0xFFU));
            }
        } else { /* One-shot */
            if (!m->LapicTimerFired && ticks >= lapic_init) {
                m->LapicTimerFired = 1;
                if (!(lvt & (1U << 16))) lapic_set_irr(m, (uint8_t)(lvt & 0xFFU));
            }
        }
    }

    /* 3. Sync i8042 PS/2 output latch & self-heal if an edge was missed across PIC->IOAPIC handoff */
    ps2_update_irq(m);
    if ((m->Ps2.Status & 0x01U) && now_us >= m->Ps2.ObfSinceUs + 25000ULL) {
        m->Ps2.ObfSinceUs = now_us;
        if ((m->Ps2.Status & 0x20U) && (m->Ps2.CmdByte & 0x02U)) {
            pc_raise_irq(m, 12);
        } else if (!(m->Ps2.Status & 0x20U) && (m->Ps2.CmdByte & 0x01U)) {
            pc_raise_irq(m, 1);
        }
    }
}

/* =========================================================================
 * i8042 PS/2 Keyboard & AUX Mouse Controller
 * ========================================================================= */
static void ps2_update_irq(PC_MACHINE *m) {
    if (!(m->Ps2.Status & 0x01U)) {
        if (m->Ps2.KbdCount > 0 && !(m->Ps2.CmdByte & 0x10U)) {
            m->Ps2.OutData = m->Ps2.KbdBuf[m->Ps2.KbdHead];
            m->Ps2.KbdHead = (uint8_t)((m->Ps2.KbdHead + 1U) % sizeof(m->Ps2.KbdBuf));
            m->Ps2.KbdCount--;
            m->Ps2.Status = (m->Ps2.Status & ~0x20U) | 0x01U;
            m->Ps2.ObfSinceUs = m->UptimeUs;
        } else if (m->Ps2.AuxCount > 0 && !(m->Ps2.CmdByte & 0x20U)) {
            m->Ps2.OutData = m->Ps2.AuxBuf[m->Ps2.AuxHead];
            m->Ps2.AuxHead = (uint8_t)((m->Ps2.AuxHead + 1U) % sizeof(m->Ps2.AuxBuf));
            m->Ps2.AuxCount--;
            m->Ps2.Status |= 0x21U;
            m->Ps2.ObfSinceUs = m->UptimeUs;
        }
    }

    uint8_t want1  = ((m->Ps2.Status & 0x01U) && !(m->Ps2.Status & 0x20U) && (m->Ps2.CmdByte & 0x01U)) ? 1U : 0U;
    uint8_t want12 = ((m->Ps2.Status & 0x01U) &&  (m->Ps2.Status & 0x20U) && (m->Ps2.CmdByte & 0x02U)) ? 1U : 0U;

    if (!want1 && m->Ps2.Irq1Asserted) {
        m->Ps2.Irq1Asserted = 0;
        pc_lower_irq(m, 1);
    }
    if (!want12 && m->Ps2.Irq12Asserted) {
        m->Ps2.Irq12Asserted = 0;
        pc_lower_irq(m, 12);
    }
    if (want1 && !m->Ps2.Irq1Asserted) {
        m->Ps2.Irq1Asserted = 1;
        pc_raise_irq(m, 1);
    }
    if (want12 && !m->Ps2.Irq12Asserted) {
        m->Ps2.Irq12Asserted = 1;
        pc_raise_irq(m, 12);
    }
}

static void ps2_ctrl_reply(PC_MACHINE *m, uint8_t b) {
    m->Ps2.OutData = b;
    m->Ps2.Status  = (m->Ps2.Status & ~0x20U) | 0x01U;
    m->Ps2.ObfSinceUs = m->UptimeUs;
    if (m->Ps2.Irq1Asserted)  { m->Ps2.Irq1Asserted  = 0; pc_lower_irq(m, 1); }
    if (m->Ps2.Irq12Asserted) { m->Ps2.Irq12Asserted = 0; pc_lower_irq(m, 12); }
    ps2_update_irq(m);
}

static void ps2_kbd_enqueue(PC_MACHINE *m, uint8_t b) {
    if (m->Ps2.KbdCount >= sizeof(m->Ps2.KbdBuf)) return;
    m->Ps2.KbdBuf[m->Ps2.KbdTail] = b;
    m->Ps2.KbdTail = (uint8_t)((m->Ps2.KbdTail + 1U) % sizeof(m->Ps2.KbdBuf));
    m->Ps2.KbdCount++;
    ps2_update_irq(m);
}

static void ps2_aux_enqueue(PC_MACHINE *m, uint8_t b) {
    if (m->Ps2.AuxCount >= sizeof(m->Ps2.AuxBuf)) return;
    m->Ps2.AuxBuf[m->Ps2.AuxTail] = b;
    m->Ps2.AuxTail = (uint8_t)((m->Ps2.AuxTail + 1U) % sizeof(m->Ps2.AuxBuf));
    m->Ps2.AuxCount++;
    ps2_update_irq(m);
}

void pc_ps2_push_key(PC_MACHINE *m, uint8_t scancode, int extended_e0) {
    if ((m->Ps2.CmdByte & 0x10U) || m->Ps2.KbdScanningOff) return; /* Keyboard disabled */
    if (extended_e0) ps2_kbd_enqueue(m, 0xE0U);
    ps2_kbd_enqueue(m, scancode);
}

void pc_ps2_push_mouse_ex(PC_MACHINE *m, int16_t dx, int16_t dy, int8_t dz, uint8_t buttons) {
    if (!m->Ps2.MouseReporting || (m->Ps2.CmdByte & 0x20U)) return;
    uint8_t pkt_len = (m->Ps2.MouseDeviceId == 3) ? 4U : 3U;
    /* Atomic whole-packet check: NEVER enqueue a partial packet, which would shift XP's 3/4-byte framing! */
    if ((uint32_t)m->Ps2.AuxCount + pkt_len > sizeof(m->Ps2.AuxBuf)) return;
    if (dx > 255) dx = 255; else if (dx < -255) dx = -255;
    if (dy > 255) dy = 255; else if (dy < -255) dy = -255;
    uint8_t b0 = (uint8_t)(0x08U | (buttons & 0x07U)
               | ((dx < 0) ? 0x10U : 0U)
               | ((dy < 0) ? 0x20U : 0U));
    ps2_aux_enqueue(m, b0);
    ps2_aux_enqueue(m, (uint8_t)(dx & 0xFF));
    ps2_aux_enqueue(m, (uint8_t)(dy & 0xFF));
    if (pkt_len == 4U) ps2_aux_enqueue(m, (uint8_t)dz);
}

void pc_ps2_push_mouse(PC_MACHINE *m, int16_t dx, int16_t dy, uint8_t buttons) {
    pc_ps2_push_mouse_ex(m, dx, dy, 0, buttons);
}

static void ps2_handle_kbd_byte(PC_MACHINE *m, uint8_t val) {
    if (m->Ps2.KbdLastCmd != 0) {
        uint8_t prev = m->Ps2.KbdLastCmd;
        m->Ps2.KbdLastCmd = 0;
        if (prev == 0xF0U && val == 0) {
            ps2_kbd_enqueue(m, 0xFAU);
            ps2_kbd_enqueue(m, (m->Ps2.CmdByte & 0x40U) ? 0x43U : 0x02U);
            return;
        }
        ps2_kbd_enqueue(m, 0xFAU);
        return;
    }
    switch (val) {
        case 0xFFU: /* Reset */
            m->Ps2.KbdScanningOff = 0;
            m->Ps2.KbdHead = m->Ps2.KbdTail = m->Ps2.KbdCount = 0;
            if ((m->Ps2.Status & 0x21U) == 0x01U) m->Ps2.Status &= ~0x01U;
            ps2_kbd_enqueue(m, 0xFAU);
            ps2_kbd_enqueue(m, 0xAAU);
            break;
        case 0xF2U: /* Identify MF2 keyboard (0x83 translates to 0x41 when Set-2->Set-1 translation bit 6 is on!) */
            ps2_kbd_enqueue(m, 0xFAU);
            ps2_kbd_enqueue(m, 0xABU);
            ps2_kbd_enqueue(m, (m->Ps2.CmdByte & 0x40U) ? 0x41U : 0x83U);
            break;
        case 0xF4U: /* Enable scanning */
            m->Ps2.KbdScanningOff = 0;
            m->Ps2.KbdHead = m->Ps2.KbdTail = m->Ps2.KbdCount = 0;
            ps2_kbd_enqueue(m, 0xFAU);
            break;
        case 0xF5U: /* Disable scanning */
            m->Ps2.KbdScanningOff = 1;
            m->Ps2.KbdHead = m->Ps2.KbdTail = m->Ps2.KbdCount = 0;
            ps2_kbd_enqueue(m, 0xFAU);
            break;
        case 0xF6U: /* Set defaults */
            m->Ps2.KbdScanningOff = 0;
            ps2_kbd_enqueue(m, 0xFAU);
            break;
        case 0xEEU: /* Echo */
            ps2_kbd_enqueue(m, 0xEEU);
            break;
        case 0xEDU: /* Set LEDs */
        case 0xF0U: /* Get/Set scancode set */
        case 0xF3U: /* Set typematic */
            m->Ps2.KbdLastCmd = val;
            ps2_kbd_enqueue(m, 0xFAU);
            break;
        default:
            ps2_kbd_enqueue(m, 0xFAU);
            break;
    }
}

static void ps2_handle_mouse_byte(PC_MACHINE *m, uint8_t val) {
    if (m->Ps2.MouseLastCmd != 0) {
        uint8_t prev = m->Ps2.MouseLastCmd;
        m->Ps2.MouseLastCmd = 0;
        if (prev == 0xF3U) {
            m->Ps2.MouseSampleRate = val;
            if (val == 200U) m->Ps2.MouseKnockSeq = 1;
            else if (val == 100U && m->Ps2.MouseKnockSeq == 1) m->Ps2.MouseKnockSeq = 2;
            else if (val == 80U  && m->Ps2.MouseKnockSeq == 2) { m->Ps2.MouseDeviceId = 3; m->Ps2.MouseKnockSeq = 0; }
            else m->Ps2.MouseKnockSeq = 0;
        } else if (prev == 0xE8U) {
            m->Ps2.MouseResolution = val;
        }
        ps2_aux_enqueue(m, 0xFAU);
        return;
    }
    switch (val) {
        case 0xFFU: /* Reset */
            m->Ps2.MouseReporting  = 0;
            m->Ps2.MouseDeviceId   = 0;
            m->Ps2.MouseSampleRate = 100;
            m->Ps2.MouseResolution = 2;
            m->Ps2.MouseKnockSeq   = 0;
            m->Ps2.AuxHead = m->Ps2.AuxTail = m->Ps2.AuxCount = 0;
            if ((m->Ps2.Status & 0x21U) == 0x21U) m->Ps2.Status &= ~0x21U;
            ps2_aux_enqueue(m, 0xFAU);
            ps2_aux_enqueue(m, 0xAAU);
            ps2_aux_enqueue(m, 0x00U);
            break;
        case 0xF6U: /* Set defaults */
            m->Ps2.MouseReporting  = 0;
            m->Ps2.MouseSampleRate = 100;
            m->Ps2.MouseResolution = 2;
            m->Ps2.MouseKnockSeq   = 0;
            ps2_aux_enqueue(m, 0xFAU);
            break;
        case 0xF5U: /* Disable data reporting */
            m->Ps2.MouseReporting = 0;
            ps2_aux_enqueue(m, 0xFAU);
            break;
        case 0xF4U: /* Enable data reporting */
            m->Ps2.MouseReporting = 1;
            ps2_aux_enqueue(m, 0xFAU);
            break;
        case 0xF2U: /* Get device ID */
            ps2_aux_enqueue(m, 0xFAU);
            ps2_aux_enqueue(m, m->Ps2.MouseDeviceId);
            break;
        case 0xE9U: /* Status request */
            ps2_aux_enqueue(m, 0xFAU);
            ps2_aux_enqueue(m, m->Ps2.MouseReporting ? 0x20U : 0x00U);
            ps2_aux_enqueue(m, m->Ps2.MouseResolution);
            ps2_aux_enqueue(m, m->Ps2.MouseSampleRate);
            break;
        case 0xF3U: /* Set sample rate */
        case 0xE8U: /* Set resolution */
            m->Ps2.MouseLastCmd = val;
            ps2_aux_enqueue(m, 0xFAU);
            break;
        default:
            ps2_aux_enqueue(m, 0xFAU);
            break;
    }
}

/* =========================================================================
 * ATA Hard Disk + ATAPI CD-ROM + PIIX3 Bus-Master IDE DMA
 * ========================================================================= */
#define ATA_SR_BSY  0x80U
#define ATA_SR_DRDY 0x40U
#define ATA_SR_DSC  0x10U
#define ATA_SR_DRQ  0x08U
#define ATA_SR_ERR  0x01U

static void ide_raise_irq(PC_MACHINE *m, IDE_CHANNEL *ch) {
    ch->BmStatus |= 0x04U; /* BMIDE Interrupt bit */
    if (!(ch->DevCtrl & 0x02U)) { /* nIEN == 0 */
        pc_raise_irq(m, ch->IrqLine);
    }
}

static uint64_t ide_get_lba(const IDE_CHANNEL *ch, int is_lba48) {
    if (is_lba48) {
        return (uint64_t)ch->SecNum
             | ((uint64_t)ch->CylLow     << 8)
             | ((uint64_t)ch->CylHigh    << 16)
             | ((uint64_t)ch->HobSecNum  << 24)
             | ((uint64_t)ch->HobCylLow  << 32)
             | ((uint64_t)ch->HobCylHigh << 40);
    }
    if (ch->DevHead & 0x40U) { /* LBA28 */
        return (uint64_t)ch->SecNum
             | ((uint64_t)ch->CylLow  << 8)
             | ((uint64_t)ch->CylHigh << 16)
             | ((uint64_t)(ch->DevHead & 0x0FU) << 24);
    }
    /* CHS fallback (16 heads, 63 sectors/track) */
    uint32_t cyl  = (uint32_t)ch->CylLow | ((uint32_t)ch->CylHigh << 8);
    uint32_t head = ch->DevHead & 0x0FU;
    uint32_t sec  = (ch->SecNum > 0) ? (ch->SecNum - 1U) : 0U;
    return ((uint64_t)cyl * 16ULL + head) * 63ULL + sec;
}

static void ide_put_ata_str(uint16_t *id, int start_word, int nwords, const char *s) {
    for (int i = 0; i < nwords; i++) {
        char c0 = *s ? *s++ : ' ';
        char c1 = *s ? *s++ : ' ';
        id[start_word + i] = ((uint16_t)(uint8_t)c0 << 8) | (uint16_t)(uint8_t)c1;
    }
}

static void ide_fill_identify(const IDE_DRIVE *drv, uint8_t *buf) {
    pc_memset(buf, 0, 512);
    uint16_t *w = (uint16_t *)buf;
    if (drv->IsCdrom) {
        w[0]  = 0x85C0U; /* ATAPI CD-ROM, removable, 12-byte packet */
        ide_put_ata_str(w, 10, 10, "XPVTXCD0001");
        ide_put_ata_str(w, 23,  4, "1.0");
        ide_put_ata_str(w, 27, 20, "XpVtx Virtual DVD-ROM");
        w[49] = (1U << 9) | (1U << 8);
        w[53] = 0x0007U;
        w[63] = 0x0107U;
        w[64] = 0x0003U;
        w[80] = 0x007EU;
        return;
    }

    uint64_t secs = drv->TotalSectors;
    uint64_t cyls = secs / (16ULL * 63ULL);
    if (cyls > 16383ULL) cyls = 16383ULL;
    if (cyls == 0) cyls = 1;

    w[0]  = 0x0040U; /* Fixed ATA hard disk */
    w[1]  = (uint16_t)cyls;
    w[3]  = 16U;
    w[6]  = 63U;
    ide_put_ata_str(w, 10, 10, "XPVTXHD0001");
    ide_put_ata_str(w, 23,  4, "1.0");
    ide_put_ata_str(w, 27, 20, "XpVtx Bare-Metal IDE Disk");
    w[47] = 0x8010U; /* Max 16 sectors per READ/WRITE MULTIPLE */
    w[49] = (1U << 9) | (1U << 8); /* LBA + DMA */
    w[53] = 0x0007U;
    w[54] = (uint16_t)cyls;
    w[55] = 16U;
    w[56] = 63U;
    uint32_t chs_cap = (uint32_t)cyls * 16U * 63U;
    w[57] = (uint16_t)(chs_cap & 0xFFFFU);
    w[58] = (uint16_t)(chs_cap >> 16);
    w[59] = 0x0110U;
    uint32_t lba28 = (secs > 0x0FFFFFFFULL) ? 0x0FFFFFFFU : (uint32_t)secs;
    w[60] = (uint16_t)(lba28 & 0xFFFFU);
    w[61] = (uint16_t)(lba28 >> 16);
    w[63] = 0x0407U; /* MDMA 0..2 */
    w[64] = 0x0003U; /* PIO 3..4 */
    w[65] = w[66] = w[67] = w[68] = 120U;
    w[80] = 0x007EU; /* ATA-1..ATA-6 */
    w[82] = (1U << 14) | (1U << 5);
    w[83] = (1U << 14) | (1U << 13) | (1U << 12) | (1U << 10); /* LBA48 + FLUSH */
    w[84] = (1U << 14);
    w[85] = (1U << 14);
    w[86] = (1U << 13) | (1U << 12) | (1U << 10);
    w[87] = (1U << 14);
    w[88] = 0x203FU; /* UDMA 0..5 */
    w[100] = (uint16_t)(secs & 0xFFFFULL);
    w[101] = (uint16_t)((secs >> 16) & 0xFFFFULL);
    w[102] = (uint16_t)((secs >> 32) & 0xFFFFULL);
    w[103] = (uint16_t)((secs >> 48) & 0xFFFFULL);
}

static void ide_load_next_pio_read_chunk(PC_MACHINE *m, IDE_CHANNEL *ch) {
    IDE_DRIVE *drv = &ch->Drives[ch->DriveSel];
    uint32_t max_sec = ch->DrqChunkBytes / 512U;
    if (max_sec == 0) max_sec = 1;
    uint32_t nsec = (ch->TransferRemSectors > max_sec) ? max_sec : ch->TransferRemSectors;
    uint32_t bytes = nsec * 512U;

    if (!drv->IoFn || drv->IoFn(drv->IoCtx, ch->TransferLba * 512ULL, bytes, ch->Buffer, 0) != 0) {
        ch->Status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_ERR;
        ch->Error  = 0x40U;
        ide_raise_irq(m, ch);
        return;
    }
    m->IdeReadSectors += nsec;
    ch->TransferLba        += nsec;
    ch->TransferRemSectors -= nsec;
    ch->DataIdx = 0;
    ch->DataLen = bytes;
    ch->Status  = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_DRQ;
    ide_raise_irq(m, ch);
}

static void ide_execute_bm_dma(PC_MACHINE *m, IDE_CHANNEL *ch) {
    /* Execute only when BOTH BM Start (bit 0) is active AND a DMA command is pending */
    if (!(ch->BmCmd & 0x01U)) return;
    uint8_t cmd = ch->CurCmd;
    int is_read  = (cmd == 0xC8U || cmd == 0x25U || cmd == 0xA0U);
    int is_write = (cmd == 0xCAU || cmd == 0x35U);
    if (!is_read && !is_write) return;

    IDE_DRIVE *drv = &ch->Drives[ch->DriveSel];
    uint32_t prd_addr = ch->BmPrdtAddr & ~3U;

    uint8_t *atapi_ptr = ch->Buffer;
    uint32_t atapi_rem = ch->DataLen;
    uint64_t lba       = ch->TransferLba;
    uint32_t rem_bytes = (cmd == 0xA0U) ? atapi_rem : (ch->TransferRemSectors * 512U);

    for (int prd_i = 0; prd_i < 512 && rem_bytes > 0; prd_i++) {
        if (prd_addr + 8 > m->RamSize) break;
        uint32_t buf_phys = *(uint32_t *)(m->Ram + prd_addr);
        uint32_t count_fl = *(uint32_t *)(m->Ram + prd_addr + 4);
        uint32_t bcnt     = count_fl & 0xFFFFU;
        if (bcnt == 0) bcnt = 65536U;
        uint32_t xfer = (bcnt < rem_bytes) ? bcnt : rem_bytes;

        if (buf_phys + xfer <= m->RamSize) {
            if (cmd == 0xA0U) {
                pc_memcpy(m->Ram + buf_phys, atapi_ptr, xfer);
                atapi_ptr += xfer;
            } else if (is_read) {
                if (drv->IoFn) (void)drv->IoFn(drv->IoCtx, lba * 512ULL, xfer, m->Ram + buf_phys, 0);
                m->IdeReadSectors += (xfer / 512U);
                lba += (xfer / 512U);
            } else {
                if (drv->IoFn) (void)drv->IoFn(drv->IoCtx, lba * 512ULL, xfer, m->Ram + buf_phys, 1);
                m->IdeWriteSectors += (xfer / 512U);
                lba += (xfer / 512U);
            }
        }
        rem_bytes -= xfer;
        if (count_fl & 0x80000000U) break; /* EOT */
        prd_addr += 8U;
    }

    ch->TransferRemSectors = 0;
    ch->CurCmd   = 0;
    ch->DataLen  = 0;
    ch->BmStatus = (ch->BmStatus & ~0x01U) | 0x04U; /* Clear Active, set IRQ */
    ch->Status   = ATA_SR_DRDY | ATA_SR_DSC;
    ide_raise_irq(m, ch);
}

static void ide_handle_atapi_packet(PC_MACHINE *m, IDE_CHANNEL *ch) {
    IDE_DRIVE *drv = &ch->Drives[ch->DriveSel];
    const uint8_t *cdb = ch->Buffer;
    uint8_t op = cdb[0];
    ch->AtapiCmdPhase = 0;

    uint32_t resp_len = 0;
    switch (op) {
        case 0x00U: /* TEST UNIT READY */
        case 0x1BU: /* START/STOP UNIT */
        case 0x1EU: /* PREVENT/ALLOW MEDIUM REMOVAL */
        case 0xBBu: /* SET CD SPEED */
            ch->SecCount = 0x03U; /* C/D=1, I/O=1 (Status) */
            ch->Status   = ATA_SR_DRDY | ATA_SR_DSC;
            ide_raise_irq(m, ch);
            return;

        case 0x03U: /* REQUEST SENSE */
            pc_memset(ch->Buffer, 0, 18);
            ch->Buffer[0]  = 0x70U;
            ch->Buffer[2]  = ch->SenseKey;
            ch->Buffer[7]  = 10;
            ch->Buffer[12] = ch->Asc;
            ch->SenseKey = ch->Asc = 0;
            resp_len = (cdb[4] < 18 && cdb[4] > 0) ? cdb[4] : 18;
            break;

        case 0x12U: /* INQUIRY */
            pc_memset(ch->Buffer, 0, 36);
            ch->Buffer[0] = 0x05U; /* CD/DVD */
            ch->Buffer[1] = 0x80U; /* Removable */
            ch->Buffer[2] = 0x00U;
            ch->Buffer[3] = 0x21U;
            ch->Buffer[4] = 31U;
            pc_memcpy(ch->Buffer + 8,  "XPVTX   ", 8);
            pc_memcpy(ch->Buffer + 16, "VIRTUAL DVD-ROM ", 16);
            pc_memcpy(ch->Buffer + 32, "1.0 ", 4);
            resp_len = (cdb[4] < 36 && cdb[4] > 0) ? cdb[4] : 36;
            break;

        case 0x25U: { /* READ CAPACITY */
            uint32_t last = (drv->TotalSectors > 0) ? (uint32_t)(drv->TotalSectors - 1ULL) : 0;
            ch->Buffer[0] = (uint8_t)(last >> 24);
            ch->Buffer[1] = (uint8_t)(last >> 16);
            ch->Buffer[2] = (uint8_t)(last >> 8);
            ch->Buffer[3] = (uint8_t)(last);
            ch->Buffer[4] = 0; ch->Buffer[5] = 0; ch->Buffer[6] = 0x08; ch->Buffer[7] = 0x00; /* 2048 */
            resp_len = 8;
            break;
        }

        case 0x43U: { /* READ TOC */
            uint16_t alloc = ((uint16_t)cdb[7] << 8) | cdb[8];
            pc_memset(ch->Buffer, 0, 20);
            ch->Buffer[0] = 0; ch->Buffer[1] = 18;
            ch->Buffer[2] = 1; ch->Buffer[3] = 1;
            ch->Buffer[5] = 0x14; ch->Buffer[6] = 1;
            ch->Buffer[13] = 0x14; ch->Buffer[14] = 0xAA;
            uint32_t tot = (uint32_t)drv->TotalSectors;
            ch->Buffer[16] = (uint8_t)(tot >> 24);
            ch->Buffer[17] = (uint8_t)(tot >> 16);
            ch->Buffer[18] = (uint8_t)(tot >> 8);
            ch->Buffer[19] = (uint8_t)(tot);
            resp_len = (alloc < 20) ? alloc : 20;
            break;
        }

        case 0x28U:   /* READ(10) */
        case 0xA8U: { /* READ(12) */
            uint32_t lba = ((uint32_t)cdb[2] << 24) | ((uint32_t)cdb[3] << 16) | ((uint32_t)cdb[4] << 8) | cdb[5];
            uint32_t cnt = (op == 0x28U)
                         ? (((uint32_t)cdb[7] << 8) | cdb[8])
                         : (((uint32_t)cdb[6] << 24) | ((uint32_t)cdb[7] << 16) | ((uint32_t)cdb[8] << 8) | cdb[9]);
            if (cnt == 0) {
                ch->SecCount = 0x03U;
                ch->Status   = ATA_SR_DRDY | ATA_SR_DSC;
                ide_raise_irq(m, ch);
                return;
            }
            if (cnt > 32) cnt = 32; /* Fit 64 KB buffer */
            resp_len = cnt * 2048U;
            if (!drv->IoFn || drv->IoFn(drv->IoCtx, (uint64_t)lba * 2048ULL, resp_len, ch->Buffer, 0) != 0) {
                ch->SenseKey = 0x03U;
                ch->Status   = ATA_SR_DRDY | ATA_SR_ERR;
                ch->Error    = 0x30U;
                ide_raise_irq(m, ch);
                return;
            }
            m->IdeReadSectors += cnt * 4U;
            break;
        }

        default:
            ch->SenseKey = 0x05U; /* ILLEGAL REQUEST */
            ch->Asc      = 0x20U;
            ch->SecCount = 0x03U;
            ch->Status   = ATA_SR_DRDY | ATA_SR_ERR;
            ch->Error    = 0x50U;
            ide_raise_irq(m, ch);
            return;
    }

    ch->DataIdx = 0;
    ch->DataLen = resp_len;
    if (ch->Feature & 0x01U) { /* ATAPI DMA transfer requested */
        ch->CurCmd = 0xA0U;
        ide_execute_bm_dma(m, ch);
        return;
    }
    uint16_t bcl = (resp_len > 0xFFFEU) ? 0xFFFEU : (uint16_t)resp_len;
    ch->CylLow        = (uint8_t)(bcl & 0xFFU);
    ch->CylHigh       = (uint8_t)(bcl >> 8);
    ch->DrqChunkBytes = resp_len;
    ch->SecCount      = 0x02U; /* I/O=1 (Data to host), C/D=0 */
    ch->Status        = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_DRQ;
    ide_raise_irq(m, ch);
}

static void ide_exec_cmd(PC_MACHINE *m, IDE_CHANNEL *ch, uint8_t cmd) {
    IDE_DRIVE *drv = &ch->Drives[ch->DriveSel];
    ch->Error         = 0;
    ch->PioWrite      = 0;
    ch->AtapiCmdPhase = 0;
    ch->CurCmd        = cmd;

    if (cmd == 0x08U) { /* DEVICE RESET */
        if (drv->Present && drv->IsCdrom) {
            ch->SecCount = 1; ch->SecNum = 1; ch->CylLow = 0x14U; ch->CylHigh = 0xEBU;
            ch->Status = 0;
        } else {
            ch->Status = drv->Present ? (ATA_SR_DRDY | ATA_SR_DSC) : 0;
        }
        return;
    }
    if (!drv->Present) {
        ch->Status = ATA_SR_ERR;
        ch->Error  = 0x04U; /* ABRT */
        return;
    }

    switch (cmd) {
        case 0xECU: /* IDENTIFY DEVICE */
            if (drv->IsCdrom) {
                ch->SecCount = 1; ch->SecNum = 1; ch->CylLow = 0x14U; ch->CylHigh = 0xEBU;
                ch->Status = ATA_SR_DRDY | ATA_SR_ERR;
                ch->Error  = 0x04U;
                ide_raise_irq(m, ch);
                return;
            }
            ide_fill_identify(drv, ch->Buffer);
            ch->DataIdx = 0; ch->DataLen = 512; ch->DrqChunkBytes = 512;
            ch->TransferRemSectors = 0;
            ch->Status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_DRQ;
            ide_raise_irq(m, ch);
            break;

        case 0xA1U: /* IDENTIFY PACKET DEVICE */
            if (!drv->IsCdrom) {
                ch->Status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_ERR;
                ch->Error  = 0x04U;
                ide_raise_irq(m, ch);
                return;
            }
            ide_fill_identify(drv, ch->Buffer);
            ch->DataIdx = 0; ch->DataLen = 512; ch->DrqChunkBytes = 512;
            ch->TransferRemSectors = 0;
            ch->Status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_DRQ;
            ide_raise_irq(m, ch);
            break;

        case 0xA0U: /* ATAPI PACKET */
            if (!drv->IsCdrom) {
                ch->Status = ATA_SR_DRDY | ATA_SR_ERR;
                ch->Error  = 0x04U;
                ide_raise_irq(m, ch);
                return;
            }
            ch->SecCount      = 0x01U; /* C/D=1 (Command), I/O=0 */
            ch->DataIdx       = 0;
            ch->DataLen       = 12;
            ch->DrqChunkBytes = 12;
            ch->AtapiCmdPhase = 1;
            ch->Status        = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_DRQ;
            break;

        case 0x20U: /* READ SECTORS */
        case 0x21U:
        case 0x24U: /* READ SECTORS EXT */
        case 0xC4U: /* READ MULTIPLE */
        case 0x29U: { /* READ MULTIPLE EXT */
            int ext = (cmd == 0x24U || cmd == 0x29U);
            int mult = (cmd == 0xC4U || cmd == 0x29U);
            uint32_t cnt = ext ? (((uint32_t)ch->HobSecCount << 8) | ch->SecCount) : ch->SecCount;
            if (cnt == 0) cnt = ext ? 65536U : 256U;
            ch->TransferLba        = ide_get_lba(ch, ext);
            ch->TransferRemSectors = cnt;
            ch->DrqChunkBytes      = (mult && ch->MultiSectors > 0) ? ((uint32_t)ch->MultiSectors * 512U) : 512U;
            if (ch->DrqChunkBytes > sizeof(ch->Buffer)) ch->DrqChunkBytes = sizeof(ch->Buffer);
            ide_load_next_pio_read_chunk(m, ch);
            break;
        }

        case 0x30U: /* WRITE SECTORS */
        case 0x31U:
        case 0x34U: /* WRITE SECTORS EXT */
        case 0xC5U: /* WRITE MULTIPLE */
        case 0x39U: { /* WRITE MULTIPLE EXT */
            int ext = (cmd == 0x34U || cmd == 0x39U);
            int mult = (cmd == 0xC5U || cmd == 0x39U);
            uint32_t cnt = ext ? (((uint32_t)ch->HobSecCount << 8) | ch->SecCount) : ch->SecCount;
            if (cnt == 0) cnt = ext ? 65536U : 256U;
            ch->TransferLba        = ide_get_lba(ch, ext);
            ch->TransferRemSectors = cnt;
            uint32_t max_s = (mult && ch->MultiSectors > 0) ? ch->MultiSectors : 1U;
            uint32_t cur_s = (cnt > max_s) ? max_s : cnt;
            ch->DrqChunkBytes = max_s * 512U;
            ch->DataIdx       = 0;
            ch->DataLen       = cur_s * 512U;
            ch->PioWrite      = 1;
            ch->Status        = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_DRQ;
            break;
        }

        case 0xC8U: /* READ DMA */
        case 0x25U: /* READ DMA EXT */
        case 0xCAU: /* WRITE DMA */
        case 0x35U: { /* WRITE DMA EXT */
            int ext = (cmd == 0x25U || cmd == 0x35U);
            uint32_t cnt = ext ? (((uint32_t)ch->HobSecCount << 8) | ch->SecCount) : ch->SecCount;
            if (cnt == 0) cnt = ext ? 65536U : 256U;
            ch->TransferLba        = ide_get_lba(ch, ext);
            ch->TransferRemSectors = cnt;
            ch->Status             = ATA_SR_BSY;
            ide_execute_bm_dma(m, ch);
            break;
        }

        case 0xC6U: /* SET MULTIPLE MODE */
            ch->MultiSectors = (ch->SecCount <= 16 && ch->SecCount > 0) ? ch->SecCount : 16U;
            ch->Status = ATA_SR_DRDY | ATA_SR_DSC;
            ide_raise_irq(m, ch);
            break;

        case 0x27U: { /* READ NATIVE MAX ADDRESS EXT */
            uint64_t max_lba = (drv->TotalSectors > 0) ? (drv->TotalSectors - 1ULL) : 0;
            ch->SecNum     = (uint8_t)(max_lba & 0xFFULL);
            ch->CylLow     = (uint8_t)((max_lba >> 8) & 0xFFULL);
            ch->CylHigh    = (uint8_t)((max_lba >> 16) & 0xFFULL);
            ch->HobSecNum  = (uint8_t)((max_lba >> 24) & 0xFFULL);
            ch->HobCylLow  = (uint8_t)((max_lba >> 32) & 0xFFULL);
            ch->HobCylHigh = (uint8_t)((max_lba >> 40) & 0xFFULL);
            ch->Status = ATA_SR_DRDY | ATA_SR_DSC;
            ide_raise_irq(m, ch);
            break;
        }

        case 0xF8U: { /* READ NATIVE MAX ADDRESS (28-bit) */
            uint32_t max28 = (drv->TotalSectors > 0x0FFFFFFFULL) ? 0x0FFFFFFFU : (uint32_t)(drv->TotalSectors - 1ULL);
            ch->SecNum  = (uint8_t)(max28 & 0xFFU);
            ch->CylLow  = (uint8_t)((max28 >> 8) & 0xFFU);
            ch->CylHigh = (uint8_t)((max28 >> 16) & 0xFFU);
            ch->DevHead = (ch->DevHead & 0xF0U) | ((uint8_t)(max28 >> 24) & 0x0FU);
            ch->Status = ATA_SR_DRDY | ATA_SR_DSC;
            ide_raise_irq(m, ch);
            break;
        }

        case 0x91U: /* INITIALIZE DEVICE PARAMETERS */
        case 0xEFU: /* SET FEATURES */
        case 0xE7U: /* FLUSH CACHE */
        case 0xEAU: /* FLUSH CACHE EXT */
        case 0x40U: /* READ VERIFY SECTORS */
        case 0x42U: /* READ VERIFY SECTORS EXT */
        case 0xE0U: /* STANDBY IMMEDIATE */
        case 0xE1U: /* IDLE IMMEDIATE */
        case 0xE2U: /* STANDBY */
        case 0xE3U: /* IDLE */
        case 0xE5U: /* CHECK POWER MODE */
            if (cmd == 0xE5U) ch->SecCount = 0xFFU;
            ch->Status = ATA_SR_DRDY | ATA_SR_DSC;
            ide_raise_irq(m, ch);
            break;

        default:
            ch->Status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_ERR;
            ch->Error  = 0x04U;
            ide_raise_irq(m, ch);
            break;
    }
}

static uint32_t ide_data_read(PC_MACHINE *m, IDE_CHANNEL *ch, uint8_t size) {
    if (!(ch->Status & ATA_SR_DRQ) || ch->DataIdx >= ch->DataLen) return 0xFFFFFFFFU;
    uint32_t val = 0;
    for (uint8_t i = 0; i < size; i++) {
        uint8_t b = (ch->DataIdx < ch->DataLen) ? ch->Buffer[ch->DataIdx++] : 0;
        val |= ((uint32_t)b << (i * 8U));
    }
    if (ch->DataIdx >= ch->DataLen) {
        if (ch->TransferRemSectors > 0) {
            ide_load_next_pio_read_chunk(m, ch);
        } else {
            if (ch->Drives[ch->DriveSel].IsCdrom && ch->CurCmd == 0xA0U) {
                ch->SecCount = 0x03U;
            }
            ch->CurCmd = 0;
            ch->Status = ATA_SR_DRDY | ATA_SR_DSC;
            if (ch->Drives[ch->DriveSel].IsCdrom) ide_raise_irq(m, ch);
        }
    }
    return val;
}

static void ide_data_write(PC_MACHINE *m, IDE_CHANNEL *ch, uint8_t size, uint32_t val) {
    if (!(ch->Status & ATA_SR_DRQ)) return;
    for (uint8_t i = 0; i < size && ch->DataIdx < ch->DataLen; i++) {
        ch->Buffer[ch->DataIdx++] = (uint8_t)((val >> (i * 8U)) & 0xFFU);
    }
    if (ch->DataIdx >= ch->DataLen) {
        if (ch->AtapiCmdPhase) {
            ide_handle_atapi_packet(m, ch);
            return;
        }
        if (ch->PioWrite) {
            IDE_DRIVE *drv = &ch->Drives[ch->DriveSel];
            uint32_t nsec = ch->DataLen / 512U;
            if (drv->IoFn) (void)drv->IoFn(drv->IoCtx, ch->TransferLba * 512ULL, ch->DataLen, ch->Buffer, 1);
            m->IdeWriteSectors     += nsec;
            ch->TransferLba        += nsec;
            ch->TransferRemSectors -= nsec;
            if (ch->TransferRemSectors > 0) {
                uint32_t max_s = ch->DrqChunkBytes / 512U;
                uint32_t cur_s = (ch->TransferRemSectors > max_s) ? max_s : ch->TransferRemSectors;
                ch->DataIdx = 0;
                ch->DataLen = cur_s * 512U;
                ch->Status  = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_DRQ;
                ide_raise_irq(m, ch);
            } else {
                ch->PioWrite = 0;
                ch->CurCmd   = 0;
                ch->Status   = ATA_SR_DRDY | ATA_SR_DSC;
                ide_raise_irq(m, ch);
            }
        }
    }
}

/* =========================================================================
 * VGA Planar A0000 Mode Check & 4-Plane Latch Read/Write Engine
 * ========================================================================= */
static void vga_check_planar_mode(PC_MACHINE *m) {
    const VGA_STATE *v = &m->Vga;
    int vbe_on = (v->VbeRegs[VBE_DISPI_INDEX_ENABLE] & VBE_DISPI_ENABLED) != 0;
    int want_planar = vbe_on
                   || (((v->Gc[6] & 0x01U) != 0)
                    && ((v->Gc[5] & 0x40U) == 0)
                    && ((v->Seq[4] & 0x08U) == 0));
    if (want_planar != m->PlanarA0000Active) {
        m->PlanarA0000Active = want_planar;
        if (m->OnEptRemap) m->OnEptRemap(m->EptCtx);
    }
}

static uint8_t vga_planar_read8(PC_MACHINE *m, uint32_t off) {
    VGA_STATE *v = &m->Vga;
    off &= 0xFFFFU;
    if (v->VbeRegs[VBE_DISPI_INDEX_ENABLE] & VBE_DISPI_ENABLED) {
        uint32_t lfb_off = ((uint32_t)v->VbeRegs[VBE_DISPI_INDEX_BANK] << 16) + off;
        return (lfb_off < VBE_VRAM_SIZE) ? m->VbeLfb[lfb_off] : 0;
    }
    for (int p = 0; p < 4; p++) {
        v->Latches[p] = m->VgaPlanes[p * VGA_PLANE_SIZE + off];
    }
    if (v->Gc[5] & 0x08U) { /* Read Mode 1: Color Compare */
        uint8_t cmp = v->Gc[2] & 0x0FU;
        uint8_t dnc = v->Gc[7] & 0x0FU;
        uint8_t res = 0xFFU;
        for (int p = 0; p < 4; p++) {
            if (dnc & (1U << p)) {
                uint8_t target = (cmp & (1U << p)) ? 0xFFU : 0x00U;
                res &= (uint8_t)~(v->Latches[p] ^ target);
            }
        }
        return res;
    }
    /* Read Mode 0: Read Map Select */
    uint8_t plane = v->Gc[4] & 0x03U;
    return v->Latches[plane];
}

static void vga_planar_write8(PC_MACHINE *m, uint32_t off, uint8_t val) {
    VGA_STATE *v = &m->Vga;
    off &= 0xFFFFU;
    if (v->VbeRegs[VBE_DISPI_INDEX_ENABLE] & VBE_DISPI_ENABLED) {
        uint32_t lfb_off = ((uint32_t)v->VbeRegs[VBE_DISPI_INDEX_BANK] << 16) + off;
        if (lfb_off < VBE_VRAM_SIZE) m->VbeLfb[lfb_off] = val;
        return;
    }
    uint8_t wmode    = v->Gc[5] & 0x03U;
    uint8_t map_mask = v->Seq[2] & 0x0FU;
    uint8_t sr_val   = v->Gc[0] & 0x0FU;
    uint8_t sr_en    = v->Gc[1] & 0x0FU;
    uint8_t rot      = v->Gc[3] & 0x07U;
    uint8_t log_op   = (v->Gc[3] >> 3) & 0x03U;
    uint8_t bit_mask = v->Gc[8];

    uint8_t rot_val = (rot == 0) ? val : (uint8_t)((val >> rot) | (val << (8U - rot)));

    if (wmode == 1) {
        for (int p = 0; p < 4; p++) {
            if (map_mask & (1U << p)) m->VgaPlanes[p * VGA_PLANE_SIZE + off] = v->Latches[p];
        }
        return;
    }

    uint8_t eff_mask = (wmode == 3) ? (rot_val & bit_mask) : bit_mask;
    for (int p = 0; p < 4; p++) {
        if (!(map_mask & (1U << p))) continue;
        uint8_t pval;
        if (wmode == 0) {
            if (sr_en & (1U << p)) pval = (sr_val & (1U << p)) ? 0xFFU : 0x00U;
            else pval = rot_val;
        } else if (wmode == 2) {
            pval = (val & (1U << p)) ? 0xFFU : 0x00U;
        } else { /* wmode == 3 */
            pval = (sr_val & (1U << p)) ? 0xFFU : 0x00U;
        }

        uint8_t lat = v->Latches[p];
        if (log_op == 1)      pval &= lat;
        else if (log_op == 2) pval |= lat;
        else if (log_op == 3) pval ^= lat;

        m->VgaPlanes[p * VGA_PLANE_SIZE + off] = (uint8_t)((pval & eff_mask) | (lat & ~eff_mask));
    }
}

/* =========================================================================
 * PCI Bus 0 Configuration Space (0xCF8 / 0xCFC)
 * ========================================================================= */
static int pci_slot_index(uint8_t bus, uint8_t dev, uint8_t fn) {
    if (bus != 0) return -1;
    if (dev == 0 && fn == 0) return 0; /* 00:00.0 i440FX */
    if (dev == 1 && fn == 0) return 1; /* 00:01.0 PIIX3 ISA */
    if (dev == 1 && fn == 1) return 2; /* 00:01.1 PIIX3 IDE */
    if (dev == 1 && fn == 3) return 3; /* 00:01.3 PIIX4 PM */
    if (dev == 2 && fn == 0) return 4; /* 00:02.0 Bochs/QEMU StdVGA */
    return -1;
}

static uint8_t pci_cfg_read8(PC_MACHINE *m, uint32_t addr) {
    if (!(addr & 0x80000000U)) return 0xFFU;
    uint8_t bus = (addr >> 16) & 0xFFU;
    uint8_t dev = (addr >> 11) & 0x1FU;
    uint8_t fn  = (addr >> 8)  & 0x07U;
    uint8_t reg = addr & 0xFFU;
    int idx = pci_slot_index(bus, dev, fn);
    if (idx < 0) return 0xFFU;
    return m->PciConfig[idx][reg];
}

static void pci_cfg_write32_aligned(PC_MACHINE *m, int idx, uint8_t reg_aligned, uint32_t val, uint8_t byte_mask) {
    uint8_t *cfg = m->PciConfig[idx];
    uint32_t cur = *(uint32_t *)(cfg + reg_aligned);
    uint32_t merged = cur;
    for (int b = 0; b < 4; b++) {
        if (byte_mask & (1U << b)) {
            uint8_t r = (uint8_t)(reg_aligned + b);
            /* Protect Read-Only PCI Vendor/Device/Class/HeaderType fields */
            if (r < 0x04 || (r >= 0x08 && r <= 0x0B) || r == 0x0E) continue;
            ((uint8_t *)&merged)[b] = ((uint8_t *)&val)[b];
        }
    }

    /* Handle BAR sizing & dynamic remapping */
    if (idx == 2 && reg_aligned == 0x20) {
        /* 00:01.1 PIIX3 IDE BAR4: 16-byte I/O space */
        if (merged == 0xFFFFFFFFU) {
            *(uint32_t *)(cfg + 0x20) = 0xFFFFFFF1U;
        } else {
            uint32_t bar = (merged & 0x0000FFF0U) | 0x01U;
            *(uint32_t *)(cfg + 0x20) = bar;
            m->BmIdeIoBase = (uint16_t)(bar & 0xFFF0U);
        }
        return;
    }
    if (idx == 3 && reg_aligned == 0x40) {
        /* 00:01.3 PIIX4 PMBASE: 64-byte I/O space */
        uint32_t pm = (merged & 0x0000FFC0U) | 0x01U;
        *(uint32_t *)(cfg + 0x40) = pm;
        if (pm & 0xFFC0U) m->PmIoBase = (uint16_t)(pm & 0xFFC0U);
        return;
    }
    if (idx == 4) {
        /* 00:02.0 Bochs StdVGA BAR0 (16 MB LFB), BAR2 (4 KB MMIO), BAR6 (0x30 64 KB ROM) */
        if (reg_aligned == 0x10) {
            if (merged == 0xFFFFFFFFU) {
                *(uint32_t *)(cfg + 0x10) = 0xFF000008U;
            } else {
                uint32_t bar0 = (merged & 0xFF000000U) | 0x08U;
                *(uint32_t *)(cfg + 0x10) = bar0;
                uint32_t new_gpa = bar0 & 0xFF000000U;
                if (new_gpa != 0 && new_gpa != m->VbeLfbGpa) {
                    m->VbeLfbGpa = new_gpa;
                    if (m->OnEptRemap) m->OnEptRemap(m->EptCtx);
                }
            }
            return;
        }
        if (reg_aligned == 0x18) {
            if (merged == 0xFFFFFFFFU) {
                *(uint32_t *)(cfg + 0x18) = 0xFFFFF000U;
            } else {
                uint32_t bar2 = merged & 0xFFFFF000U;
                *(uint32_t *)(cfg + 0x18) = bar2;
                m->VgaMmioGpa = bar2;
            }
            return;
        }
        if (reg_aligned == 0x14 || reg_aligned == 0x1C || reg_aligned == 0x20 || reg_aligned == 0x24) {
            *(uint32_t *)(cfg + reg_aligned) = 0;
            return;
        }
        if (reg_aligned == 0x30) {
            if ((merged & 0xFFFFF800U) == 0xFFFFF800U) {
                *(uint32_t *)(cfg + 0x30) = 0xFFFF0000U; /* 64 KB ROM */
            } else {
                uint32_t rom = merged & 0xFFFF0001U;
                *(uint32_t *)(cfg + 0x30) = rom;
                uint32_t gpa = rom & 0xFFFF0000U;
                int en = (rom & 1U) && (gpa != 0);
                if (gpa != m->VgaRomGpa || en != m->VgaRomMapped) {
                    m->VgaRomGpa    = gpa;
                    m->VgaRomMapped = en;
                    if (m->OnEptRemap) m->OnEptRemap(m->EptCtx);
                }
            }
            return;
        }
    }
    /* All other BARs (0x10..0x24) and Expansion ROM (0x30) are unimplemented:
     * hardwire to 0 so sizing reads back 0 and the BIOS/OS assigns nothing. */
    if ((reg_aligned >= 0x10 && reg_aligned <= 0x24) || reg_aligned == 0x30) {
        *(uint32_t *)(cfg + reg_aligned) = 0;
        return;
    }

    *(uint32_t *)(cfg + reg_aligned) = merged;
}

/* =========================================================================
 * Port I/O Read & Write Dispatchers
 * ========================================================================= */
static uint8_t pc_io_read8(PC_MACHINE *m, uint16_t port) {
    /* Dynamic PIIX4 ACPI PM block (default 0x0600) */
    if (m->PmIoBase && port >= m->PmIoBase && port < m->PmIoBase + 0x40U) {
        uint16_t off = port - m->PmIoBase;
        if (off >= 0x08 && off <= 0x0B) {
            /* 3.579545 MHz 24-bit PM Timer: ticks = us * 3579545 / 1000000 */
            uint32_t pmt = (uint32_t)(((m->UptimeUs * 3579545ULL) / 1000000ULL) & 0x00FFFFFFULL);
            return (uint8_t)((pmt >> ((off - 0x08U) * 8U)) & 0xFFU);
        }
        if (off == 0x02U) return (uint8_t)(m->Pm1En & 0xFFU);
        if (off == 0x03U) return (uint8_t)(m->Pm1En >> 8);
        if (off == 0x04U) return (uint8_t)(m->Pm1Cnt & 0xFFU);
        if (off == 0x05U) return (uint8_t)((m->Pm1Cnt >> 8) & 0xDFU);
        return 0;
    }

    /* Dynamic PIIX3 Bus-Master IDE BAR4 (16 bytes: +0..7 Primary, +8..15 Secondary) */
    if (m->BmIdeIoBase && port >= m->BmIdeIoBase && port < m->BmIdeIoBase + 16U) {
        uint16_t off = port - m->BmIdeIoBase;
        IDE_CHANNEL *ch = &m->Ide[(off >= 8) ? 1 : 0];
        uint16_t r = off & 7U;
        if (r == 0) return ch->BmCmd;
        if (r == 2) return ch->BmStatus;
        if (r >= 4) return (uint8_t)((ch->BmPrdtAddr >> ((r - 4U) * 8U)) & 0xFFU);
        return 0;
    }

    switch (port) {
        /* 8259A Master & Slave PIC + ELCR */
        case 0x0020: case 0x0021: return pic_read(&m->PicMaster, port - 0x20U);
        case 0x00A0: case 0x00A1: return pic_read(&m->PicSlave,  port - 0xA0U);
        case 0x04D0: return m->PicMaster.Elcr;
        case 0x04D1: return m->PicSlave.Elcr;

        /* 8254 PIT */
        case 0x0040: case 0x0041: case 0x0042: {
            PIT_CHAN *c = &m->Pit[port - 0x40U];
            uint16_t v = c->Latched ? c->Latch : pit_current_count(c, us_to_pit_ticks(m->UptimeUs));
            if (c->AccessMode == 1) { c->Latched = 0; return (uint8_t)(v & 0xFFU); }
            if (c->AccessMode == 2) { c->Latched = 0; return (uint8_t)(v >> 8); }
            if (!c->RwFlip) { c->RwFlip = 1; return (uint8_t)(v & 0xFFU); }
            c->RwFlip = 0; c->Latched = 0; return (uint8_t)(v >> 8);
        }
        case 0x0061: {
            m->Port61 ^= 0x10U; /* Toggle DRAM refresh bit 4 */
            if (m->Pit[2].OutPin) m->Port61 |= 0x20U;
            else m->Port61 &= ~0x20U;
            return m->Port61;
        }

        /* i8042 PS/2 Keyboard & Mouse */
        case 0x0060: {
            uint8_t val = m->Ps2.OutData;
            if (m->Ps2.Status & 0x01U) {
                m->Ps2.Status &= ~0x21U;
                if (m->Ps2.Irq1Asserted)  { m->Ps2.Irq1Asserted  = 0; pc_lower_irq(m, 1); }
                if (m->Ps2.Irq12Asserted) { m->Ps2.Irq12Asserted = 0; pc_lower_irq(m, 12); }
                ps2_update_irq(m);
            }
            return val;
        }
        case 0x0064:
            return m->Ps2.Status;

        /* MC146818 CMOS & RTC */
        case 0x0070:
            return m->CmosIdx;
        case 0x0071: {
            uint8_t idx = m->CmosIdx & 0x7FU;
            if (idx <= 0x09U || idx == 0x32U) {
                uint64_t total_sec = (uint64_t)m->HostHour * 3600ULL + (uint64_t)m->HostMin * 60ULL
                                   + (uint64_t)m->HostSec + (m->UptimeUs / 1000000ULL);
                uint8_t sec = (uint8_t)(total_sec % 60ULL);
                uint8_t min = (uint8_t)((total_sec / 60ULL) % 60ULL);
                uint8_t hr  = (uint8_t)((total_sec / 3600ULL) % 24ULL);
                int bin = (m->Cmos[0x0B] & 0x04U) != 0;
                switch (idx) {
                    case 0x00: return bin ? sec : to_bcd(sec);
                    case 0x02: return bin ? min : to_bcd(min);
                    case 0x04: return bin ? hr  : to_bcd(hr);
                    case 0x06: return 1;
                    case 0x07: return bin ? m->HostDay : to_bcd(m->HostDay);
                    case 0x08: return bin ? m->HostMonth : to_bcd(m->HostMonth);
                    case 0x09: return bin ? (uint8_t)(m->HostYear % 100U) : to_bcd((uint8_t)(m->HostYear % 100U));
                    case 0x32: return bin ? (uint8_t)(m->HostYear / 100U) : to_bcd((uint8_t)(m->HostYear / 100U));
                    default: break;
                }
            }
            if (idx == 0x0CU) {
                uint8_t c = m->Cmos[0x0C];
                m->Cmos[0x0C] = 0;
                pc_lower_irq(m, 8);
                return c;
            }
            if (idx == 0x0AU) {
                /* UIP (bit 7): asserted for the last ~2 ms of every second, just before
                 * the seconds register ticks. NT HALs time 1 s between UIP edges to
                 * calibrate the TSC and Local APIC timer (HalpScaleTimers). */
                uint8_t a = m->Cmos[0x0A] & 0x7FU;
                if (!(m->Cmos[0x0B] & 0x80U) && (m->UptimeUs % 1000000ULL) >= 998000ULL) a |= 0x80U;
                return a;
            }
            return m->Cmos[idx];
        }

        case 0x0092:
            return m->Port92 | 0x02U; /* A20 always enabled */

        /* Primary (0x1F0..0x1F7, 0x3F6) & Secondary (0x170..0x177, 0x376) IDE */
        case 0x01F0: case 0x0170: {
            IDE_CHANNEL *ch = &m->Ide[(port == 0x1F0) ? 0 : 1];
            return (uint8_t)ide_data_read(m, ch, 1);
        }
        case 0x01F1: case 0x0171: return m->Ide[(port < 0x180) ? 1 : 0].Error;
        case 0x01F2: case 0x0172: return m->Ide[(port < 0x180) ? 1 : 0].SecCount;
        case 0x01F3: case 0x0173: return m->Ide[(port < 0x180) ? 1 : 0].SecNum;
        case 0x01F4: case 0x0174: return m->Ide[(port < 0x180) ? 1 : 0].CylLow;
        case 0x01F5: case 0x0175: return m->Ide[(port < 0x180) ? 1 : 0].CylHigh;
        case 0x01F6: case 0x0176: return m->Ide[(port < 0x180) ? 1 : 0].DevHead;
        case 0x01F7: case 0x0177: {
            IDE_CHANNEL *ch = &m->Ide[(port < 0x180) ? 1 : 0];
            pc_lower_irq(m, ch->IrqLine);
            if (!ch->Drives[ch->DriveSel].Present) return 0x00U;
            return ch->Status;
        }
        case 0x03F6: case 0x0376: {
            IDE_CHANNEL *ch = &m->Ide[(port == 0x3F6) ? 0 : 1];
            if (!ch->Drives[ch->DriveSel].Present) return 0x00U;
            return ch->Status;
        }

        /* Standard VGA + Bochs VBE */
        case 0x03C0: return m->Vga.AttrIdx;
        case 0x03C1: return m->Vga.Attr[m->Vga.AttrIdx & 0x1FU];
        case 0x03C2: return 0x10U;
        case 0x03C4: return m->Vga.SeqIdx;
        case 0x03C5: return m->Vga.Seq[m->Vga.SeqIdx & 0x07U];
        case 0x03C6: return m->Vga.DacMask;
        case 0x03C7: return 0x00U;
        case 0x03C8: return m->Vga.DacWriteIdx;
        case 0x03C9: {
            uint8_t val = m->Vga.DacPal[(uint32_t)m->Vga.DacReadIdx * 3U + m->Vga.DacReadComp];
            if (++m->Vga.DacReadComp >= 3) { m->Vga.DacReadComp = 0; m->Vga.DacReadIdx++; }
            return val;
        }
        case 0x03CC: return m->Vga.MiscOut;
        case 0x03CE: return m->Vga.GcIdx;
        case 0x03CF: return m->Vga.Gc[m->Vga.GcIdx & 0x0FU];
        case 0x03B4: case 0x03D4: return m->Vga.CrtcIdx;
        case 0x03B5: case 0x03D5: return m->Vga.Crtc[m->Vga.CrtcIdx & 0x1FU];
        case 0x03BA: case 0x03DA:
            m->Vga.AttrFlipFlop = 0;
            m->Vga.InputStatus1Toggle ^= 0x09U; /* Toggle VRetrace + Display Enable */
            return m->Vga.InputStatus1Toggle;

        /* 16550A COM1 UART (ready to transmit) */
        case 0x03F8: case 0x03F9: case 0x03FA: case 0x03FB: case 0x03FC: case 0x03FE:
            return 0x00U;
        case 0x03FD:
            return 0x60U; /* THRE | TEMT */

        /* SeaBIOS Debug Console Presence Signature */
        case 0x0402:
            return 0xE9U;

        /* Floppy Controller Status (report no drive cleanly without timeout) */
        case 0x03F4:
            return 0x80U;
        case 0x03F5:
            return 0x80U;

        /* APM SMI_CMD / status (no real SMM: handler "completes" instantly) */
        case 0x00B2: return m->ApmCnt;
        case 0x00B3: return m->ApmSts;

        /* PCI Config Address & Data */
        case 0x0CF8: case 0x0CF9: case 0x0CFA: case 0x0CFB:
            return (uint8_t)((m->PciAddrReg >> ((port - 0xCF8U) * 8U)) & 0xFFU);
        case 0x0CFC: case 0x0CFD: case 0x0CFE: case 0x0CFF:
            return pci_cfg_read8(m, (m->PciAddrReg & 0x80FFFFFCU) + (port - 0xCFCU));

        default:
            return 0xFFU;
    }
}

static void pc_io_write8(PC_MACHINE *m, uint16_t port, uint8_t val) {
    /* Dynamic PIIX4 ACPI PM block */
    if (m->PmIoBase && port >= m->PmIoBase && port < m->PmIoBase + 0x40U) {
        uint16_t off = port - m->PmIoBase;
        if (off == 0x02U) m->Pm1En = (uint16_t)((m->Pm1En & 0xFF00U) | val);
        else if (off == 0x03U) m->Pm1En = (uint16_t)((m->Pm1En & 0x00FFU) | ((uint16_t)val << 8));
        else if (off == 0x04U) m->Pm1Cnt = (uint16_t)((m->Pm1Cnt & 0xFF00U) | val);
        else if (off == 0x05U) {
            m->Pm1Cnt = (uint16_t)((m->Pm1Cnt & 0x00FFU) | ((uint16_t)(val & 0xDFU) << 8));
            /* SLP_EN (bit 13) with SLP_TYP 0 (S5 on PIIX4/SeaBIOS DSDT) -> power off */
            if ((val & 0x20U) && ((val >> 2) & 7U) == 0U) m->ShutdownRequested = 1;
        }
        return;
    }

    /* Dynamic PIIX3 Bus-Master IDE BAR4 */
    if (m->BmIdeIoBase && port >= m->BmIdeIoBase && port < m->BmIdeIoBase + 16U) {
        uint16_t off = port - m->BmIdeIoBase;
        IDE_CHANNEL *ch = &m->Ide[(off >= 8) ? 1 : 0];
        uint16_t r = off & 7U;
        if (r == 0) {
            uint8_t prev = ch->BmCmd;
            ch->BmCmd = val & 0x09U;
            if ((val & 0x01U) && !(prev & 0x01U)) {
                ch->BmStatus |= 0x01U;
                ide_execute_bm_dma(m, ch);
            } else if (!(val & 0x01U)) {
                ch->BmStatus &= ~0x01U;
            }
        } else if (r == 2) {
            /* Bits 1 & 2 are R/WC (write 1 to clear) */
            ch->BmStatus = (uint8_t)((ch->BmStatus & ~(val & 0x06U) & ~0x60U) | (val & 0x60U));
        } else if (r >= 4) {
            uint32_t sh = (r - 4U) * 8U;
            ch->BmPrdtAddr = (ch->BmPrdtAddr & ~(0xFFU << sh)) | ((uint32_t)val << sh);
        }
        return;
    }

    switch (port) {
        case 0x0020: case 0x0021: pic_write(&m->PicMaster, port - 0x20U, val); break;
        case 0x00A0: case 0x00A1: pic_write(&m->PicSlave,  port - 0xA0U, val); break;
        case 0x04D0: m->PicMaster.Elcr = val & 0xF8U; break;
        case 0x04D1: m->PicSlave.Elcr  = val & 0xDEU; break;

        /* 8254 PIT */
        case 0x0043: {
            uint8_t ch_idx = (val >> 6) & 0x03U;
            if (ch_idx >= 3) break;
            PIT_CHAN *c = &m->Pit[ch_idx];
            uint8_t acc = (val >> 4) & 0x03U;
            if (acc == 0) {
                if (!c->Latched) {
                    c->Latch   = pit_current_count(c, us_to_pit_ticks(m->UptimeUs));
                    c->Latched = 1;
                    c->RwFlip  = 0;
                }
            } else {
                c->AccessMode = acc;
                c->Mode       = (val >> 1) & 0x07U;
                if (c->Mode >= 6) c->Mode -= 4;
                c->Bcd        = val & 1U;
                c->RwFlip     = 0;
                c->Latched    = 0;
                c->OutPin     = (c->Mode == 0) ? 0 : 1;
            }
            break;
        }
        case 0x0040: case 0x0041: case 0x0042: {
            PIT_CHAN *c = &m->Pit[port - 0x40U];
            if (c->AccessMode == 1) {
                c->Reload = (c->Reload & 0xFF00U) | val;
                c->StartTick1193182 = us_to_pit_ticks(m->UptimeUs);
            } else if (c->AccessMode == 2) {
                c->Reload = ((uint16_t)val << 8) | (c->Reload & 0x00FFU);
                c->StartTick1193182 = us_to_pit_ticks(m->UptimeUs);
            } else {
                if (!c->RwFlip) {
                    c->Reload = (c->Reload & 0xFF00U) | val;
                    c->RwFlip = 1;
                } else {
                    c->Reload = ((uint16_t)val << 8) | (c->Reload & 0x00FFU);
                    c->RwFlip = 0;
                    c->StartTick1193182 = us_to_pit_ticks(m->UptimeUs);
                }
            }
            break;
        }
        case 0x0061:
            if ((val & 1U) && !(m->Port61 & 1U)) {
                m->Pit[2].StartTick1193182 = us_to_pit_ticks(m->UptimeUs);
            }
            m->Port61 = (m->Port61 & 0x30U) | (val & 0x0FU);
            break;

        /* i8042 PS/2 */
        case 0x0060: {
            uint8_t pcmd = m->Ps2.PendingCtrlCmd;
            m->Ps2.PendingCtrlCmd = 0;
            if (pcmd == 0x60U) {
                m->Ps2.CmdByte = val;
                ps2_update_irq(m);
            } else if (pcmd == 0xD1U) {
                m->Ps2.OutPort = val;
                if (!(val & 0x01U)) m->ResetRequested = 1;
            } else if (pcmd == 0xD2U) {
                ps2_ctrl_reply(m, val);
            } else if (pcmd == 0xD3U) {
                m->Ps2.OutData = val;
                m->Ps2.Status |= 0x21U;
                m->Ps2.ObfSinceUs = m->UptimeUs;
                if (m->Ps2.Irq12Asserted) { m->Ps2.Irq12Asserted = 0; pc_lower_irq(m, 12); }
                ps2_update_irq(m);
            } else if (pcmd == 0xD4U) {
                m->Ps2.CmdByte &= ~0x20U; /* Transmitting to AUX enables AUX clock on real i8042 */
                ps2_handle_mouse_byte(m, val);
            } else {
                m->Ps2.CmdByte &= ~0x10U; /* Transmitting to KBD enables KBD clock on real i8042 */
                ps2_handle_kbd_byte(m, val);
            }
            break;
        }
        case 0x0064:
            switch (val) {
                case 0x20U: ps2_ctrl_reply(m, m->Ps2.CmdByte); break;
                case 0x60U: case 0xD1U: case 0xD2U: case 0xD3U: case 0xD4U:
                    m->Ps2.PendingCtrlCmd = val; break;
                case 0xA7U: m->Ps2.CmdByte |= 0x20U;  ps2_update_irq(m); break;
                case 0xA8U: m->Ps2.CmdByte &= ~0x20U; ps2_update_irq(m); break;
                case 0xA9U: ps2_ctrl_reply(m, 0x00U); break;
                case 0xAAU:
                    m->Ps2.KbdHead = m->Ps2.KbdTail = m->Ps2.KbdCount = 0;
                    m->Ps2.AuxHead = m->Ps2.AuxTail = m->Ps2.AuxCount = 0;
                    m->Ps2.Status  = 0x14U;
                    ps2_ctrl_reply(m, 0x55U);
                    break;
                case 0xABU: ps2_ctrl_reply(m, 0x00U); break;
                case 0xADU: m->Ps2.CmdByte |= 0x10U;  ps2_update_irq(m); break;
                case 0xAEU: m->Ps2.CmdByte &= ~0x10U; ps2_update_irq(m); break;
                case 0xC0U: ps2_ctrl_reply(m, 0x80U); break;
                case 0xD0U: ps2_ctrl_reply(m, m->Ps2.OutPort | 0x03U); break;
                case 0xFEU: m->ResetRequested = 1; break;
                default: break;
            }
            break;

        /* CMOS */
        case 0x0070: m->CmosIdx = val; break;
        case 0x0071: {
            uint8_t idx = m->CmosIdx & 0x7FU;
            if (idx == 0x0AU) m->Cmos[0x0A] = val & 0x7FU; /* Keep UIP bit 7 = 0 */
            else if (idx != 0x0CU && idx != 0x0DU) m->Cmos[idx] = val;
            break;
        }

        case 0x0080: m->PostCode80 = val; break;
        case 0x0092:
            if ((val & 1U) && !(m->Port92 & 1U)) m->ResetRequested = 1;
            m->Port92 = val;
            break;

        /* PCI Reset Control 0xCF9 */
        case 0x0CF9:
            if (val & 0x04U) m->ResetRequested = 1;
            break;

        /* Primary & Secondary IDE */
        case 0x01F0: case 0x0170:
            ide_data_write(m, &m->Ide[(port == 0x1F0) ? 0 : 1], 1, val); break;
        case 0x01F1: case 0x0171: m->Ide[(port < 0x180) ? 1 : 0].Feature = val; break;
        case 0x01F2: case 0x0172: {
            IDE_CHANNEL *ch = &m->Ide[(port < 0x180) ? 1 : 0];
            ch->HobSecCount = ch->SecCount; ch->SecCount = val; break;
        }
        case 0x01F3: case 0x0173: {
            IDE_CHANNEL *ch = &m->Ide[(port < 0x180) ? 1 : 0];
            ch->HobSecNum = ch->SecNum; ch->SecNum = val; break;
        }
        case 0x01F4: case 0x0174: {
            IDE_CHANNEL *ch = &m->Ide[(port < 0x180) ? 1 : 0];
            ch->HobCylLow = ch->CylLow; ch->CylLow = val; break;
        }
        case 0x01F5: case 0x0175: {
            IDE_CHANNEL *ch = &m->Ide[(port < 0x180) ? 1 : 0];
            ch->HobCylHigh = ch->CylHigh; ch->CylHigh = val; break;
        }
        case 0x01F6: case 0x0176: {
            IDE_CHANNEL *ch = &m->Ide[(port < 0x180) ? 1 : 0];
            ch->DevHead  = val;
            ch->DriveSel = (val >> 4) & 1U;
            if (ch->Drives[ch->DriveSel].Present) {
                ch->Status = (ch->Drives[ch->DriveSel].IsCdrom) ? ATA_SR_DRDY : (ATA_SR_DRDY | ATA_SR_DSC);
            } else {
                ch->Status = 0;
            }
            break;
        }
        case 0x01F7: case 0x0177:
            ide_exec_cmd(m, &m->Ide[(port < 0x180) ? 1 : 0], val);
            break;
        case 0x03F6: case 0x0376: {
            IDE_CHANNEL *ch = &m->Ide[(port == 0x3F6) ? 0 : 1];
            uint8_t prev = ch->DevCtrl;
            ch->DevCtrl = val;
            if (!(val & 0x04U) && (prev & 0x04U)) { /* SRST falling edge */
                for (int d = 0; d < 2; d++) {
                    if (ch->Drives[d].Present && ch->Drives[d].IsCdrom) {
                        ch->SecCount = 1; ch->SecNum = 1; ch->CylLow = 0x14U; ch->CylHigh = 0xEBU;
                    }
                }
                ch->Status = ch->Drives[ch->DriveSel].Present ? (ATA_SR_DRDY | ATA_SR_DSC) : 0;
            }
            break;
        }

        /* Standard VGA */
        case 0x03C0:
            if (!m->Vga.AttrFlipFlop) {
                m->Vga.AttrIdx = val & 0x3FU;
                m->Vga.AttrFlipFlop = 1;
            } else {
                m->Vga.Attr[m->Vga.AttrIdx & 0x1FU] = val;
                m->Vga.AttrFlipFlop = 0;
            }
            break;
        case 0x03C2: m->Vga.MiscOut = val; break;
        case 0x03C4: m->Vga.SeqIdx = val; break;
        case 0x03C5:
            m->Vga.Seq[m->Vga.SeqIdx & 0x07U] = val;
            vga_check_planar_mode(m);
            break;
        case 0x03C6: m->Vga.DacMask = val; break;
        case 0x03C7: m->Vga.DacReadIdx = val; m->Vga.DacReadComp = 0; break;
        case 0x03C8: m->Vga.DacWriteIdx = val; m->Vga.DacWriteComp = 0; break;
        case 0x03C9:
            m->Vga.DacPal[(uint32_t)m->Vga.DacWriteIdx * 3U + m->Vga.DacWriteComp] = val & 0x3FU;
            if (++m->Vga.DacWriteComp >= 3) { m->Vga.DacWriteComp = 0; m->Vga.DacWriteIdx++; }
            break;
        case 0x03CE: m->Vga.GcIdx = val; break;
        case 0x03CF:
            m->Vga.Gc[m->Vga.GcIdx & 0x0FU] = val;
            vga_check_planar_mode(m);
            break;
        case 0x03B4: case 0x03D4: m->Vga.CrtcIdx = val; break;
        case 0x03B5: case 0x03D5: m->Vga.Crtc[m->Vga.CrtcIdx & 0x1FU] = val; break;

        /* SeaBIOS 0x402 & COM1 0x3F8 Debug Log Capture */
        case 0x0402:
        case 0x03F8:
            if (m->BiosLogLen + 1 < sizeof(m->BiosLog)) {
                m->BiosLog[m->BiosLogLen++] = (char)val;
                m->BiosLog[m->BiosLogLen]   = '\0';
            }
            if (val == '\n' || val == '\r') {
                m->LastBiosLineLen = 0;
            } else if (val >= 32 && val < 127 && m->LastBiosLineLen + 1 < sizeof(m->LastBiosLine)) {
                m->LastBiosLine[m->LastBiosLineLen++] = (char)val;
                m->LastBiosLine[m->LastBiosLineLen]   = '\0';
            }
            break;

        /* APM SMI_CMD: emulate an instantly-completing SMI handler.
         * 0xF1 = ACPI_ENABLE (set SCI_EN), 0xF0 = ACPI_DISABLE.
         * Always clear 0xB3 so SeaBIOS' SMM relocation poll loop exits. */
        case 0x00B2:
            m->ApmCnt = val;
            if (val == 0xF1U) m->Pm1Cnt |= 1U;
            else if (val == 0xF0U) m->Pm1Cnt &= (uint16_t)~1U;
            m->ApmSts = 0;
            break;
        case 0x00B3:
            m->ApmSts = val;
            break;

        default:
            break;
    }
}

static uint16_t vbe_dispi_read(const PC_MACHINE *m, uint16_t idx) {
    if (idx == VBE_DISPI_INDEX_VIDEO_MEM_64K) return (uint16_t)(VBE_VRAM_SIZE / 65536U);
    /* VBE_DISPI_GETCAPS (bit 1 = 0x02): SeaVGABIOS queries maximum supported XRES/YRES/BPP! */
    if (m->Vga.VbeRegs[VBE_DISPI_INDEX_ENABLE] & 0x0002U) {
        if (idx == VBE_DISPI_INDEX_XRES) return 1920U;
        if (idx == VBE_DISPI_INDEX_YRES) return 1200U;
        if (idx == VBE_DISPI_INDEX_BPP)  return 32U;
    }
    return (idx < 16) ? m->Vga.VbeRegs[idx] : 0;
}

uint32_t pc_io_read(PC_MACHINE *m, uint16_t port, uint8_t size) {
    m->IoExitCount++;

    /* 16/32-bit IDE Data Port fast path */
    if ((port == 0x01F0 || port == 0x0170) && (size == 2 || size == 4)) {
        return ide_data_read(m, &m->Ide[(port == 0x1F0) ? 0 : 1], size);
    }

    /* Bochs VBE DISPI 16-bit Ports (0x01CE / 0x01CF / 0x01D0) */
    if (port == 0x01CE && size == 2) return m->Vga.VbeIndex;
    if ((port == 0x01CF || port == 0x01D0) && size == 2) {
        return vbe_dispi_read(m, m->Vga.VbeIndex);
    }

    /* PIIX4 32-bit PM Timer read */
    if (m->PmIoBase && port == m->PmIoBase + 0x08U && size == 4) {
        return (uint32_t)(((m->UptimeUs * 3579545ULL) / 1000000ULL) & 0x00FFFFFFULL);
    }

    uint32_t res = 0;
    for (uint8_t i = 0; i < size; i++) {
        res |= ((uint32_t)pc_io_read8(m, (uint16_t)(port + i)) << (i * 8U));
    }
    return res;
}

void pc_io_write(PC_MACHINE *m, uint16_t port, uint8_t size, uint32_t val) {
    m->IoExitCount++;

    /* 16/32-bit IDE Data Port fast path */
    if ((port == 0x01F0 || port == 0x0170) && (size == 2 || size == 4)) {
        ide_data_write(m, &m->Ide[(port == 0x1F0) ? 0 : 1], size, val);
        return;
    }

    /* Bochs VBE DISPI 16-bit Ports */
    if (port == 0x01CE && size == 2) {
        m->Vga.VbeIndex = (uint16_t)val;
        return;
    }
    if ((port == 0x01CF || port == 0x01D0) && size == 2) {
        uint16_t idx = m->Vga.VbeIndex;
        if (idx < 16) {
            if (idx == VBE_DISPI_INDEX_ID) {
                if (val >= 0xB0C0U && val <= 0xB0C5U) m->Vga.VbeRegs[idx] = (uint16_t)val;
            } else if (idx == VBE_DISPI_INDEX_ENABLE) {
                uint16_t prev = m->Vga.VbeRegs[idx];
                m->Vga.VbeRegs[idx] = (uint16_t)val;
                if ((val & VBE_DISPI_ENABLED) && !(prev & VBE_DISPI_ENABLED)) {
                    if (m->Vga.VbeRegs[VBE_DISPI_INDEX_VIRT_WIDTH] < m->Vga.VbeRegs[VBE_DISPI_INDEX_XRES]) {
                        m->Vga.VbeRegs[VBE_DISPI_INDEX_VIRT_WIDTH] = m->Vga.VbeRegs[VBE_DISPI_INDEX_XRES];
                    }
                    if (!(val & VBE_DISPI_NOCLEARMEM)) {
                        uint32_t clr = (uint32_t)m->Vga.VbeRegs[VBE_DISPI_INDEX_XRES]
                                     * (uint32_t)m->Vga.VbeRegs[VBE_DISPI_INDEX_YRES] * 4U;
                        if (clr > VBE_VRAM_SIZE) clr = VBE_VRAM_SIZE;
                        pc_memset(m->VbeLfb, 0, clr);
                    }
                }
                vga_check_planar_mode(m);
            } else {
                m->Vga.VbeRegs[idx] = (uint16_t)val;
            }
        }
        return;
    }

    /* PIIX4 16-bit PM1_CNT S5 Shutdown / QEMU 0x604 */
    if ((port == 0x0604 || port == 0xB004) && size == 2 && (val & 0x2000U)) {
        m->ShutdownRequested = 1;
        return;
    }
    if (m->PmIoBase && port == m->PmIoBase + 0x04U && size == 2 && (val & 0x2000U)) {
        m->ShutdownRequested = 1;
        return;
    }

    /* PCI 0xCF8 / 0xCFC */
    if (port == 0x0CF8 && size == 4) {
        m->PciAddrReg = val;
        return;
    }
    if (port >= 0x0CFC && port + size <= 0x0D00 && (m->PciAddrReg & 0x80000000U)) {
        uint8_t bus = (m->PciAddrReg >> 16) & 0xFFU;
        uint8_t dev = (m->PciAddrReg >> 11) & 0x1FU;
        uint8_t fn  = (m->PciAddrReg >> 8)  & 0x07U;
        uint8_t reg_aligned = m->PciAddrReg & 0xFCU;
        int idx = pci_slot_index(bus, dev, fn);
        if (idx >= 0) {
            uint8_t shift = (uint8_t)(port - 0x0CFCU);
            uint8_t mask  = (uint8_t)(((1U << size) - 1U) << shift);
            pci_cfg_write32_aligned(m, idx, reg_aligned, val << (shift * 8U), mask);
        }
        return;
    }

    for (uint8_t i = 0; i < size; i++) {
        pc_io_write8(m, (uint16_t)(port + i), (uint8_t)((val >> (i * 8U)) & 0xFFU));
    }
}

/* =========================================================================
 * MMIO Read & Write (Planar VGA 0xA0000, IOAPIC 0xFEC00000, LAPIC 0xFEE00000)
 * ========================================================================= */
uint32_t pc_mmio_read(PC_MACHINE *m, uint64_t gpa, uint8_t size) {
    m->MmioExitCount++;

    /* 1. Planar 16-Color VGA Window 0xA0000..0xAFFFF */
    if (gpa >= 0xA0000ULL && gpa < 0xB0000ULL) {
        uint32_t res = 0;
        for (uint8_t i = 0; i < size; i++) {
            res |= ((uint32_t)vga_planar_read8(m, (uint32_t)(gpa - 0xA0000ULL + i)) << (i * 8U));
        }
        return res;
    }

    /* 2. QEMU StdVGA MMIO BAR2 (4 KB: +0x400 IOPORT mirror, +0x500 Bochs VBE regs) */
    if (m->VgaMmioGpa && gpa >= m->VgaMmioGpa && gpa < (uint64_t)m->VgaMmioGpa + 0x1000ULL) {
        uint32_t off = (uint32_t)(gpa - m->VgaMmioGpa);
        if (off >= 0x500U && off < 0x520U) {
            return vbe_dispi_read(m, (uint16_t)((off - 0x500U) >> 1));
        }
        if (off >= 0x400U && off < 0x440U) {
            return pc_io_read(m, (uint16_t)(0x3C0U + (off - 0x400U)), size);
        }
        return 0;
    }

    /* 3. IOAPIC (0xFEC00000) */
    if (gpa >= 0xFEC00000ULL && gpa < 0xFEC01000ULL) {
        uint32_t off = (uint32_t)(gpa - 0xFEC00000ULL);
        if (off == 0x00U) return m->IoapicSel;
        if (off == 0x10U) {
            uint8_t reg = (uint8_t)(m->IoapicSel & 0xFFU);
            if (reg == 0x00U) return m->IoapicId;
            if (reg == 0x01U) return 0x00170011U; /* Version 0x11, 24 redir entries (0..23) */
            if (reg == 0x02U) return m->IoapicId;
            if (reg >= 0x10U && reg < 0x40U) {
                uint32_t pin = (reg - 0x10U) >> 1;
                return (reg & 1U) ? (uint32_t)(m->IoapicRedir[pin] >> 32)
                                  : (uint32_t)(m->IoapicRedir[pin] & 0xFFFFFFFFULL);
            }
        }
        return 0;
    }

    /* 4. Local APIC (0xFEE00000) */
    if (gpa >= 0xFEE00000ULL && gpa < 0xFEE01000ULL) {
        uint32_t off = (uint32_t)(gpa - 0xFEE00000ULL) & 0xFFCU;
        if (off == 0x30U) return 0x00050014U; /* Integrated APIC, 6 LVT entries */
        if (off == 0xA0U) { /* PPR */
            int isr_vec = lapic_highest_bit(&m->LapicRegs[0x100U / 4U]);
            uint32_t tpr = m->LapicRegs[0x80U / 4U] & 0xFFU;
            uint32_t isr_p = (isr_vec >= 0) ? ((uint32_t)isr_vec & 0xF0U) : 0U;
            return (tpr > isr_p) ? tpr : isr_p;
        }
        if (off == 0x390U) { /* Current Count */
            uint32_t init_cnt = m->LapicRegs[0x380U / 4U];
            if (init_cnt == 0) return 0;
            uint32_t dcr = m->LapicRegs[0x3E0U / 4U];
            uint32_t dcode = ((dcr & 8U) >> 1) | (dcr & 3U);
            uint32_t shift = (dcode == 7U) ? 0U : (dcode + 1U);
            uint64_t el_us = (m->UptimeUs >= m->LapicTimerStartUs) ? (m->UptimeUs - m->LapicTimerStartUs) : 0ULL;
            uint64_t ticks = (el_us * 100ULL) >> shift;
            if (m->LapicRegs[0x320U / 4U] & (1U << 17)) {
                return init_cnt - (uint32_t)(ticks % init_cnt);
            }
            return (ticks >= init_cnt) ? 0U : (init_cnt - (uint32_t)ticks);
        }
        if (off == 0xA0U) {
            lapic_sync_ppr(m);
            return m->LapicRegs[0xA0U / 4U];
        }
        return m->LapicRegs[off / 4U];
    }

    return 0xFFFFFFFFU;
}

void pc_mmio_write(PC_MACHINE *m, uint64_t gpa, uint8_t size, uint32_t val) {
    m->MmioExitCount++;

    /* 1. Planar 16-Color VGA Window 0xA0000..0xAFFFF */
    if (gpa >= 0xA0000ULL && gpa < 0xB0000ULL) {
        for (uint8_t i = 0; i < size; i++) {
            vga_planar_write8(m, (uint32_t)(gpa - 0xA0000ULL + i), (uint8_t)((val >> (i * 8U)) & 0xFFU));
        }
        return;
    }

    /* 2. QEMU StdVGA MMIO BAR2 */
    if (m->VgaMmioGpa && gpa >= m->VgaMmioGpa && gpa < (uint64_t)m->VgaMmioGpa + 0x1000ULL) {
        uint32_t off = (uint32_t)(gpa - m->VgaMmioGpa);
        if (off >= 0x500U && off < 0x520U) {
            m->Vga.VbeIndex = (uint16_t)((off - 0x500U) >> 1);
            pc_io_write(m, 0x01CFU, 2, val & 0xFFFFU);
        } else if (off >= 0x400U && off < 0x440U) {
            pc_io_write(m, (uint16_t)(0x3C0U + (off - 0x400U)), size, val);
        }
        return;
    }

    /* 3. IOAPIC (0xFEC00000) */
    if (gpa >= 0xFEC00000ULL && gpa < 0xFEC01000ULL) {
        uint32_t off = (uint32_t)(gpa - 0xFEC00000ULL);
        if (off == 0x00U) {
            m->IoapicSel = val;
        } else if (off == 0x10U) {
            uint8_t reg = (uint8_t)(m->IoapicSel & 0xFFU);
            if (reg == 0x00U) m->IoapicId = val & 0x0F000000U;
            else if (reg >= 0x10U && reg < 0x40U) {
                uint32_t pin = (reg - 0x10U) >> 1;
                uint64_t old_redir = m->IoapicRedir[pin];
                if (reg & 1U) m->IoapicRedir[pin] = (old_redir & 0x00000000FFFFFFFFULL) | ((uint64_t)val << 32);
                else          m->IoapicRedir[pin] = (old_redir & 0xFFFFFFFF00000000ULL) | (uint64_t)val;
                /* If pin 1 (KBD) or pin 12 (Mouse) was just unmasked while i8042 holds IRQ high, deliver immediately! */
                if ((old_redir & (1ULL << 16)) && !(m->IoapicRedir[pin] & (1ULL << 16))) {
                    if (pin == 1U  && m->Ps2.Irq1Asserted)  pc_raise_irq(m, 1);
                    if (pin == 12U && m->Ps2.Irq12Asserted) pc_raise_irq(m, 12);
                }
            }
        }
        return;
    }

    /* 4. Local APIC (0xFEE00000) */
    if (gpa >= 0xFEE00000ULL && gpa < 0xFEE01000ULL) {
        uint32_t off = (uint32_t)(gpa - 0xFEE00000ULL) & 0xFFCU;
        if (off == 0xB0U) { /* EOI: clear highest bit in ISR */
            int isr_vec = lapic_highest_bit(&m->LapicRegs[0x100U / 4U]);
            if (isr_vec >= 0) {
                m->LapicRegs[0x100U / 4U + ((uint32_t)isr_vec / 32U)] &= ~(1U << (isr_vec & 31U));
                lapic_sync_ppr(m);
            }
            return;
        }
        if (off == 0x300U) { /* ICR Low: handle self-IPI if ever issued */
            m->LapicRegs[0x300U / 4U] = val & ~(1U << 12); /* Clear delivery pending */
            uint8_t shorthand = (val >> 18) & 3U;
            uint8_t deliv     = (val >> 8)  & 7U;
            if (deliv == 0 && (shorthand == 1 || shorthand == 2 || (m->LapicRegs[0x310U / 4U] >> 24) == 0)) {
                lapic_set_irr(m, (uint8_t)(val & 0xFFU));
            }
            return;
        }
        m->LapicRegs[off / 4U] = val;
        if (off == 0x80U) lapic_sync_ppr(m);
        if (off == 0x380U) { /* Timer Initial Count */
            m->LapicTimerStartUs    = m->UptimeUs;
            m->LapicTimerLastPeriod = 0;
            m->LapicTimerFired      = 0;
            m->LapicRegs[0x390U / 4U] = val;
        }
        return;
    }
}

/* =========================================================================
 * Virtual PC Initialization & Storage Attachment
 * ========================================================================= */
void pc_machine_init(
    PC_MACHINE *m,
    uint8_t    *ram,
    uint32_t    ram_size,
    uint8_t    *bios_rom,
    uint8_t    *vgabios_rom,
    uint8_t    *vga_planes,
    uint8_t    *vbe_lfb
) {
    pc_memset(m, 0, sizeof(*m));
    m->Ram        = ram;
    m->RamSize    = ram_size;
    m->BiosRom    = bios_rom;
    m->VgaBiosRom = vgabios_rom;
    m->VgaPlanes  = vga_planes;
    m->VbeLfb     = vbe_lfb;

    m->HostYear = 2026; m->HostMonth = 12; m->HostDay = 19;
    m->HostHour = 12;   m->HostMin   = 0;  m->HostSec = 0;

    /* Shadow upper 128 KB of SeaBIOS into 0xE0000..0xFFFFF (0xC0000..0xDFFFF left zeroed for PCI BAR6 VGABIOS) */
    pc_memcpy(m->Ram + 0xE0000U, bios_rom + (BIOS_ROM_SIZE - 0x20000U), 0x20000U);

    m->VbeLfbGpa   = 0xE0000000U;
    m->VgaMmioGpa  = 0xFEBF0000U;
    m->BmIdeIoBase = 0xC040U;
    m->PmIoBase    = 0x0600U;

    /* 1. Populate PCI Config Space:
     *    [0] 00:00.0 Intel 82441FX (i440FX) Host Bridge (8086:1237) */
    uint8_t *c0 = m->PciConfig[0];
    *(uint16_t *)(c0 + 0x00) = 0x8086U; *(uint16_t *)(c0 + 0x02) = 0x1237U;
    *(uint16_t *)(c0 + 0x04) = 0x0006U; c0[0x08] = 0x02U; c0[0x0B] = 0x06U;

    /*    [1] 00:01.0 Intel 82371SB (PIIX3) ISA Bridge (8086:7000, multi-function 0x80) */
    uint8_t *c1 = m->PciConfig[1];
    *(uint16_t *)(c1 + 0x00) = 0x8086U; *(uint16_t *)(c1 + 0x02) = 0x7000U;
    *(uint16_t *)(c1 + 0x04) = 0x0007U; c1[0x0A] = 0x01U; c1[0x0B] = 0x06U; c1[0x0E] = 0x80U;
    c1[0x60] = 11; c1[0x61] = 10; c1[0x62] = 10; c1[0x63] = 11; /* PIRQRC LNKA..LNKD */

    /*    [2] 00:01.1 Intel 82371SB (PIIX3) Bus-Master IDE (8086:7010) */
    uint8_t *c2 = m->PciConfig[2];
    *(uint16_t *)(c2 + 0x00) = 0x8086U; *(uint16_t *)(c2 + 0x02) = 0x7010U;
    *(uint16_t *)(c2 + 0x04) = 0x0005U; c2[0x09] = 0x80U; c2[0x0A] = 0x01U; c2[0x0B] = 0x01U;
    *(uint32_t *)(c2 + 0x20) = 0x0000C041U; /* BAR4 = 0xC040 I/O */
    *(uint16_t *)(c2 + 0x40) = 0x8000U;     /* Primary channel enabled */
    *(uint16_t *)(c2 + 0x42) = 0x8000U;     /* Secondary channel enabled */

    /*    [3] 00:01.3 Intel 82371AB (PIIX4) ACPI Power Management (8086:7113) */
    uint8_t *c3 = m->PciConfig[3];
    *(uint16_t *)(c3 + 0x00) = 0x8086U; *(uint16_t *)(c3 + 0x02) = 0x7113U;
    *(uint16_t *)(c3 + 0x04) = 0x0001U; c3[0x08] = 0x03U; c3[0x0A] = 0x80U; c3[0x0B] = 0x06U;
    c3[0x3C] = 9; c3[0x3D] = 1;             /* SCI IRQ 9 */
    *(uint32_t *)(c3 + 0x40) = 0x00000601U; /* PMBASE = 0x0600 */
    c3[0x80] = 0x01U;                       /* PMIOSE enabled */
    /* DEVACTB (0x58) bit 25 APMC_EN: tells SeaBIOS SMM is already set up,
     * so it skips smm_relocate (we have no SMRAM / SMM handler). */
    *(uint32_t *)(c3 + 0x58) = (1U << 25);

    /*    [4] 00:02.0 Bochs/QEMU Standard VGA + VBE (1234:1111) */
    uint8_t *c4 = m->PciConfig[4];
    *(uint16_t *)(c4 + 0x00) = 0x1234U; *(uint16_t *)(c4 + 0x02) = 0x1111U;
    *(uint16_t *)(c4 + 0x04) = 0x0003U; c4[0x08] = 0x02U; c4[0x0B] = 0x03U;
    *(uint16_t *)(c4 + 0x2C) = 0x1AF4U; *(uint16_t *)(c4 + 0x2E) = 0x1100U;
    *(uint32_t *)(c4 + 0x10) = 0xE0000008U; /* BAR0 = 16 MB LFB */
    *(uint32_t *)(c4 + 0x18) = 0xFEBF0000U; /* BAR2 = 4 KB MMIO */
    *(uint32_t *)(c4 + 0x30) = 0x00000000U; /* BAR6 = 64 KB Expansion ROM */

    /* 2. Initialize PIC, PIT, CMOS RAM Size, PS/2, IDE, Local APIC & IOAPIC */
    m->PicMaster.VectorBase = 0x08U;
    m->PicSlave.VectorBase  = 0x70U;

    for (int i = 0; i < 3; i++) {
        m->Pit[i].Reload     = 0; /* 65536 (~18.2 Hz) */
        m->Pit[i].Mode       = 3;
        m->Pit[i].AccessMode = 3;
        m->Pit[i].OutPin     = 1;
    }

    /* Populate CMOS RAM size registers so SeaBIOS builds exact E820 map! */
    m->Cmos[0x0A] = 0x26U; /* 32.768 kHz, 1024 Hz periodic divider */
    m->Cmos[0x0B] = 0x02U; /* 24-hour BCD mode */
    m->Cmos[0x0D] = 0x80U; /* Battery valid */
    m->Cmos[0x15] = 0x80U; m->Cmos[0x16] = 0x02U; /* 640 KB base memory */
    uint32_t ext_kb = (ram_size > 0x100000U) ? ((ram_size - 0x100000U) / 1024U) : 0;
    if (ext_kb > 0xFC00U) ext_kb = 0xFC00U;
    m->Cmos[0x17] = m->Cmos[0x30] = (uint8_t)(ext_kb & 0xFFU);
    m->Cmos[0x18] = m->Cmos[0x31] = (uint8_t)((ext_kb >> 8) & 0xFFU);
    if (ram_size > 16U * 1024U * 1024U) {
        uint32_t blocks64k = (ram_size - 16U * 1024U * 1024U) / 65536U;
        m->Cmos[0x34] = (uint8_t)(blocks64k & 0xFFU);
        m->Cmos[0x35] = (uint8_t)((blocks64k >> 8) & 0xFFU);
    }
    m->Cmos[0x3D] = 0x23U; /* Boot Priority: HDD (2) then CD-ROM (3) */
    m->Cmos[0x5F] = 0x00U; /* 1 SMP processor (0 extra APs) */

    m->Ps2.Status  = 0x14U;
    m->Ps2.CmdByte = 0x47U; /* Translate Set 2->1, IRQ1 + IRQ12 enabled */
    m->Ps2.OutPort = 0xDFU;
    m->Port92      = 0x02U; /* A20 gate enabled at power-on */

    m->Ide[0].IrqLine = 14; m->Ide[0].MultiSectors = 16; m->Ide[0].Status = ATA_SR_DRDY | ATA_SR_DSC;
    m->Ide[1].IrqLine = 15; m->Ide[1].MultiSectors = 16; m->Ide[1].Status = 0;

    m->LapicRegs = m->LapicRegsStorage;
    m->LapicRegs[0x30U / 4U] = 0x00050014U; /* Integrated APIC, 6 LVT entries */
    m->LapicRegs[0xF0U / 4U] = 0x000001FFU; /* Spurious vector 0xFF, enabled */
    for (int i = 0; i < 24; i++) m->IoapicRedir[i] = (1ULL << 16); /* Masked */

    /* Default VGA 16-color text mode & Bochs VBE ID */
    m->Vga.MiscOut = 0x67U;
    m->Vga.Seq[2]  = 0x0FU;
    m->Vga.Gc[8]   = 0xFFU;
    m->Vga.DacMask = 0xFFU;
    m->Vga.VbeRegs[VBE_DISPI_INDEX_ID]  = 0xB0C5U;
    m->Vga.VbeRegs[VBE_DISPI_INDEX_BPP] = 32;
    for (int i = 0; i < 16; i++) m->Vga.Attr[i] = (uint8_t)i;
    static const uint8_t cga16[16][3] = {
        {0,0,0}, {0,0,42}, {0,42,0}, {0,42,42}, {42,0,0}, {42,0,42}, {42,21,0}, {42,42,42},
        {21,21,21}, {21,21,63}, {21,63,21}, {21,63,63}, {63,21,21}, {63,21,63}, {63,63,21}, {63,63,63}
    };
    for (int i = 0; i < 16; i++) {
        m->Vga.DacPal[i*3+0] = cga16[i][0];
        m->Vga.DacPal[i*3+1] = cga16[i][1];
        m->Vga.DacPal[i*3+2] = cga16[i][2];
    }
}

void pc_machine_attach_hdd(PC_MACHINE *m, uint64_t total_sectors, DISK_IO_FN fn, void *ctx) {
    m->Ide[0].Drives[0].Present      = (total_sectors > 0 && fn != NULL);
    m->Ide[0].Drives[0].IsCdrom      = 0;
    m->Ide[0].Drives[0].TotalSectors = total_sectors;
    m->Ide[0].Drives[0].IoFn         = fn;
    m->Ide[0].Drives[0].IoCtx        = ctx;
    m->Ide[0].Status                 = ATA_SR_DRDY | ATA_SR_DSC;
    m->Ide[0].BmStatus               = 0x20U; /* Drive 0 DMA capable */
    /* Standard CMOS type 47 user-defined HDD presence bit so SeaBIOS probes ATA0 immediately */
    m->Cmos[0x12] = 0xF0U;
    m->Cmos[0x19] = 47U;
}

void pc_machine_attach_cdrom(PC_MACHINE *m, uint64_t total_2k_sectors, DISK_IO_FN fn, void *ctx) {
    m->Ide[1].Drives[0].Present      = (total_2k_sectors > 0 && fn != NULL);
    m->Ide[1].Drives[0].IsCdrom      = 1;
    m->Ide[1].Drives[0].TotalSectors = total_2k_sectors;
    m->Ide[1].Drives[0].IoFn         = fn;
    m->Ide[1].Drives[0].IoCtx        = ctx;
    m->Ide[1].Status                 = ATA_SR_DRDY;
    m->Ide[1].BmStatus               = 0x20U;
    /* Boot CD-ROM first if attached and no HDD, else HDD then CD-ROM */
    if (!m->Ide[0].Drives[0].Present) {
        m->Cmos[0x3D] = 0x03U;
    }
}
