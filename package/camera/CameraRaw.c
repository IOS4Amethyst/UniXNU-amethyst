// SPDX-License-Identifier: BSD-2-Clause-Patent
// Register facts: cam_tfe_csid665.h, cam_tfe665.h, tpg_hw_v_1_3_1.h, cpastop_v665_100.h and the order of the code that uses them.
#include "CameraRaw.h"
enum {  // CSID
    CsidReset = 0x10, CsidRx = 0x20, CsidPix = 0x30, CsidRdi = 0x40, CsidPpp = 0xa0, CsidTop = 0x70, Status = 0, Mask = 4, Clear = 8,
    CsidIrqCmd = 0x80, RxCfg0 = 0x100, RxCfg1 = 0x104, RdiCfg0 = 0x300, RdiCfg1 = 0x304, RdiCtrl = 0x308, RdiMeasured = 0x378, RdiErrors = 0x3b0,
};
enum {  // TFE
    TfeVersion = 0x1800, TfeReset = 0x1814, TfeUpdate = 0x182c, TfeIrqCmd = 0x1830, TfeMask = 0x1834, TfeClear = 0x1840, TfeStatus = 0x184c,
    RdiModule = 0x1e60, RdiEpoch = 0x1e70, BusVersion = 0x3000, BusMask = 0x3018, BusClear = 0x3020, BusStatus = 0x3028, BusCmd = 0x3030,
    BusOverflowClear = 0x3060, BusViolation = 0x3064, BusOverflow = 0x3068, Writer = 0x3900,     // client 7, RDI 0
    WAddress = 4, WIncrement = 8, WSize = 0xc, WOffset = 0x10, WStride = 0x14, WPacker = 0x18, WLimit = 0x1c, WIrqPeriod = 0x30, WIrqPattern = 0x34,
    WDropPeriod = 0x38, WDropPattern = 0x3c, WLastAddress = 0x68,
};
enum {  // test generator
    TpgVersion = 0, TpgCtrl = 0x64, TpgVc = 0x68, TpgSeed = 0x6c, TpgHbi = 0x70, TpgVbi = 0x74, TpgBars = 0x78, TpgSize = 0x7c, TpgType = 0x80,
    TpgPattern = 0x84, TpgThrottle = 0x1cc, TpgIrqMask = 0x1e4, TpgIrqClear = 0x1e8, TpgIrqCmd = 0x1f0, TpgClear = 0x1f4,
};
enum {
    Raw8 = 0x2a, AsIs = 0xf, TpgPhy = 3,            // CSI data type, "no decoding", the receiver's input for generator 0
    RxErrors = 0x01fff800 & ~(1u << 14) & ~(1u << 22), PathErrors = 1u << 2 | 7u << 13,
    Done = 1u << (8 + 5),                           // composite group 5: RDI 0's picture is in memory
    BusErrors = 0xd0000000u, TopErrors = 1u << 9 | 1u << 17, ViolationErrors = 1u << 2,
};
typedef const struct CameraIo Io;
static uint32_t rd(Io *io, uint32_t o) {return io->read(io->context, o);}
static void wr(Io *io, uint32_t o, uint32_t v) {io->write(io->context, o, v);}
static void tfe(Io *io, uint32_t o, uint32_t v) {wr(io, CameraTfe0 + o, v);}
static void tpg(Io *io, uint32_t o, uint32_t v) {wr(io, CameraTpg0 + o, v);}
static bool wait(Io *io, uint32_t o, uint32_t mask, unsigned ms) {
    for (unsigned i = 0; i < ms * 20; ++i) {
        if (rd(io, o) & mask) return true;
        io->delay_us(io->context, 50);
    }
    return (rd(io, o) & mask) != 0;
}
void camera_versions(Io *io, struct CameraVersions *v) {
    v->cpas = rd(io, CameraCpas);
    v->csid = rd(io, CameraTfe0);
    v->tfe = rd(io, CameraTfe0 + TfeVersion);
    v->bus = rd(io, CameraTfe0 + BusVersion);
    v->tpg = rd(io, CameraTpg0 + TpgVersion);
}
static void tpg_reset(Io *io) {
    tpg(io, TpgCtrl, 0);
    tpg(io, TpgIrqMask, 0);
    tpg(io, TpgIrqClear, 1);
    tpg(io, TpgIrqCmd, 1);
    tpg(io, TpgClear, 1);
}
static void csid_quiet(Io *io) {
    static const uint32_t groups[] = {CsidTop, CsidRx, CsidPix, CsidPpp, CsidRdi, CsidRdi + 0x10, CsidRdi + 0x20};
    for (unsigned i = 0; i < sizeof groups / sizeof groups[0]; ++i) {tfe(io, groups[i] + Mask, 0); tfe(io, groups[i] + Clear, ~0u);}
    tfe(io, CsidIrqCmd, 1);
}
static bool csid_reset(Io *io) {
    csid_quiet(io);
    tfe(io, RxCfg1, 0x80);
    tfe(io, CsidReset, 0x1e);                       // the hardware, then its registers
    if (!wait(io, CameraTfe0 + CsidTop, 1, 10)) return false;
    tfe(io, CsidTop + Clear, 1);
    tfe(io, CsidIrqCmd, 1);
    tfe(io, CsidReset, 1);
    if (!wait(io, CameraTfe0 + CsidTop, 1, 10)) return false;
    csid_quiet(io);
    return true;
}
static void tfe_quiet(Io *io) {
    for (unsigned i = 0; i < 3; ++i) {tfe(io, TfeMask + 4 * i, 0); tfe(io, TfeClear + 4 * i, ~0u);}
    tfe(io, TfeIrqCmd, 1);
    for (unsigned i = 0; i < 2; ++i) {tfe(io, BusMask + 4 * i, 0); tfe(io, BusClear + 4 * i, ~0u);}
    tfe(io, BusCmd, 1);
}
static bool tfe_reset(Io *io) {
    tfe_quiet(io);
    tfe(io, TfeMask, 1);                            // "reset done" only shows when it is asked for; no interrupt line is attached
    tfe(io, TfeReset, 1);
    const bool ok = wait(io, CameraTfe0 + TfeStatus, 1, 10);
    tfe_quiet(io);
    return ok;
}
static void stop(Io *io) {
    tpg_reset(io);
    tfe(io, RdiCtrl, 0);
    tfe(io, Writer, 0);
    tfe(io, RdiModule, 0);
    tfe(io, TfeUpdate, 2);
    io->delay_us(io->context, 1000);                // what is on its way to memory arrives before the buffer goes
    tfe(io, RdiCfg0, 0);
}
bool camera_raw_capture(Io *io, uint32_t address, uint32_t width, uint32_t height, struct CameraRawResult *r) {
    *r = (struct CameraRawResult){0};
    if (!width || !height || width > 4096 || height > 4096 || (width & 15) || (address & 15)) {r->step = CameraRawSize; return false;}
    tpg_reset(io);
    if (!csid_reset(io)) {r->step = CameraRawCsidReset; r->top[0] = rd(io, CameraTfe0 + CsidTop); return false;}
    if (!tfe_reset(io)) {r->step = CameraRawTfeReset; r->top[0] = rd(io, CameraTfe0 + TfeStatus); return false;}
    // The writer: rows of 16-byte words.
    tfe(io, BusOverflowClear, 1);
    tfe(io, BusOverflowClear, 0);
    tfe(io, BusMask, Done | BusErrors);
    tfe(io, Writer + WLimit, 0);
    tfe(io, Writer + WSize, height << 16 | width / 16);
    tfe(io, Writer + WOffset, 0);
    tfe(io, Writer + WStride, width);
    tfe(io, Writer + WPacker, 0);
    tfe(io, Writer + WDropPeriod, 0);               // no picture is dropped, every one is reported
    tfe(io, Writer + WDropPattern, 1);
    tfe(io, Writer + WIrqPeriod, 0);
    tfe(io, Writer + WIrqPattern, 1);
    tfe(io, Writer + WAddress, address);
    tfe(io, Writer + WIncrement, width * height);
    tfe(io, Writer, 1);
    tfe(io, RdiModule, 1);
    tfe(io, RdiEpoch, 0x00140014);
    tfe(io, TfeUpdate, 2);
    // The receiver: four lanes in order, from the generator.
    tfe(io, RxCfg0, 3 | 0x3210u << 4 | TpgPhy << 20);
    wr(io, CameraCpas + 0x1c, rd(io, CameraCpas + 0x1c) | 1);
    tfe(io, RxCfg1, 1 | 1u << 2 | 1u << 6);
    tfe(io, RdiCfg0, Raw8 << 16 | AsIs << 12 | 1u << 2 | 1);
    tfe(io, RdiCfg1, 2);
    tfe(io, RdiErrors, 9);
    tfe(io, RdiCtrl, 0);
    tfe(io, RdiCfg0, 1u << 31 | Raw8 << 16 | AsIs << 12 | 1u << 2 | 1);
    tfe(io, RdiCtrl, 1);                            // from the next picture's start
    // The generator: colour bars. The gaps are generous, nothing here needs speed.
    tpg(io, TpgBars, 0);
    tpg(io, TpgHbi, 1000);
    tpg(io, TpgVbi, 5000);
    tpg(io, TpgSeed, 0x12345678);
    tpg(io, TpgVc, 0);
    tpg(io, TpgSize, width << 16 | height);
    tpg(io, TpgType, Raw8);
    tpg(io, TpgPattern, 1u << 28 | 8);
    tpg(io, TpgThrottle, 0);
    tpg(io, TpgCtrl, 3u << 4 | 1);
    const bool done = wait(io, CameraTfe0 + BusStatus, Done | BusErrors, 500);
    for (unsigned i = 0; i < 2; ++i) r->bus[i] = rd(io, CameraTfe0 + BusStatus + 4 * i);
    for (unsigned i = 0; i < 3; ++i) r->top[i] = rd(io, CameraTfe0 + TfeStatus + 4 * i);
    r->rx = rd(io, CameraTfe0 + CsidRx);
    r->path = rd(io, CameraTfe0 + CsidRdi);
    r->measured = rd(io, CameraTfe0 + RdiMeasured);
    r->address = rd(io, CameraTfe0 + Writer + WLastAddress);
    r->violation = rd(io, CameraTfe0 + BusViolation);
    r->overflow = rd(io, CameraTfe0 + BusOverflow);
    stop(io);
    if (!done || !(r->bus[0] & Done)) {r->step = CameraRawNoFrame; return false;}
    if ((r->bus[0] & BusErrors) || (r->top[0] & TopErrors) || (r->top[2] & ViolationErrors) || (r->rx & RxErrors) || (r->path & PathErrors) || r->violation ||
        r->overflow) {r->step = CameraRawErrors; return false;}
    return true;
}
