#include "tabulasonora/c_api.h"

#include "test_data.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace {

float peak(const std::vector<float>& samples)
{
    float result = 0.0F;
    for (const float sample : samples) {
        result = std::max(result, std::abs(sample));
    }
    return result;
}

/// A format 0 file: one middle C, held for a quarter at 120 bpm and 96 ticks per quarter.
std::vector<std::uint8_t> one_note_smf()
{
    std::vector<std::uint8_t> track{
        0x00, 0x90, 60, 100,     // note on
        0x60, 0x80, 60, 0,       // note off after 96 ticks
        0x00, 0xFF, 0x2F, 0x00,  // end of track
    };
    std::vector<std::uint8_t> file{'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
                                   'M', 'T', 'r', 'k', 0, 0, 0,
                                   static_cast<std::uint8_t>(track.size())};
    file.insert(file.end(), track.begin(), track.end());
    return file;
}

} // namespace

TEST_CASE("the C interface reports failures instead of throwing", "[capi]")
{
    CHECK(ts_rom_open("this file does not exist.dll", TS_VERIFY_QUICK) == nullptr);
    CHECK(std::string{ts_last_error()}.find("cannot open") != std::string::npos);

    CHECK(ts_renderer_new(nullptr) == nullptr);
    CHECK(ts_generator_render(nullptr, nullptr, nullptr, 0) == -1);
    CHECK(std::string{ts_last_error()} == "generator is null");

    const ts_generator_options defaults = ts_generator_options_default();
    CHECK(defaults.polyphony == 64);
    CHECK(defaults.map == TS_MAP_SC8820);
    CHECK(defaults.output_gain == 1.0);
}

TEST_CASE("the C interface plays a note and a file", "[capi][rom]")
{
    const auto path = ts::testdata::require_sccore();

    ts_rom* rom = ts_rom_open(path.string().c_str(), TS_VERIFY_QUICK);
    REQUIRE(rom != nullptr);
    CHECK(std::string{ts_rom_build_id(rom)}.empty() == false);

    ts_renderer* renderer = ts_renderer_new(rom);
    REQUIRE(renderer != nullptr);

    ts_generator* generator = ts_generator_new(renderer, nullptr);
    REQUIRE(generator != nullptr);

    std::vector<float> left(TS_SAMPLE_RATE / 2);
    std::vector<float> right(left.size());

    SECTION("live")
    {
        REQUIRE(ts_generator_send_channel(generator, 0x90, 60, 100) == 0);
        REQUIRE(ts_generator_render(generator, left.data(), right.data(), left.size()) == 0);
        CHECK(peak(left) > 0.001F);
        CHECK(ts_generator_active_voices(generator) > 0);

        // A muted part stays silent.
        ts_generator_reset(generator);
        ts_generator_set_muted(generator, 0, 1);
        REQUIRE(ts_generator_send_channel(generator, 0x90, 64, 100) == 0);
        REQUIRE(ts_generator_render(generator, left.data(), right.data(), left.size()) == 0);
        CHECK(peak(left) == 0.0F);
        ts_generator_clear_mutes(generator);
    }

    SECTION("sequence")
    {
        const auto smf = one_note_smf();
        ts_sequence* sequence = ts_sequence_new(generator, smf.data(), smf.size());
        REQUIRE(sequence != nullptr);
        CHECK(ts_sequence_length(sequence) == TS_SAMPLE_RATE / 2);

        REQUIRE(ts_sequence_render(sequence, left.data(), right.data(), left.size()) == 0);
        CHECK(peak(left) > 0.001F);
        CHECK(ts_sequence_position(sequence) == static_cast<std::int64_t>(left.size()));

        for (int block = 0; block < 20 && ts_sequence_at_end(sequence) == 0; ++block) {
            REQUIRE(ts_sequence_render(sequence, left.data(), right.data(), left.size()) == 0);
        }
        CHECK(ts_sequence_at_end(sequence) == 1);

        REQUIRE(ts_sequence_seek(sequence, 0) == 0);
        CHECK(ts_sequence_position(sequence) == 0);
        CHECK(ts_sequence_at_end(sequence) == 0);

        ts_sequence_free(sequence);
    }

    ts_generator_free(generator);
    ts_renderer_free(renderer);
    ts_rom_free(rom);
}
