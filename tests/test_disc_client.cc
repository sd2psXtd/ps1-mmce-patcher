// Conformance: the launcher disc client (launcher/mmce_disc.c) against the
// Redux MMCE device (pcsx-redux/src/core/mmce.cc), through an ACK-enforcing
// byte bus like pcsx-redux tests/core/mmce-sdk.cc.
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <filesystem>
#include <fstream>
#include <vector>

#include "core/mmce.h"
extern "C" {
#include "mmce_disc.h"
#include "mmce/mmce_fs.h"
#include "mmce/mmce_disc.h"
#include "burst_probe.h"
/* Bursts need the console's SIO registers; the adapter's other path is tested here. */
uint32_t burst_read(const sio_bus_t *, unsigned, uint32_t, const uint16_t *, uint32_t, uint32_t, uint16_t, uint8_t *) { return 0; }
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
    // CUE/BIN is not mounted (ps1-mmce-image.md): the host tool packs it.
    auto pack = [&](bool sbi) {
        fs::remove(root / "g/game.sbi");
        if (sbi) {
            std::ofstream s(root / "g/game.sbi", std::ios::binary);
            s.write("SBI", 4);
            const uint8_t e1[14] = {0x00, 0x02, 0x20, 1, 0x41, 0x01, 0x01, 0x00, 0x00, 0x23, 0x00, 0x00, 0x02, 0x20};  // LBA 20
            const uint8_t e0[14] = {0x00, 0x02, 0x17, 1, 0x41, 0x01, 0x01, 0x00, 0x00, 0x17, 0x00, 0x00, 0x02, 0x17};  // LBA 17
            s.write(reinterpret_cast<const char*>(e1), 14);
            s.write(reinterpret_cast<const char*>(e0), 14);
        }
        std::string cmd = "python3 -I ps1-mmce/tools/mmce_disc.py pack '" + (root / "g/game.cue").string() + "' -o '" +
                          (root / "g/game.mmcd").string() + "' > /dev/null";
        assert(std::system(cmd.c_str()) == 0);
    };
    pack(false);
    device.configure(true, root);
    sio_bus_t bus{};
    bus.select = sel; bus.xfer = xfer; bus.deselect = desel; bus.wait_us = wait; bus.set_baud = baud;
    bus.receive_block = recv_block;
    mmce_fs_set_read_ack(1, SIO_BLOCK_ACK_LAST);

    uint8_t h = 0xff, a = 0, b = 0;
    uint32_t lba = 0;
    assert(pv2_disc_open(&bus, 1, "g/missing.mmcd", &h) == (0x100 | 6));   // NOT_FOUND
    assert(pv2_disc_open(&bus, 1, "g/game.cue", &h) == (0x100 | 2));       // UNSUPPORTED
    assert(pv2_disc_open(&bus, 1, "g/game.mmcd", &h) == 0 && h != 0xff);
    assert(pv2_disc_toc(&bus, 1, h, 0, &a, &b, &lba) == 0 && a == 1 && b == 2 && lba == 50);
    assert(pv2_disc_toc(&bus, 1, h, 1, &a, &b, &lba) == 0 && a == 2 && lba == 0);
    assert(pv2_disc_toc(&bus, 1, h, 2, &a, &b, &lba) == 0 && a == 0 && lba == 42);
    assert(pv2_disc_toc(&bus, 1, h, 3, &a, &b, &lba) == (0x100 | 14));     // RANGE

    // GET_SUBQ (sd2psx 0x15): no table, then a Redump SBI (unsorted) packed
    // into the image header.
    {
        uint8_t q[10];
        uint16_t count = 0xffff;
        assert(pv2_disc_subq(&bus, 1, h, 0, &lba, q, &count) == (0x100 | 14) && count == 0);
        assert(pv2_disc_close(&bus, 1, h) == 0);
        pack(true);
        assert(pv2_disc_open(&bus, 1, "g/game.mmcd", &h) == 0);
        assert(pv2_disc_subq(&bus, 1, h, 0, &lba, q, &count) == 0 && count == 2 && lba == 17 && q[0] == 0x41 && q[5] == 0x17);
        assert(pv2_disc_subq(&bus, 1, h, 1, &lba, q, &count) == 0 && lba == 20 && q[5] == 0x23 && q[9] == 0x20);
        assert(pv2_disc_subq(&bus, 1, h, 2, &lba, q, &count) == (0x100 | 14) && count == 2);
        // GET_SUBQ_AT (0x17): lookup by LBA, the GetlocP bytes; NOT_FOUND
        // between and around entries.
        uint8_t loc[8], result = 0xff;
        assert(mmce_fs_get_subq_at(&bus, 1, h, 20, loc, &result) == 0 && result == 0);
        assert(loc[0] == q[1] && loc[1] == q[2] && !memcmp(loc + 2, q + 3, 3) && !memcmp(loc + 5, q + 7, 3));
        assert(mmce_fs_get_subq_at(&bus, 1, h, 17, loc, &result) == 0 && result == 0 && loc[4] == 0x17);
        for (uint32_t l : {0u, 16u, 18u, 19u, 21u, 1000u}) {
            assert(mmce_fs_get_subq_at(&bus, 1, h, l, loc, &result) == 0);
            assert(result == MMCE_FS_RESULT_NOT_FOUND && !loc[0] && !loc[7]);
        }
        assert(mmce_fs_get_subq_at(&bus, 1, h + 1, 20, loc, &result) == 0 && result == MMCE_FS_RESULT_BAD_HANDLE);
    }

    static uint8_t out[3 * 2048];
    assert(pv2_disc_read(&bus, 1, h, 16, 3, out) == 0);
    for (uint32_t s = 0; s < 3; ++s)
        for (uint32_t i = 0; i < 2048; ++i) assert(out[s * 2048 + i] == pattern(16 + s, 24 + i, 0));
    // DATA on the audio track: device error after the readable prefix.
    assert(pv2_disc_read(&bus, 1, h, 39, 2, out) != 0);
    // DATA in the audio track's INDEX 00 region.
    assert(pv2_disc_read(&bus, 1, h, 40, 1, out) != 0);

    // Partial-sector reads through the reader (as the PoC ISO/calibration code does).
    static uint8_t part[2048];
    pv2_disc_reader rd{&bus, 1, h, part};
    static uint8_t piece[700];
    assert(pv2_disc_reader_read(&rd, 17 * 2048 + 1800, piece, sizeof piece) == 0);
    for (uint32_t i = 0; i < sizeof piece; ++i) {
        uint32_t at = 1800 + i, s = 17 + at / 2048;
        assert(piece[i] == pattern(s, 24 + at % 2048, 0));
    }
    // Library READ_AT (sd2psx 0x14) on a file handle and on the SECT view:
    // misses and ring hits, with and without the fast ACK request (the device
    // ignores it).
    for (int view = 0; view < 2; ++view) {
        uint8_t fh = 0xff, result = 0xff;
        uint32_t got = 0;
        static uint8_t buf[5000];
        if (view)
            assert(mmce_fs_open_disc_blob(&bus, 1, h, "SECT", MMCE_FS_BLOB_READ, &fh, &result) == 0 && result == 0);
        else
            assert(mmce_fs_open_file(&bus, 1, 0, "g/Game (Track 1).bin", &fh, &result) == 0 && result == 0);
        uint32_t end = view ? 50 * 2352 : 40 * 2352;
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
            // Past the end: the readable prefix and EOF.
            assert(mmce_fs_read_at(&bus, 1, fh, end - 10, buf, 100, &got, &result) == 0);
            assert(result == MMCE_FS_RESULT_EOF && got == 10);
        }
        mmce_fs_set_fast_ack(1, 0);
        mmce_fs_set_baud(1, 0x88);
        if (view) {  // read only
            uint32_t put = 0;
            assert(mmce_fs_write_file(&bus, 1, fh, buf, 16, &put, &result) == 0 && result == MMCE_FS_RESULT_ACCESS);
        }
        assert(mmce_fs_close_file(&bus, 1, fh, &result) == 0 && result == 0);
    }
    // Blob views (OPEN_DISC_BLOB 0x16): replace, read back, update, discard.
    {
        uint8_t v = 0xff, w = 0xff, result = 0xff;
        uint32_t n = 0;
        uint64_t pos = 0;
        static uint8_t data[6000], back[6000];
        for (uint32_t i = 0; i < sizeof data; ++i) data[i] = uint8_t(i * 13 + 5);
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "PV2P", MMCE_FS_BLOB_READ, &v, &result) == 0 &&
               result == MMCE_FS_RESULT_NOT_FOUND);
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "SECT", MMCE_FS_BLOB_REPLACE, &v, &result) == 0 &&
               result == MMCE_FS_RESULT_ACCESS);
        assert(mmce_fs_open_disc_blob(&bus, 1, 3, "PV2P", MMCE_FS_BLOB_READ, &v, &result) == 0 &&
               result == MMCE_FS_RESULT_BAD_HANDLE);
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "PV2P", MMCE_FS_BLOB_REPLACE, &v, &result) == 0 && result == 0);
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "PV2I", MMCE_FS_BLOB_REPLACE, &w, &result) == 0 &&
               result == MMCE_FS_RESULT_ACCESS);   // one blob in progress per disc
        // Written in two pieces, the second first (a seek past the end grows it).
        assert(mmce_fs_seek_file(&bus, 1, v, 4000, 0, &pos, &result) == 0 && result == 0 && pos == 4000);
        assert(mmce_fs_write_file(&bus, 1, v, data + 4000, 2000, &n, &result) == 0 && result == 0 && n == 2000);
        assert(mmce_fs_seek_file(&bus, 1, v, 0, 0, &pos, &result) == 0 && result == 0);
        for (uint32_t at = 0; at < 4000; at += 1000)
            assert(mmce_fs_write_file(&bus, 1, v, data + at, 1000, &n, &result) == 0 && result == 0 && n == 1000);
        assert(mmce_fs_seek_file(&bus, 1, v, 0, 2, &pos, &result) == 0 && pos == 6000);
        // Not visible before CLOSE_FILE commits it.
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "PV2P", MMCE_FS_BLOB_READ, &w, &result) == 0 &&
               result == MMCE_FS_RESULT_NOT_FOUND);
        assert(mmce_fs_close_file(&bus, 1, v, &result) == 0 && result == 0);
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "PV2P", MMCE_FS_BLOB_READ, &v, &result) == 0 && result == 0);
        assert(mmce_fs_read_at(&bus, 1, v, 0, back, 6000, &n, &result) == 0 && result == 0 && n == 6000);
        assert(!memcmp(back, data, 6000));
        assert(mmce_fs_read_at(&bus, 1, v, 5990, back, 100, &n, &result) == 0 && result == MMCE_FS_RESULT_EOF && n == 10);
        // Views do not take file handles: three files and the disc still fit.
        uint8_t f[3];
        for (int k = 0; k < 3; ++k)
            assert(mmce_fs_open_file(&bus, 1, 0, "g/game.cue", &f[k], &result) == 0 && result == 0);
        // update: in place, fixed size; the open read view sees it.
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "PV2P", MMCE_FS_BLOB_UPDATE, &w, &result) == 0 && result == 0);
        assert(mmce_fs_seek_file(&bus, 1, w, 5000, 0, &pos, &result) == 0);
        assert(mmce_fs_write_file(&bus, 1, w, data, 1000, &n, &result) == 0 && result == 0 && n == 1000);
        assert(mmce_fs_write_file(&bus, 1, w, data, 1, &n, &result) == 0 && result != 0 && n == 0);   // past the end
        assert(mmce_fs_close_file(&bus, 1, w, &result) == 0 && result == 0);
        assert(mmce_fs_read_at(&bus, 1, v, 5000, back, 1000, &n, &result) == 0 && n == 1000 && !memcmp(back, data, 1000));
        // At most four views per disc (v is open).
        uint8_t extra[3];
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "GMID", MMCE_FS_BLOB_READ, &w, &result) == 0 &&
               result == MMCE_FS_RESULT_NOT_FOUND);   // the test disc has no SYSTEM.CNF
        for (int k = 0; k < 3; ++k)
            assert(mmce_fs_open_disc_blob(&bus, 1, h, "NAME", MMCE_FS_BLOB_READ, &extra[k], &result) == 0 && result == 0);
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "NAME", MMCE_FS_BLOB_READ, &w, &result) == 0 &&
               result == MMCE_FS_RESULT_NO_HANDLES);
        for (int k = 0; k < 3; ++k) assert(mmce_fs_close_file(&bus, 1, f[k], &result) == 0 && result == 0);
        // CLOSE_DISC ends the views; an uncommitted replace is discarded.
        for (int k = 0; k < 3; ++k) assert(mmce_fs_close_file(&bus, 1, extra[k], &result) == 0 && result == 0);
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "PV2I", MMCE_FS_BLOB_REPLACE, &w, &result) == 0 && result == 0);
        assert(mmce_fs_write_file(&bus, 1, w, data, 100, &n, &result) == 0 && result == 0);
        assert(pv2_disc_close(&bus, 1, h) == 0);
        assert(mmce_fs_read_at(&bus, 1, v, 0, back, 16, &n, &result) == 0 && result == MMCE_FS_RESULT_BAD_HANDLE);
        assert(pv2_disc_open(&bus, 1, "g/game.mmcd", &h) == 0);
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "PV2I", MMCE_FS_BLOB_READ, &w, &result) == 0 &&
               result == MMCE_FS_RESULT_NOT_FOUND);
        assert(pv2_disc_close(&bus, 1, h) == 0);
        // The host tool agrees: directory and blob CRCs check out.
        std::string cmd = "python3 -I ps1-mmce/tools/mmce_disc.py verify '" + (root / "g/game.mmcd").string() + "' > /dev/null";
        assert(std::system(cmd.c_str()) == 0);
        cmd = "python3 -I ps1-mmce/tools/mmce_disc.py get '" + (root / "g/game.mmcd").string() + "' PV2P '" +
              (root / "pv2p.bin").string() + "' > /dev/null";
        assert(std::system(cmd.c_str()) == 0);
        std::ifstream in(root / "pv2p.bin", std::ios::binary);
        std::vector<char> got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        assert(got.size() == 6000 && !memcmp(got.data(), data, 4000) && !memcmp(got.data() + 5000, data, 1000));
    }
    // A playlist (.m3u) as the image, and CHANGE_DISC (0x1B): the handle and
    // the read-only views stay and show the other disc.
    {
        std::ofstream d(root / "g/Second.bin", std::ios::binary);
        for (uint32_t s = 0; s < 30; ++s)
            for (uint32_t i = 0; i < 2352; ++i) d.put(char(pattern(s, i, 0x80)));
        d.close();
        std::ofstream(root / "g/second.cue") << "FILE \"Second.bin\" BINARY\r\n  TRACK 01 MODE2/2352\r\n    INDEX 01 00:00:00\r\n";
        std::string cmd = "python3 -I ps1-mmce/tools/mmce_disc.py pack '" + (root / "g/second.cue").string() + "' -o '" +
                          (root / "g/second.mmcd").string() + "' > /dev/null";
        assert(std::system(cmd.c_str()) == 0);
        std::ofstream(root / "g/all.m3u", std::ios::binary)
            << "\xef\xbb\xbf# two discs, one that is missing\r\n\r\ngame.mmcd\r\nsecond.mmcd\r\nmissing.mmcd\r\n";
        std::ofstream(root / "g/none.m3u") << "# nothing\n";
        uint8_t v = 0xff, result = 0xff, byte[16];
        uint32_t n = 0;
        auto shown = [&](uint8_t tag) {   // sector 5, through the disc and through its view
            assert(pv2_disc_read(&bus, 1, h, 5, 1, out) == 0);
            for (uint32_t i = 0; i < 2048; ++i) assert(out[i] == pattern(5, 24 + i, tag));
            assert(mmce_fs_read_at(&bus, 1, v, 5 * 2352, byte, 16, &n, &result) == 0 && result == 0 && n == 16);
            for (uint32_t i = 0; i < 16; ++i) assert(byte[i] == pattern(5, i, tag));
        };
        assert(pv2_disc_open(&bus, 1, "g/none.m3u", &h) != 0);
        assert(pv2_disc_open(&bus, 1, "g/game.mmcd", &h) == 0);   // one image: a list of one disc
        assert(pv2_disc_change(&bus, 1, h, 1) == 0 && pv2_disc_change(&bus, 1, h, MMCE_FS_DISC_NEXT) == 0);
        assert(pv2_disc_change(&bus, 1, h, 2) == (0x100 | 14));
        assert(pv2_disc_close(&bus, 1, h) == 0);
        assert(pv2_disc_open(&bus, 1, "g/all.m3u", &h) == 0);
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "SECT", MMCE_FS_BLOB_READ, &v, &result) == 0 && result == 0);
        shown(0);
        assert(pv2_disc_change(&bus, 1, h, MMCE_FS_DISC_NEXT) == 0);
        shown(0x80);
        assert(pv2_disc_toc(&bus, 1, h, 0, &a, &b, &lba) == 0 && a == 1 && b == 1 && lba == 30);
        assert(pv2_disc_change(&bus, 1, h, 2) == 0);             // the same disc again
        shown(0x80);
        assert(pv2_disc_change(&bus, 1, h, 3) == (0x100 | 6));   // its image is gone: the old disc stays
        shown(0x80);
        assert(pv2_disc_change(&bus, 1, h, 4) == (0x100 | 14));
        assert(pv2_disc_change(&bus, 1, uint8_t(h + 1), 1) == (0x100 | MMCE_FS_RESULT_BAD_HANDLE));
        assert(pv2_disc_change(&bus, 1, h, 1) == 0);
        shown(0);
        // Not while a blob of the disc is being written.
        uint8_t w = 0xff;
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "PV2I", MMCE_FS_BLOB_REPLACE, &w, &result) == 0 && result == 0);
        assert(pv2_disc_change(&bus, 1, h, 2) == (0x100 | MMCE_FS_RESULT_ACCESS));
        assert(pv2_disc_close(&bus, 1, h) == 0);
        // After the last disc the first one.
        std::ofstream(root / "g/all.m3u") << "game.mmcd\nsecond.mmcd";
        assert(pv2_disc_open(&bus, 1, "g/all.m3u", &h) == 0);
        assert(mmce_fs_open_disc_blob(&bus, 1, h, "SECT", MMCE_FS_BLOB_READ, &v, &result) == 0 && result == 0);
        for (int k = 0; k < 4; ++k) {
            assert(pv2_disc_change(&bus, 1, h, MMCE_FS_DISC_NEXT) == 0);
            shown(k & 1 ? 0 : 0x80);
        }
        assert(pv2_disc_close(&bus, 1, h) == 0);
    }
    // Control commands: game ID (echo checked by the client) and ping.
    assert(pv2_set_game_id(&bus, 1, "cdrom:\\SLPS_009.50;1") == 0);
    assert(pv2_ping(&bus, 1) == 0);
    puts("disc client conformance passed");
    device.reset();
    fs::remove_all(root);
    return 0;
}
