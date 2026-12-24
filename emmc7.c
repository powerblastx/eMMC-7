/*
 * emmc7.sys - Storport miniport for SDHCI-attached eMMC on Windows Vista / 7 (x64 and x86)
 *
 * Hardware        : SDHCI eMMC controllers on PCI (e.g. Intel 8086:31CC) or ACPI
 *                   (e.g. ACPI\80860F14); QEMU sdhci-pci (1B36:0007) for VM tests
 *
 * Version 3.0
 *   - Registers with Storport for PCI and for the bus types ACPI-enumerated
 *     SDHCI controllers report (Internal, ACPIBus), so ACPI IDs in the INF bind
 *   - Bus modes, fastest first with automatic fallback:
 *       HS200 (8-bit, 200 MHz, tuned) > DDR52 (8-bit, both clock edges) >
 *       HS52 8-bit > HS52 4-bit > 25 MHz 4-bit > 25 MHz 1-bit
 *     Cap with the registry: Services\emmc7\Parameters\Device,
 *     DriverParameter (REG_SZ) = "mode=hs200|ddr52|hs52|legacy" [" cache=0"]
 *   - Re-tuning and step-down to a slower mode on repeated transfer errors
 *   - eMMC write cache on, flushed on SYNCHRONIZE CACHE / flush / shutdown /
 *     adapter stop; off for crash dump and hibernation writes
 *   - 512 KB transfers (ADMA2 32-bit, Storport scatter/gather lists)
 *   - Interrupt-driven transfers (polled in crash-dump/hibernate mode or
 *     when no interrupt is assigned)
 *   - READ-ONLY by default (see EMMC7_READ_ONLY)
 *
 * Written from the public SD Host Controller Simplified Specification and
 * the JEDEC eMMC command set. No code copied from other drivers.
 *
 * SPDX-License-Identifier: MIT
 */

#include "stormin.h"

/* ------------------------------------------------------------------ */
/* Build-time knobs                                                    */
/* ------------------------------------------------------------------ */

#ifndef EMMC7_READ_ONLY
#define EMMC7_READ_ONLY     1   /* 1 = refuse all writes (safe first test)  */
#endif
#ifndef EMMC7_BUS_WIDTH
#define EMMC7_BUS_WIDTH     8   /* 1, 4 or 8 data lines (falls back to 4)  */
#endif
#ifndef EMMC7_FORCE_POLLED
#define EMMC7_FORCE_POLLED  0   /* 1 = never use interrupts                */
#endif
#ifndef EMMC7_HIGH_SPEED
#define EMMC7_HIGH_SPEED    1   /* 0 = 25 MHz legacy, 1 = 52 MHz high speed */
#endif

/* ------------------------------------------------------------------ */

#define _ReadWriteBarrier() __asm__ __volatile__("" ::: "memory")

#define LOG(fmt, ...) StorPortDebugPrint(0, "emmc7: " fmt "\n", __VA_ARGS__)

/* SDHCI registers */
#define SDHCI_BLOCK_SIZE        0x04
#define SDHCI_BLOCK_COUNT       0x06
#define SDHCI_ARGUMENT          0x08
#define SDHCI_TRANSFER_MODE     0x0C
#define SDHCI_COMMAND           0x0E
#define SDHCI_RESPONSE          0x10
#define SDHCI_BUFFER            0x20
#define SDHCI_PRESENT_STATE     0x24
#define SDHCI_HOST_CONTROL      0x28
#define SDHCI_POWER_CONTROL     0x29
#define SDHCI_CLOCK_CONTROL     0x2C
#define SDHCI_TIMEOUT_CONTROL   0x2E
#define SDHCI_SOFTWARE_RESET    0x2F
#define SDHCI_INT_STATUS        0x30
#define SDHCI_ERR_STATUS        0x32
#define SDHCI_INT_ENABLE        0x34
#define SDHCI_ERR_ENABLE        0x36
#define SDHCI_INT_SIGNAL        0x38
#define SDHCI_ERR_SIGNAL        0x3A
#define SDHCI_HOST_CONTROL2     0x3E
#define SDHCI_CAPABILITIES      0x40
#define SDHCI_CAPABILITIES_1    0x44
#define SDHCI_ADMA_ERROR        0x54
#define SDHCI_ADMA_ADDRESS      0x58
#define SDHCI_ADMA_ADDRESS_HI   0x5C
#define SDHCI_HOST_VERSION      0xFE

/* Present state */
#define PS_CMD_INHIBIT          0x00000001
#define PS_DAT_INHIBIT          0x00000002
#define PS_DAT0_LEVEL           0x00100000

/* Normal interrupt status */
#define INT_CMD_COMPLETE        0x0001
#define INT_XFER_COMPLETE       0x0002
#define INT_BUF_READ_READY      0x0020
#define INT_RETUNE              0x1000
#define INT_ERROR               0x8000

/* Software reset */
#define RESET_ALL               0x01
#define RESET_CMD               0x02
#define RESET_DATA              0x04

/* Host control 1 */
#define HC_4BIT                 0x02
#define HC_HIGH_SPEED           0x04
#define HC_DMA_MASK             0x18
#define HC_ADMA32               0x10
#define HC_8BIT                 0x20

/* Host control 2 */
#define HC2_VDD180              0x0008
#define HC2_UHS_MASK            0x0007
#define HC2_UHS_SDR104          0x0003      /* used for eMMC HS200 */
#define HC2_UHS_DDR50           0x0004      /* used for eMMC DDR52 */
#define HC2_EXEC_TUNING         0x0040
#define HC2_TUNED_CLK           0x0080

/* capabilities 1 (0x44) */
#define CAP1_SDR104             0x00000002
#define CAP1_DDR50              0x00000004

/* Clock control */
#define CLK_INT_EN              0x0001
#define CLK_INT_STABLE          0x0002
#define CLK_CARD_EN             0x0004

/* Power control */
#define PWR_ON                  0x01
#define PWR_180                 0x0A
#define PWR_300                 0x0C
#define PWR_330                 0x0E

/* Capabilities */
#define CAP_8BIT                0x00040000
#define CAP_HIGH_SPEED          0x00200000
#define CAP_VDD330              0x01000000
#define CAP_VDD300              0x02000000

/* Command register flags */
#define RSP_NONE                0x00
#define RSP_136                 0x01
#define RSP_48                  0x02
#define RSP_48_BUSY             0x03
#define RSP_MASK                0x03
#define CMD_CRC                 0x08
#define CMD_INDEX               0x10
#define CMD_DATA                0x20

#define F_R1    (RSP_48 | CMD_CRC | CMD_INDEX)
#define F_R1B   (RSP_48_BUSY | CMD_CRC | CMD_INDEX)
#define F_R2    (RSP_136 | CMD_CRC)
#define F_R3    (RSP_48)

/* Transfer mode */
#define XM_DMA                  0x0001
#define XM_BLK_CNT_EN           0x0002
#define XM_AUTO_CMD12           0x0004
#define XM_READ                 0x0010
#define XM_MULTI                0x0020

/* ADMA2 descriptor attributes */
#define ADMA_VALID              0x01
#define ADMA_END                0x02
#define ADMA_TRAN               0x20

/* eMMC R1 card status error bits */
#define R1_ERRORS               0xFDF98080

/* EXT_CSD fields */
#define EXT_CSD_FLUSH_CACHE     32
#define EXT_CSD_CACHE_CTRL      33
#define EXT_CSD_PART_CONFIG     179
#define EXT_CSD_BUS_WIDTH       183
#define EXT_CSD_HS_TIMING       185
#define EXT_CSD_REV             192
#define EXT_CSD_CARD_TYPE       196
#define EXT_CSD_SEC_COUNT       212
#define EXT_CSD_CACHE_SIZE      249         /* 4 bytes, KB */

/* EXT_CSD CARD_TYPE bits */
#define CT_HS52                 0x02
#define CT_DDR52                0x04        /* DDR52 at 1.8 V or 3 V I/O */
#define CT_HS200_18             0x10

/* SCSI opcodes */
#define OP_TEST_UNIT_READY      0x00
#define OP_READ6                0x08
#define OP_WRITE6               0x0A
#define OP_INQUIRY              0x12
#define OP_MODE_SELECT6         0x15
#define OP_MODE_SENSE6          0x1A
#define OP_START_STOP           0x1B
#define OP_MEDIUM_REMOVAL       0x1E
#define OP_READ_CAPACITY10      0x25
#define OP_READ10               0x28
#define OP_WRITE10              0x2A
#define OP_VERIFY10             0x2F
#define OP_SYNC_CACHE10         0x35
#define OP_MODE_SELECT10        0x55
#define OP_MODE_SENSE10         0x5A
#define OP_READ16               0x88
#define OP_WRITE16              0x8A
#define OP_VERIFY16             0x8F
#define OP_SYNC_CACHE16         0x91
#define OP_SERVICE_ACTION_IN16  0x9E
#define OP_REPORT_LUNS          0xA0
#define OP_READ12               0xA8
#define OP_WRITE12              0xAA

/* Limits */
#define MAX_XFER                (512 * 1024)
#define MAX_DESC                512         /* 512 x 8 bytes = the 4 KB table */
#define DESC_CHUNK              0xF000      /* < 64 KiB, multiple of 512 */
#define UNCACHED_SIZE           4096

/* bus modes, fastest first */
enum { T_LEGACY = 0, T_HS52 = 1, T_DDR52 = 2, T_HS200 = 3 };
static const struct { UCHAR width; UCHAR timing; const char *name; } g_Modes[] = {
    { 8, T_HS200,  "HS200 8-bit 200 MHz"  },
    { 8, T_DDR52,  "DDR52 8-bit 52 MHz"   },
    { 8, T_HS52,   "HS52 8-bit 52 MHz"    },
    { 4, T_HS52,   "HS52 4-bit 52 MHz"    },
    { 4, T_LEGACY, "legacy 4-bit 25 MHz"  },
    { 1, T_LEGACY, "legacy 1-bit 25 MHz"  },
};
#define NMODES  (sizeof(g_Modes) / sizeof(g_Modes[0]))

typedef struct _EMMC_EXT {
    PUCHAR      Regs;
    ULONG       BusNumber;
    ULONG       SlotNumber;
    ULONG       Caps;
    UCHAR       Version;        /* 0=v1.00, 1=v2.00, 2=v3.00, 3=v4.00 ... */
    ULONG       BaseClockMHz;
    UCHAR       PowerBits;
    BOOLEAN     Use18V;
    BOOLEAN     SectorMode;
    BOOLEAN     Ready;
    ULONG       Rca;
    ULONG       Ocr;
    ULONGLONG   SectorCount;
    PULONG      Desc;           /* ADMA2 descriptor table (uncached) */
    ULONG       DescPhys;
    UCHAR       ExtCsd[512];
    PSCSI_REQUEST_BLOCK volatile Cur;   /* in-flight async transfer */
    BOOLEAN     Polled;         /* dump/hiber mode or no interrupt */
    BOOLEAN     DumpMode;
    ULONG       Width;          /* bus width in use */
    BOOLEAN     HighSpeed;      /* 52 MHz in use */
    ULONG volatile IntCount;    /* interrupts seen since load */
    ULONG       Caps1;          /* capabilities register 1 (0x44) */
    ULONG       ModeFirst;      /* fastest mode allowed (index into g_Modes) */
    ULONG       Mode;           /* mode in use */
    ULONG volatile ErrCount;    /* transfer errors in the current mode */
    BOOLEAN volatile Retune;    /* re-run tuning before the next transfer */
    BOOLEAN volatile StepDown;  /* re-init one mode slower before the next transfer */
    BOOLEAN     CacheAllowed;   /* "cache=0" turns it off */
    BOOLEAN     CacheOn;        /* eMMC write cache enabled */
} EMMC_EXT, *PEMMC_EXT;

/* ------------------------------------------------------------------ */
/* Register access                                                     */
/* ------------------------------------------------------------------ */

static __inline ULONG  R32(PEMMC_EXT e, ULONG o) { ULONG v;  _ReadWriteBarrier(); v = *(volatile ULONG  *)(e->Regs + o); _ReadWriteBarrier(); return v; }
static __inline USHORT R16(PEMMC_EXT e, ULONG o) { USHORT v; _ReadWriteBarrier(); v = *(volatile USHORT *)(e->Regs + o); _ReadWriteBarrier(); return v; }
static __inline UCHAR  R8 (PEMMC_EXT e, ULONG o) { UCHAR v;  _ReadWriteBarrier(); v = *(volatile UCHAR  *)(e->Regs + o); _ReadWriteBarrier(); return v; }
static __inline VOID W32(PEMMC_EXT e, ULONG o, ULONG v)  { _ReadWriteBarrier(); *(volatile ULONG  *)(e->Regs + o) = v; _ReadWriteBarrier(); }
static __inline VOID W16(PEMMC_EXT e, ULONG o, ULONG v)  { _ReadWriteBarrier(); *(volatile USHORT *)(e->Regs + o) = (USHORT)v; _ReadWriteBarrier(); }
static __inline VOID W8 (PEMMC_EXT e, ULONG o, ULONG v)  { _ReadWriteBarrier(); *(volatile UCHAR  *)(e->Regs + o) = (UCHAR)v; _ReadWriteBarrier(); }

/* The compiler may emit calls to these; there is no CRT in a driver. */
void * __cdecl memset(void *d, int c, ULONG_PTR n)
{ volatile UCHAR *p = (volatile UCHAR *)d; while (n--) *p++ = (UCHAR)c; return d; }
void * __cdecl memcpy(void *d, const void *s, ULONG_PTR n)
{ volatile UCHAR *p = (volatile UCHAR *)d; const UCHAR *q = (const UCHAR *)s; while (n--) *p++ = *q++; return d; }

static VOID Zero(PVOID p, ULONG n)
{
    volatile UCHAR *b = (volatile UCHAR *)p;
    while (n--) *b++ = 0;
}

static VOID CopyPad(PUCHAR dst, const char *src, ULONG n)
{
    ULONG i;
    for (i = 0; i < n; i++) {
        if (*src) dst[i] = (UCHAR)*src++;
        else      dst[i] = ' ';
    }
}

/* ------------------------------------------------------------------ */
/* Low-level SDHCI helpers                                             */
/* ------------------------------------------------------------------ */

static BOOLEAN WaitClear32(PEMMC_EXT e, ULONG off, ULONG mask, ULONG timeoutUs)
{
    ULONG t;
    for (t = 0; t < timeoutUs; t += 10) {
        if (!(R32(e, off) & mask)) return TRUE;
        StorPortStallExecution(10);
    }
    return FALSE;
}

static BOOLEAN HcReset(PEMMC_EXT e, UCHAR mask)
{
    ULONG t;
    W8(e, SDHCI_SOFTWARE_RESET, mask);
    for (t = 0; t < 100000; t += 10) {
        if (!(R8(e, SDHCI_SOFTWARE_RESET) & mask)) return TRUE;
        StorPortStallExecution(10);
    }
    LOG("reset 0x%x timed out", mask);
    return FALSE;
}

static VOID Recover(PEMMC_EXT e)
{
    W16(e, SDHCI_INT_STATUS, 0xFFFF);
    W16(e, SDHCI_ERR_STATUS, 0xFFFF);
    HcReset(e, RESET_CMD);
    HcReset(e, RESET_DATA);
}

/* Wait until all bits in 'want' are set in normal int status, or error. */
static BOOLEAN WaitInt(PEMMC_EXT e, USHORT want, ULONG timeoutUs)
{
    ULONG t;
    USHORT st;

    for (t = 0; ; t += 10) {
        st = R16(e, SDHCI_INT_STATUS);
        if (st & INT_ERROR) {
            LOG("int error: status=0x%04x err=0x%04x adma=0x%02x",
                st, R16(e, SDHCI_ERR_STATUS), R8(e, SDHCI_ADMA_ERROR));
            return FALSE;
        }
        if ((st & want) == want) {
            W16(e, SDHCI_INT_STATUS, want);
            return TRUE;
        }
        if (t >= timeoutUs) {
            LOG("timeout waiting for 0x%04x (status=0x%04x state=0x%08x)",
                want, st, R32(e, SDHCI_PRESENT_STATE));
            return FALSE;
        }
        StorPortStallExecution(10);
    }
}

static BOOLEAN SendCmd(PEMMC_EXT e, UCHAR idx, ULONG arg, UCHAR flags,
                       USHORT xferMode, PULONG resp)
{
    ULONG inhibit = PS_CMD_INHIBIT;
    ULONG t;

    if ((flags & CMD_DATA) || (flags & RSP_MASK) == RSP_48_BUSY)
        inhibit |= PS_DAT_INHIBIT;

    if (!WaitClear32(e, SDHCI_PRESENT_STATE, inhibit, 1000000)) {
        LOG("CMD%u: lines busy (state=0x%08x)", idx, R32(e, SDHCI_PRESENT_STATE));
        Recover(e);
        return FALSE;
    }

    W16(e, SDHCI_INT_STATUS, 0xFFFF);
    W16(e, SDHCI_ERR_STATUS, 0xFFFF);
    W32(e, SDHCI_ARGUMENT, arg);
    W16(e, SDHCI_TRANSFER_MODE, xferMode);
    _ReadWriteBarrier();
    W16(e, SDHCI_COMMAND, (USHORT)((idx << 8) | flags));

    if (!WaitInt(e, INT_CMD_COMPLETE, 100000)) {
        LOG("CMD%u arg=0x%08x failed", idx, arg);
        Recover(e);
        return FALSE;
    }

    if (resp) {
        resp[0] = R32(e, SDHCI_RESPONSE);
        if ((flags & RSP_MASK) == RSP_136) {
            resp[1] = R32(e, SDHCI_RESPONSE + 4);
            resp[2] = R32(e, SDHCI_RESPONSE + 8);
            resp[3] = R32(e, SDHCI_RESPONSE + 12);
        }
    }

    /* R1b without data: wait for the card to release DAT0 */
    if ((flags & RSP_MASK) == RSP_48_BUSY && !(flags & CMD_DATA)) {
        for (t = 0; t < 10000000; t += 10) {
            USHORT st = R16(e, SDHCI_INT_STATUS);
            if (st & INT_ERROR) {
                LOG("CMD%u busy wait error 0x%04x", idx, R16(e, SDHCI_ERR_STATUS));
                Recover(e);
                return FALSE;
            }
            if (st & INT_XFER_COMPLETE) {
                W16(e, SDHCI_INT_STATUS, INT_XFER_COMPLETE);
                return TRUE;
            }
            if ((R32(e, SDHCI_PRESENT_STATE) & PS_DAT0_LEVEL) && t > 100)
                return TRUE;
            StorPortStallExecution(10);
        }
        LOG("CMD%u busy timeout", idx);
        Recover(e);
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN SetClock(PEMMC_EXT e, ULONG hz)
{
    ULONG baseHz = e->BaseClockMHz * 1000000;
    ULONG div, reg, t;

    W16(e, SDHCI_CLOCK_CONTROL, 0);
    if (hz == 0) return TRUE;

    if (e->Version >= 2) {
        /* v3+: 10-bit divider, SDCLK = base / (2*N), N=0 -> base */
        if (hz >= baseHz) div = 0;
        else {
            div = (baseHz + 2 * hz - 1) / (2 * hz);
            if (div > 1023) div = 1023;
        }
        reg = ((div & 0xFF) << 8) | (((div >> 8) & 0x3) << 6);
    } else {
        /* v1/v2: power-of-two divider */
        div = 0;
        if (hz < baseHz) {
            div = 1;
            while (div < 128 && baseHz / (2 * div) > hz) div <<= 1;
        }
        reg = (div & 0xFF) << 8;
    }

    reg |= CLK_INT_EN;
    W16(e, SDHCI_CLOCK_CONTROL, reg);
    for (t = 0; ; t += 10) {
        if (R16(e, SDHCI_CLOCK_CONTROL) & CLK_INT_STABLE) break;
        if (t > 20000) { LOG("internal clock never stabilised"); return FALSE; }
        StorPortStallExecution(10);
    }
    reg |= CLK_CARD_EN;
    W16(e, SDHCI_CLOCK_CONTROL, reg);
    StorPortStallExecution(1000);
    return TRUE;
}

static VOID SetPower(PEMMC_EXT e)
{
    W8(e, SDHCI_POWER_CONTROL, 0);
    StorPortStallExecution(1000);
    W8(e, SDHCI_POWER_CONTROL, e->PowerBits);
    W8(e, SDHCI_POWER_CONTROL, e->PowerBits | PWR_ON);
    StorPortStallExecution(20000);
}

/* ------------------------------------------------------------------ */
/* eMMC protocol                                                       */
/* ------------------------------------------------------------------ */

static BOOLEAN WaitTran(PEMMC_EXT e)
{
    ULONG i, r;
    for (i = 0; i < 1000; i++) {
        if (!SendCmd(e, 13, e->Rca << 16, F_R1, 0, &r)) return FALSE;
        if (r & R1_ERRORS) { LOG("card status error 0x%08x", r); return FALSE; }
        if (((r >> 9) & 0xF) == 4 && (r & 0x100)) return TRUE;   /* tran + ready */
        StorPortStallExecution(1000);
    }
    LOG("card never returned to tran state");
    return FALSE;
}

static BOOLEAN Switch(PEMMC_EXT e, UCHAR index, UCHAR value)
{
    ULONG r;
    ULONG arg = (3UL << 24) | ((ULONG)index << 16) | ((ULONG)value << 8);
    if (!SendCmd(e, 6, arg, F_R1B, 0, &r)) return FALSE;
    return WaitTran(e);
}

static BOOLEAN ReadExtCsd(PEMMC_EXT e)
{
    ULONG i, v, r;

    W16(e, SDHCI_BLOCK_SIZE, 512);
    W16(e, SDHCI_BLOCK_COUNT, 1);
    if (!SendCmd(e, 8, 0, F_R1 | CMD_DATA, XM_READ, &r)) return FALSE;
    if (!WaitInt(e, INT_BUF_READ_READY, 1000000)) { Recover(e); return FALSE; }
    for (i = 0; i < 128; i++) {
        v = R32(e, SDHCI_BUFFER);
        e->ExtCsd[i * 4 + 0] = (UCHAR)(v);
        e->ExtCsd[i * 4 + 1] = (UCHAR)(v >> 8);
        e->ExtCsd[i * 4 + 2] = (UCHAR)(v >> 16);
        e->ExtCsd[i * 4 + 3] = (UCHAR)(v >> 24);
    }
    if (!WaitInt(e, INT_XFER_COMPLETE, 1000000)) { Recover(e); return FALSE; }
    return TRUE;
}

/* Host timing for DDR52 / HS200 (SDHCI 3.0 UHS mode select). The SD clock
 * must be off while it changes; SetClock() turns it back on. */
static VOID SetUhs(PEMMC_EXT e, USHORT uhs)
{
    USHORT hc2;
    W16(e, SDHCI_CLOCK_CONTROL, R16(e, SDHCI_CLOCK_CONTROL) & ~CLK_CARD_EN);
    hc2 = R16(e, SDHCI_HOST_CONTROL2);
    hc2 = (USHORT)((hc2 & ~HC2_UHS_MASK) | uhs);
    if (e->Use18V) hc2 |= HC2_VDD180;
    W16(e, SDHCI_HOST_CONTROL2, hc2);
}

/* SDHCI 3.0 tuning for HS200: send CMD21 (SEND_TUNING_BLOCK) until the host
 * clears Execute Tuning, then check that it picked a sampling point. */
static BOOLEAN Tune(PEMMC_EXT e)
{
    USHORT hc2, st;
    ULONG i, t;
    USHORT blk = (e->Width == 8) ? 128 : 64;
    BOOLEAN ok = FALSE;

    W16(e, SDHCI_INT_SIGNAL, 0);
    W16(e, SDHCI_ERR_SIGNAL, 0);
    hc2 = R16(e, SDHCI_HOST_CONTROL2);
    hc2 = (USHORT)((hc2 & ~HC2_TUNED_CLK) | HC2_EXEC_TUNING);
    W16(e, SDHCI_HOST_CONTROL2, hc2);

    for (i = 0; i < 40; i++) {
        if (!WaitClear32(e, SDHCI_PRESENT_STATE, PS_CMD_INHIBIT | PS_DAT_INHIBIT, 10000)) break;
        W16(e, SDHCI_INT_STATUS, 0xFFFF);
        W16(e, SDHCI_ERR_STATUS, 0xFFFF);
        W16(e, SDHCI_BLOCK_SIZE, blk);
        W16(e, SDHCI_BLOCK_COUNT, 1);
        W32(e, SDHCI_ARGUMENT, 0);
        W16(e, SDHCI_TRANSFER_MODE, XM_READ);
        _ReadWriteBarrier();
        W16(e, SDHCI_COMMAND, (USHORT)((21 << 8) | F_R1 | CMD_DATA));
        for (t = 0; t < 50000; t += 10) {          /* 50 ms per tuning block */
            st = R16(e, SDHCI_INT_STATUS);
            if (st & INT_BUF_READ_READY) break;
            StorPortStallExecution(10);
        }
        W16(e, SDHCI_INT_STATUS, 0xFFFF);
        W16(e, SDHCI_ERR_STATUS, 0xFFFF);
        hc2 = R16(e, SDHCI_HOST_CONTROL2);
        if (!(hc2 & HC2_EXEC_TUNING)) { ok = (hc2 & HC2_TUNED_CLK) ? TRUE : FALSE; break; }
    }
    if (!ok) {
        LOG("tuning failed after %u blocks (hc2=0x%04x)", i + 1, R16(e, SDHCI_HOST_CONTROL2));
        W16(e, SDHCI_HOST_CONTROL2, R16(e, SDHCI_HOST_CONTROL2) & ~(HC2_EXEC_TUNING | HC2_TUNED_CLK));
    }
    Recover(e);
    W16(e, SDHCI_INT_SIGNAL, (e->Ready && !e->Polled) ? INT_XFER_COMPLETE : 0);
    W16(e, SDHCI_ERR_SIGNAL, (e->Ready && !e->Polled) ? 0x03FF : 0);
    return ok;
}

/* CMD6 without the CMD13 check - used where the status check has to wait
 * until the host has switched to the new timing (HS200). */
static BOOLEAN SwitchNoCheck(PEMMC_EXT e, UCHAR index, UCHAR value)
{
    ULONG r;
    ULONG arg = (3UL << 24) | ((ULONG)index << 16) | ((ULONG)value << 8);
    return SendCmd(e, 6, arg, F_R1B, 0, &r);
}

static ULONG CacheSizeKB(PEMMC_EXT e)
{
    return  (ULONG)e->ExtCsd[EXT_CSD_CACHE_SIZE]
         | ((ULONG)e->ExtCsd[EXT_CSD_CACHE_SIZE + 1] << 8)
         | ((ULONG)e->ExtCsd[EXT_CSD_CACHE_SIZE + 2] << 16)
         | ((ULONG)e->ExtCsd[EXT_CSD_CACHE_SIZE + 3] << 24);
}

static BOOLEAN CardInitTry(PEMMC_EXT e, ULONG mode)
{
    ULONG width = g_Modes[mode].width;
    UCHAR timing = g_Modes[mode].timing;
    ULONG resp[4], i, sec;
    UCHAR hc = 0;

    e->Ready = FALSE;
    e->CacheOn = FALSE;

    /* ---- controller ---- */
    if (!HcReset(e, RESET_ALL)) return FALSE;

    e->Caps    = R32(e, SDHCI_CAPABILITIES);
    e->Caps1   = R32(e, SDHCI_CAPABILITIES_1);
    e->Version = (UCHAR)(R16(e, SDHCI_HOST_VERSION) & 0xFF);
    e->BaseClockMHz = (e->Version >= 2) ? ((e->Caps >> 8) & 0xFF)
                                        : ((e->Caps >> 8) & 0x3F);
    if (e->BaseClockMHz == 0) e->BaseClockMHz = 200;   /* GLK default */

    SetPower(e);
    W16(e, SDHCI_HOST_CONTROL2, e->Use18V ? HC2_VDD180 : 0);   /* no UHS mode, no tuning */

    W8(e,  SDHCI_TIMEOUT_CONTROL, 0x0E);
    W16(e, SDHCI_INT_ENABLE, 0x003F);
    W16(e, SDHCI_ERR_ENABLE, 0x03FF);
    W16(e, SDHCI_INT_SIGNAL, 0);        /* polled: no interrupts */
    W16(e, SDHCI_ERR_SIGNAL, 0);
    W8(e,  SDHCI_HOST_CONTROL, 0);      /* 1-bit, normal speed */

    if (!SetClock(e, 400000)) return FALSE;
    StorPortStallExecution(2000);

    /* ---- card identification ---- */
    SendCmd(e, 0, 0, RSP_NONE, 0, NULL);            /* GO_IDLE */
    StorPortStallExecution(2000);

    for (i = 0; i < 100; i++) {                     /* SEND_OP_COND, ~1 s */
        if (!SendCmd(e, 1, 0x40FF8080, F_R3, 0, resp)) return FALSE;
        if (resp[0] & 0x80000000) break;
        StorPortStallExecution(10000);
    }
    if (i == 100) { LOG("CMD1: card never left busy (ocr=0x%08x)", resp[0]); return FALSE; }
    e->Ocr = resp[0];
    e->SectorMode = (resp[0] & 0x40000000) ? TRUE : FALSE;

    if (!SendCmd(e, 2, 0, F_R2, 0, resp)) return FALSE;        /* ALL_SEND_CID */
    e->Rca = 1;
    if (!SendCmd(e, 3, e->Rca << 16, F_R1, 0, resp)) return FALSE; /* SET_RCA */
    if (!SendCmd(e, 7, e->Rca << 16, F_R1B, 0, resp)) return FALSE; /* SELECT */

    if (!ReadExtCsd(e)) { LOG("EXT_CSD read failed"); return FALSE; }

    sec =  (ULONG)e->ExtCsd[EXT_CSD_SEC_COUNT]
        | ((ULONG)e->ExtCsd[EXT_CSD_SEC_COUNT + 1] << 8)
        | ((ULONG)e->ExtCsd[EXT_CSD_SEC_COUNT + 2] << 16)
        | ((ULONG)e->ExtCsd[EXT_CSD_SEC_COUNT + 3] << 24);
    if (timing == T_HS200 && (!(e->ExtCsd[EXT_CSD_CARD_TYPE] & CT_HS200_18) || !(e->Caps & CAP_8BIT) ||
                              !(e->Caps1 & CAP1_SDR104) || !e->Use18V || width != 8)) {
        LOG("HS200 not available (card_type=0x%02x caps1=0x%08x 1.8V=%u)",
            e->ExtCsd[EXT_CSD_CARD_TYPE], e->Caps1, e->Use18V);
        return FALSE;
    }
    if (timing == T_DDR52 && (!(e->ExtCsd[EXT_CSD_CARD_TYPE] & CT_DDR52) ||
                              !(e->Caps1 & CAP1_DDR50) || !(e->Caps & CAP_8BIT))) {
        LOG("DDR52 not available (card_type=0x%02x caps1=0x%08x)",
            e->ExtCsd[EXT_CSD_CARD_TYPE], e->Caps1);
        return FALSE;
    }
    if (!e->SectorMode || sec == 0) {
        LOG("byte-addressed (<2GB) eMMC not supported");
        return FALSE;
    }
    e->SectorCount = sec;

    LOG("ocr=0x%08x ext_csd_rev=%u card_type=0x%02x part_cfg=0x%02x sectors=%u",
        e->Ocr, e->ExtCsd[EXT_CSD_REV], e->ExtCsd[EXT_CSD_CARD_TYPE],
        e->ExtCsd[EXT_CSD_PART_CONFIG], sec);

    /* Make sure we are looking at the user area, not a boot partition */
    if (e->ExtCsd[EXT_CSD_PART_CONFIG] & 0x07) {
        if (!Switch(e, EXT_CSD_PART_CONFIG,
                    (UCHAR)(e->ExtCsd[EXT_CSD_PART_CONFIG] & ~0x07))) return FALSE;
    }

    /* ---- bus width ---- */
    if (width == 8 && !(e->Caps & CAP_8BIT)) width = 4;
    if (width == 8) {
        if (!Switch(e, EXT_CSD_BUS_WIDTH, 2)) return FALSE;
        hc |= HC_8BIT;
    } else if (width == 4) {
        if (!Switch(e, EXT_CSD_BUS_WIDTH, 1)) return FALSE;
        hc |= HC_4BIT;
    }
    W8(e, SDHCI_HOST_CONTROL, hc);
    e->Width = width;

    /* ---- timing ---- */
    if (timing == T_HS200) {
        /* JEDEC: 8-bit SDR bus set (above), then HS_TIMING=2, then the host
         * switches to HS200 timing and 200 MHz, tunes, and checks status */
        if (!SwitchNoCheck(e, EXT_CSD_HS_TIMING, 2)) return FALSE;
        hc |= HC_HIGH_SPEED;
        W8(e, SDHCI_HOST_CONTROL, hc);
        SetUhs(e, HC2_UHS_SDR104);
        if (!SetClock(e, 200000000)) return FALSE;
        if (!Tune(e)) return FALSE;
        if (!WaitTran(e)) return FALSE;
    } else if (timing == T_DDR52 || timing == T_HS52) {
        if (!(e->Caps & CAP_HIGH_SPEED) || !(e->ExtCsd[EXT_CSD_CARD_TYPE] & CT_HS52)) {
            LOG("52 MHz high speed not available");
            return FALSE;
        }
        if (!Switch(e, EXT_CSD_HS_TIMING, 1)) return FALSE;
        hc |= HC_HIGH_SPEED;
        W8(e, SDHCI_HOST_CONTROL, hc);
        if (!SetClock(e, 52000000)) return FALSE;
        if (!WaitTran(e)) return FALSE;
        if (timing == T_DDR52) {
            /* 8-bit DDR bus width, then the host switches to DDR timing */
            if (!Switch(e, EXT_CSD_BUS_WIDTH, 6)) return FALSE;
            SetUhs(e, HC2_UHS_DDR50);
            if (!SetClock(e, 52000000)) return FALSE;
            if (!WaitTran(e)) return FALSE;
        }
    } else {
        if (!SetClock(e, 25000000)) return FALSE;
        if (!WaitTran(e)) return FALSE;
    }

    /* the bus must really work in this mode: read EXT_CSD again */
    if (timing != T_LEGACY) {
        UCHAR rev = e->ExtCsd[EXT_CSD_REV];
        if (!ReadExtCsd(e) || e->ExtCsd[EXT_CSD_REV] != rev) {
            LOG("EXT_CSD read back failed in %s", g_Modes[mode].name);
            return FALSE;
        }
    }

    /* ---- write cache: on for normal use, off for crash dump / hibernation ---- */
    if (e->ExtCsd[EXT_CSD_REV] >= 6 && CacheSizeKB(e) > 0) {
        if (e->DumpMode || !e->CacheAllowed) {
            if (!Switch(e, EXT_CSD_CACHE_CTRL, 0)) LOG("could not turn the write cache off");
        } else if (Switch(e, EXT_CSD_CACHE_CTRL, 1)) {
            e->CacheOn = TRUE;
        } else {
            LOG("could not turn the write cache on - continuing without it");
        }
    }

    /* ---- select ADMA2 32-bit for data transfers ---- */
    hc = (UCHAR)((hc & ~HC_DMA_MASK) | HC_ADMA32);
    W8(e, SDHCI_HOST_CONTROL, hc);

    e->Width = width;
    e->HighSpeed = (hc & HC_HIGH_SPEED) ? TRUE : FALSE;
    e->Mode = mode;
    e->ErrCount = 0;
    e->Retune = FALSE;
    e->StepDown = FALSE;
    LOG("ready: %s, base clock %u MHz, host v%u, %I64u sectors, %s, write cache %s (%u KB)",
        g_Modes[mode].name, e->BaseClockMHz, e->Version + 1, e->SectorCount,
        e->Polled ? "polled" : "interrupts", e->CacheOn ? "on" : "off", CacheSizeKB(e));
    return TRUE;
}

/* Try the fastest configured mode first, fall back to safer ones. */
static BOOLEAN CardInit(PEMMC_EXT e)
{
    ULONG i;

    e->Ready = FALSE;
    e->Cur = NULL;
    for (i = e->ModeFirst; i < NMODES; i++) {
        if (g_Modes[i].width > EMMC7_BUS_WIDTH) continue;
        if (g_Modes[i].timing != T_LEGACY && !EMMC7_HIGH_SPEED) continue;
        if (CardInitTry(e, i)) {
            /* interrupts only for data transfers, and only now */
            W16(e, SDHCI_INT_STATUS, 0xFFFF);
            W16(e, SDHCI_ERR_STATUS, 0xFFFF);
            W16(e, SDHCI_INT_SIGNAL, e->Polled ? 0 : INT_XFER_COMPLETE);
            W16(e, SDHCI_ERR_SIGNAL, e->Polled ? 0 : 0x03FF);
            e->Ready = TRUE;
            return TRUE;
        }
        LOG("init in %s failed, trying a slower mode", g_Modes[i].name);
    }
    return FALSE;
}

/* Write the eMMC cache to flash (CMD6 FLUSH_CACHE). Only called with no
 * transfer in flight; interrupts are masked so the ISR stays out of it. */
static BOOLEAN FlushCache(PEMMC_EXT e)
{
    BOOLEAN ok;
    if (!e->CacheOn || !e->Ready) return TRUE;
    W16(e, SDHCI_INT_SIGNAL, 0);
    W16(e, SDHCI_ERR_SIGNAL, 0);
    ok = Switch(e, EXT_CSD_FLUSH_CACHE, 1);
    if (!ok) LOG("cache flush failed");
    W16(e, SDHCI_INT_STATUS, 0xFFFF);
    W16(e, SDHCI_ERR_STATUS, 0xFFFF);
    W16(e, SDHCI_INT_SIGNAL, e->Polled ? 0 : INT_XFER_COMPLETE);
    W16(e, SDHCI_ERR_SIGNAL, e->Polled ? 0 : 0x03FF);
    return ok;
}

/* Before a transfer: re-tune or step down to a slower mode if the ISR asked
 * for it. Runs at StartIo time with nothing in flight. */
static VOID Maintain(PEMMC_EXT e)
{
    if (e->StepDown) {
        ULONG next = e->Mode + 1;
        e->StepDown = FALSE;
        if (next < NMODES) {
            LOG("%u transfer errors in %s - switching to a slower mode", e->ErrCount, g_Modes[e->Mode].name);
            if (e->CacheOn) FlushCache(e);
            e->ModeFirst = next;
            if (!CardInit(e)) LOG("re-init FAILED");
        }
        return;
    }
    if (e->Retune) {
        e->Retune = FALSE;
        if (g_Modes[e->Mode].timing == T_HS200) {
            LOG("re-tuning");
            if (!Tune(e)) e->StepDown = TRUE;
        }
    }
}

static BOOLEAN BuildAdma(PEMMC_EXT e, PSCSI_REQUEST_BLOCK Srb, ULONG blocks)
{
    PSTOR_SCATTER_GATHER_LIST sg;
    ULONG n = 0, i, total = 0;

    sg = StorPortGetScatterGatherList(e, Srb);
    if (!sg) { LOG("no S/G list"); return FALSE; }

    for (i = 0; i < sg->NumberOfElements; i++) {
        ULONGLONG pa = (ULONGLONG)sg->List[i].PhysicalAddress.QuadPart;
        ULONG len = sg->List[i].Length;
        while (len) {
            ULONG chunk = (len > DESC_CHUNK) ? DESC_CHUNK : len;
            if (pa + chunk - 1 > 0xFFFFFFFFULL || (pa & 3) || n >= MAX_DESC) {
                LOG("bad S/G element pa=0x%I64x len=%u n=%u", pa, chunk, n);
                return FALSE;
            }
            e->Desc[n * 2]     = (chunk << 16) | ADMA_VALID | ADMA_TRAN;
            e->Desc[n * 2 + 1] = (ULONG)pa;
            n++; pa += chunk; len -= chunk; total += chunk;
        }
    }
    if (n == 0 || total != blocks * 512) {
        LOG("S/G total %u != %u blocks", total, blocks);
        return FALSE;
    }
    e->Desc[(n - 1) * 2] |= ADMA_END;
    _ReadWriteBarrier();
    return TRUE;
}

/* Program registers for a DMA data command. Does not wait. */
static BOOLEAN IssueXfer(PEMMC_EXT e, BOOLEAN write, ULONGLONG lba, ULONG blocks)
{
    USHORT xm;
    UCHAR idx;

    if (!WaitClear32(e, SDHCI_PRESENT_STATE, PS_CMD_INHIBIT | PS_DAT_INHIBIT, 100000)) {
        LOG("lines busy before transfer (state=0x%08x)", R32(e, SDHCI_PRESENT_STATE));
        Recover(e);
        return FALSE;
    }
    W16(e, SDHCI_INT_STATUS, 0xFFFF);
    W16(e, SDHCI_ERR_STATUS, 0xFFFF);
    W32(e, SDHCI_ADMA_ADDRESS, e->DescPhys);
    W32(e, SDHCI_ADMA_ADDRESS_HI, 0);
    W16(e, SDHCI_BLOCK_SIZE, 512);
    W16(e, SDHCI_BLOCK_COUNT, (USHORT)blocks);

    xm = XM_DMA | (write ? 0 : XM_READ);
    if (blocks > 1) {
        xm |= XM_BLK_CNT_EN | XM_AUTO_CMD12 | XM_MULTI;
        idx = write ? 25 : 18;
    } else {
        idx = write ? 24 : 17;
    }

    W32(e, SDHCI_ARGUMENT, (ULONG)lba);
    W16(e, SDHCI_TRANSFER_MODE, xm);
    _ReadWriteBarrier();
    W16(e, SDHCI_COMMAND, (USHORT)((idx << 8) | F_R1 | CMD_DATA));
    return TRUE;
}

/* Polled transfer: used in crash-dump / hibernate mode or without an IRQ. */
static BOOLEAN DmaXfer(PEMMC_EXT e, PSCSI_REQUEST_BLOCK Srb, BOOLEAN write,
                       ULONGLONG lba, ULONG blocks)
{
    ULONG t;

    if (!BuildAdma(e, Srb, blocks)) return FALSE;
    if (!IssueXfer(e, write, lba, blocks)) return FALSE;
    if (!WaitInt(e, INT_XFER_COMPLETE, write ? 5000000 : 2000000)) {
        LOG("%s lba=%I64u blocks=%u failed", write ? "write" : "read", lba, blocks);
        Recover(e);
        return FALSE;
    }
    if (write) {
        for (t = 0; t < 5000000; t += 10) {
            if (R32(e, SDHCI_PRESENT_STATE) & PS_DAT0_LEVEL) break;
            StorPortStallExecution(10);
        }
    }
    W16(e, SDHCI_INT_STATUS, 0xFFFF);
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* SCSI translation                                                    */
/* ------------------------------------------------------------------ */

static VOID Reply(PSCSI_REQUEST_BLOCK Srb, PUCHAR data, ULONG len)
{
    ULONG n = (len < Srb->DataTransferLength) ? len : Srb->DataTransferLength;
    if (n && Srb->DataBuffer) memcpy(Srb->DataBuffer, data, n);
    Srb->DataTransferLength = n;
    Srb->SrbStatus = SRB_STATUS_SUCCESS;
}

static VOID Sense(PSCSI_REQUEST_BLOCK Srb, UCHAR key, UCHAR asc, UCHAR ascq)
{
    Srb->ScsiStatus = 0x02;  /* CHECK CONDITION */
    Srb->DataTransferLength = 0;
    if (Srb->SenseInfoBuffer && Srb->SenseInfoBufferLength >= 18) {
        PUCHAR s = (PUCHAR)Srb->SenseInfoBuffer;
        Zero(s, 18);
        s[0] = 0x70; s[2] = key; s[7] = 10; s[12] = asc; s[13] = ascq;
        Srb->SrbStatus = SRB_STATUS_ERROR | SRB_STATUS_AUTOSENSE_VALID;
    } else {
        Srb->SrbStatus = SRB_STATUS_ERROR;
    }
}

/* Returns TRUE if the request is now in flight (the ISR will complete it).
 * After that the caller must not touch Srb again. */
static BOOLEAN DoReadWrite(PEMMC_EXT e, PSCSI_REQUEST_BLOCK Srb, BOOLEAN write,
                           ULONGLONG lba, ULONG blocks)
{
    if (blocks == 0) {
        Srb->DataTransferLength = 0;
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        return FALSE;
    }
    if (lba + blocks > e->SectorCount || blocks > 0xFFFF) {
        Sense(Srb, 0x05, 0x21, 0x00);           /* LBA out of range */
        return FALSE;
    }
    if ((ULONGLONG)blocks * 512 != Srb->DataTransferLength) {
        LOG("length mismatch: %u blocks vs %u bytes", blocks, Srb->DataTransferLength);
        Sense(Srb, 0x05, 0x24, 0x00);
        return FALSE;
    }
    if (write && EMMC7_READ_ONLY) {
        Sense(Srb, 0x07, 0x27, 0x00);           /* write protected */
        return FALSE;
    }
    if ((e->Retune || e->StepDown) && !e->Cur) Maintain(e);
    if (!e->Ready) {
        Sense(Srb, 0x02, 0x04, 0x00);           /* not ready */
        return FALSE;
    }
    if (e->Polled) {
        if (!DmaXfer(e, Srb, write, lba, blocks)) {
            e->ErrCount++;
            if (g_Modes[e->Mode].timing == T_HS200) e->Retune = TRUE;
            if (e->ErrCount >= 3 && e->Mode + 1 < NMODES) e->StepDown = TRUE;
            Sense(Srb, 0x03, write ? 0x0C : 0x11, 0x00);  /* medium error */
            return FALSE;
        }
        if (write && e->CacheOn && Srb->Cdb[0] != OP_WRITE6 && (Srb->Cdb[1] & 0x08) &&
            !Switch(e, EXT_CSD_FLUSH_CACHE, 1)) {
            Sense(Srb, 0x03, 0x0C, 0x00);
            return FALSE;
        }
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        return FALSE;
    }

    /* Write-through (FUA) with the cache on: write and flush before
     * completing, so file system journals really are on flash. Polled, with
     * interrupts masked; these writes are small and infrequent. */
    if (write && e->CacheOn && Srb->Cdb[0] != OP_WRITE6 && (Srb->Cdb[1] & 0x08)) {
        BOOLEAN ok;
        if (e->Cur) { Srb->SrbStatus = SRB_STATUS_BUSY; return FALSE; }
        W16(e, SDHCI_INT_SIGNAL, 0);
        W16(e, SDHCI_ERR_SIGNAL, 0);
        ok = DmaXfer(e, Srb, write, lba, blocks);
        if (ok) ok = Switch(e, EXT_CSD_FLUSH_CACHE, 1);
        W16(e, SDHCI_INT_STATUS, 0xFFFF);
        W16(e, SDHCI_ERR_STATUS, 0xFFFF);
        W16(e, SDHCI_INT_SIGNAL, INT_XFER_COMPLETE);
        W16(e, SDHCI_ERR_SIGNAL, 0x03FF);
        if (!ok) {
            e->ErrCount++;
            if (e->ErrCount >= 3 && e->Mode + 1 < NMODES) e->StepDown = TRUE;
            Sense(Srb, 0x03, 0x0C, 0x00);
            return FALSE;
        }
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        return FALSE;
    }

    /* Interrupt mode: start the transfer and return; the ISR completes it. */
    if (e->Cur) {
        Srb->SrbStatus = SRB_STATUS_BUSY;      /* Storport will retry */
        return FALSE;
    }
    if (!BuildAdma(e, Srb, blocks)) {
        Sense(Srb, 0x03, write ? 0x0C : 0x11, 0x00);
        return FALSE;
    }
    Srb->SrbStatus = SRB_STATUS_PENDING;       /* set BEFORE the hardware can finish */
    e->Cur = Srb;
    StorPortBusy(e, 1);                        /* hold new I/O until this one ends */
    if (!IssueXfer(e, write, lba, blocks)) {
        e->Cur = NULL;
        Sense(Srb, 0x03, write ? 0x0C : 0x11, 0x00);
        return FALSE;
    }
    return TRUE;                               /* Srb now belongs to the ISR */
}

static BOOLEAN ExecuteScsi(PEMMC_EXT e, PSCSI_REQUEST_BLOCK Srb)
{
    PUCHAR c = Srb->Cdb;
    UCHAR buf[64];
    ULONGLONG lba, last;
    ULONG blocks, n, i;
    UCHAR wp = EMMC7_READ_ONLY ? 0x80 : 0x00;

    Zero(buf, sizeof(buf));

    switch (c[0]) {
    case OP_TEST_UNIT_READY:
    case OP_START_STOP:
    case OP_MEDIUM_REMOVAL:
    case OP_SYNC_CACHE10:
    case OP_SYNC_CACHE16:
        if (!FlushCache(e)) { Sense(Srb, 0x03, 0x0C, 0x00); return FALSE; }
        Srb->DataTransferLength = 0;
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        return FALSE;

    case OP_VERIFY10:
    case OP_VERIFY16:
    case OP_MODE_SELECT6:
    case OP_MODE_SELECT10:
        Srb->DataTransferLength = 0;
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        return FALSE;

    case OP_INQUIRY:
        if (c[1] & 1) {
            if (c[2] == 0x00) {
                buf[3] = 2; buf[4] = 0x00; buf[5] = 0x80;
                Reply(Srb, buf, 6);
            } else if (c[2] == 0x80) {
                buf[1] = 0x80; buf[3] = 8;
                CopyPad(buf + 4, "EMMC7SN1", 8);
                Reply(Srb, buf, 12);
            } else {
                Sense(Srb, 0x05, 0x24, 0x00);
            }
            return FALSE;
        }
        buf[0] = 0x00;          /* direct-access block device */
        buf[1] = 0x00;          /* NOT removable (Win7 setup needs this) */
        buf[2] = 0x05;
        buf[3] = 0x02;
        buf[4] = 31;
        CopyPad(buf + 8,  "EMMC7", 8);
        CopyPad(buf + 16, "Gemini Lake eMMC", 16);
        CopyPad(buf + 32, "3.0", 4);
        Reply(Srb, buf, 36);
        return FALSE;

    case OP_READ_CAPACITY10:
        last = e->SectorCount - 1;
        if (last > 0xFFFFFFFFULL) last = 0xFFFFFFFFULL;
        buf[0] = (UCHAR)(last >> 24); buf[1] = (UCHAR)(last >> 16);
        buf[2] = (UCHAR)(last >> 8);  buf[3] = (UCHAR)last;
        buf[6] = 0x02;          /* 512-byte blocks */
        Reply(Srb, buf, 8);
        return FALSE;

    case OP_SERVICE_ACTION_IN16:
        if ((c[1] & 0x1F) != 0x10) { Sense(Srb, 0x05, 0x20, 0x00); return FALSE; }
        last = e->SectorCount - 1;
        for (i = 0; i < 8; i++) buf[i] = (UCHAR)(last >> (56 - 8 * i));
        buf[10] = 0x02;
        Reply(Srb, buf, 32);
        return FALSE;

    case OP_MODE_SENSE6:
    case OP_MODE_SENSE10: {
        UCHAR page = c[2] & 0x3F;
        ULONG hdr = (c[0] == OP_MODE_SENSE6) ? 4 : 8;
        if (page != 0x08 && page != 0x3F) { Sense(Srb, 0x05, 0x24, 0x00); return FALSE; }
        n = hdr;
        buf[n] = 0x08; buf[n + 1] = 0x12;       /* caching page */
        if (e->CacheOn) buf[n + 2] = 0x04;      /* WCE: Windows sends SYNCHRONIZE CACHE */
        n += 20;
        if (hdr == 4) { buf[0] = (UCHAR)(n - 1); buf[2] = wp; }
        else          { buf[0] = (UCHAR)((n - 2) >> 8); buf[1] = (UCHAR)(n - 2); buf[3] = wp; }
        Reply(Srb, buf, n);
        return FALSE;
    }

    case OP_REPORT_LUNS:
        buf[3] = 8;
        Reply(Srb, buf, 16);
        return FALSE;

    case OP_READ6:
    case OP_WRITE6:
        lba = ((ULONGLONG)(c[1] & 0x1F) << 16) | ((ULONGLONG)c[2] << 8) | c[3];
        blocks = c[4] ? c[4] : 256;
        return DoReadWrite(e, Srb, c[0] == OP_WRITE6, lba, blocks);

    case OP_READ10:
    case OP_WRITE10:
        lba = ((ULONGLONG)c[2] << 24) | ((ULONGLONG)c[3] << 16) |
              ((ULONGLONG)c[4] << 8)  |  (ULONGLONG)c[5];
        blocks = ((ULONG)c[7] << 8) | c[8];
        return DoReadWrite(e, Srb, c[0] == OP_WRITE10, lba, blocks);

    case OP_READ12:
    case OP_WRITE12:
        lba = ((ULONGLONG)c[2] << 24) | ((ULONGLONG)c[3] << 16) |
              ((ULONGLONG)c[4] << 8)  |  (ULONGLONG)c[5];
        blocks = ((ULONG)c[6] << 24) | ((ULONG)c[7] << 16) | ((ULONG)c[8] << 8) | c[9];
        return DoReadWrite(e, Srb, c[0] == OP_WRITE12, lba, blocks);

    case OP_READ16:
    case OP_WRITE16:
        lba = 0;
        for (i = 2; i <= 9; i++) lba = (lba << 8) | c[i];
        blocks = ((ULONG)c[10] << 24) | ((ULONG)c[11] << 16) | ((ULONG)c[12] << 8) | c[13];
        return DoReadWrite(e, Srb, c[0] == OP_WRITE16, lba, blocks);

    default:
        Sense(Srb, 0x05, 0x20, 0x00);           /* invalid opcode */
        return FALSE;
    }
}

/* ------------------------------------------------------------------ */
/* Storport entry points                                               */
/* ------------------------------------------------------------------ */

static ULONG Emmc7FindAdapter(PVOID ext, PVOID HwContext, PVOID BusInfo,
                              PCHAR ArgString, PPORT_CONFIGURATION_INFORMATION ci,
                              PBOOLEAN Again)
{
    PEMMC_EXT e = (PEMMC_EXT)ext;
    PACCESS_RANGE r = NULL;
    ULONG i, len, cfg[2];
    USHORT cmd, hc2;
    UCHAR pwr;
    PVOID unc;
    STOR_PHYSICAL_ADDRESS pa;

    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(BusInfo);

    LOG("FindAdapter: bus type %u, %u access ranges, irq level %u vector %u",
        (ULONG)ci->AdapterInterfaceType, ci->NumberOfAccessRanges,
        ci->BusInterruptLevel, ci->BusInterruptVector);

    /* Crash-dump / hibernate path: Storport passes "dump=1" here */
    e->DumpMode = FALSE;
    if (ArgString) {
        PCHAR a = ArgString;
        for (; *a; a++)
            if ((a[0] | 0x20) == 'd' && (a[1] | 0x20) == 'u' &&
                (a[2] | 0x20) == 'm' && (a[3] | 0x20) == 'p') { e->DumpMode = TRUE; break; }
    }
    e->Polled = EMMC7_FORCE_POLLED || e->DumpMode ||
                (ci->BusInterruptLevel == 0 && ci->BusInterruptVector == 0);

    /* Registry: Services\emmc7\Parameters\Device  DriverParameter (REG_SZ)
     *   mode=hs200 | ddr52 | hs52 | legacy   fastest mode to try (default hs200)
     *   cache=0                              leave the eMMC write cache off */
    e->ModeFirst = 0;
    e->CacheAllowed = TRUE;
    if (ArgString) {
        PCHAR a = ArgString;
        for (; *a; a++) {
            if ((a[0] | 0x20) == 'm' && (a[1] | 0x20) == 'o' && (a[2] | 0x20) == 'd' &&
                (a[3] | 0x20) == 'e' && a[4] == '=') {
                PCHAR v = a + 5;
                if      ((v[0] | 0x20) == 'h' && (v[1] | 0x20) == 's' && v[2] == '2') e->ModeFirst = 0;
                else if ((v[0] | 0x20) == 'd' && (v[1] | 0x20) == 'd')                e->ModeFirst = 1;
                else if ((v[0] | 0x20) == 'h' && (v[1] | 0x20) == 's' && v[2] == '5') e->ModeFirst = 2;
                else if ((v[0] | 0x20) == 'l')                                         e->ModeFirst = 4;
            }
            if ((a[0] | 0x20) == 'c' && (a[1] | 0x20) == 'a' && (a[2] | 0x20) == 'c' &&
                (a[3] | 0x20) == 'h' && (a[4] | 0x20) == 'e' && a[5] == '=' && a[6] == '0')
                e->CacheAllowed = FALSE;
        }
    }
    /* crash dump / hibernation: proven 52 MHz SDR mode, no tuning */
    if (e->DumpMode && e->ModeFirst < 2) e->ModeFirst = 2;

    for (i = 0; i < ci->NumberOfAccessRanges; i++) {
        if ((*ci->AccessRanges)[i].RangeInMemory &&
            (*ci->AccessRanges)[i].RangeLength >= 0x100) {
            r = &(*ci->AccessRanges)[i];
            break;
        }
    }
    if (!r) { LOG("no MMIO BAR"); return SP_RETURN_NOT_FOUND; }

    e->Regs = (PUCHAR)StorPortGetDeviceBase(e, ci->AdapterInterfaceType,
                                            ci->SystemIoBusNumber, r->RangeStart,
                                            r->RangeLength, FALSE);
    if (!e->Regs) { LOG("could not map BAR"); return SP_RETURN_ERROR; }
    e->BusNumber  = ci->SystemIoBusNumber;
    e->SlotNumber = ci->SlotNumber;

    /* PCI only: make sure memory decode + bus mastering are on.
     * ACPI-enumerated controllers have no PCI config space; ACPI powers them. */
    if (ci->AdapterInterfaceType == PCIBus &&
        StorPortGetBusData(e, PCIConfiguration, e->BusNumber, e->SlotNumber,
                           cfg, sizeof(cfg)) >= sizeof(cfg)) {
        cmd = (USHORT)(cfg[1] & 0xFFFF);
        LOG("PCI %04x:%04x cmd=0x%04x", cfg[0] & 0xFFFF, cfg[0] >> 16, cmd);
        if ((cmd & 0x06) != 0x06) {
            cmd |= 0x06;
            StorPortSetBusDataByOffset(e, PCIConfiguration, e->BusNumber,
                                       e->SlotNumber, &cmd, 4, sizeof(cmd));
        }
    }

    ci->MaximumTransferLength       = MAX_XFER;
    ci->NumberOfPhysicalBreaks      = MAX_XFER / 4096 + 1;
    ci->AlignmentMask               = 3;
    ci->ScatterGather               = TRUE;
    ci->Master                      = TRUE;
    ci->CachesData                  = TRUE;     /* sends flush / shutdown requests */
    ci->Dma32BitAddresses           = TRUE;
    ci->NumberOfBuses               = 1;
    ci->MaximumNumberOfTargets      = 1;
    ci->MaximumNumberOfLogicalUnits = 1;
    ci->InitiatorBusId[0]           = 1;
    ci->MapBuffers                  = STOR_MAP_NON_READ_WRITE_BUFFERS;
    ci->SynchronizationModel        = StorSynchronizeFullDuplex;

    unc = StorPortGetUncachedExtension(e, ci, UNCACHED_SIZE);
    if (!unc) { LOG("no uncached extension"); return SP_RETURN_ERROR; }
    len = UNCACHED_SIZE;
    pa = StorPortGetPhysicalAddress(e, NULL, unc, &len);
    if (pa.HighPart != 0) { LOG("descriptor table above 4 GB"); return SP_RETURN_ERROR; }
    e->Desc     = (PULONG)unc;
    e->DescPhys = pa.LowPart;

    /* Remember what the firmware chose for voltage before we reset */
    pwr = R8(e, SDHCI_POWER_CONTROL);
    hc2 = R16(e, SDHCI_HOST_CONTROL2);
    e->Caps = R32(e, SDHCI_CAPABILITIES);
    if ((pwr & PWR_ON) && (pwr & 0x0E))      e->PowerBits = pwr & 0x0E;
    else if (e->Caps & CAP_VDD330)           e->PowerBits = PWR_330;
    else if (e->Caps & CAP_VDD300)           e->PowerBits = PWR_300;
    else                                     e->PowerBits = PWR_180;
    e->Use18V = (hc2 & HC2_VDD180) ? TRUE : FALSE;

    LOG("caps=0x%08x caps1=0x%08x ver=0x%04x fw_power=0x%02x fw_hc2=0x%04x mode_first=%u cache=%u",
        e->Caps, R32(e, SDHCI_CAPABILITIES_1), R16(e, SDHCI_HOST_VERSION), pwr, hc2,
        e->ModeFirst, e->CacheAllowed);

    if (!CardInit(e))
        LOG("card init FAILED - adapter loaded but no disk will appear");

    *Again = FALSE;
    return SP_RETURN_FOUND;
}

static BOOLEAN Emmc7Initialize(PVOID ext)
{
    UNREFERENCED_PARAMETER(ext);
    return TRUE;
}

static BOOLEAN Emmc7Interrupt(PVOID ext)
{
    PEMMC_EXT e = (PEMMC_EXT)ext;
    PSCSI_REQUEST_BLOCK srb;
    USHORT st, err;

    if (!e->Regs || e->Polled) return FALSE;
    st = R16(e, SDHCI_INT_STATUS);
    if (st == 0xFFFF || !(st & (INT_XFER_COMPLETE | INT_ERROR)))
        return FALSE;                          /* not ours (shared line) */
    if (st & INT_RETUNE) e->Retune = TRUE;

    e->IntCount++;
    srb = e->Cur;
    if (st & INT_ERROR) {
        err = R16(e, SDHCI_ERR_STATUS);
        LOG("transfer error: status=0x%04x err=0x%04x adma=0x%02x",
            st, err, R8(e, SDHCI_ADMA_ERROR));
        Recover(e);
        e->ErrCount++;
        if (g_Modes[e->Mode].timing == T_HS200) e->Retune = TRUE;
        if (e->ErrCount >= 3 && e->Mode + 1 < NMODES) e->StepDown = TRUE;
        if (srb) {
            BOOLEAN wr = (srb->Cdb[0] == OP_WRITE6 || srb->Cdb[0] == OP_WRITE10 ||
                          srb->Cdb[0] == OP_WRITE12 || srb->Cdb[0] == OP_WRITE16);
            Sense(srb, 0x03, wr ? 0x0C : 0x11, 0x00);
        }
    } else {
        W16(e, SDHCI_INT_STATUS, 0xFFFF);
        if (srb) srb->SrbStatus = SRB_STATUS_SUCCESS;
    }

    if (srb) {
        e->Cur = NULL;
        StorPortNotification(RequestComplete, e, srb);
    }
    return TRUE;
}

static BOOLEAN Emmc7StartIo(PVOID ext, PSCSI_REQUEST_BLOCK Srb)
{
    PEMMC_EXT e = (PEMMC_EXT)ext;

    switch (Srb->Function) {
    case SRB_FUNCTION_EXECUTE_SCSI:
        if (Srb->PathId || Srb->TargetId || Srb->Lun || !e->Ready)
            Srb->SrbStatus = SRB_STATUS_NO_DEVICE;
        else if (ExecuteScsi(e, Srb))
            return TRUE;                /* in flight: ISR completes it */
        break;

    case SRB_FUNCTION_FLUSH:
    case SRB_FUNCTION_SHUTDOWN:
        Srb->SrbStatus = (e->Cur || FlushCache(e)) ? SRB_STATUS_SUCCESS : SRB_STATUS_ERROR;
        break;

    case SRB_FUNCTION_RESET_BUS:
    case SRB_FUNCTION_RESET_DEVICE:
    case SRB_FUNCTION_RESET_LOGICAL_UNIT:
    case SRB_FUNCTION_PNP:
    case SRB_FUNCTION_POWER:
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        break;

    default:
        Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
        break;
    }

    StorPortNotification(RequestComplete, e, Srb);
    return TRUE;
}

static BOOLEAN Emmc7ResetBus(PVOID ext, ULONG PathId)
{
    PEMMC_EXT e = (PEMMC_EXT)ext;
    LOG("bus reset requested (transfer in flight: %s, interrupts seen: %u)",
        e->Cur ? "yes" : "no", e->IntCount);
    /* A transfer timed out and no interrupt has ever arrived: the IRQ is not
     * reaching us. Fall back to polled mode for good instead of hanging. */
    if (e->Cur && !e->Polled && e->IntCount == 0) {
        LOG("no interrupts received - switching to polled mode");
        e->Polled = TRUE;
    }
    W16(e, SDHCI_INT_SIGNAL, 0);
    W16(e, SDHCI_ERR_SIGNAL, 0);
    e->Cur = NULL;
    Recover(e);
    W16(e, SDHCI_INT_SIGNAL, e->Polled ? 0 : INT_XFER_COMPLETE);
    W16(e, SDHCI_ERR_SIGNAL, e->Polled ? 0 : 0x03FF);
    /* completes every outstanding request, including the one in flight */
    StorPortCompleteRequest(e, (UCHAR)PathId, SP_UNTAGGED, SP_UNTAGGED,
                            SRB_STATUS_BUS_RESET);
    return TRUE;
}

static SCSI_ADAPTER_CONTROL_STATUS Emmc7AdapterControl(PVOID ext,
                                    SCSI_ADAPTER_CONTROL_TYPE type, PVOID p)
{
    PEMMC_EXT e = (PEMMC_EXT)ext;

    switch (type) {
    case ScsiQuerySupportedControlTypes: {
        PSCSI_SUPPORTED_CONTROL_TYPE_LIST l = (PSCSI_SUPPORTED_CONTROL_TYPE_LIST)p;
        if (l->MaxControlType > ScsiQuerySupportedControlTypes)
            l->SupportedTypeList[ScsiQuerySupportedControlTypes] = TRUE;
        if (l->MaxControlType > ScsiStopAdapter)
            l->SupportedTypeList[ScsiStopAdapter] = TRUE;
        if (l->MaxControlType > ScsiRestartAdapter)
            l->SupportedTypeList[ScsiRestartAdapter] = TRUE;
        return ScsiAdapterControlSuccess;
    }
    case ScsiStopAdapter:
        FlushCache(e);                          /* sleep / hibernate / removal */
        e->Ready = FALSE;
        W16(e, SDHCI_INT_SIGNAL, 0);
        W16(e, SDHCI_ERR_SIGNAL, 0);
        W16(e, SDHCI_CLOCK_CONTROL, 0);
        return ScsiAdapterControlSuccess;

    case ScsiRestartAdapter:
        /* After sleep/hibernate the card has lost power: redo everything */
        return CardInit(e) ? ScsiAdapterControlSuccess : ScsiAdapterControlUnsuccessful;

    default:
        return ScsiAdapterControlUnsuccessful;
    }
}

ULONG DriverEntry(PVOID DriverObject, PVOID RegistryPath);

/* Absolute pointer -> guarantees the image carries a .reloc section,
 * which the kernel loader needs to relocate us safely. */
static PVOID volatile g_RelocAnchor = (PVOID)&DriverEntry;

ULONG DriverEntry(PVOID DriverObject, PVOID RegistryPath)
{
    HW_INITIALIZATION_DATA h;

    if (g_RelocAnchor == NULL) return 0xC0000001;
    Zero(&h, sizeof(h));
    h.HwInitializationDataSize = sizeof(h);
    h.AdapterInterfaceType     = PCIBus;
    h.HwInitialize             = Emmc7Initialize;
    h.HwStartIo                = Emmc7StartIo;
    h.HwInterrupt              = Emmc7Interrupt;
    h.HwFindAdapter            = Emmc7FindAdapter;
    h.HwResetBus               = Emmc7ResetBus;
    h.HwAdapterControl         = Emmc7AdapterControl;
    h.DeviceExtensionSize      = sizeof(EMMC_EXT);
    h.NumberOfAccessRanges     = 2;
    h.NeedPhysicalAddresses    = TRUE;
    h.TaggedQueuing            = FALSE;
    h.AutoRequestSense         = TRUE;
    h.MultipleRequestPerLu     = FALSE;
    h.MapBuffers               = STOR_MAP_NON_READ_WRITE_BUFFERS;

    LOG("DriverEntry (v3.0, %s)", EMMC7_READ_ONLY ? "READ-ONLY" : "read/write");
    {
        /* PCI controllers, then ACPI-enumerated ones: Storport picks the
         * registration whose bus type matches the device. */
        static const ULONG types[] = { 5 /* PCIBus */, 0 /* Internal */, 17 /* ACPIBus */ };
        ULONG st, first = 0xC0000001, i;
        for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
            h.AdapterInterfaceType = (INTERFACE_TYPE)types[i];
            st = StorPortInitialize(DriverObject, RegistryPath, &h, NULL);
            LOG("StorPortInitialize bus type %u: 0x%08x", types[i], st);
            if (i == 0) first = st;
            else if (st == 0 && first != 0) first = 0;
        }
        return first;
    }
}
