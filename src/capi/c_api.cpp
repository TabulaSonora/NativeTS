#include "tabulasonora/c_api.h"

#include "tabulasonora/note_renderer.hpp"
#include "tabulasonora/render_options.hpp"
#include "tabulasonora/rom_image.hpp"
#include "tabulasonora/sequence_player.hpp"
#include "tabulasonora/smf_reader.hpp"
#include "tabulasonora/tone_generator.hpp"

#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// The handles are the C++ objects plus whatever has to live beside them. Each owns what the C++
// API says the caller must keep alive -- the ROM its bytes, the generator its channel mask -- so the
// C side has nothing to hold but the handle.
struct ts_rom {
    std::vector<std::uint8_t> bytes;
    std::optional<ts::RomImage> image;
};

struct ts_renderer {
    explicit ts_renderer(const ts::RomImage& rom) : notes(rom) {}
    ts::NoteRenderer notes;
};

struct ts_generator {
    ts_generator(ts::NoteRenderer& notes, const ts::ToneGeneratorOptions& options)
        : generator(notes, with_mask(options, mask))
    {
    }

    static ts::ToneGeneratorOptions with_mask(ts::ToneGeneratorOptions options,
                                              const ts::ChannelMask& mask)
    {
        options.channels = &mask;
        return options;
    }

    // Declared first, so it exists before the generator that keeps a pointer to it.
    ts::ChannelMask mask;
    ts::ToneGenerator generator;
};

struct ts_sequence {
    ts_sequence(ts::ToneGenerator& generator, ts::smf::Song song) : player(generator, std::move(song)) {}
    ts::SequencePlayer player;
};

namespace {

thread_local std::string last_error;

void fail(const char* what) noexcept
{
    try {
        last_error = what;
    } catch (...) {
        // Out of memory while recording an error: the return value still says it failed.
    }
}

/// Runs `body`, turning any exception into `fallback` and a recorded message.
template <typename T, typename Body>
T guarded(T fallback, Body&& body) noexcept
{
    try {
        return body();
    } catch (const std::exception& error) {
        fail(error.what());
    } catch (...) {
        fail("unknown error");
    }
    return fallback;
}

ts::RomVerification to_verification(int value)
{
    switch (value) {
    case TS_VERIFY_FULL: return ts::RomVerification::full;
    case TS_VERIFY_QUICK: return ts::RomVerification::quick;
    case TS_VERIFY_NONE: return ts::RomVerification::none;
    default: throw std::invalid_argument("unknown verification level " + std::to_string(value));
    }
}

ts::ToneMap to_map(int value)
{
    switch (value) {
    case TS_MAP_SC55: return ts::ToneMap::sc55;
    case TS_MAP_SC88: return ts::ToneMap::sc88;
    case TS_MAP_SC88PRO: return ts::ToneMap::sc88pro;
    case TS_MAP_SC8820: return ts::ToneMap::sc8820;
    case TS_MAP_XG: return ts::ToneMap::xg;
    default: throw std::invalid_argument("unknown tone map " + std::to_string(value));
    }
}

ts_rom* adopt(std::vector<std::uint8_t> bytes, int verification, std::string name)
{
    auto rom = std::make_unique<ts_rom>();
    rom->bytes = std::move(bytes);
    rom->image.emplace(ts::RomImage::from_memory(std::span<const std::uint8_t>{rom->bytes},
                                                 to_verification(verification), nullptr,
                                                 std::move(name)));
    return rom.release();
}

void require(const void* handle, const char* what)
{
    if (handle == nullptr) {
        throw std::invalid_argument(std::string{what} + " is null");
    }
}

std::span<float> plane(float* data, std::size_t frames)
{
    if (data == nullptr && frames != 0) {
        throw std::invalid_argument("output buffer is null");
    }
    return {data, frames};
}

} // namespace

extern "C" {

const char* ts_last_error(void)
{
    return last_error.c_str();
}

ts_rom* ts_rom_open(const char* path, int verification)
{
    return guarded<ts_rom*>(nullptr, [&] {
        require(path, "path");
        // UTF-8 in, whatever the platform's native path type is out. Reading through
        // std::filesystem rather than RomImage::open is what makes a non-ANSI path work on
        // Windows, where the file source opens with CreateFileA.
        const std::u8string utf8{reinterpret_cast<const char8_t*>(path)};
        const std::filesystem::path native{utf8};
        std::ifstream stream{native, std::ios::binary};
        if (!stream) {
            throw std::runtime_error("cannot open '" + std::string{path} + "'");
        }
        std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>{stream},
                                        std::istreambuf_iterator<char>{}};
        // UTF-8 out as in: filename().string() would narrow through the ANSI code page and
        // throw for characters it cannot represent.
        const auto name_utf8 = native.filename().u8string();
        return adopt(std::move(bytes), verification,
                     std::string(name_utf8.begin(), name_utf8.end()));
    });
}

ts_rom* ts_rom_open_memory(const uint8_t* data, size_t length, int verification)
{
    return guarded<ts_rom*>(nullptr, [&] {
        require(data, "data");
        return adopt(std::vector<std::uint8_t>(data, data + length), verification, "<memory>");
    });
}

void ts_rom_free(ts_rom* rom)
{
    delete rom;
}

const char* ts_rom_build_id(const ts_rom* rom)
{
    return rom != nullptr ? rom->image->build().id().c_str() : "";
}

const char* ts_rom_build_description(const ts_rom* rom)
{
    return rom != nullptr ? rom->image->build().description().c_str() : "";
}

ts_renderer* ts_renderer_new(const ts_rom* rom)
{
    return guarded<ts_renderer*>(nullptr, [&] {
        require(rom, "rom");
        return new ts_renderer(*rom->image);
    });
}

void ts_renderer_free(ts_renderer* renderer)
{
    delete renderer;
}

ts_generator_options ts_generator_options_default(void)
{
    const ts::ToneGeneratorOptions defaults;
    ts_generator_options options{};
    options.polyphony = defaults.polyphony;
    options.ports = defaults.ports;
    options.event_delay_blocks = defaults.event_delay_blocks;
    options.bypass_output_filter = defaults.bypass_output_filter ? 1 : 0;
    options.map = static_cast<int>(defaults.map);
    options.drum_channel = defaults.drum_channel;
    options.reverb = defaults.reverb ? 1 : 0;
    options.chorus = defaults.chorus ? 1 : 0;
    options.delay = defaults.delay ? 1 : 0;
    options.efx = defaults.efx ? 1 : 0;
    options.extended_interpolation = defaults.extended_interpolation ? 1 : 0;
    options.flush_before_sysex = defaults.flush_before_sysex ? 1 : 0;
    options.output_gain = defaults.output_gain;
    return options;
}

ts_generator* ts_generator_new(ts_renderer* renderer, const ts_generator_options* options)
{
    return guarded<ts_generator*>(nullptr, [&] {
        require(renderer, "renderer");
        const ts_generator_options given =
            options != nullptr ? *options : ts_generator_options_default();

        ts::ToneGeneratorOptions converted;
        converted.polyphony = given.polyphony;
        converted.ports = given.ports;
        converted.event_delay_blocks = given.event_delay_blocks;
        converted.bypass_output_filter = given.bypass_output_filter != 0;
        converted.map = to_map(given.map);
        converted.drum_channel = given.drum_channel;
        converted.reverb = given.reverb != 0;
        converted.chorus = given.chorus != 0;
        converted.delay = given.delay != 0;
        converted.efx = given.efx != 0;
        converted.extended_interpolation = given.extended_interpolation != 0;
        converted.flush_before_sysex = given.flush_before_sysex != 0;
        converted.output_gain = given.output_gain;
        return new ts_generator(renderer->notes, converted);
    });
}

void ts_generator_free(ts_generator* generator)
{
    delete generator;
}

void ts_generator_reset(ts_generator* generator)
{
    if (generator != nullptr) {
        generator->generator.reset();
    }
}

int ts_generator_send_channel(ts_generator* generator, int status, int data1, int data2)
{
    return guarded(-1, [&] {
        require(generator, "generator");
        generator->generator.send_channel(status, data1, data2);
        return 0;
    });
}

int ts_generator_send_channel_at(ts_generator* generator, int sample_offset, int status, int data1,
                                 int data2)
{
    return guarded(-1, [&] {
        require(generator, "generator");
        generator->generator.send_channel_at(sample_offset, status, data1, data2);
        return 0;
    });
}

int ts_generator_send_sysex(ts_generator* generator, const uint8_t* bytes, size_t length)
{
    return guarded(-1, [&] {
        require(generator, "generator");
        require(bytes, "bytes");
        generator->generator.send_sysex(std::span<const std::uint8_t>{bytes, length});
        return 0;
    });
}

int ts_generator_send_sysex_at(ts_generator* generator, int sample_offset, const uint8_t* bytes,
                               size_t length)
{
    return guarded(-1, [&] {
        require(generator, "generator");
        require(bytes, "bytes");
        generator->generator.send_sysex_at(sample_offset,
                                           std::span<const std::uint8_t>{bytes, length});
        return 0;
    });
}

int ts_generator_render(ts_generator* generator, float* left, float* right, size_t frames)
{
    return guarded(-1, [&] {
        require(generator, "generator");
        generator->generator.render(plane(left, frames), plane(right, frames));
        return 0;
    });
}

void ts_generator_set_output_gain(ts_generator* generator, double gain)
{
    if (generator != nullptr) {
        generator->generator.set_output_gain(gain);
    }
}

int ts_generator_active_voices(const ts_generator* generator)
{
    return generator != nullptr ? generator->generator.active_voices() : 0;
}

void ts_generator_set_muted(ts_generator* generator, int part, int muted)
{
    if (generator != nullptr && part >= 0 && part < ts::ChannelMask::channel_count) {
        generator->mask.set_muted(part, muted != 0);
    }
}

void ts_generator_set_soloed(ts_generator* generator, int part, int soloed)
{
    if (generator != nullptr && part >= 0 && part < ts::ChannelMask::channel_count) {
        generator->mask.set_soloed(part, soloed != 0);
    }
}

void ts_generator_clear_mutes(ts_generator* generator)
{
    if (generator != nullptr) {
        generator->mask.reset();
    }
}

ts_sequence* ts_sequence_new(ts_generator* generator, const uint8_t* data, size_t length)
{
    return guarded<ts_sequence*>(nullptr, [&] {
        require(generator, "generator");
        require(data, "data");
        ts::smf::Song song = ts::smf::load(std::span<const std::uint8_t>{data, length},
                                           TS_SAMPLE_RATE);
        return new ts_sequence(generator->generator, std::move(song));
    });
}

void ts_sequence_free(ts_sequence* sequence)
{
    delete sequence;
}

int ts_sequence_render(ts_sequence* sequence, float* left, float* right, size_t frames)
{
    return guarded(-1, [&] {
        require(sequence, "sequence");
        sequence->player.render(plane(left, frames), plane(right, frames));
        return 0;
    });
}

int ts_sequence_seek(ts_sequence* sequence, int64_t sample)
{
    return guarded(-1, [&] {
        require(sequence, "sequence");
        sequence->player.seek(sample < 0 ? 0 : sample);
        return 0;
    });
}

int64_t ts_sequence_position(const ts_sequence* sequence)
{
    return sequence != nullptr ? sequence->player.position() : 0;
}

int64_t ts_sequence_length(const ts_sequence* sequence)
{
    return sequence != nullptr ? sequence->player.last_event_position() : 0;
}

int ts_sequence_at_end(const ts_sequence* sequence)
{
    return sequence == nullptr || sequence->player.at_end() ? 1 : 0;
}

void ts_sequence_set_spread_bursts(ts_sequence* sequence, int spread)
{
    if (sequence != nullptr) {
        sequence->player.set_spread_bursts(spread != 0);
    }
}

} // extern "C"
