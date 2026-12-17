#include "vdp.h"
#include "machine.h"
#include "win32/deinterlace.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

template<class Write>
void command(Write write, unsigned address, unsigned code)
{
    write(true, static_cast<std::uint16_t>((address & 0x3fff) | ((code & 3) << 14)));
    write(true, static_cast<std::uint16_t>((address >> 14) | ((code & 0x3c) << 2)));
}

template<class Write>
void reg(Write write, unsigned index, unsigned value)
{
    write(true, static_cast<std::uint16_t>(0x8000 | (index << 8) | value));
}

auto ports(acemd::Vdp& vdp)
{
    return [&vdp](bool control, std::uint16_t value) {
        if (control)
            vdp.writeControl(value);
        else {
            vdp.writeData(value);
            // The isolated renderer test supplies a settled bus write before sampling a line.
            while (vdp.nextTransfer() != acemd::Vdp::noTransfer)
                vdp.stepTransfer(vdp.nextTransfer(), 0);
        }
    };
}

template<class Write>
void scene(Write write)
{
    reg(write, 0, 4);
    reg(write, 1, 4); // Mode 5 with display off while loading the scene.
    reg(write, 2, 0x30); // A: 0xc000.
    reg(write, 3, 0x34); // Window: 0xd000.
    reg(write, 4, 7); // B: 0xe000.
    reg(write, 5, 0x78); // SAT: 0xf000.
    reg(write, 12, 0x81); // H40.
    reg(write, 13, 0x3f); // HScroll: 0xfc00.
    reg(write, 15, 2);
    reg(write, 17, 0x82); // Window from x=32 onward.

    command(write, 0, 3);
    write(false, 0x0222);
    write(false, 0x0e00);
    for (const auto [address, rgb] : std::array<std::pair<unsigned, unsigned>, 3>{
             {{34, 0x00e0}, {66, 0x000e}, {98, 0x0ee0}}}) {
        command(write, address, 3);
        write(false, static_cast<std::uint16_t>(rgb));
    }
    command(write, 32, 1);
    for (unsigned i = 0; i < 16; ++i)
        write(false, 0x1111);

    for (unsigned row = 0; row < 8; ++row) {
        command(write, 0xc000 + row * 64, 1);
        for (const auto tile : {0x2001, 0x2001, 0xa001, 0x2001, 0x2001, 0x2001})
            write(false, static_cast<std::uint16_t>(tile));
        command(write, 0xe000 + row * 64, 1);
        for (const auto tile : {1, 0x8001, 1, 1, 1, 1})
            write(false, static_cast<std::uint16_t>(tile));
        command(write, 0xd000 + row * 128 + 8, 1);
        write(false, 0x4001);
    }

    command(write, 0xf000, 1);
    for (const auto word : {128, 1, 0x6001, 144, 128, 0, 0xe001, 152})
        write(false, static_cast<std::uint16_t>(word));
    reg(write, 1, 0x44);
}

void scan(acemd::Vdp& vdp, unsigned lines, bool pal = false)
{
    for (unsigned i = 0; i < lines; ++i)
        vdp.scanline(pal);
}

std::uint32_t pixel(const acemd::VideoFrame& frame, unsigned x, unsigned y)
{
    return frame.pixels.at(y * frame.width + x);
}

constexpr std::uint32_t grey = 0xff242424;
constexpr std::uint32_t red = 0xff0000ff;
constexpr std::uint32_t green = 0xff00ff00;
constexpr std::uint32_t blue = 0xffff0000;
constexpr std::uint32_t cyan = 0xffffff00;

std::uint32_t expectedScene(unsigned x, unsigned y)
{
    if (y >= 64)
        return grey;
    // The 32-cell scrolling name tables wrap at x=256, whereas Window does not scroll.
    if (x < 8) return green;
    if (x < 16) return blue;
    if (x < 24) return green;
    if (x < 32) return y < 8 ? cyan : green;
    if (x < 40) return red;
    if (x < 48 || (x >= 256 && x < 304)) return blue;
    return grey;
}

void checkScene(const acemd::VideoFrame& frame)
{
    require(frame.width == 320 && frame.height == 224 && frame.number != 0, "H40 frame dimensions");
    for (unsigned y = 0; y < frame.height; ++y)
        for (unsigned x = 0; x < frame.width; ++x)
            require(pixel(frame, x, y) == expectedScene(x, y), "Scene plane, priority, window, sprite or palette pixel");
}

void testPorts()
{
    acemd::Vdp vdp;
    const auto write = ports(vdp);
    reg(write, 1, 4);
    reg(write, 15, 2);
    command(write, 0xffff, 1);
    write(false, 0x1234);
    write(false, 0x5678);
    command(write, 0xfffe, 0);
    require(vdp.readData() == 0x3412 && vdp.readData() == 0x7856, "VRAM odd lanes or address wrap");

    command(write, 0x82, 3);
    write(false, 0xffff);
    command(write, 2, 8);
    require(vdp.readData() == 0x0eee, "CRAM mirror or mask");
    command(write, 78, 5);
    write(false, 0x8abc);
    command(write, 78, 4);
    require(vdp.readData() == 0x02bc, "VSRAM mask or access code");

    write(true, 0x4000);
    vdp.readControl();
    reg(write, 15, 4);
    command(write, 0x10, 1);
    write(false, 0xaaaa);
    write(false, 0xbbbb);
    command(write, 0x14, 0);
    require(vdp.readData() == 0xbbbb, "Control read did not cancel the command latch");
}

void testScrollWindowAndFlips()
{
    acemd::Vdp vdp;
    const auto write = ports(vdp);
    reg(write, 0, 4);
    reg(write, 1, 0x4c); // PAL V30.
    reg(write, 2, 0x30);
    reg(write, 3, 0x34);
    reg(write, 13, 0x3f);
    reg(write, 15, 2);
    reg(write, 18, 1); // Top eight rows use Window.
    command(write, 2, 3);
    write(false, 0x000e);
    command(write, 0, 5);
    write(false, 248); // Line 8 samples row 0 of the 32-cell plane.
    command(write, 0xfc00, 1);
    write(false, 8); // First eight columns sample the last map column.
    command(write, 32, 1);
    write(false, 0x1000); // One red pixel in the top left of tile 1.
    command(write, 0xc03e, 1);
    write(false, 0x1001); // Vertical flip.
    command(write, 0xd000, 1);
    write(false, 0x0801); // Horizontal flip.
    scan(vdp, 241, true);
    const auto& frame = vdp.frame();
    require(frame.width == 256 && frame.height == 240, "PAL H32/V30 dimensions");
    require(pixel(frame, 7, 0) == red && pixel(frame, 0, 0) == 0xff000000, "Window ignores scroll and flips horizontally");
    require(pixel(frame, 0, 15) == red && pixel(frame, 0, 8) == 0xff000000, "Plane scroll wrapping and vertical flip");
}

void testRasterSamplesPalette()
{
    acemd::Vdp vdp;
    const auto write = ports(vdp);
    reg(write, 0, 4);
    command(write, 0, 3);
    write(false, 0x000e);
    scan(vdp, 8);
    command(write, 0, 3);
    write(false, 0x0e00);
    scan(vdp, 216);
    require(vdp.frame().number == 0, "Partial frame was published");
    scan(vdp, 1);
    require(pixel(vdp.frame(), 0, 7) == red && pixel(vdp.frame(), 0, 8) == blue,
        "Palette change lost at the scanline boundary");
}

void testShadowHighlight()
{
    acemd::Vdp vdp;
    const auto write = ports(vdp);
    reg(write, 0, 4);
    reg(write, 1, 4);
    reg(write, 2, 0x30);
    reg(write, 3, 0x34);
    reg(write, 4, 7);
    reg(write, 5, 0x78);
    reg(write, 13, 0x3f);
    reg(write, 15, 2);
    reg(write, 17, 0x87); // Window from x=112.
    for (const auto [index, color] : std::array<std::pair<unsigned, unsigned>, 6>{{
             {0, 0x0444}, {1, 0x0006}, {0x21, 0x0060}, {0x2e, 0x0060}, {0x3e, 0x0600}, {0x3f, 0x0666}}}) {
        command(write, index * 2, 3);
        write(false, static_cast<std::uint16_t>(color));
    }
    command(write, 32, 1);
    for (const auto pattern : {0x1111, 0xeeee, 0xffff})
        for (unsigned word = 0; word < 16; ++word)
            write(false, static_cast<std::uint16_t>(pattern));

    command(write, 0xc000, 1);
    for (const auto tile : {1, 1, 0x8001, 0x8000, 1, 0x8001, 0x8001, 1, 1, 1, 1, 1, 1, 0})
        write(false, static_cast<std::uint16_t>(tile));
    for (unsigned column : {1, 12}) {
        command(write, 0xe000 + column * 2, 1);
        write(false, 0x8000); // Transparent high-priority Plane B tile.
    }
    command(write, 0xe01c, 1);
    write(false, 1);
    command(write, 0xd01c, 1);
    write(false, 0x8000); // Transparent high-priority Window over Plane B.

    struct Sprite { unsigned column; unsigned tile; };
    constexpr Sprite sprites[]{{2, 0x6002}, {4, 0xe002}, {5, 0xe002}, {6, 0xe003}, {7, 0x6002},
        {8, 0x4001}, {9, 0xc001}, {10, 0x4002}, {11, 0x6003}, {12, 0x4001}, {13, 0x6002}, {13, 0xc001}};
    command(write, 0xf000, 1);
    for (unsigned i = 0; i < std::size(sprites); ++i) {
        const auto [column, tile] = sprites[i];
        for (const auto value : {128u, i + 1 == std::size(sprites) ? 0u : i + 1, tile, 128 + column * 8})
            write(false, static_cast<std::uint16_t>(value));
    }
    reg(write, 12, 8);
    reg(write, 1, 0x44);
    scan(vdp, 7);
    reg(write, 1, 4);
    scan(vdp, 1);
    reg(write, 1, 0x44);
    scan(vdp, 254);

    constexpr std::uint32_t shadowRed = 0xff000037, normalRed = 0xff00006d, highlightRed = 0xff8080b6;
    constexpr std::uint32_t shadowGreen = 0xff003700, normalGreen = 0xff006d00, normalBackdrop = 0xff494949;
    constexpr std::uint32_t expected[]{shadowRed, normalRed, normalRed, normalBackdrop, normalRed,
        highlightRed, shadowRed, normalRed, shadowGreen, normalGreen, normalGreen, shadowRed, normalGreen,
        normalBackdrop, normalRed, grey};
    for (unsigned i = 0; i < std::size(expected); ++i) {
        const auto actual = pixel(vdp.frame(), i * 8 + 4, 0);
        if (actual != expected[i]) {
            std::cerr << "Tile " << i << std::hex << " expected 0x" << expected[i] << ", got 0x" << actual << '\n';
            throw std::runtime_error("Shadow/Highlight plane or sprite composition");
        }
    }
    require(pixel(vdp.frame(), 0, 7) == normalBackdrop, "Forced blank must output the normal backdrop color");
    require((vdp.readControl() & 0x20) != 0, "Modifier sprite must still participate in sprite collision");

    reg(write, 12, 0);
    scan(vdp, 225);
    require(pixel(vdp.frame(), 4, 0) == normalRed && pixel(vdp.frame(), 36, 0) == 0xff6d0000
        && pixel(vdp.frame(), 52, 0) == 0xff6d6d6d, "Disabling Shadow/Highlight must restore ordinary sprite colors");
}

void testScrollTables()
{
    acemd::Vdp vdp;
    const auto write = ports(vdp);
    reg(write, 0, 4);
    reg(write, 1, 0x44);
    reg(write, 2, 0x30);
    reg(write, 11, 7); // Per-line horizontal and per-two-cell vertical.
    reg(write, 13, 0x3f);
    reg(write, 15, 2);

    command(write, 2, 3);
    write(false, 0x000e);
    command(write, 32, 1);
    for (int i = 0; i < 16; ++i)
        write(false, 0x1111);
    for (const unsigned address : {0xc03e, 0xc07e, 0xc044}) {
        command(write, address, 1);
        write(false, 1);
    }
    for (const unsigned address : {0xfc04, 0xfc20}) {
        command(write, address, 1);
        write(false, 8);
    }
    command(write, 4, 5);
    write(false, 8); // Second column pair for Plane A.

    scan(vdp, 262);
    require(pixel(vdp.frame(), 0, 0) == 0xff000000 && pixel(vdp.frame(), 0, 1) == red
        && pixel(vdp.frame(), 16, 0) == red, "Per-line horizontal or column vertical scroll");
    reg(write, 11, 2); // Per-eight-line horizontal.
    scan(vdp, 225);
    require(pixel(vdp.frame(), 0, 7) == 0xff000000 && pixel(vdp.frame(), 0, 8) == red
        && pixel(vdp.frame(), 0, 9) == red, "Horizontal cell scroll must share a value across eight lines");
}

void testFineColumnScroll()
{
    for (const bool wide : {false, true}) {
        acemd::Vdp vdp;
        const auto write = ports(vdp);
        reg(write, 0, 4);
        reg(write, 1, 0x44);
        reg(write, 2, 0x30);
        reg(write, 4, 7);
        reg(write, 11, 4);
        reg(write, 12, wide ? 1 : 0);
        reg(write, 13, 0x3f);
        reg(write, 15, 2);
        command(write, 2, 3);
        for (const auto color : {0x000e, 0x00e0, 0x0e00, 0x0ee0})
            write(false, static_cast<std::uint16_t>(color));
        command(write, 32, 1);
        for (unsigned tile = 1; tile <= 4; ++tile)
            for (unsigned word = 0; word < 16; ++word)
                write(false, static_cast<std::uint16_t>(tile * 0x1111));
        for (const unsigned base : {0xc000, 0xe000}) {
            command(write, base, 1);
            for (unsigned row = 1; row <= 4; ++row)
                for (unsigned x = 0; x < 32; ++x)
                    write(false, static_cast<std::uint16_t>(row));
        }
        command(write, 0xfc00, 1);
        write(false, 7); // A and B have different horizontal phases.
        write(false, 3);
        command(write, 0, 5);
        for (const auto offset : {16, 8, 24, 16})
            write(false, static_cast<std::uint16_t>(offset));
        command(write, 0x4c, 5);
        write(false, 24);
        write(false, 8); // H40's extra column gets 24 & 8, or 8.

        scan(vdp, 262);
        const auto left = wide ? green : red;
        const auto& frame = vdp.frame();
        require(pixel(frame, 0, 0) == left && pixel(frame, 6, 0) == left && pixel(frame, 7, 0) == blue,
            "Plane A extra left column did not use the hardware VSRAM value");
        require(pixel(frame, 22, 0) == blue && pixel(frame, 23, 0) == cyan,
            "Plane A VSRAM column did not follow fine horizontal scroll");

        reg(write, 2, 0x28); // Use an empty Plane A table so Plane B is visible.
        scan(vdp, 262);
        require(pixel(frame, 0, 0) == left && pixel(frame, 2, 0) == left && pixel(frame, 3, 0) == green,
            "Plane B extra left column did not use the hardware VSRAM value");
        require(pixel(frame, 18, 0) == green && pixel(frame, 19, 0) == blue,
            "Plane B VSRAM column did not follow its own horizontal phase");

        command(write, 0xfc02, 1);
        write(false, 16);
        scan(vdp, 262);
        require(pixel(frame, 0, 0) == green && pixel(frame, 16, 0) == blue,
            "Aligned horizontal scroll introduced an extra VSRAM column");
    }
}

void testInterlace()
{
    acemd::Vdp vdp;
    vdp.enableInterlacedPresentation();
    const auto write = ports(vdp);
    reg(write, 0, 4);
    reg(write, 1, 0x64);
    reg(write, 2, 0x30);
    reg(write, 3, 0x34);
    reg(write, 5, 0x78);
    reg(write, 12, 6);
    reg(write, 13, 0x3f);
    reg(write, 15, 2);
    reg(write, 18, 1); // One 16-dot Window row.

    command(write, 2, 3);
    for (const auto color : {0x000e, 0x00e0, 0x0e00})
        write(false, static_cast<std::uint16_t>(color));
    command(write, 64, 1);
    for (unsigned y = 0; y < 16; ++y)
        for (unsigned word = 0; word < 2; ++word)
            write(false, y & 1 ? 0x2222 : 0x1111);
    for (const auto pattern : {0x3333, 0x2222})
        for (unsigned word = 0; word < 32; ++word)
            write(false, static_cast<std::uint16_t>(pattern));
    command(write, 0xd000, 1);
    write(false, 0x0401); // Only the low ten bits select the pattern.
    write(false, 0x1001); // Flip all sixteen rows, including their parity.
    command(write, 0xc040, 1);
    write(false, 1);
    command(write, 0, 5);
    write(false, 1); // VSRAM scrolls by one output row in mode 2.
    command(write, 0xf000, 1);
    // Odd Y; the first sprite spans two cells and the second uses Y bit 9.
    for (const auto attribute : {257, 0x0101, 2, 144, 521, 0, 2, 152})
        write(false, static_cast<std::uint16_t>(attribute));

    scan(vdp, 129);
    require((vdp.counters(0) >> 8) == 1 && !(vdp.readControl() & 0x10), "Interlace 2 V counter or initial field");
    scan(vdp, 96);
    require(vdp.soundInterrupt() && vdp.interruptLevel() == 6 && (vdp.readControl() & 0x10),
        "Interlaced drawing changed VBlank timing or failed to toggle ODD");
    require(vdp.frame().height == 448 && vdp.frame().field == acemd::VideoFrame::Field::even
        && pixel(vdp.frame(), 0, 0) == red && pixel(vdp.frame(), 8, 0) == green,
        "Interlace 2 even-field Window pattern or vertical flip");
    const auto& firstPresentation = vdp.presentationFrame();
    require(firstPresentation.field == acemd::VideoFrame::Field::progressive
        && firstPresentation.number == vdp.frame().number
        && pixel(firstPresentation, 0, 0) == red && pixel(firstPresentation, 0, 1) == green
        && pixel(vdp.frame(), 0, 1) == 0xff000000,
        "Host presentation reused the guest's older field instead of sampling both rows");

    command(write, 2, 3);
    write(false, 0x0eee); // Change color 1 before the next field starts.
    scan(vdp, 262);
    require(pixel(vdp.presentationFrame(), 0, 0) == 0xffffffff && pixel(vdp.frame(), 0, 0) == red,
        "Host presentation mixed color changes from different fields");
    command(write, 2, 3);
    write(false, 0x000e);
    const auto& frame = vdp.frame();
    require(frame.height == 448 && frame.number == 2 && frame.field == acemd::VideoFrame::Field::odd
        && !(vdp.readControl() & 0x10), "Interlace fields did not alternate");
    require(pixel(frame, 0, 1) == green && pixel(frame, 8, 1) == 0xffffffff && pixel(frame, 0, 14) == red,
        "Interlace 2 did not preserve the other field in the same frame");
    require(pixel(frame, 0, 16) == green && pixel(frame, 0, 17) == 0xffffffff, "Interlace 2 vertical scroll parity");
    require(pixel(frame, 16, 0) == 0xff000000 && pixel(frame, 16, 1) == blue && pixel(frame, 16, 16) == blue
        && pixel(frame, 16, 17) == green && pixel(frame, 16, 32) == green && pixel(frame, 16, 33) == 0xff000000,
        "Interlace 2 sprite Y origin, height, or tile progression");
    require(pixel(frame, 24, 264) == 0xff000000 && pixel(frame, 24, 265) == blue, "Interlace 2 sprite Y bit 9");

    scan(vdp, 37);
    reg(write, 12, 2);
    command(write, 0xd000, 1);
    write(false, 2); // Mode 1 uses the ordinary 32-byte pattern and 8 rows.
    scan(vdp, 4);
    require((vdp.counters(0) >> 8) == 2, "Interlace 1 V counter");
    scan(vdp, 221 + 262);
    require(vdp.frame().height == 448 && pixel(vdp.frame(), 0, 0) == red && pixel(vdp.frame(), 0, 1) == red
        && pixel(vdp.frame(), 0, 2) == green && pixel(vdp.frame(), 0, 3) == green, "Interlace 1 pattern or fields");

    scan(vdp, 37);
    reg(write, 12, 0);
    scan(vdp, 225);
    require(vdp.frame().height == 224 && vdp.frame().field == acemd::VideoFrame::Field::progressive
        && !(vdp.readControl() & 0x10), "Interlace-to-progressive switch");

    vdp.reset();
    reg(write, 1, 0x4c);
    reg(write, 12, 6);
    scan(vdp, 241, true);
    require(vdp.frame().height == 480 && vdp.soundInterrupt(), "PAL V30 interlace geometry or VBlank");

    vdp.reset();
    reg(write, 0, 4);
    reg(write, 1, 0x44);
    reg(write, 5, 0x78);
    reg(write, 12, 6);
    reg(write, 15, 2);
    command(write, 64, 1);
    for (unsigned y = 0; y < 16; ++y)
        for (unsigned word = 0; word < 2; ++word)
            write(false, y & 1 ? 0x1111 : 0);
    command(write, 0xf000, 1);
    for (const auto word : {256, 1, 1, 128, 256, 0, 1, 128})
        write(false, static_cast<std::uint16_t>(word));
    scan(vdp, 225);
    require(!(vdp.readControl() & 0x20), "Host-only rows triggered a guest sprite collision");
    scan(vdp, 262);
    require(vdp.readControl() & 0x20, "Real odd-field sprite collision was lost");
}

void testSpriteOrderAndLimits()
{
    acemd::Vdp vdp;
    const auto write = ports(vdp);
    reg(write, 0, 4);
    reg(write, 1, 0x44);
    reg(write, 5, 0x78);
    reg(write, 15, 2);
    command(write, 2, 3);
    for (const auto color : {0x000e, 0x00e0, 0x0e00, 0x0ee0})
        write(false, static_cast<std::uint16_t>(color));
    command(write, 32, 1);
    for (unsigned tile = 1; tile <= 4; ++tile)
        for (unsigned i = 0; i < 16; ++i)
            write(false, static_cast<std::uint16_t>(0x1111 * tile));
    const auto sprite = [&](unsigned index, unsigned x, unsigned y, unsigned sizeLink, unsigned attributes) {
        command(write, 0xf000 + 8 * index, 1);
        for (const auto word : {y + 128, sizeLink, attributes, x + 128})
            write(false, static_cast<std::uint16_t>(word));
    };
    sprite(0, 0, 0, 0x0503, 0x1801); // 2x2, flip both axes, link to entry 3.
    sprite(1, 32, 0, 0, 0x8001); // Outside the linked list.
    sprite(3, 0, 0, 4, 0x8001); // High priority, behind sprite 0.
    for (unsigned i = 4; i <= 20; ++i)
        sprite(i, (i - 4) * 8, 32, i == 20 ? 0 : i + 1, 1);
    scan(vdp, 225);
    const auto& frame = vdp.frame();
    require(pixel(frame, 0, 0) == cyan && pixel(frame, 8, 0) == green
        && pixel(frame, 0, 8) == blue && pixel(frame, 8, 8) == red, "Sprite tile order, flips or list priority");
    require(pixel(frame, 32, 0) == 0xff000000 && pixel(frame, 120, 32) == red
        && pixel(frame, 128, 32) == 0xff000000, "Sprite links or H32 scanline limit");
    require((vdp.readControl() & 0x60) == 0x60 && (vdp.readControl() & 0x60) == 0,
        "Sprite overflow and collision status latch");
}

template<class Write>
void spriteMaskScene(Write write)
{
    reg(write, 0, 4);
    reg(write, 1, 4);
    reg(write, 5, 0x78);
    reg(write, 12, 0x81);
    reg(write, 15, 2);
    command(write, 2, 3);
    write(false, 0x000e);
    write(false, 0x00e0);
    command(write, 32, 1);
    for (const auto pattern : {0x1111, 0x2222})
        for (unsigned i = 0; i < 16; ++i)
            write(false, static_cast<std::uint16_t>(pattern));

    command(write, 0xf000, 1);
    unsigned index = 0;
    const auto sprite = [&](unsigned y, unsigned x, unsigned tile, unsigned size = 0, bool last = false) {
        ++index;
        for (const auto word : {y + 128, size | (last ? 0 : index), tile, x})
            write(false, static_cast<std::uint16_t>(word));
    };
    sprite(32, 0, 0);
    sprite(32, 176, 2);
    sprite(64, 160, 1);
    sprite(64, 512, 0); // Only the low nine bits of X are significant.
    sprite(64, 176, 0x8002);
    sprite(64, 160, 2); // Hidden, so this must not collide with the red sprite.
    sprite(96, 1, 0); // A nonzero X outside the display still arms the mask.
    sprite(96, 0, 0);
    sprite(96, 176, 2);
    for (unsigned i = 0; i < 10; ++i)
        sprite(120, 1, 0, 0x0c00); // 10 x 32 pixels fill the H40 fetch budget.
    sprite(127, 0, 0);
    sprite(127, 176, 2, 0, true);
    reg(write, 1, 0x44);
}

template<class Write>
void windowBoundaryScene(Write write, bool wide = true)
{
    reg(write, 0, 4);
    reg(write, 1, 4);
    reg(write, 2, 0x30);
    reg(write, 3, 0x34);
    reg(write, 12, wide ? 0x81 : 0);
    reg(write, 11, 3);
    reg(write, 13, 0x3f);
    reg(write, 15, 2);
    reg(write, 17, 2); // Window occupies x=0..31.
    command(write, 2, 3);
    for (auto color : {0x000e, 0x00e0, 0x0e00, 0x0ee0, 0x0eee})
        write(false, static_cast<std::uint16_t>(color));
    command(write, 32, 1);
    for (unsigned tile = 1; tile <= 5; ++tile)
        for (unsigned i = 0; i < 16; ++i)
            write(false, static_cast<std::uint16_t>(tile * 0x1111));
    command(write, 0xc000, 1);
    for (unsigned y = 0; y < 28; ++y)
        for (unsigned x = 0; x < 32; ++x)
            write(false, static_cast<std::uint16_t>(x % 4 + 1));
    for (unsigned y = 0; y < 28; ++y) {
        command(write, 0xd000 + y * (wide ? 128 : 64), 1);
        for (unsigned x = 0; x < 4; ++x)
            write(false, 5);
    }
    command(write, 0xfc00, 1);
    for (const auto offset : {0, 1, 7, 8, 9, 15, 16})
        for (unsigned y = 0; y < 32; ++y) {
            write(false, static_cast<std::uint16_t>(offset));
            write(false, 0);
        }
    reg(write, 1, 0x44);
}

template<class Write>
void satCacheScene(Write write)
{
    reg(write, 0, 4);
    reg(write, 1, 4);
    reg(write, 5, 0x78); // Cache writes at $f000.
    reg(write, 12, 0x81);
    reg(write, 15, 2);
    command(write, 2, 3);
    for (auto color : {0x000e, 0x00e0, 0x0e00})
        write(false, static_cast<std::uint16_t>(color));
    command(write, 32, 1);
    for (unsigned tile = 1; tile <= 3; ++tile)
        for (unsigned i = 0; i < 16; ++i)
            write(false, static_cast<std::uint16_t>(tile * 0x1111));

    command(write, 0xf000, 1);
    for (const auto word : {152, 0x0402, 1, 144, 200, 0, 1, 144, 176, 0, 1, 144})
        write(false, static_cast<std::uint16_t>(word));
    command(write, 0xe000, 1);
    for (const auto word : {224, 1, 2, 168, 240, 0, 3, 208, 256, 0, 1, 248})
        write(false, static_cast<std::uint16_t>(word));
    reg(write, 5, 0x70); // X and pattern now come from $e000. The cached fields are unchanged.
    reg(write, 1, 0x44);
}

enum class RomScene { basic, interlace, spriteMask, windowBoundary, satCache, readBuffer };

std::vector<std::uint8_t> syntheticRom(RomScene setup = RomScene::basic)
{
    std::vector<std::uint8_t> rom(0x200);
    rom[1] = 0xff;
    rom[2] = 0xff;
    rom[3] = 0xf0;
    rom[6] = 2;
    rom[0x1f0] = 'U';
    auto emit = [&rom](std::uint16_t word) {
        rom.push_back(static_cast<std::uint8_t>(word >> 8));
        rom.push_back(static_cast<std::uint8_t>(word));
    };
    const auto write = [&emit](bool control, std::uint16_t value) {
        emit(0x33fc); // MOVE.W #value,$c0000x.l
        emit(value);
        emit(0x00c0);
        emit(control ? 6 : 2); // Mirrored ports.
    };
    if (setup == RomScene::readBuffer) {
        reg(write, 0, 4);
        reg(write, 1, 4);
        reg(write, 2, 0x30);
        reg(write, 4, 7);
        reg(write, 12, 0x81);
        reg(write, 15, 2);
        command(write, 0xfffc, 1);
        for (const auto word : {0x000e, 0x0eee, 0x0e00, 0x0eee, 0x00e0})
            write(false, static_cast<std::uint16_t>(word));
        command(write, 0x0020, 1);
        write(false, 0x00ee);
        reg(write, 15, 4);
        command(write, 0xfffc, 0);
        // Two words in the same instruction, then the next word in a separate read.
        for (const auto word : {0x23f9, 0x00c0, 0x0000, 0x00ff, 0x0030,
                                0x33f9, 0x00c0, 0x0000, 0x00ff, 0x0034})
            emit(static_cast<std::uint16_t>(word));
        reg(write, 15, 2);
        command(write, 0x0020, 0);
        for (unsigned i = 0; i < 16; ++i)
            emit(0x4e71); // Allow the command's prefetch to complete before the data read.
        for (const auto word : {0x33f9, 0x00c0, 0x0000, 0x00ff, 0x0036})
            emit(static_cast<std::uint16_t>(word));

        command(write, 2, 3);
        for (unsigned source = 0x0030; source <= 0x0036; source += 2) {
            for (const auto word : {0x33f9u, 0x00ffu, source, 0x00c0u, 0x0000u})
                emit(static_cast<std::uint16_t>(word));
        }
        command(write, 0x0100, 1);
        for (unsigned tile = 1; tile <= 4; ++tile)
            for (unsigned i = 0; i < 16; ++i)
                write(false, static_cast<std::uint16_t>(tile * 0x1111));
        for (unsigned y = 4; y < 8; ++y) {
            command(write, 0xc000 + 64 * y + 16, 1);
            for (unsigned tile = 8; tile < 12; ++tile)
                for (unsigned x = 0; x < 4; ++x)
                    write(false, static_cast<std::uint16_t>(tile));
        }
        reg(write, 1, 0x44);
    } else if (setup == RomScene::spriteMask)
        spriteMaskScene(write);
    else if (setup == RomScene::windowBoundary)
        windowBoundaryScene(write);
    else if (setup == RomScene::satCache) {
        satCacheScene(write);
        command(write, 0xe010, 1);
        write(false, 256); // Refresh sprite 2's cached Y at the active base.
    }
    else
        scene(write);
    if (setup == RomScene::interlace)
        reg(write, 12, 0x87);
    emit(0x23fc); // MOVE.L #$00200000,$C00004.l, selecting VRAM read at $0020.
    for (const auto word : {0x0020, 0x0000, 0x00c0, 0x0004})
        emit(static_cast<std::uint16_t>(word));
    emit(0x33f9); // MOVE.W $C00000.l,$FF0010.l.
    for (const auto word : {0x00c0, 0x0000, 0x00ff, 0x0010})
        emit(static_cast<std::uint16_t>(word));
    emit(0x4e72); // STOP #$2700.
    emit(0x2700);
    return rom;
}

void testMachine()
{
    acemd::Machine one(acemd::Cartridge::fromBytes(syntheticRom()));
    acemd::Machine split(acemd::Cartridge::fromBytes(syntheticRom()));
    constexpr auto ticks = acemd::Vdp::ticksPerLine * (262 + 224) + 1;
    one.runUntil(ticks);
    split.runUntil(145);
    split.runUntil(acemd::Vdp::ticksPerLine * 262 + 7);
    split.runUntil(ticks);
    checkScene(one.frame());
    require(one.frame().number == 2 && one.frame().hash() == 0x62069c3f77645525ull
        && one.frame().hash() == split.frame().hash()
        && one.diagnostics().mainStatus == acemd::CpuStatus::stopped, "68000 bus, VDP time or frame determinism");
    require(one.workRam()[0x10] == 0x11 && one.workRam()[0x11] == 0x11,
        "68000 long control write or data port read");
    one.reset();
    require(one.frame().number == 0 && pixel(one.frame(), 0, 0) == 0xff000000, "Reset VDP frame");
}

void testSpriteMask()
{
    acemd::Vdp vdp;
    spriteMaskScene(ports(vdp));
    scan(vdp, 225);
    require((vdp.readControl() & 0x20) == 0, "Masked sprites contributed to sprite collision");

    const auto rom = syntheticRom(RomScene::spriteMask);
    acemd::Machine original(acemd::Cartridge::fromBytes(rom));
    acemd::Machine restored(acemd::Cartridge::fromBytes(rom));
    constexpr auto start = 262 * acemd::Vdp::ticksPerLine;
    constexpr auto end = start + 224 * acemd::Vdp::ticksPerLine + 1;
    original.runUntil(start + 127 * acemd::Vdp::ticksPerLine + 1);
    restored.loadState(original.saveState("sprite mask"), "sprite mask");
    original.runUntil(end);
    restored.runUntil(end);
    const auto& frame = original.frame();
    require(frame.number == 2 && frame.width == 320 && frame.height == 224, "Sprite mask ROM frame size");
    require(pixel(frame, 48, 32) == green && pixel(frame, 32, 64) == red
        && pixel(frame, 48, 64) == 0xff000000, "X=0 did not mask only subsequent sprites in SAT order");
    require(pixel(frame, 48, 96) == 0xff000000, "Off-screen nonzero X did not arm the mask");
    require(pixel(frame, 48, 128) == 0xff000000 && pixel(frame, 48, 129) == green,
        "Sprite fetch budget did not carry X=0 masking across exactly one scanline");
    require(restored.frame().hash() == frame.hash(), "Sprite mask carry did not survive state restore");
}

void testWindowBoundary()
{
    const auto checkBoundary = [](const acemd::VideoFrame& frame) {
        constexpr auto white = 0xffffffffu;
        require(pixel(frame, 31, 32) == white, "Left Window moved with Plane A");
        require(pixel(frame, 32, 32) == green && pixel(frame, 33, 32) == red,
            "Left Window did not repeat the next Plane A tile pair for one pixel");
        require(pixel(frame, 38, 64) == green && pixel(frame, 39, 64) == red,
            "Left Window seven-pixel fragment ended at the wrong position");
        require(pixel(frame, 39, 96) == green && pixel(frame, 40, 96) == red,
            "Left Window eight-pixel fragment did not use the next pair");
        require(pixel(frame, 32, 128) == red && pixel(frame, 33, 128) == green
            && pixel(frame, 41, 128) == red, "Left Window nine-pixel fragment did not cross two tiles");
        require(pixel(frame, 38, 160) == red && pixel(frame, 39, 160) == green
            && pixel(frame, 46, 160) == green && pixel(frame, 47, 160) == red,
            "Left Window fifteen-pixel fragment did not cross two tiles");
        require(pixel(frame, 32, 0) == red && pixel(frame, 32, 192) == blue,
            "Column-aligned scroll incorrectly repeated a tile pair");
    };

    acemd::Vdp narrow;
    const auto write = ports(narrow);
    windowBoundaryScene(write, false);
    scan(narrow, 262);
    require(narrow.frame().width == 256, "H32 Window fixture width");
    checkBoundary(narrow.frame());
    reg(write, 17, 0);
    scan(narrow, 262);
    require(pixel(narrow.frame(), 32, 32) == cyan, "Disabled Window changed the Plane A tile fetch");
    reg(write, 17, 0x82);
    scan(narrow, 262);
    require(pixel(narrow.frame(), 0, 32) == cyan && pixel(narrow.frame(), 31, 32) == cyan,
        "Right Window changed the Plane A tile fetch");

    acemd::Machine machine(acemd::Cartridge::fromBytes(syntheticRom(RomScene::windowBoundary)));
    machine.runUntil(1662121);
    require(machine.frame().width == 320 && machine.frame().number == 2
        && machine.diagnostics().mainStatus == acemd::CpuStatus::stopped, "H40 Window ROM did not complete");
    checkBoundary(machine.frame());
}

void testSatCache()
{
    acemd::Vdp vdp;
    const auto write = ports(vdp);
    satCacheScene(write);
    scan(vdp, 262);
    const auto& frame = vdp.frame();
    require(pixel(frame, 40, 24) == green && pixel(frame, 48, 24) == blue,
        "SAT base change did not keep cached Y and size with the selected table's X and pattern");
    require(pixel(frame, 120, 48) == red && pixel(frame, 80, 112) == 0xff000000,
        "SAT base change replaced cached link data");
    command(write, 0xe010, 1);
    write(false, 256);
    scan(vdp, 262);
    require(pixel(frame, 120, 48) == 0xff000000 && pixel(frame, 120, 128) == red
        && pixel(frame, 40, 24) == green, "Writing active SAT Y did not update just the selected cache entry");
    command(write, 0xe002, 1);
    write(false, 1);
    scan(vdp, 262);
    require(pixel(frame, 48, 24) == 0xff000000 && pixel(frame, 80, 72) == blue
        && pixel(frame, 120, 128) == 0xff000000, "Writing active SAT size/link did not update the traversal");

    reg(write, 1, 0x54);
    reg(write, 19, 1);
    command(write, 0xe000, 0x21);
    vdp.stepTransfer(vdp.nextTransfer(), 168);
    scan(vdp, 262);
    require(pixel(frame, 40, 40) == green, "Bus DMA did not update cached SAT Y");

    command(write, 0x8000, 1);
    write(false, 184);
    reg(write, 15, 1);
    reg(write, 19, 1);
    reg(write, 21, 0);
    reg(write, 22, 0x80);
    reg(write, 23, 0xc0);
    command(write, 0xe000, 0x30);
    vdp.stepTransfer(vdp.nextTransfer(), 0);
    scan(vdp, 262);
    require(pixel(frame, 40, 56) == green, "VRAM Copy did not update the low byte of cached SAT Y");

    reg(write, 19, 1);
    reg(write, 23, 0x80);
    command(write, 0xdfff, 0x21);
    write(false, 0xc800);
    scan(vdp, 262);
    require(pixel(frame, 40, 72) == green, "VRAM Fill did not update the low byte of cached SAT Y");

    const auto rom = syntheticRom(RomScene::satCache);
    acemd::Machine machine(acemd::Cartridge::fromBytes(rom));
    acemd::Machine restored(acemd::Cartridge::fromBytes(rom));
    machine.runUntil(262 * acemd::Vdp::ticksPerLine + 1);
    restored.loadState(machine.saveState("SAT cache"), "SAT cache");
    machine.runUntil(1662121);
    restored.runUntil(1662121);
    require(machine.frame().width == 320 && machine.frame().number == 2
        && pixel(machine.frame(), 40, 24) == green && pixel(machine.frame(), 48, 24) == blue
        && pixel(machine.frame(), 120, 128) == red && pixel(machine.frame(), 80, 112) == 0xff000000,
        "SAT cache ROM did not retain or refresh the expected fields");
    require(machine.frame().hash() == restored.frame().hash(), "SAT cache contents changed after state restore");
}

void testReadBuffer()
{
    acemd::Vdp vdp;
    const auto write = ports(vdp);
    reg(write, 15, 2);
    command(write, 0xfffe, 1);
    write(false, 0x1234);
    write(false, 0x5678);
    command(write, 0x0020, 1);
    write(false, 0x9abc);
    command(write, 0xfffe, 0);
    require(vdp.nextTransfer() != acemd::Vdp::noTransfer && !vdp.holdsCpu(),
        "VRAM read command did not schedule an independent prefetch");
    vdp.stepTransfer(vdp.nextTransfer(), 0);
    require(vdp.readData() == 0x1234 && !vdp.holdsCpu(), "Completed prefetch was not ready on the data port");
    require(vdp.nextTransfer() != acemd::Vdp::noTransfer, "Consuming a word did not schedule another prefetch");
    vdp.stepTransfer(vdp.nextTransfer(), 0);
    require(vdp.readData() == 0x5678, "Continuous prefetch failed to wrap its address");
    command(write, 0x0020, 0);
    require(vdp.readData() == 0x9abc && vdp.holdsCpu(), "Read before prefetch completion did not wait for its slot");
    vdp.stepTransfer(vdp.nextTransfer(), 0);
    require(!vdp.holdsCpu(), "An early read stalled the CPU for the next prefetch too");

    const auto rom = syntheticRom(RomScene::readBuffer);
    acemd::Machine machine(acemd::Cartridge::fromBytes(rom));
    acemd::Machine pending(acemd::Cartridge::fromBytes(rom));
    acemd::Machine ready(acemd::Cartridge::fromBytes(rom));
    constexpr std::array<std::uint8_t, 8> nops{0x4e, 0x71, 0x4e, 0x71, 0x4e, 0x71, 0x4e, 0x71};
    const auto startOfWait = static_cast<unsigned>(std::ranges::search(rom, nops).begin() - rom.begin());
    const auto saveAt = [&](acemd::Machine& restored, unsigned pc) {
        while (machine.diagnostics().ticks < 10000 && machine.diagnostics().mainPc < pc)
            machine.runUntil(machine.diagnostics().ticks + 1);
        require(machine.diagnostics().mainPc == pc, "VRAM read ROM did not reach the snapshot point");
        restored.loadState(machine.saveState("VRAM prefetch"), "VRAM prefetch");
    };
    saveAt(pending, startOfWait);
    saveAt(ready, startOfWait + nops.size());
    machine.runUntil(1662121);
    pending.runUntil(1662121);
    ready.runUntil(1662121);
    const auto ram = machine.workRam();
    constexpr std::array<std::uint8_t, 8> expected{0, 0x0e, 0x0e, 0, 0, 0xe0, 0, 0xee};
    require(std::ranges::equal(ram.subspan(0x30, expected.size()), expected), "VRAM reads or prefetch wrap in synthetic ROM");
    const auto& frame = machine.frame();
    require(pixel(frame, 72, 40) == red && pixel(frame, 104, 40) == blue && pixel(frame, 136, 40) == green
        && pixel(frame, 168, 40) == 0xff00ffff, "VRAM readings did not reach all four display swatches");
    require(pending.frame().hash() == frame.hash() && ready.frame().hash() == frame.hash(),
        "VRAM read result changed after restoring a pending or completed prefetch");
}

void testInterlaceSnapshot()
{
    acemd::Machine original(acemd::Cartridge::fromBytes(syntheticRom(RomScene::interlace)));
    acemd::Machine restored(acemd::Cartridge::fromBytes(syntheticRom(RomScene::interlace)));
    original.enableInterlacedPresentation();
    restored.enableInterlacedPresentation();
    // Capture partway through the odd field, with the even field already published.
    original.runUntil(acemd::Vdp::ticksPerLine * (262 * 2 + 73) + 1);
    require(original.frame().height == 448, "Snapshot fixture did not enter interlace mode");
    const auto state = original.saveState("interlace");
    restored.runUntil(original.diagnostics().ticks);
    require(restored.presentationFrame().field == acemd::VideoFrame::Field::progressive,
        "Fixture did not finish a host field before restore");
    restored.loadState(state, "interlace");
    require(restored.frame().height == 448 && restored.frame().field == original.frame().field
        && restored.frame().hash() == original.frame().hash(),
        "Interlaced frame did not restore");
    require(restored.presentationFrame().field == restored.frame().field,
        "A pre-restore host frame was reused after restore");
    constexpr auto endOfField = acemd::Vdp::ticksPerLine * (262 * 2 + 224) + 1;
    original.runUntil(endOfField);
    restored.runUntil(endOfField);
    require(original.frame().hash() == restored.frame().hash()
        && original.saveState("interlace") == restored.saveState("interlace"),
        "Partially drawn interlaced field did not continue identically after restore");
    require(restored.presentationFrame().field == restored.frame().field,
        "A partially rendered host field was presented after restore");
    constexpr auto nextField = endOfField + acemd::Vdp::ticksPerLine * 262;
    original.runUntil(nextField);
    restored.runUntil(nextField);
    require(restored.presentationFrame().field == acemd::VideoFrame::Field::progressive
        && restored.presentationFrame().hash() == original.presentationFrame().hash(),
        "Rendering did not resume with the first full host field after restore");
}

void testInterlacePresentation()
{
    acemd::win32::Deinterlacer deinterlacer;
    acemd::VideoFrame frame;
    using Field = acemd::VideoFrame::Field;
    constexpr unsigned width = 33;
    frame.width = width;
    frame.height = 4;
    frame.field = Field::even;
    constexpr std::uint32_t dark = 0xff000000, light = 0xffffffff;
    for (unsigned x = 0; x < width; ++x) {
        frame.pixels[x] = x < 6 ? dark : light;
        frame.pixels[width + x] = 0xff0000ff;
        frame.pixels[2 * width + x] = x < 8 ? dark : light;
        frame.pixels[3 * width + x] = 0xff0000ff;
    }
    const auto edge = deinterlacer.pixels(frame);
    require(edge[width + 6] == dark && edge[width + 7] == light && edge[3 * width + 8] == light,
        "Fallback interpolation used an older field or blurred a clean sloping edge");

    frame.field = Field::progressive;
    require(std::ranges::equal(deinterlacer.pixels(frame), frame.visiblePixels()), "Progressive output was filtered");
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    try {
        if (argc == 3) {
            const auto option = std::filesystem::path(argv[1]);
            require(option == "--write-rom" || option == "--write-mask-rom" || option == "--write-window-rom"
                || option == "--write-sat-rom" || option == "--write-read-rom",
                "Unknown synthetic ROM fixture");
            const auto rom = syntheticRom(option == "--write-mask-rom" ? RomScene::spriteMask
                : option == "--write-window-rom" ? RomScene::windowBoundary
                : option == "--write-sat-rom" ? RomScene::satCache
                : option == "--write-read-rom" ? RomScene::readBuffer : RomScene::basic);
            std::ofstream output(std::filesystem::path(argv[2]), std::ios::binary);
            output.write(reinterpret_cast<const char*>(rom.data()), rom.size());
            output.close();
            require(static_cast<bool>(output), "Could not write the VDP synthetic ROM");
            return 0;
        }
        testPorts();
        acemd::Vdp vdp;
        scene(ports(vdp));
        scan(vdp, 225);
        checkScene(vdp.frame());
        testScrollWindowAndFlips();
        testRasterSamplesPalette();
        testShadowHighlight();
        testScrollTables();
        testFineColumnScroll();
        testInterlace();
        testSpriteOrderAndLimits();
        testMachine();
        testSpriteMask();
        testWindowBoundary();
        testSatCache();
        testReadBuffer();
        testInterlaceSnapshot();
        testInterlacePresentation();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
