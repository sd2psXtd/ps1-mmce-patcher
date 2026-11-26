// Conformance: the launcher disc client (launcher/mmce_disc.c) against the
// Redux MMCE device (pcsx-redux/src/core/mmce.cc), through an ACK-enforcing
// byte bus like pcsx-redux tests/core/mmce-sdk.cc.
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "core/mmce.h"
extern "C" {
#include "mmce_disc.h"
#include "mmce/mmce_fs.h"
}

namespace fs = std::filesystem;
static PCSX::MMCE device;
static unsigned offset;

static int sel(void*, unsigned) { offset = 0; device.deselect(); return 0; }
static void desel(void*) { device.deselect(); }
static int xfer(void*, uint8_t tx, uint8_t* rx, int ack) {
    auto r = offset == 0 ? PCSX::MMCE::Reply{0xff, tx == 0x81} : offset == 1 ? device.start(tx) : device.transceive(tx);
    ++offset;
    *rx = r.value;
    return ack && !r.ack ? -3 : 0;
}
static int recv_block(void* ctx, uint8_t* d, uint32_t n, sio_block_ack_t policy) {
    for (uint32_t i = 0; i < n; ++i)
        if (xfer(ctx, 0, d + i, policy == SIO_BLOCK_ACK_EACH || (policy == SIO_BLOCK_ACK_LAST && i + 1 == n)))
            return -1;
    return 0;
}
static void wait(void*, uint32_t) {}
static int baud(void*, uint16_t) { return 0; }

static uint8_t pattern(uint32_t sector, uint32_t i, uint8_t tag) { return uint8_t(sector * 7 + i + tag); }

int main() {
    fs::path root = fs::temp_directory_path() /
                    ("pv2-disc-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "g");
    {
        std::ofstream d(root / "g/Game (Track 1).bin", std::ios::binary), a(root / "g/Game (Track 2).bin", std::ios::binary);
        for (uint32_t s = 0; s < 40; ++s)
            for (uint32_t i = 0; i < 2352; ++i) d.put(char(pattern(s, i, 0)));
        for (uint32_t s = 0; s < 10; ++s)
            for (uint32_t i = 0; i < 2352; ++i) a.put(char(pattern(s, i, 0x40)));
        std::ofstream c(root / "g/game.cue");
        c << "FILE \"Game (Track 1).bin\" BINARY\r\n  TRACK 01 MODE2/2352\r\n    INDEX 01 00:00:00\r\n"
             "FILE \"Game (Track 2).bin\" BINARY\r\n  TRACK 02 AUDIO\r\n    INDEX 00 00:00:00\r\n"
             "    INDEX 01 00:00:02\r\n";
    }
    device.configure(true, root);
    mc_link_t bus{};
    bus.select = sel; bus.xfer = xfer; bus.deselect = desel; bus.wait_us = wait; bus.set_baud = baud;
    bus.receive_block = recv_block;
    mmce_fs_set_read_ack(1, SIO_BLOCK_ACK_LAST);

    uint8_t h = 0xff, a = 0, b = 0;
    uint32_t lba = 0;
    assert(pv2_disc_open(&bus, 1, "g/missing.cue", &h) == (0x100 | 6));     // NOT_FOUND
    assert(pv2_disc_open(&bus, 1, "g/game.cue", &h) == 0 && h != 0xff);
    assert(pv2_disc_toc(&bus, 1, h, 0, &a, &b, &lba) == 0 && a == 1 && b == 2 && lba == 50);
    assert(pv2_disc_toc(&bus, 1, h, 1, &a, &b, &lba) == 0 && a == 2 && lba == 0);
    assert(pv2_disc_toc(&bus, 1, h, 2, &a, &b, &lba) == 0 && a == 0 && lba == 42);
    assert(pv2_disc_toc(&bus, 1, h, 3, &a, &b, &lba) == (0x100 | 14));     // RANGE

    static uint8_t out[3 * 2048];
    assert(pv2_disc_read(&bus, 1, h, 16, 3, out) == 0);
    for (uint32_t s = 0; s < 3; ++s)
        for (uint32_t i = 0; i < 2048; ++i) assert(out[s * 2048 + i] == pattern(16 + s, 24 + i, 0));
    // DATA on the audio track: device error after the readable prefix.
    assert(pv2_disc_read(&bus, 1, h, 39, 2, out) != 0);

    // Partial-sector reads through the reader (as the PoC ISO/calibration code does).
    pv2_disc_reader rd{&bus, 1, h};
    static uint8_t piece[700];
    assert(pv2_disc_reader_read(&rd, 17 * 2048 + 1800, piece, sizeof piece) == 0);
    for (uint32_t i = 0; i < sizeof piece; ++i) {
        uint32_t at = 1800 + i, s = 17 + at / 2048;
        assert(piece[i] == pattern(s, 24 + at % 2048, 0));
    }
    // Library READ_AT (sd2psx 0x14) on a file handle: misses and ring hits,
    // with and without the fast ACK request (the device ignores it).
    {
        uint8_t fh = 0xff, result = 0xff;
        uint32_t got = 0;
        static uint8_t buf[5000];
        assert(mmce_fs_open_file(&bus, 1, 0, "g/Game (Track 1).bin", &fh, &result) == 0 && result == 0);
        for (int fast = 0; fast < 2; ++fast) {
            mmce_fs_set_fast_ack(1, fast);
            mmce_fs_set_baud(1, fast ? 0x12 : 0x88);
            static const uint32_t at[] = {0, 2352 * 5 + 17, 2352 * 5 + 17 + 3000, 100, 2352 * 39};
            static const uint32_t len[] = {300, 3000, 2000, 256, 2352};
            for (unsigned k = 0; k < 5; ++k) {
                assert(mmce_fs_read_at(&bus, 1, fh, at[k], buf, len[k], &got, &result) == 0);
                assert(result == 0 && got == len[k]);
                for (uint32_t i = 0; i < len[k]; ++i)
                    assert(buf[i] == pattern((at[k] + i) / 2352, (at[k] + i) % 2352, 0));
            }
            // Past the end of the file: the readable prefix and EOF.
            assert(mmce_fs_read_at(&bus, 1, fh, 40 * 2352 - 10, buf, 100, &got, &result) == 0);
            assert(result == MMCE_FS_RESULT_EOF && got == 10);
        }
        mmce_fs_set_fast_ack(1, 0);
        mmce_fs_set_baud(1, 0x88);
        assert(mmce_fs_close_file(&bus, 1, fh, &result) == 0 && result == 0);
    }
    // Control commands: game ID (echo checked by the client) and ping.
    assert(pv2_set_game_id(&bus, 1, "cdrom:\\SLPS_009.50;1") == 0);
    assert(pv2_ping(&bus, 1) == 0);
    puts("disc client conformance passed");
    device.reset();
    fs::remove_all(root);
    return 0;
}
