#include "machine.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

constexpr char usage[] = "Usage: acemd_headless [--bios] IMAGE MASTER_TICKS [--frame-hash] [--wav FILE]"
    " [--md-audio-profile ID] [--cd-audio-profile ID] [--audio-output md|cd-rca|cd-rca-cable]"
    " [--sram | --bram] [--disc CUE_OR_CHD [--start-at TICKS] [--c-at TICKS]]\n";

bool sameFile(const std::filesystem::path& left, const std::filesystem::path& right)
{
    return std::filesystem::absolute(left).lexically_normal() == std::filesystem::absolute(right).lexically_normal()
        || (std::filesystem::exists(left) && std::filesystem::exists(right)
            && std::filesystem::equivalent(left, right));
}

class Wav {
public:
    Wav(const std::filesystem::path& path, std::uint64_t frames)
    {
        constexpr unsigned alignment = 4;
        if (frames > (0xffffffffu - 36u) / alignment)
            throw std::runtime_error("PCM output exceeds the RIFF size limit");
        const auto bytes = static_cast<std::uint32_t>(frames * alignment);
        output_.open(path, std::ios::binary);
        output_.exceptions(std::ios::failbit | std::ios::badbit);
        output_.write("RIFF", 4); field(bytes + 36, 4);
        output_.write("WAVEfmt ", 8); field(16, 4);
        field(1, 2); field(2, 2); // PCM, stereo.
        field(acemd::Audio::sampleRate, 4); field(acemd::Audio::sampleRate * alignment, 4);
        field(alignment, 2); field(16, 2);
        output_.write("data", 4); field(bytes, 4);
    }

    void write(std::span<const acemd::PcmFrame> frames)
    {
        for (const auto frame : frames) {
            field(static_cast<std::uint16_t>(frame.left), 2);
            field(static_cast<std::uint16_t>(frame.right), 2);
        }
    }

    void close() { output_.close(); }

private:
    void field(std::uint32_t value, unsigned size)
    {
        unsigned char bytes[4]{};
        for (unsigned i = 0; i < size; ++i)
            bytes[i] = static_cast<unsigned char>(value >> (8 * i));
        output_.write(reinterpret_cast<const char*>(bytes), size);
    }
    std::ofstream output_;
};

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    const bool bios = argc > 1 && std::filesystem::path(argv[1]) == "--bios";
    const int imageIndex = bios ? 2 : 1;
    if (argc <= imageIndex + 1) {
        std::cerr << usage;
        return 2;
    }
    try {
        bool frameHash = false;
        bool persistSram = false;
        bool persistBram = false;
        std::optional<std::filesystem::path> wavPath;
        std::optional<std::filesystem::path> cuePath;
        std::optional<acemd::AnalogProfile> mdProfile, cdProfile;
        std::optional<acemd::AnalogOutput> audioOutput;
        constexpr acemd::PadButton buttons[]{acemd::PadButton::start, acemd::PadButton::c};
        std::array<std::optional<std::uint64_t>, std::size(buttons)> pressAt;
        for (int i = imageIndex + 2; i < argc; ++i) {
            const std::filesystem::path option(argv[i]);
            if (option == "--frame-hash" && !frameHash)
                frameHash = true;
            else if (option == "--sram" && !persistSram && !bios)
                persistSram = true;
            else if (option == "--bram" && !persistBram && bios)
                persistBram = true;
            else if (option == "--wav" && !wavPath && i + 1 < argc)
                wavPath = argv[++i];
            else if (i + 1 < argc && (option == "--audio-profile" || option == "--md-audio-profile"
                         || option == "--cd-audio-profile")) {
                const auto profile = acemd::findAnalogProfile(std::filesystem::path(argv[++i]).string());
                if (!profile)
                    throw std::runtime_error("Unknown analog audio profile");
                const bool cd = *profile == acemd::AnalogProfile::legacy ? option == "--cd-audio-profile"
                    : acemd::isCdProfile(*profile);
                auto& selected = cd ? cdProfile : mdProfile;
                if (selected || (cd && option == "--md-audio-profile") || (!cd && option == "--cd-audio-profile"))
                    throw std::runtime_error("Specify one analog profile of the correct type per system");
                selected = *profile;
            } else if (option == "--audio-output" && !audioOutput && i + 1 < argc) {
                audioOutput = acemd::findAnalogOutput(std::filesystem::path(argv[++i]).string());
                if (!audioOutput)
                    throw std::runtime_error("Unknown analog audio output");
            } else if (option == "--disc" && bios && !cuePath && i + 1 < argc)
                cuePath = argv[++i];
            else if (bios && i + 1 < argc && (option == "--start-at" || option == "--c-at")) {
                auto& press = pressAt[option == "--start-at" ? 0 : 1];
                const auto value = std::filesystem::path(argv[++i]).string();
                std::uint64_t tick{};
                const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), tick);
                if (press || error != std::errc{} || end != value.data() + value.size())
                    throw std::runtime_error("Specify each button at most once with unsigned decimal ticks");
                press = tick;
            } else {
                std::cerr << usage;
                return 2;
            }
        }
        const auto argument = std::filesystem::path(argv[imageIndex + 1]).string();
        std::uint64_t ticks{};
        const auto [end, error] = std::from_chars(argument.data(), argument.data() + argument.size(), ticks);
        if (error != std::errc{} || end != argument.data() + argument.size()) {
            std::cerr << "MASTER_TICKS must be an unsigned decimal integer\n";
            return 2;
        }

        const std::filesystem::path image(argv[imageIndex]);
        for (const auto press : pressAt) {
            if (press && (!cuePath || *press >= ticks))
                throw std::runtime_error("A button press requires a disc and a tick before MASTER_TICKS");
        }
        if (wavPath && sameFile(image, *wavPath))
            throw std::runtime_error("WAV output would overwrite the input image");
        std::unique_ptr<acemd::Machine> instance;
        if (bios) {
            auto disc = cuePath ? std::optional{acemd::DiscImage::load(*cuePath)} : std::nullopt;
            if (disc && wavPath && disc->usesFile(*wavPath))
                throw std::runtime_error("WAV output would overwrite the disc image");
            auto firmware = acemd::CdBios::load(image, persistBram);
            if (wavPath && persistBram) {
                auto temporary = firmware.bramPath();
                temporary += ".tmp";
                if (sameFile(firmware.bramPath(), *wavPath) || sameFile(temporary, *wavPath))
                    throw std::runtime_error("WAV output conflicts with the BRAM path");
            }
            instance = std::make_unique<acemd::Machine>(std::move(firmware), std::move(disc));
        } else {
            auto cartridge = acemd::Cartridge::load(image, persistSram);
            if (wavPath && !cartridge.sramPath().empty()) {
                auto temporary = cartridge.sramPath();
                temporary += ".tmp";
                if (sameFile(cartridge.sramPath(), *wavPath) || sameFile(temporary, *wavPath))
                    throw std::runtime_error("WAV output conflicts with the SRAM path");
            }
            instance = std::make_unique<acemd::Machine>(std::move(cartridge));
        }
        auto& machine = *instance;
        machine.setAnalogSettings({mdProfile.value_or(acemd::AnalogProfile::legacy),
            cdProfile.value_or(acemd::AnalogProfile::legacy), audioOutput.value_or(acemd::AnalogOutput::md)});
        std::optional<Wav> wav;
        const std::uint64_t hz = machine.clockHz();
        if (wavPath) {
            wav.emplace(*wavPath, (ticks / hz) * acemd::Audio::sampleRate
                + (ticks % hz) * acemd::Audio::sampleRate / hz);
        }
        for (std::uint64_t now = 0; now < ticks;) {
            auto length = std::min(ticks - now, hz);
            std::uint16_t heldButtons{};
            for (unsigned i = 0; i < pressAt.size(); ++i) {
                if (!pressAt[i])
                    continue;
                if (now < *pressAt[i]) {
                    length = std::min(length, *pressAt[i] - now);
                } else if (const auto held = now - *pressAt[i]; held < hz / 4) {
                    heldButtons |= acemd::padBit(buttons[i]);
                    length = std::min(length, hz / 4 - held);
                }
            }
            machine.setPadButtons(0, heldButtons);
            now += length;
            machine.runUntil(now);
            if (wav)
                wav->write(machine.audioFrames());
            machine.clearAudioFrames();
        }
        if (wav)
            wav->close();
        machine.savePersistentRam();
        const auto state = machine.diagnostics();
        const char* status = state.mainStatus == acemd::CpuStatus::running ? "running"
            : state.mainStatus == acemd::CpuStatus::stopped ? "stopped" : "fault";
        std::cout << "ticks=" << state.ticks << " 68k=" << status << std::hex << std::setfill('0')
            << " pc=" << std::setw(6) << state.mainPc << " z80_pc=" << std::setw(4) << state.soundPc
            << " z80_fault=" << state.soundFault << " ram0=" << std::setw(2)
            << static_cast<unsigned>(machine.workRam().front()) << '\n';
        if (frameHash) {
            const auto& frame = machine.frame();
            std::cout << std::dec << "frame=" << frame.number << " size=" << frame.width << 'x' << frame.height
                << " rgba_fnv1a=" << std::hex << std::setw(16) << frame.hash() << '\n';
        }
        if (state.cd) {
            std::cout << std::hex << "sub_pc=" << std::setw(6) << state.cd->pc
                << " main_flags=" << std::setw(2) << static_cast<unsigned>(state.cd->mainFlags)
                << " sub_flags=" << std::setw(2) << static_cast<unsigned>(state.cd->subFlags)
                << std::dec << " sub_cycles=" << state.cd->cycles << " sub_reset=" << state.cd->reset
                << " sub_busreq=" << state.cd->busRequested << " sub_stopped=" << state.cd->stopped
                << " sub_fault=" << state.cd->fault << '\n';
            if (state.cd->discMounted)
                std::cout << "cdd_status=" << state.cd->driveStatus << " lba=" << state.cd->lba
                    << " decoded_sectors=" << state.cd->decodedSectors << " cd_host_bytes=" << state.cd->hostBytes
                    << " cd_dma_bytes=" << state.cd->dmaBytes << " gfx_jobs=" << state.cd->graphicsJobs << '\n';
        }
        return state.mainStatus == acemd::CpuStatus::fault || state.soundFault || (state.cd && state.cd->fault) ? 1 : 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
