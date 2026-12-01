#include "tabulasonora/insertion_effect.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace ts {
namespace {

// ---------------------------------------------------------------------------------------------
// DLL layout. Everything here is `.rdata`, where the virtual-to-file adjustment is the same
// -0x1000 the other table readers use. Offsets are pinned to SOUND Canvas VA 1.1.6.
// ---------------------------------------------------------------------------------------------

constexpr std::int64_t image_base = 0x180000000LL;
constexpr std::int64_t section_adjust = 0x1000;

[[nodiscard]] constexpr std::int64_t file_offset(std::int64_t virtual_address) noexcept
{
    return virtual_address - image_base - section_adjust;
}

/// The EFX directory: 66 records of 0x28 bytes. The `g_fx_type_to_algo_map` symbol lands on the
/// type key 12 bytes in; this is the true record start.
constexpr std::int64_t directory_offset = file_offset(0x181895660);
constexpr int directory_records = 66;
constexpr int directory_stride = 0x28;

/// `PTR_DAT_1818953d0`: 67 pointers, one per dispatch index, to the per-algorithm register width
/// maps `fx_reg_write` consults (0 = byte, 1 = 16-bit high half, 2 = 16-bit low half).
///
/// The maps themselves live in `.data`, and some — Thru's among them — sit past the section's
/// raw bytes, in BSS: their content is *zeros*, meaning every register is a plain byte register.
/// So the read has to be section-aware where every other table is happily `.rdata`.
constexpr std::int64_t width_map_pointers_offset = file_offset(0x1818953D0);
constexpr int dispatch_count = 67;

/// `.data` for this build: virtual base, raw file base, raw size. Bytes past the raw size are
/// zero-initialised at load.
constexpr std::int64_t data_virtual = 0x181A09000;
constexpr std::int64_t data_raw = 0x1A07C00;
constexpr std::int64_t data_raw_size = 0x8600;

/// `fx_set_algo_index` reads a {u16 offset, u16 count} slice per dispatch index out of
/// `0x18199E630` and pours that many packed values from `0x18198F580` into registers
/// `0x8A`–`0x1EF`. The values are raw u32 register words — bit 15 is the scale select
/// `fx_reg_write` honours, which is why they are not plain bytes.
constexpr std::int64_t preset_slices_offset = file_offset(0x18199E630);
constexpr std::int64_t preset_data_offset = file_offset(0x18198F580);

// Parameter curves of the Overdrive/Distortion apply handler (`fx_param_apply_53a10`).
constexpr std::int64_t drive_curve_a_offset = file_offset(0x18198C160); // → reg 0xA5
constexpr std::int64_t drive_curve_b_offset = file_offset(0x18198E3C0); // → reg 0xD9
constexpr std::int64_t pan_left_offset = file_offset(0x18198BE60); // → reg 0x11B
constexpr std::int64_t pan_right_offset = file_offset(0x18198BFE0); // → reg 0x11C
constexpr std::int64_t level_curve_offset = file_offset(0x18198B360); // → regs 0x80, 0x1F0
constexpr std::int64_t amp_switch_a_offset = file_offset(0x181897364); // → reg 0x10C
constexpr std::int64_t amp_switch_b_offset = file_offset(0x181897354); // → reg 0x10B
constexpr std::int64_t low_gain_f_offset = file_offset(0x18198A5C0); // → reg 0x10F
constexpr std::int64_t low_gain_d_offset = file_offset(0x18198A9C0); // → reg 0x10D
constexpr std::int64_t low_gain_h_offset = file_offset(0x18198A8C0); // → reg 0x111
constexpr std::int64_t high_gain_f_offset = file_offset(0x18198A7C0); // → reg 0x115
constexpr std::int64_t high_gain_d_offset = file_offset(0x18198ADE0); // → reg 0x113
constexpr std::int64_t high_gain_h_offset = file_offset(0x18198ACE0); // → reg 0x117

/// The amp-simulator register bank (`chorus_load_algo_regs` — the name is historical, the routine
/// programs any 0x13-register bank): the register numbers live at `0x181896F50` and the per-type
/// values in sixteen four-entry tables, indexed by amp type 0–3.
constexpr std::int64_t amp_bank_registers_offset = file_offset(0x181896F50);
constexpr int amp_bank_register_count = 0x13;

// The EFX Reverb (`fx_process` @ 0x180056560, the record's own apply handler). Its Character
// parameter programs a register bank — two 16-bit registers at `0x181897148`, seventeen byte
// registers at `0x18189714C` — first with the defaults at `0x18198EE18`, then with one of six
// per-character value tables (2 × u16, 16 low bytes, and a final byte for register 0x9F), and
// pours a 32-entry tap program into the delay-line index array the algorithm reads.
constexpr std::int64_t reverb_bank_regs16_offset = file_offset(0x181897148);
constexpr std::int64_t reverb_bank_regs8_offset = file_offset(0x18189714C);
constexpr std::int64_t reverb_bank_defaults_offset = file_offset(0x18198EE18);
constexpr std::int64_t reverb_default_taps_offset = file_offset(0x18198F320);
constexpr std::int64_t reverb_char_tap_pointers = file_offset(0x181897178);
constexpr std::int64_t reverb_char_value_pointers = file_offset(0x1818971B0);
constexpr std::int64_t reverb_fallback_taps_offset = file_offset(0x18198F4B0);
constexpr std::int64_t reverb_fallback_values_offset = file_offset(0x18198F530);
constexpr std::int64_t reverb_lpf_curve_offset = file_offset(0x18198B8E0); // → lfo5 @ 0xA9
constexpr std::int64_t reverb_time_curve_offset = file_offset(0x18198F1D0); // → 0xF5, 0x137
constexpr std::int64_t reverb_feedback_a_offset = file_offset(0x18198BAE0); // → 0xF1, 0x133
constexpr std::int64_t reverb_feedback_b_offset = file_offset(0x18198BBE0); // → 0xEE, 0x130
constexpr std::int64_t reverb_p16_a_offset = file_offset(0x18198B5E0); // → 0x18C, 0x1B4
constexpr std::int64_t reverb_p16_b_offset = file_offset(0x18198B660); // → 0x18B, 0x1B3

// OD / OD2 (`fx_param_apply_51be0`). Two overdrive chains side by side, each with its own type,
// drive, amp simulator, pan and level, mixed at the end. Selecting a chain's OD type programs a
// bank of nineteen byte registers from these tables, indexed by the type (0 or 1); both chains
// read the same tables and write different registers.
constexpr std::array<std::int64_t, 19> od2_bank_tables{
    0x18198E0A8, 0x18198E0A8, 0x18198E464, 0x18198E440, 0x18198E3BC, 0x18198E3B8, 0x18198E468,
    0x18198E3B0, 0x18198E45C, 0x18198E460, 0x18198E454, 0x18198E458, 0x18198E470, 0x18198E444,
    0x18198E46C, 0x18198E448, 0x18198E3B4, 0x18198E44C, 0x18198E450,
};
/// The register each of those tables writes, as `fx_reg_write` indices (register minus 0x80).
constexpr std::array<int, 19> od2_bank_registers_a{
    0x2D, 0x30, 0x16, 0x17, 0x18, 0x1B, 0x1A, 0x19, 0x1E, 0x1D,
    0x1C, 0x4D, 0x4C, 0x4B, 0x50, 0x4F, 0x4E, 0x51, 0x52,
};
constexpr std::array<int, 19> od2_bank_registers_b{
    0xAF, 0xB2, 0x98, 0x99, 0x9A, 0x9D, 0x9C, 0x9B, 0xA0, 0x9F,
    0x9E, 0xCF, 0xCE, 0xCD, 0xD2, 0xD1, 0xD0, 0xD3, 0xD4,
};
/// The second drive curve has two variants here, picked by the chain's OD type rather than fixed:
/// `0x18198E3C0` is Overdrive's, `0x18198E480` the other one.
constexpr std::int64_t od2_drive_alt_offset = file_offset(0x18198E480);
// Stereo EQ (`fx_param_apply_48680`). Each shelf has two frequency settings, and the setting
// picks which triple of gain tables the band reads — the shared ones the other types use, or
// these alternates.
constexpr std::int64_t eq_low_alt_f_offset = file_offset(0x18198B1E0);
constexpr std::int64_t eq_low_alt_d_offset = file_offset(0x18198B0E0);
constexpr std::int64_t eq_low_alt_h_offset = file_offset(0x18198A6C0);
constexpr std::int64_t eq_high_alt_f_offset = file_offset(0x18198AEE0);
constexpr std::int64_t eq_high_alt_d_offset = file_offset(0x18198AFE0);
constexpr std::int64_t eq_high_alt_h_offset = file_offset(0x18198AAC0);

// The four-argument bank loader (`reverb_load_algo_regs` @ 0x1800053E0) the EQ's two mid bands
// and several other types program through. A band picks one of seventeen coefficient tables by
// its frequency, then a five-byte row inside it by gain and Q, and the row's fifth byte carries
// four scale flags for the four registers the first four bytes fill.
constexpr std::array<std::int64_t, 17> bank_coef_tables{
    0x181989940, 0x181988F40, 0x181988A40, 0x1819891C0, 0x181989BC0, 0x1819882A0,
    0x181989440, 0x181988CC0, 0x18198A0C0, 0x1819887C0, 0x181989E40, 0x18198A340,
    0x181988020, 0x181987DA0, 0x181987B20, 0x181988520, 0x1819896C0,
};
/// Index 7 falls to the same table the switch uses as its default.
constexpr std::size_t bank_default_table = 7;
constexpr int bank_table_rows = 125; ///< (gain 0-24) x (Q 0-4)
constexpr int bank_row_bytes = 5;
/// The byte pair each frequency also carries: value, then a flag in the high bit of the next.
constexpr std::int64_t bank_pair_offset = file_offset(0x181988798);

/// The EQ's four register banks — the two mid bands, each programmed twice (once per channel).
constexpr std::array<std::int64_t, 4> eq_mid_banks{
    0x1818967E0, 0x181896768, 0x181896798, 0x181896778,
};
constexpr int bank_register_count = 7;

// Rotary (`fx_param_apply_57bc0`). Its own three curves on top of the shared gain and level ones.
constexpr std::int64_t rotary_rate_offset = file_offset(0x18198CA60);   // u16 -> 0x139, 0xBE
constexpr std::int64_t rotary_spread_offset = file_offset(0x18198F040); // u8  -> 0xF2, 0x126
/// The chorus depth curve, u16. Hexa Chorus takes it >> 4, Space D >> 6.
constexpr std::int64_t chorus_depth_offset = file_offset(0x18198B6E0);

// St. Chorus (`fx_param_apply_58f40`). The gain triples, level, depth (b8e0), chorus_depth (b6e0)
// and the p16 pair (b5e0/b660) are shared; these are the tables it alone reads. The two chorus
// types each spend three u8 banks on the same six registers; type 0 hard-wires them.
constexpr std::int64_t sc_type1_a_offset = file_offset(0x18198EE40); // u8 -> 0xA4, 0xAD
constexpr std::int64_t sc_type1_b_offset = file_offset(0x18198EAF0); // u8 -> 0xA5, 0xAE
constexpr std::int64_t sc_type1_c_offset = file_offset(0x18198EEC0); // u8 -> 0xA6, 0xAF
constexpr std::int64_t sc_type2_a_offset = file_offset(0x18198EC00); // u8 -> 0xA4, 0xAD
constexpr std::int64_t sc_type2_b_offset = file_offset(0x18198E9E0); // u8 -> 0xA5, 0xAE
constexpr std::int64_t sc_type2_c_offset = file_offset(0x18198ED00); // u8 -> 0xA6, 0xAF
constexpr std::int64_t sc_p6_curve_offset = file_offset(0x18198EF40);  // u16 -> 0xF9
constexpr std::int64_t sc_drive_curve_offset = file_offset(0x18198B7E0); // u16 -> 0xB7

// GTR Multi 2 (`fx_param_apply_49e40`). A multi-effect: compressor, overdrive, amp simulator and
// chorus, twenty parameters across the four. It reuses the Overdrive's curves, the OD / OD2
// nineteen-register bank and both bank loaders, and adds four curves of its own.
constexpr std::int64_t gm2_p0_curve_offset = file_offset(0x18198C3E0);  // u16 -> 0xB6
constexpr std::int64_t gm2_p1_curve_offset = file_offset(0x18198C200);  // u16 -> 0xA6, 0xCC
constexpr std::int64_t gm2_p17_curve_offset = file_offset(0x18198BCE0); // u8  -> 0x180
constexpr std::int64_t gm2_p15_curve_offset = file_offset(0x18198C060); // u16 -> 0x18D
constexpr std::int64_t gm2_amp_bank_offset = file_offset(0x1818969E0);
constexpr std::int64_t gm2_eq_bank_offset = file_offset(0x181896A38);

/// GTR Multi 3 (`fx_param_apply_4ab60`). Most of its curves are the ones above — the level,
/// drive, gain triples, amp switches and the OD type bank are all shared; these are the tables
/// it alone reads.
constexpr std::int64_t gm3_comp_switch_a_offset = file_offset(0x1819863F4); // u8[2] -> 0xDF
constexpr std::int64_t gm3_comp_switch_b_offset = file_offset(0x181897384); // u8[2] -> 0xE0
constexpr std::int64_t gm3_comp_switch_c_offset = file_offset(0x181897404); // u8[2] -> 0xC0
constexpr std::int64_t gm3_comp_ratio_offset = file_offset(0x1819863A4);    // u16[2] -> 0xC2
constexpr std::int64_t gm3_comp_curve_a_offset = file_offset(0x18198BD60);  // u16 -> 0xD0, type 0
constexpr std::int64_t gm3_comp_curve_b_offset = file_offset(0x18198BEE0);  // u16 -> 0xC6, type 1
constexpr std::int64_t gm3_chorus_bank_offset = file_offset(0x181896A58);
constexpr std::int64_t gm3_delay_tap_offset = file_offset(0x18198C610);     // u16 + 0x4000 -> read index
constexpr std::int64_t gm3_delay_level_offset = file_offset(0x18198C590);   // u8 -> 0x1D8

/// Auto Wah (`fx_param_apply_41c90`). It shares the compressor switch/ratio/curve tables with the
/// multis (the `gm3_comp_*` set), the gain triples, level, pan and rotary-speed curves; these three
/// are its own, all two-entry tables indexed by the latched mode parameter 6.
constexpr std::int64_t aw_mode_switch_offset = file_offset(0x1818F2804);    // u8[2] -> 0x63
constexpr std::int64_t aw_mode_curve_offset = file_offset(0x181986384);     // u16[2] -> 0xE1
constexpr std::int64_t aw_mode_byte_offset = file_offset(0x181986824);      // u8[2] -> 0x60

/// Gate Reverb (`fx_param_apply_48b40`). A 24-register bank stored as (reg, 0) u16 pairs, four
/// per-type byte tables reached through a pointer array, and 24 character tap tables (128 u16
/// each) likewise. The LPF, p16 and gain/level curves are the EFX Reverb's, shared.
constexpr std::int64_t gr_bank_regs_offset = file_offset(0x181896940);      // 24 u16 at stride 4
constexpr std::int64_t gr_type_bytes_pointers = file_offset(0x1818968C0);   // 4 ptrs -> 24 bytes
constexpr std::int64_t gr_tap_table_pointers = file_offset(0x181896800);    // 24 ptrs -> 128 u16
constexpr int gr_tap_count = 25;

/// Compressor (`fx_param_apply_46640`). Two four-entry byte tables for the latched type; the rest
/// (the GM2 p0/p1 curves, gain triples, pan, level) are shared.
constexpr std::int64_t comp_curve_a_offset = file_offset(0x18198C71C);      // u8[4] -> 0xD3
constexpr std::int64_t comp_curve_b_offset = file_offset(0x18198C718);      // u8[4] -> 0xD6

/// Phaser (`fx_param_apply_53d90`). Two tail curves (rate u16, depth byte); the rest (chorus
/// depth, the delay-level curve, gain triples, level, rotary speed) are shared.
constexpr std::int64_t ph_rate_curve_offset = file_offset(0x18198E6B0);     // u16 -> 0xB5
constexpr std::int64_t ph_depth_curve_offset = file_offset(0x18198E630);    // u8 -> 0xB4

/// The registers the OD type bank programs in GTR Multi 3, in the handler's write order. The
/// tables are the OD / OD2 pair's (`od2_bank`); only the destinations differ.
constexpr std::array<int, 19> gm3_od_bank_registers{{
    0x86, 0x89, 0x6F, 0x70, 0x71, 0x74, 0x73, 0x72, 0x77, 0x76,
    0x75, 0xA2, 0xA1, 0xA0, 0xA5, 0xA4, 0xA3, 0xA6, 0xA7,
}};
/// Where its OD type pours the shared nineteen-value bank: raw `fx_reg_write` indices, in the same
/// order as `od2_bank_tables`, so only the destinations differ from the OD / OD2 chains'.
constexpr std::array<int, 19> gm2_bank_registers{
    0x7D, 0x80, 0x66, 0x67, 0x68, 0x6B, 0x6A, 0x69, 0x6E, 0x6D,
    0x6C, 0x9D, 0x9C, 0x9B, 0xA0, 0x9F, 0x9E, 0xA1, 0xA2,
};

/// Space D's third parameter, u16 straight to register 0xC5.
constexpr std::int64_t space_d_p3_offset = file_offset(0x18198EF40);

constexpr std::int64_t rotary_speed_offset = file_offset(0x18198B7E0);  // u16 -> 0xB6/0xBA, 0x131/0x135

/// The two chains' amp-simulator register banks (`chorus_load_algo_regs` takes the bank).
constexpr std::int64_t od2_amp_bank_a_offset = file_offset(0x181896E60);
constexpr std::int64_t od2_amp_bank_b_offset = file_offset(0x181896E88);

/// The tap index array `DAT_181a0f108`–`0f18c`: slot 0 is pinned to 0x6001 by the programmer
/// (one sample behind the fixed write at float index 0x6000), slot 1 is unused, and slots 2–33
/// carry the 32 unpacked u16 taps.
constexpr int reverb_tap_count = 34;
constexpr int reverb_write_index = 0x6000;

constexpr float anti_denormal = 1e-05F;

// ---------------------------------------------------------------------------------------------
// Register file — `fx_reg_write` @ 0x1800898D0 and its wrappers, transcribed.
//
// A register is a byte with a u32 word behind it whose upper bits carry flags — bit 15 selects
// the wide scale — and the conversion to float depends on the current algorithm's width map.
// "Slew" writes step one unit per iteration *inside one call*, so their end state is the target;
// only the end state matters to an offline render and only it is reproduced.
// ---------------------------------------------------------------------------------------------

class RegisterFile {
public:
    static constexpr int count = InsertionEffect::register_count;

    /// Coefficients, `g_fx_coef_f32`. One slot of headroom: a width-1 write lands one slot on.
    std::array<float, count + 1> coef{};

    void set_width_map(const std::uint8_t* map) noexcept { width_map_ = map; }

    /// `fx_reg_write`: zero-based index, raw register word.
    void write_index(int index, std::uint32_t value) noexcept
    {
        if (index < 0 || index >= count) {
            return;
        }
        const std::uint8_t kind = width_map_ == nullptr ? 0xFF : width_map_[index];
        const float scale8 = (value & 0x8000U) != 0 ? 0.03125F : 0.0078125F;
        const float scale16 = (value & 0x8000U) != 0 ? 0.00012207031F : 3.0517578e-05F;
        const auto low = static_cast<std::int8_t>(value & 0xFFU);
        shadow_byte_[static_cast<std::size_t>(index)] = low;
        if (kind == 0) {
            coef[static_cast<std::size_t>(index)] =
                low != 0 ? static_cast<float>(low) * scale8 : anti_denormal;
        } else if (kind == 1) {
            // This register is the high byte; the pair's coefficient lands one slot on, where the
            // low byte lives.
            const auto pair = static_cast<std::int16_t>(
                static_cast<std::uint8_t>(shadow_byte_[static_cast<std::size_t>(index) + 1])
                + low * 0x100);
            coef[static_cast<std::size_t>(index) + 1] =
                pair != 0 ? static_cast<float>(pair) * scale16 : anti_denormal;
        } else if (kind == 2) {
            const auto pair = static_cast<std::int16_t>(
                (index > 0 ? shadow_byte_[static_cast<std::size_t>(index) - 1] : 0) * 0x100
                + static_cast<int>(value & 0xFFU));
            coef[static_cast<std::size_t>(index)] =
                pair != 0 ? static_cast<float>(pair) * scale16 : anti_denormal;
        }
        // Any other kind stores the byte without producing a coefficient.
    }

    /// `fx_reg_write_slew`: engine register number (0x80-based), byte target. The word's upper
    /// bits — including the scale flag the preset planted — ride along.
    void write_slew(int reg, std::uint8_t target) noexcept
    {
        const std::uint32_t merged = (mirror(reg) & ~0xFFU) | target;
        write_index(reg - 0x80, merged);
        mirror(reg) = merged;
    }

    /// `fx_reg_write16`: high byte to `reg`, low byte to `reg + 1`.
    void write16(int reg, std::uint16_t value) noexcept
    {
        const std::uint32_t high = (value >> 8) | (mirror(reg) & ~0xFFU);
        const std::uint32_t low = (mirror(reg + 1) & ~0xFFU) | (value & 0xFFU);
        write_index(reg - 0x80, high);
        mirror(reg) = high;
        write_index(reg - 0x7F, low);
        mirror(reg + 1) = low;
    }

    /// `fx_reg_write_pair_ordered` sorts the two writes for the slew's benefit; end state is both.
    void write_pair(int reg_a, std::uint8_t a, int reg_b, std::uint8_t b) noexcept
    {
        write_slew(reg_a, a);
        write_slew(reg_b, b);
    }

    /// `fx_reg_write_lfo5` @ 0x180062100: five 3-bit fields into bits 16-18 of registers
    /// `reg+1`–`reg+5`, and bit 15 of the value into bit 16 of `reg+6`. The low bytes ride
    /// through unchanged, so the audible state lives in the mirror words, exactly as it does in
    /// the engine.
    void write_lfo5(int reg, std::uint16_t value) noexcept
    {
        for (int k = 0; k < 5; ++k) {
            const std::uint32_t field =
                (static_cast<std::uint32_t>(value >> (3 * k)) << 16) & 0x70000U;
            const std::uint32_t merged = (mirror(reg + 1 + k) & ~0x70000U) | field;
            write_index(reg + 1 + k - 0x80, merged);
            mirror(reg + 1 + k) = merged;
        }
        const std::uint32_t merged = (mirror(reg + 6) & 0xFFFEFFFFU)
                                     | ((static_cast<std::uint32_t>(value) & 0x8000U) << 1);
        write_index(reg + 6 - 0x80, merged);
        mirror(reg + 6) = merged;
    }

    /// A write that also sets the wide-scale flag from a table bit: the low byte and bit 15 are
    /// cleared, the flag reinstated, and the value merged in.
    void write_flagged(int reg, std::uint8_t value, bool flag) noexcept
    {
        std::uint32_t merged = mirror(reg) & 0xFFFF7F00U;
        if (flag) {
            merged |= 0x8000U;
        }
        merged |= value;
        write_index(reg - 0x80, merged);
        mirror(reg) = merged;
    }

    /// A raw-index byte write: the value merges into the mirror's low byte, index unbiased.
    void write_index_byte(int index, std::uint8_t value) noexcept
    {
        const std::uint32_t merged = (mirror(index + 0x80) & ~0xFFU) | value;
        write_index(index, merged);
        mirror(index + 0x80) = merged;
    }

    /// The byte-merge write the bank programmer uses: low byte into the mirror word, whole word
    /// through `fx_reg_write`. The same end state as a slew, kept separate to mirror the callers.
    void write_low(int reg, std::uint8_t low) noexcept { write_slew(reg, low); }

    /// The preset fill of `fx_set_algo_index`: registers 0x8A–0x1EF from the packed slice, zeros
    /// once the slice runs out, raw words into the mirror.
    void fill_preset(std::span<const std::uint32_t> slice) noexcept
    {
        std::size_t next = 0;
        for (int reg = 0x8A; reg < 0x1F0; ++reg) {
            const std::uint32_t value = next < slice.size() ? slice[next++] : 0;
            write_index(reg - 0x80, value);
            mirror(reg) = value;
        }
    }

    /// The "no effect" reset: the whole coefficient area to the anti-denormal zero.
    void clear_coefficients() noexcept { coef.fill(anti_denormal); }

    /// The startup program for the block's I/O conditioner rows, registers 0x80–0x89 and
    /// 0x1F0–0x1FF. Captured from the live engine (`scdec efxdump`) and identical across every
    /// type selected: these words carry the routing scale flags — bit 15 of 0x83/0x85 and their
    /// 0x1F3/0x1F5 twins is what makes the normal routing value 0x7F mean ×3.97, which is the
    /// block's whole make-up gain. The upper bytes ride along so later merges preserve them.
    void seed_startup() noexcept
    {
        static constexpr std::array<std::pair<std::uint16_t, std::uint32_t>, 20> words{{
            {0x000, 0x0020787FU}, {0x001, 0x00C87E7FU}, {0x002, 0x00000000U},
            {0x003, 0x0028F57FU}, {0x004, 0x00287520U}, {0x005, 0x00208120U},
            {0x006, 0x0008757FU}, {0x007, 0x00087E00U}, {0x008, 0x00000000U},
            {0x009, 0x00C85800U}, {0x170, 0x0020797FU}, {0x171, 0x00C87E7FU},
            {0x172, 0x00000000U}, {0x173, 0x0028F57FU}, {0x174, 0x00287520U},
            {0x175, 0x00208120U}, {0x176, 0x0008757FU}, {0x177, 0x00087E00U},
            {0x178, 0x00000000U}, {0x179, 0x00C85800U},
        }};
        for (const auto& [index, word] : words) {
            write_index(index, word);
            mirror(index + 0x80) = word;
        }
        // The one signed value in the rows: reg 0x1FA, −3/128.
        write_index(0x17A, 0x00C86FFDU);
        mirror(0x1FA) = 0x00C86FFDU;
        for (int index = 0x17B; index < 0x180; ++index) {
            write_index(index, 0);
        }
    }

    /// The mirror words base, for the oracle accessor: regs 0x80–0x1FF are the first `count`.
    [[nodiscard]] const std::uint32_t* mirror_data() const noexcept { return mirror_.data(); }

private:
    [[nodiscard]] std::uint32_t& mirror(int reg) noexcept
    {
        return mirror_[static_cast<std::size_t>(reg - 0x80)];
    }

    const std::uint8_t* width_map_ = nullptr;
    std::array<std::int8_t, count + 2> shadow_byte_{};
    std::array<std::uint32_t, count + 2> mirror_{};
};

// ---------------------------------------------------------------------------------------------
// The delay lines. `fx_delayline_wrap` moves each buffer's base down one float per sample and
// relocates the block when it hits the bottom; the relocation exists only to keep C pointers
// contiguous, so a power-of-two ring with a decrementing base is the same machine. An algorithm
// addresses state and delays alike as taps at fixed byte offsets from the base: a slot written at
// offset X reads back at X + 4 one sample later.
// ---------------------------------------------------------------------------------------------

class Tape {
public:
    /// `fx_buffer_alloc` seeds every cell with the anti-denormal 1e-05, not zero.
    explicit Tape(int floats)
        : ring_(static_cast<std::size_t>(floats), anti_denormal), mask_(floats - 1)
    {
    }

    [[nodiscard]] float& at(int byte_offset) noexcept
    {
        return ring_[static_cast<std::size_t>((base_ + (byte_offset >> 2)) & mask_)];
    }

    /// A tap by float index, the way the reverb's tap program addresses buffer B.
    [[nodiscard]] float& tap(int float_index) noexcept
    {
        return ring_[static_cast<std::size_t>((base_ + float_index) & mask_)];
    }

    void step() noexcept { base_ = (base_ - 1) & mask_; }

    /// The window an algorithm can address, from the current base — `out[n]` is `at(4 * n)`.
    void snapshot(std::span<float> out) noexcept
    {
        for (std::size_t n = 0; n < out.size(); ++n) {
            out[n] = ring_[static_cast<std::size_t>((base_ + static_cast<int>(n)) & mask_)];
        }
    }

    void clear() noexcept { std::fill(ring_.begin(), ring_.end(), anti_denormal); }

private:
    std::vector<float> ring_;
    int mask_;
    int base_ = 0;
};

// ---------------------------------------------------------------------------------------------
// Algorithm processors — straight transcriptions, one engine sample per call. Inputs arrive
// already doubled and outputs are halved by the caller, matching `fx_process_block`. Stores that
// nothing in the function reads back (the 0x1D4 scratch slot) are kept: another tap may read them
// a sample later, and proving otherwise per algorithm is not worth the risk.
// ---------------------------------------------------------------------------------------------

/// `fx_algo_thru` @ 0x18003D220: a one-sample-delayed, gain-scaled pass. The right channel runs
/// registers 0x80–0x8B, the left 0x1F0–0x1F6 with the cross through slot 0x1F8.
void thru_sample(float in_left,
                 float in_right,
                 float& out_left,
                 float& out_right,
                 Tape& a,
                 const float* c) noexcept
{
    a.at(0x1F8) = in_right;
    float right = c[0] * a.at(0x1E0) + 1e-08F;
    const float right_in = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = right;
    a.at(0x1D4) = right_in;
    right = c[3] * right + 1e-08F;
    a.at(0x1D4) = right;
    a.at(0x1F8) = c[4] * right_in + 1e-08F;
    out_right = c[6] * right + 1e-08F;
    a.at(0x1DC) = c[0xB] * a.at(0x1F8) + 1e-08F;
    a.at(0x1E4) = a.at(0x1FC) * c[10] + 1e-08F;
    a.at(0x1F8) = in_left;
    float left = c[0x170] * a.at(0x1E4) + 1e-08F;
    const float left_in = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1D4) = left_in;
    left = c[0x173] * left + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1F8) = c[0x174] * left_in + 1e-08F;
    out_left = c[0x176] * left + 1e-08F;
}

/// `fx_algo_overdrive` @ 0x18002DAA0 and `fx_algo_distortion` @ 0x180018560 — the two decompiled
/// functions are the same dataflow to the instruction (verified by diff); only their presets
/// differ. Input conditioner, tone shelves, a gain ladder into the clipper at slot 0x140, the
/// amp-simulator filter bank, and the output stage.
void overdrive_sample(float in_left,
                      float in_right,
                      float& out_left,
                      float& out_right,
                      Tape& a,
                      const float* c) noexcept
{
    a.at(0x1F8) = in_right;
    float f3 = c[0] * a.at(0x1E0) + 1e-08F;
    float f5 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f3;
    a.at(0x1D4) = f5;
    f3 = f3 * c[3] + 1e-08F;
    a.at(0x1D4) = f3;
    a.at(0x1F8) = f5 * c[4] + 1e-08F;
    out_right = c[6] * f3 + 1e-08F;
    float f4 = a.at(0x1FC) * c[10] + c[0xB] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f4;
    f3 = c[0xE] * f4 + 1e-08F;
    a.at(0x1D4) = f3;
    f3 = c[0x10] * a.at(0x1C) + f3 * 1e-05F + f3 * c[0x12] + 1e-08F;
    a.at(0x40) = f3;
    a.at(0x18) = f3 * 1e-05F + c[0x14] * a.at(0x1C) + f3 * c[0x16] + 1e-08F;
    float f7 = f3 * c[0x1A] + c[0x1B] * a.at(0x44) + a.at(0x48) * c[0x1C] + 1e-08F;
    a.at(0x44) = f7;
    float f6 = c[0x1D] * a.at(0x4C) + c[0x1E] * a.at(0x48) + c[0x1F] * f7 + 1e-08F;
    a.at(0x48) = f6;
    f6 = c[0x20] * a.at(0x50) + c[0x21] * a.at(0x4C) + c[0x22] * f6 + 1e-08F;
    a.at(0x4C) = f6;
    f6 = c[0x25] * f6 + 1e-08F;
    a.at(0x1D4) = f6;
    f6 = c[0x28] * f6 + 1e-08F;
    a.at(0x1D4) = f6;
    f6 = c[0x2B] * f6 + 1e-08F;
    a.at(0x1D4) = f6;
    f6 = c[0x2E] * f6 + 1e-08F;
    a.at(0x1D4) = f6;
    f6 = c[0x31] * f6 + 1e-08F;
    a.at(0x1D4) = f6;
    f4 = c[0x34] * f6 + 1e-08F;
    // The clipper, with the engine's exact branch shape.
    f6 = 1.0F;
    if (f4 <= 1.0F) {
        f6 = f4;
        if (f4 < -1.0F) {
            f6 = -1.0F;
        }
    }
    a.at(0x140) = f6;
    float t = c[0x37] * a.at(0x140);
    if (t <= 0.0F) {
        t = -t;
    }
    t = c[0x38] * 0.5F + t;
    a.at(0x1D4) = t + 1e-08F;
    if (t < 0.0F) {
        a.at(0x1D4) = c[0x3E] * 1.52588e-05F + 1e-08F;
    }
    f4 = c[0x42] * a.at(0x1D4) + c[0x43] * 0.5F + 1e-08F;
    a.at(0x1D4) = f4;
    const float knee = c[0x46] * f4 + c[0x45] * 0.5F + 1e-08F;
    f3 = (a.at(0x140) * 1e-05F - knee * a.at(0x140)) + 1e-08F;
    a.at(0x1D4) = f3;
    a.at(0x60) = c[0x4E] * f3 + 1e-08F;
    f6 = c[0x50] * a.at(0x64) + a.at(0x68) * c[0x4F] + c[0x51] * a.at(0x60) + 1e-08F;
    a.at(0x64) = f6;
    f3 = c[0x52] * a.at(0x6C) + a.at(0x68) * c[0x53] + c[0x54] * f6 + c[0x55] * a.at(0x70)
         + c[0x56] * a.at(0x74) + 1e-08F;
    a.at(0x6C) = f3;
    const float d110 = a.at(0x110);
    a.at(0x80) = c[0x59] * f3 + 1e-08F;
    f3 = a.at(0x80);
    float f8 = (c[0x5B] + 1e-05F) * a.at(0x84) + f3 * 1e-05F + f3 * c[0x5D] + a.at(0x88) * 1e-05F
               + a.at(0x88) * c[0x5F] + 1e-08F;
    a.at(0x84) = f8;
    const float d120 = a.at(0x120);
    f8 = c[0x63] * f8 + d110 * c[0x64] + 1e-08F;
    a.at(0x114) = (c[0x61] + 1e-05F) * d110 + c[0x62] * a.at(0x118) + 1e-08F;
    a.at(0x1D4) = f8;
    a.at(0x8C) = c[0x67] * f8 + c[0x66] * a.at(0x114) + 1e-08F;
    const float f8c = a.at(0x8C);
    a.at(0x10C) = f8c * 1e-05F + d110 * c[0x69] + f8c * c[0x6B] + 1e-08F;
    const float f9 = c[0x79] * a.at(0x128) + (c[0x78] + 1e-05F) * d120 + 1e-08F;
    const float f8d = c[0x6E] * a.at(0x10C) + (c[0x6D] + 1e-05F) * f8c + a.at(0x90) * 1e-05F
                      + a.at(0x90) * c[0x70] + a.at(0x94) * 1e-05F + a.at(0x94) * c[0x72]
                      + a.at(0x98) * 1e-05F + a.at(0x98) * c[0x74] + a.at(0x9C) * 1e-05F
                      + a.at(0x9C) * c[0x76] + 1e-08F;
    a.at(0x94) = f8d;
    a.at(0x124) = f9;
    f5 = d120 * c[0x7B] + c[0x7A] * f8d + 1e-08F;
    a.at(0x1D4) = f5;
    f7 = c[0x7E] * f5 + c[0x7D] * a.at(0x124) + 1e-08F;
    a.at(0x1D4) = f7;
    a.at(0x9C) = f9;
    a.at(0x11C) = f7 * 1e-05F + d120 * c[0x80] + f7 * c[0x82] + 1e-08F;
    f7 = (c[0x87] + 1e-05F) * f9 + a.at(0x108) * 1e-05F + a.at(0x108) * c[0x89] + 1e-08F;
    a.at(0x1D4) = f7;
    const float d188 = a.at(0x188);
    a.at(0x180) = c[0x8C] * f7 + f3 * c[0x8B] + 1e-08F;
    f4 = (c[0x8E] + 1e-05F) * a.at(0x184) + a.at(0x180) * 1e-05F + a.at(0x180) * c[0x90]
         + d188 * 1e-05F + d188 * c[0x92] + 1e-08F;
    a.at(0x184) = f4;
    f4 = (c[0x94] + 1e-05F) * d188 + f4 * 1e-05F + f4 * c[0x96] + a.at(0x18C) * 1e-05F
         + a.at(0x18C) * c[0x98] + 1e-08F;
    a.at(0x188) = f4;
    a.at(0x1DC) = f4 * c[0x9C] + 1e-08F;
    a.at(0x1E4) = f4 * c[0x9B] + 1e-08F;
    a.at(0x1F8) = in_left;
    float left = c[0x170] * a.at(0x1E4) + 1e-08F;
    const float left_in = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1D4) = left_in;
    left = c[0x173] * left + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1F8) = c[0x174] * left_in + 1e-08F;
    out_left = c[0x176] * left + 1e-08F;
}

/// `fx_algo_reverb` @ 0x180036230: the EFX Reverb. The same input conditioner and output stage
/// as the others around a tank built on buffer B — the input joins at the fixed write index
/// 0x6000, and everything else reads and writes through the 34-slot tap program the Character
/// parameter loads. `taps` are float indices into B; buffer A carries the conditioner and the
/// four output shelving sections.
void reverb_sample(float in_left,
                   float in_right,
                   float& out_left,
                   float& out_right,
                   Tape& a,
                   Tape& b,
                   const std::int32_t* t,
                   const float* c) noexcept
{
    a.at(0x1F8) = in_right;
    float f5 = c[0] * a.at(0x1E0) + 1e-08F;
    float f7 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x1D4) = f7;
    f5 = c[3] * f5 + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x1F8) = f7 * c[4] + 1e-08F;
    out_right = c[6] * f5 + 1e-08F;
    float f6 = c[10] * a.at(0x1FC) + c[0xB] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f6;
    f6 = (c[0xF] + 1e-05F) * f6 + a.at(0x20) * c[0x10] + 1e-08F;
    a.at(0x1D4) = f6;
    a.at(0x1C) = f6 * c[0x14] + f6 * 1e-05F + a.at(0x20) * c[0x15] + 1e-08F;
    a.at(0x24) = f6 * c[0x1A] + f6 * 1e-05F + a.at(0x28) * 1e-05F + a.at(0x28) * c[0x1C] + 1e-08F;
    f6 = c[0x1F] * a.at(0x24) + 1e-08F;
    a.at(0x1D4) = f6;
    b.tap(reverb_write_index) = c[0x22] * f6 + 1e-08F;
    a.at(0x1E8) = b.tap(t[3]);
    a.at(0x1EC) = b.tap(t[0]);
    f7 = c[0x35] * a.at(0x1EC) + c[0x2F] * a.at(0x1E8) + 1e-08F;
    b.tap(t[2]) = f7;
    a.at(0x1D4) = f7;
    float carry = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[5]);
    f7 = c[0x42] * a.at(0x1E8) + c[0x3A] * carry + c[0x39] * f7 + 1e-08F;
    b.tap(t[4]) = f7;
    a.at(0x1D4) = f7;
    carry = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[7]);
    f7 = c[0x4F] * a.at(0x1E8) + c[0x46] * f7 + c[0x47] * carry + 1e-08F;
    b.tap(t[6]) = f7;
    a.at(0x1D4) = f7;
    carry = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[9]);
    f6 = c[0x5C] * a.at(0x1E8) + c[0x53] * f7 + c[0x54] * carry + 1e-08F;
    b.tap(t[8]) = f6;
    a.at(0x1D4) = f6;
    a.at(0x80) = c[0x60] * f6 + c[0x61] * a.at(0x1E8) + 1e-08F;
    f6 = b.tap(t[21]);
    a.at(0x1E8) = f6;
    float f8 = (c[0x6F] + 1e-05F) * a.at(0x44) + f6 * c[0x70] + f6 * 1e-05F + f6 * c[0x72]
               + 1e-08F;
    a.at(0x40) = f8;
    a.at(0x1E8) = b.tap(t[11]);
    f6 = f8 * 1e-05F + c[0x64] * a.at(0x80) + f8 * c[0x76] + c[0x83] * a.at(0x1E8) + 1e-08F;
    b.tap(t[10]) = f6;
    a.at(0x1D4) = f6;
    b.tap(t[12]) = c[0x88] * f6 + c[0x89] * a.at(0x1E8) + 1e-08F;
    a.at(0x1E8) = b.tap(t[15]);
    carry = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[17]);
    f6 = c[0x9C] * a.at(0x1E8) + c[0x96] * carry + 1e-08F;
    b.tap(t[16]) = f6;
    a.at(0x1D4) = f6;
    b.tap(t[18]) = c[0xA0] * f6 + c[0xA1] * a.at(0x1E8) + 1e-08F;
    float f5b = b.tap(t[33]);
    a.at(0x1E8) = f5b;
    f5b = (c[0xB1] + 1e-05F) * a.at(0x4C) + f5b * c[0xB2] + f5b * 1e-05F + f5b * c[0xB4] + 1e-08F;
    a.at(0x48) = f5b;
    a.at(0x1E8) = b.tap(t[23]);
    f6 = f5b * 1e-05F + c[0xA6] * a.at(0x80) + f5b * c[0xB8] + c[0xC5] * a.at(0x1E8) + 1e-08F;
    b.tap(t[22]) = f6;
    a.at(0x1D4) = f6;
    b.tap(t[24]) = c[0xCA] * f6 + c[0xCB] * a.at(0x1E8) + 1e-08F;
    a.at(0x1E8) = b.tap(t[27]);
    carry = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[29]);
    f6 = c[0xDE] * a.at(0x1E8) + c[0xD8] * carry + 1e-08F;
    b.tap(t[28]) = f6;
    a.at(0x1D4) = f6;
    b.tap(t[30]) = c[0xE2] * f6 + c[0xE3] * a.at(0x1E8) + 1e-08F;
    a.at(0x1E8) = b.tap(t[13]);
    carry = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[19]);
    float f7b = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[25]);
    const float f2 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[31]);
    f8 = c[0xFA] * f7b + c[0xF4] * carry + c[0x100] * f2 + c[0x106] * a.at(0x1E8) + 1e-08F;
    a.at(0x1D4) = f8;
    f8 = c[0x109] * f8 + 1e-08F;
    a.at(0x1D4) = f8;
    a.at(0x180) = c[0x10C] * f8 + c[0x10B] * a.at(0x1FC) + 1e-08F;
    a.at(0x1E8) = b.tap(t[14]);
    carry = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[20]);
    f7b = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[26]);
    const float f2b = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[32]);
    f8 = c[0x122] * f7b + c[0x11C] * carry + c[0x128] * f2b + c[0x12E] * a.at(0x1E8) + 1e-08F;
    a.at(0x1D4) = f8;
    f5 = c[0x131] * f8 + 1e-08F;
    a.at(0x1D4) = f5;
    f8 = a.at(0x188);
    a.at(0x190) = c[0x134] * f5 + c[0x133] * a.at(0x1F8) + 1e-08F;
    const float f5c = a.at(0x198);
    f7 = (c[0x139] + 1e-05F) * a.at(0x184) + a.at(0x180) * 1e-05F + a.at(0x180) * c[0x13B]
         + f8 * 1e-05F + f8 * c[0x13D] + 1e-08F;
    a.at(0x184) = f7;
    f6 = (c[0x13F] + 1e-05F) * f8 + f7 * 1e-05F + f7 * c[0x141] + a.at(0x18C) * 1e-05F
         + a.at(0x18C) * c[0x143] + 1e-08F;
    a.at(0x188) = f6;
    a.at(0x1E4) = f6;
    f8 = (c[0x149] + 1e-05F) * a.at(0x194) + a.at(0x190) * 1e-05F + a.at(0x190) * c[0x14B]
         + f5c * 1e-05F + f5c * c[0x14D] + 1e-08F;
    a.at(0x194) = f8;
    f6 = (c[0x14F] + 1e-05F) * f5c + f8 * 1e-05F + f8 * c[0x151] + a.at(0x19C) * 1e-05F
         + a.at(0x19C) * c[0x153] + 1e-08F;
    a.at(0x198) = f6;
    a.at(0x1DC) = f6;
    a.at(0x1F8) = in_left;
    float left = c[0x170] * a.at(0x1E4) + 1e-08F;
    const float left_in = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1D4) = left_in;
    left = c[0x173] * left + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1F8) = c[0x174] * left_in + 1e-08F;
    out_left = c[0x176] * left + 1e-08F;
}

/// `fx_algo_overdrive_1_par_overdrive_2` @ 0x18002F450: OD / OD2, two overdrive chains running
/// side by side off the same input and mixed at the end, each with its own drive, clipper, amp
/// simulator and tone stack. The chains are not quite symmetric in one respect worth keeping:
/// chain one reads the conditioned input one sample late (slot 0x1FC, where the conditioner wrote
/// 0x1F8 last sample) while chain two reads it in the same sample. That is the engine's, not a
/// transcription slip.
void od_od2_sample(float in_left,
                   float in_right,
                   float& out_left,
                   float& out_right,
                   Tape& a,
                   const float* c) noexcept
{
    const auto clamp_unit = [](float x) noexcept {
        const float v = x + 1e-08F;
        return v > 1.0F ? 1.0F : (v < -1.0F ? -1.0F : v);
    };

    a.at(0x1F8) = in_right;
    float f4 = c[0] * a.at(0x1E0) + 1e-08F;
    const float f6 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1D4) = f6;
    f4 = c[3] * f4 + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1F8) = c[4] * f6 + 1e-08F;
    out_right = c[6] * f4 + 1e-08F;

    // ---- chain one -------------------------------------------------------------------------
    float x = a.at(0x1FC) * c[0x0A] + 1e-08F;
    a.at(0x1D4) = x;
    x = x * 1e-05F + a.at(0x1C) * c[0x0C] + x * c[0x0E] + 1e-08F;
    a.at(0x28) = x;
    a.at(0x18) = a.at(0x1C) * c[0x10] + x * 1e-05F + x * c[0x12] + 1e-08F;
    float t1 = x * c[0x16] + c[0x17] * a.at(0x2C) + a.at(0x30) * c[0x18] + 1e-08F;
    a.at(0x2C) = t1;
    float t2 = c[0x1A] * a.at(0x30) + a.at(0x34) * c[0x19] + c[0x1B] * t1 + 1e-08F;
    a.at(0x30) = t2;
    t2 = c[0x1C] * a.at(0x38) + c[0x1D] * a.at(0x34) + c[0x1E] * t2 + 1e-08F;
    a.at(0x34) = t2;
    for (const int k : {0x21, 0x24, 0x27, 0x2A, 0x2D}) {
        t2 = c[k] * t2 + 1e-08F;
        a.at(0x1D4) = t2;
    }
    a.at(0x1E8) = clamp_unit(c[0x30] * t2);
    float shape = c[0x33] * a.at(0x1E8);
    if (shape <= 0.0F) {
        shape = -shape;
    }
    shape = c[0x34] * 0.5F + shape;
    a.at(0x1D4) = shape + 1e-08F;
    if (shape < 0.0F) {
        a.at(0x1D4) = c[0x3A] * 1.52588e-05F + 1e-08F;
    }
    float f5 = c[0x3E] * a.at(0x1D4) + c[0x3F] * 0.5F + 1e-08F;
    a.at(0x1D4) = f5;
    float knee = c[0x42] * f5 + c[0x41] * 0.5F + 1e-08F;
    x = (a.at(0x1E8) * 1e-05F - knee * a.at(0x1E8)) + 1e-08F;
    a.at(0x1D4) = x;
    a.at(0x3C) = c[0x4A] * x + 1e-08F;
    t2 = a.at(0x44) * c[0x4B] + c[0x4C] * a.at(0x40) + c[0x4D] * a.at(0x3C) + 1e-08F;
    a.at(0x40) = t2;
    x = a.at(0x44) * c[0x4F] + c[0x4E] * a.at(0x48) + c[0x50] * t2 + c[0x51] * a.at(0x4C)
        + c[0x52] * a.at(0x50) + 1e-08F;
    a.at(0x48) = x;
    const float d110 = a.at(0x110);
    a.at(0x80) = c[0x55] * x + 1e-08F;
    const float chain_a_tap = a.at(0x80);
    float f8 = (c[0x57] + 1e-05F) * a.at(0x84) + chain_a_tap * 1e-05F + chain_a_tap * c[0x59]
               + a.at(0x88) * 1e-05F + a.at(0x88) * c[0x5B] + 1e-08F;
    a.at(0x84) = f8;
    const float d120 = a.at(0x120);
    f8 = c[0x60] * d110 + c[0x5F] * f8 + 1e-08F;
    a.at(0x114) = (c[0x5D] + 1e-05F) * d110 + c[0x5E] * a.at(0x118) + 1e-08F;
    a.at(0x1D4) = f8;
    a.at(0x8C) = c[0x63] * f8 + c[0x62] * a.at(0x114) + 1e-08F;
    const float f8c = a.at(0x8C);
    a.at(0x10C) = f8c * 1e-05F + d110 * c[0x65] + f8c * c[0x67] + 1e-08F;
    const float f10 = c[0x75] * a.at(0x128) + (c[0x74] + 1e-05F) * d120 + 1e-08F;
    const float f8d = (c[0x69] + 1e-05F) * f8c + c[0x6A] * a.at(0x10C) + a.at(0x90) * 1e-05F
                      + a.at(0x90) * c[0x6C] + a.at(0x94) * 1e-05F + a.at(0x94) * c[0x6E]
                      + a.at(0x98) * 1e-05F + a.at(0x98) * c[0x70] + a.at(0x9C) * 1e-05F
                      + a.at(0x9C) * c[0x72] + 1e-08F;
    a.at(0x94) = f8d;
    a.at(0x124) = f10;
    float f6b = c[0x76] * f8d + d120 * c[0x77] + 1e-08F;
    a.at(0x1D4) = f6b;
    float f9b = c[0x7A] * f6b + c[0x79] * a.at(0x124) + 1e-08F;
    a.at(0x1D4) = f9b;
    a.at(0x9C) = f10;
    a.at(0x11C) = f9b * 1e-05F + d120 * c[0x7C] + f9b * c[0x7E] + 1e-08F;
    f5 = (c[0x83] + 1e-05F) * f10 + a.at(0x108) * 1e-05F + a.at(0x108) * c[0x85] + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x1E8) = c[0x88] * f5 + chain_a_tap * c[0x87] + 1e-08F;

    // ---- chain two -------------------------------------------------------------------------
    float y = c[0x8C] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = y;
    y = y * 1e-05F + a.at(0x24) * c[0x8E] + y * c[0x90] + 1e-08F;
    a.at(0x54) = y;
    a.at(0x20) = y * 1e-05F + a.at(0x24) * c[0x92] + y * c[0x94] + 1e-08F;
    t1 = y * c[0x98] + c[0x99] * a.at(0x58) + a.at(0x5C) * c[0x9A] + 1e-08F;
    a.at(0x58) = t1;
    t2 = c[0x9D] * t1 + a.at(0x5C) * c[0x9C] + a.at(0x60) * c[0x9B] + 1e-08F;
    a.at(0x5C) = t2;
    t2 = c[0xA0] * t2 + a.at(0x60) * c[0x9F] + c[0x9E] * a.at(0x64) + 1e-08F;
    a.at(0x60) = t2;
    for (const int k : {0xA3, 0xA6, 0xA9, 0xAC, 0xAF}) {
        t2 = c[k] * t2 + 1e-08F;
        a.at(0x1D4) = t2;
    }
    a.at(0x1EC) = clamp_unit(c[0xB2] * t2);
    shape = c[0xB5] * a.at(0x1EC);
    if (shape <= 0.0F) {
        shape = -shape;
    }
    shape = c[0xB6] * 0.5F + shape;
    a.at(0x1D4) = shape + 1e-08F;
    if (shape < 0.0F) {
        a.at(0x1D4) = c[0xBC] * 1.52588e-05F + 1e-08F;
    }
    f5 = c[0xC0] * a.at(0x1D4) + c[0xC1] * 0.5F + 1e-08F;
    a.at(0x1D4) = f5;
    knee = c[0xC4] * f5 + c[0xC3] * 0.5F + 1e-08F;
    y = (a.at(0x1EC) * 1e-05F - a.at(0x1EC) * knee) + 1e-08F;
    a.at(0x1D4) = y;
    a.at(0x68) = c[0xCC] * y + 1e-08F;
    t2 = c[0xCE] * a.at(0x6C) + a.at(0x70) * c[0xCD] + c[0xCF] * a.at(0x68) + 1e-08F;
    a.at(0x6C) = t2;
    y = c[0xD0] * a.at(0x74) + a.at(0x70) * c[0xD1] + c[0xD2] * t2 + c[0xD3] * a.at(0x78)
        + c[0xD4] * a.at(0x7C) + 1e-08F;
    a.at(0x74) = y;
    const float d1bc = a.at(0x1BC);
    a.at(0x12C) = c[0xD7] * y + 1e-08F;
    const float chain_b_tap = a.at(0x12C);
    f8 = (c[0xD9] + 1e-05F) * a.at(0x130) + chain_b_tap * 1e-05F + chain_b_tap * c[0xDB]
         + a.at(0x134) * 1e-05F + a.at(0x134) * c[0xDD] + 1e-08F;
    a.at(0x130) = f8;
    const float d1cc = a.at(0x1CC);
    f8 = c[0xE1] * f8 + d1bc * c[0xE2] + 1e-08F;
    a.at(0x1C0) = (c[0xDF] + 1e-05F) * d1bc + c[0xE0] * a.at(0x1C4) + 1e-08F;
    a.at(0x1D4) = f8;
    a.at(0x138) = c[0xE5] * f8 + c[0xE4] * a.at(0x1C0) + 1e-08F;
    const float f8e = a.at(0x138);
    a.at(0x1B8) = f8e * 1e-05F + d1bc * c[0xE7] + f8e * c[0xE9] + 1e-08F;
    const float f10b = c[0xF7] * a.at(0x1F4) + (c[0xF6] + 1e-05F) * d1cc + 1e-08F;
    const float f8f = c[0xEC] * a.at(0x1B8) + (c[0xEB] + 1e-05F) * f8e + a.at(0x13C) * 1e-05F
                      + a.at(0x13C) * c[0xEE] + a.at(0x140) * 1e-05F + a.at(0x140) * c[0xF0]
                      + a.at(0x144) * 1e-05F + a.at(0x144) * c[0xF2] + a.at(0x148) * 1e-05F
                      + a.at(0x148) * c[0xF4] + 1e-08F;
    a.at(0x140) = f8f;
    a.at(0x1F0) = f10b;
    f6b = c[0xF8] * f8f + d1cc * c[0xF9] + 1e-08F;
    a.at(0x1D4) = f6b;
    f9b = c[0xFC] * f6b + c[0xFB] * a.at(0x1F0) + 1e-08F;
    a.at(0x1D4) = f9b;
    a.at(0x148) = f10b;
    a.at(0x1C8) = f9b * 1e-05F + d1cc * c[0xFE] + f9b * c[0x100] + 1e-08F;
    f5 = (c[0x105] + 1e-05F) * f10b + a.at(0x1B4) * 1e-05F + a.at(0x1B4) * c[0x107] + 1e-08F;
    a.at(0x1D4) = f5;
    const float chain_b_out = c[0x10A] * f5 + chain_b_tap * c[0x109] + 1e-08F;
    a.at(0x1EC) = chain_b_out;

    // ---- mix the two chains into the output pair ---------------------------------------------
    const float mix_a = c[0x10E] * a.at(0x1E8) + 1e-08F;
    const float mix_b = c[0x10F] * chain_b_out + 1e-08F;
    a.at(0x1D4) = mix_a;
    a.at(0x1D8) = mix_b;
    a.at(0x1E4) = mix_b * c[0x112] + mix_a * c[0x111] + 1e-08F;
    a.at(0x1DC) = mix_a * c[0x116] + mix_b * c[0x117] + 1e-08F;

    a.at(0x1F8) = in_left;
    float left = c[0x170] * a.at(0x1E4) + 1e-08F;
    const float left_in = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1D4) = left_in;
    left = c[0x173] * left + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1F8) = c[0x174] * left_in + 1e-08F;
    out_left = c[0x176] * left + 1e-08F;
}

/// The ±2 fold into [-1, 1) with **no** nudge, for the algorithms that inline it.
///
/// `dsp_phase_wrap` adds 1e-08 before folding, and an algorithm that calls it therefore gets the
/// nudge for free. One that has the fold inlined instead carries the nudge in its own constants --
/// Space D asks for 1.48828e-08 where the Hexa Chorus asks for 4.8828e-09, 5.0099998e-06 where it
/// asks for 5e-06, and 1.001e-05 where it asks for 1e-05, each of which is the other plus exactly
/// 1e-08. Using the nudging version there adds it twice, which is worth about 1e-08 of output and
/// is exactly what an impulse comparison catches.
[[nodiscard]] inline float phase_fold(float x) noexcept
{
    while (x < -1.0F) {
        x += 2.0F;
    }
    while (x >= 1.0F) {
        x -= 2.0F;
    }
    return x;
}

/// `dsp_phase_wrap` @ 0x180005C20: fold a float into [-1, 1) by repeated ±2, after the same
/// 1e-08 nudge every node in this engine applies.
[[nodiscard]] inline float phase_wrap(float x) noexcept
{
    x += 1e-08F;
    while (x < -1.0F) {
        x += 2.0F;
    }
    while (x >= 1.0F) {
        x -= 2.0F;
    }
    return x;
}

/// `dsp_wavetable_lookup` @ 0x180005C80: read the delay buffer as a table at a fractional
/// position. The phase is scaled by 2^27 into an int, and the index and fraction come out of that
/// by shifting rather than by float arithmetic — which is why a negative phase clamps to zero
/// rather than wrapping, and why the fraction is a tenth of a bit's worth of resolution.
struct TableTap {
    float fraction;
    float sample;
    float next;
};

[[nodiscard]] inline TableTap wavetable_tap(float phase, Tape& table) noexcept
{
    std::int32_t scaled = 0;
    if (phase >= 0.0F) {
        if (phase >= 16.0F) {
            scaled = 0x7FFFFFFF;
        } else {
            scaled = static_cast<std::int32_t>(phase * 1.3421773e+08F);
        }
    } else {
        scaled = 0;
    }
    const std::int32_t shifted = (scaled >> 4) & 0x0FFFFFFF;
    const int index = shifted >> 10;
    return TableTap{
        .fraction = static_cast<float>((scaled >> 4) & 0x3FF) * 0.0009765625F,
        .sample = table.tap(index),
        .next = table.tap(index + 1),
    };
}

/// `fx_algo_rotary` @ 0x1800382F0: the rotating speaker. Verified sample-identical to the module
/// through `scdec efxir`, which resets the shared state buffer so both sides' rotor phases start
/// together — without that the free-running rotors make any comparison meaningless.
/// Horn and drum are written into the delay
/// buffer at two fixed points and read back by a *rotating* tap — a phase accumulator per rotor,
/// wrapped into [-1, 1), turned into a table position, and interpolated. Each rotor also has its
/// own tremolo, taken from the same phase, so a rotor modulates level and delay together, which is
/// what a Leslie does.
void rotary_sample(float in_left,
                   float in_right,
                   float& out_left,
                   float& out_right,
                   Tape& a,
                   Tape& b,
                   const float* c) noexcept
{
    a.at(0x1F8) = in_right;
    float f4 = c[0] * a.at(0x1E0) + 1e-08F;
    float f7 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1D4) = f7;
    f4 = f4 * c[3] + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1F8) = c[4] * f7 + 1e-08F;
    out_right = c[6] * f4 + 1e-08F;

    float f5 = a.at(0x1FC) * c[0x0A] + c[0x0B] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f5;
    f4 = c[0x0E] * f5 + 1e-08F;
    a.at(0x1D4) = f4;
    f4 = f4 * 1e-05F + c[0x10] * a.at(0x20) + f4 * c[0x12] + 1e-08F;
    a.at(0x1D4) = f4;
    f7 = c[0x17] * f4 + 1e-08F;
    a.at(0x80) = f7;
    a.at(0x1C) = c[0x14] * a.at(0x20) + f4 * 1e-05F + f4 * c[0x16] + 1e-08F;

    // The horn feed: a five-pole shelf into the buffer's head.
    f5 = (c[0x1B] + 1e-05F) * a.at(0x80) + a.at(0x84) * 1e-05F + a.at(0x84) * c[0x1D]
         + a.at(0x88) * 1e-05F + a.at(0x88) * c[0x1F] + a.at(0x8C) * 1e-05F + a.at(0x8C) * c[0x21]
         + a.at(0x90) * 1e-05F + a.at(0x90) * c[0x23] + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x88) = f5;
    b.tap(0) = c[0x26] * f5 + 1e-08F;

    // The drum feed, into the far half of the buffer.
    a.at(0x94) = f7;
    f5 = (c[0x2B] + 1e-05F) * a.at(0x94) + a.at(0x98) * 1e-05F + a.at(0x98) * c[0x2D]
         + a.at(0x9C) * 1e-05F + a.at(0x9C) * c[0x2F] + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x98) = f5;
    b.tap(0x4000) = c[0x32] * f5 + 1e-08F;

    // ---- rotor one -----------------------------------------------------------------------------
    float f6 = a.at(0x104) * c[0x38] + c[0x37] * 0.5F + 1e-05F + c[0x3B] * 0.5F + 1e-08F;
    a.at(0x1D4) = f6;
    f6 = (c[0x3F] + 1e-05F) * f6 + 1e-08F;
    a.at(0x1D4) = f6;
    float rate = c[0x42] * f6 + a.at(0x104) * c[0x43] + 1e-08F;
    a.at(0x100) = rate;
    a.at(0x40) = phase_wrap(c[0x48] * a.at(0x44) + 4.8828e-09F + (rate * 0.00195312F));

    float tremolo = c[0x4D] * a.at(0x40);
    if (tremolo <= 0.0F) {
        tremolo = -tremolo;
    }
    f6 = tremolo + 1e-08F;
    a.at(0x1D4) = f6;
    f6 = f6 * f6 + f6 * 1e-05F + 1e-08F;
    a.at(0x1D4) = f6;
    TableTap tap =
        wavetable_tap(phase_wrap((c[0x56] + 1e-05F) * f6 + c[0x58] * 0.5F + c[0x59] * 0.5F), b);
    a.at(0x1EC) = tap.next;
    a.at(0x1E8) = tap.sample;
    float wet = (tap.sample * c[0x6F]) + (tap.fraction * tap.next) - (tap.fraction * tap.sample);
    float pan = c[0x71] * phase_wrap(c[0x6C] * a.at(0x40) + c[0x6D] * 0.5F);
    a.at(0x1D4) = pan;
    if (pan <= 0.0F) {
        pan = -pan;
    }
    wet += 1e-08F;
    a.at(0x1D4) = wet;
    f5 = b.tap(0x7B);
    a.at(0x1E8) = f5;
    float depth = c[0x72] * 0.5F + pan + 1e-08F;
    f6 = c[0x75] * f5 + wet * c[0x74] + 1e-08F;
    a.at(0x1D4) = f6;
    a.at(0xC4) = f6 * depth + f6 * 1e-05F + 1e-08F;

    // ---- rotor two, the same shape on its own phase ---------------------------------------------
    float pan2 = c[0x81] * phase_wrap(c[0x7D] * a.at(0x40) + c[0x7E] * 0.5F);
    a.at(0x1D4) = pan2;
    if (pan2 <= 0.0F) {
        pan2 = -pan2;
    }
    f6 = pan2 + 1e-08F;
    a.at(0x1D4) = f6;
    f6 = f6 * f6 + f6 * 1e-05F + 1e-08F;
    a.at(0x1D4) = f6;
    tap = wavetable_tap(phase_wrap((c[0x8A] + 1e-05F) * f6 + c[0x8C] * 0.5F + c[0x8D] * 0.5F), b);
    a.at(0x1EC) = tap.next;
    a.at(0x1E8) = tap.sample;
    float wet2 = (tap.sample * c[0xA3]) + (tap.fraction * tap.next) - (tap.fraction * tap.sample);
    float pan3 = c[0xA5] * phase_wrap(c[0xA0] * a.at(0x40) + c[0xA1] * 0.5F);
    a.at(0x1D4) = pan3;
    if (pan3 <= 0.0F) {
        pan3 = -pan3;
    }
    wet2 += 1e-08F;
    a.at(0x1D4) = wet2;
    a.at(0x1E8) = b.tap(0x385);
    const float depth2 = c[0xA6] * 0.5F + pan3 + 1e-08F;
    f6 = wet2 * c[0xA8] + c[0xA9] * a.at(0x1E8) + 1e-08F;
    a.at(0x1D4) = f6;
    a.at(0xC8) = f6 * depth2 + f6 * 1e-05F + 1e-08F;

    // ---- the drum rotor ------------------------------------------------------------------------
    f6 = a.at(0x10C) * c[0xB3] + c[0xB2] * 0.5F + 1e-05F + c[0xB6] * 0.5F + 1e-08F;
    a.at(0x1D4) = f6;
    f6 = (c[0xBA] + 1e-05F) * f6 + 1e-08F;
    a.at(0x1D4) = f6;
    const float rate2 = c[0xBD] * f6 + a.at(0x10C) * c[0xBE] + 1e-08F;
    a.at(0x108) = rate2;
    a.at(0x48) = phase_wrap(c[0xC3] * a.at(0x4C) + 4.8828e-09F + (rate2 * 0.00195312F));
    float trem2 = c[0xC8] * a.at(0x48);
    if (trem2 <= 0.0F) {
        trem2 = -trem2;
    }
    a.at(0x1D4) = trem2 + 1e-08F;
    tap = wavetable_tap(
        phase_wrap((c[0xCC] + 1e-05F) * (trem2 + 1e-08F) + c[0xCE] * 0.5F + c[0xCF] * 0.5F), b);
    const float shelf = a.at(0x188);
    a.at(0x1EC) = tap.next;
    a.at(0x1E8) = tap.sample;
    a.at(0xD4) = (tap.sample * c[0xE5]) + (tap.fraction * tap.next) - (tap.fraction * tap.sample)
                 + 1e-08F;
    a.at(0x1E8) = b.tap(0x4148);
    a.at(0xCC) = c[0xEB] * a.at(0x1E8) + 1e-08F;
    a.at(0x1E8) = b.tap(0x44A4);
    f7 = c[0xF1] * a.at(0x1E8) + 1e-08F;
    a.at(0xD0) = f7;

    // ---- the two output shelves ----------------------------------------------------------------
    a.at(0x180) = a.at(0xC4) * c[0xF5] + a.at(0xC8) * c[0xF6] + a.at(0xCC) * c[0xF7]
                  + f7 * c[0xF8] + a.at(0xD4) * c[0xF9] + 1e-08F;
    const float shelf_r = a.at(0x198);
    float f8 = (c[0xFD] + 1e-05F) * a.at(0x180) + a.at(0x184) * 1e-05F + a.at(0x184) * c[0xFF]
               + shelf * 1e-05F + shelf * c[0x101] + 1e-08F;
    a.at(0x184) = f8;
    f6 = shelf * c[0x103] + shelf * 1e-05F + f8 * 1e-05F + f8 * c[0x105] + a.at(0x18C) * 1e-05F
         + a.at(0x18C) * c[0x107] + 1e-08F;
    a.at(0x188) = f6;
    a.at(0x1E4) = c[0x10A] * f6 + 1e-08F;

    a.at(0x190) = a.at(0xC4) * c[0x10E] + a.at(0xC8) * c[0x10F] + a.at(0xCC) * c[0x110]
                  + f7 * c[0x111] + a.at(0xD4) * c[0x112] + 1e-08F;
    f5 = (c[0x116] + 1e-05F) * a.at(0x190) + a.at(0x194) * 1e-05F + a.at(0x194) * c[0x118]
         + shelf_r * 1e-05F + shelf_r * c[0x11A] + 1e-08F;
    a.at(0x194) = f5;
    f6 = (c[0x11C] + 1e-05F) * shelf_r + f5 * 1e-05F + f5 * c[0x11E] + a.at(0x19C) * 1e-05F
         + a.at(0x19C) * c[0x120] + 1e-08F;
    a.at(0x198) = f6;
    a.at(0x1DC) = c[0x123] * f6 + 1e-08F;

    a.at(0x1F8) = in_left;
    float left = c[0x170] * a.at(0x1E4) + 1e-08F;
    const float left_in = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1D4) = left_in;
    left = c[0x173] * left + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1F8) = c[0x174] * left_in + 1e-08F;
    out_left = c[0x176] * left + 1e-08F;
}

/// `fx_algo_stereo_eq` @ 0x18001B730: the four-band stereo EQ. Two identical chains of shelving
/// and peaking sections, one per channel, and the only transcribed algorithm with no modulation
/// and no delay line at all — it never touches the second buffer.
///
/// Both chains are fed from the *same* conditioned sample (slot 0x1F8, which the input stage just
/// filled from the right input); the left input only reaches the output stage. That is the same
/// shape OD / OD2's second chain has, and it is the engine's, not a transcription slip.
void stereo_eq_sample(float in_left,
                      float in_right,
                      float& out_left,
                      float& out_right,
                      Tape& a,
                      const float* c) noexcept
{
    a.at(0x1F8) = in_right;
    float f4 = c[0] * a.at(0x1E0) + 1e-08F;
    float f6 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1D4) = f6;
    f4 = f4 * c[3] + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1F8) = c[4] * f6 + 1e-08F;
    out_right = c[6] * f4 + 1e-08F;

    // One channel's four sections. The two state slots each section reads are captured before any
    // of them is rewritten, which is what makes this a cascade rather than a feedback path.
    const auto chain = [&a, c](int base, int coef, float input, int out_slot) noexcept {
        const float s0 = a.at(base + 0x08);
        const float s1 = a.at(base + 0x0C);
        a.at(base) = input;
        float f = (c[coef + 0x04] + 1e-05F) * a.at(base) + a.at(base + 0x04) * 1e-05F
                  + a.at(base + 0x04) * c[coef + 0x06] + s0 * 1e-05F + s0 * c[coef + 0x08] + 1e-08F;
        a.at(base + 0x04) = f;
        const float s2 = a.at(base + 0x10);
        const float g = (c[coef + 0x0C] + 1e-05F) * f + s0 * 1e-05F + s0 * c[coef + 0x0E]
                        + s1 * 1e-05F + s1 * c[coef + 0x10] + 1e-08F;
        a.at(base + 0x08) = g;
        a.at(base + 0x14) = s2 * c[coef + 0x15] + c[coef + 0x16] * a.at(base + 0x18) + 1e-08F;
        const float s3 = a.at(base + 0x20);
        float h = s1 * c[coef + 0x14] + c[coef + 0x13] * g
                  + (c[coef + 0x18] + c[coef + 0x17]) * s2 + c[coef + 0x19] * a.at(base + 0x14)
                  + 1e-08F;
        a.at(0x1D4) = h;
        h = c[coef + 0x1C] * h + s2 * c[coef + 0x1B] + 1e-08F;
        a.at(base + 0x0C) = h;
        const float k = c[coef + 0x1F] * h + g * c[coef + 0x1E] + 1e-08F;
        a.at(base + 0x18) = k;
        a.at(base + 0x24) = c[coef + 0x25] * a.at(base + 0x28) + s3 * c[coef + 0x24] + 1e-08F;
        float m = (c[coef + 0x26] + c[coef + 0x27]) * s3 + c[coef + 0x23] * a.at(base + 0x1C)
                  + k * c[coef + 0x22] + c[coef + 0x28] * a.at(base + 0x24) + 1e-08F;
        a.at(0x1D4) = m;
        m = c[coef + 0x2B] * m + s3 * c[coef + 0x2A] + 1e-08F;
        a.at(base + 0x1C) = m;
        const float n = c[coef + 0x2E] * m + k * c[coef + 0x2D] + 1e-08F;
        a.at(0x1D4) = n;
        a.at(out_slot) = c[coef + 0x31] * n + 1e-08F;
    };

    chain(0x40, 0x0A, a.at(0x1FC) * c[0x0A] + 1e-08F, 0x1E4);
    chain(0x80, 0x3F, c[0x3F] * a.at(0x1F8) + 1e-08F, 0x1DC);

    a.at(0x1F8) = in_left;
    float left = c[0x170] * a.at(0x1E4) + 1e-08F;
    const float left_in = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1D4) = left_in;
    left = c[0x173] * left + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1F8) = c[0x174] * left_in + 1e-08F;
    out_left = c[0x176] * left + 1e-08F;
}

/// Dispatch 7 — the Enhancer.
///
/// The same skeleton as the stereo EQ: the shared input staging, one chain per channel, the shared
/// output staging. Only the chain differs, and the two channels are one chain at a coefficient
/// stride of **0x31** and a state stride of 0x40, with the tail pair 0x10 apart — checked term by
/// term across all twenty-two coefficients each channel reads.
///
/// What the chain is: a one-pole into a three-tap comb, three bare gains in series, a second
/// three-tap, and a two-stage tail that mixes the comb's output back against its own history. The
/// `0x1D4` scratch writes are kept because the engine makes them; they are dead stores into the
/// tape's scratch slot and cost nothing to reproduce.
///
/// The two channels differ in the *order* the decompiler prints the three terms of the first sum,
/// and only there. Floating-point addition is not associative, so that is not nothing — but the
/// terms are identical and one order has to be chosen for a shared body, exactly as `stereo_eq`
/// chose one. The right channel's order is used.
void enhancer_sample(float in_left,
                     float in_right,
                     float& out_left,
                     float& out_right,
                     Tape& a,
                     const float* c) noexcept
{
    a.at(0x1F8) = in_right;
    float f4 = c[0] * a.at(0x1E0) + 1e-08F;
    float f6 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1D4) = f6;
    f4 = f4 * c[3] + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1F8) = c[4] * f6 + 1e-08F;
    out_right = c[6] * f4 + 1e-08F;

    const auto chain = [&a, c](int base, int tail, int coef, float input, int out_slot) noexcept {
        a.at(0x1D4) = input;

        const float f5 = c[coef + 0x02] * a.at(base + 0x04) + input * 1e-05F
                         + input * c[coef + 0x04] + 1e-08F;
        a.at(base + 0x08) = f5;
        a.at(base) = f5 * 1e-05F + c[coef + 0x06] * a.at(base + 0x04) + f5 * c[coef + 0x08]
                     + 1e-08F;
        a.at(base + 0x10) = a.at(base + 0x0C) * c[coef + 0x0D] + f5 * c[coef + 0x0C]
                            + a.at(base + 0x14) * c[coef + 0x0E] + 1e-08F;

        // Three gains in series, each landing in the scratch slot on the way past.
        float g = c[coef + 0x11] * a.at(base + 0x10) + 1e-08F;
        a.at(0x1D4) = g;
        g = c[coef + 0x14] * g + 1e-08F;
        a.at(0x1D4) = g;
        g = c[coef + 0x17] * g + 1e-08F;
        a.at(0x1D4) = g;
        a.at(base + 0x18) = c[coef + 0x1A] * g + 1e-08F;

        // Read before the tail is rewritten: this stage mixes against the *previous* sample's
        // output, which is what makes it a filter rather than a feed-forward sum.
        const float held = a.at(tail + 0x08);

        a.at(base + 0x20) = c[coef + 0x1B] * a.at(base + 0x24) + c[coef + 0x1C] * a.at(base + 0x1C)
                            + c[coef + 0x1D] * a.at(base + 0x18) + 1e-08F;
        a.at(tail) = c[coef + 0x20] * a.at(base + 0x20) + c[coef + 0x1F] * f5 + 1e-08F;

        float h = (c[coef + 0x22] + 1e-05F) * a.at(tail + 0x04) + a.at(tail) * 1e-05F
                  + a.at(tail) * c[coef + 0x24] + held * 1e-05F + held * c[coef + 0x26] + 1e-08F;
        a.at(tail + 0x04) = h;
        h = (c[coef + 0x28] + 1e-05F) * held + h * 1e-05F + h * c[coef + 0x2A]
            + a.at(tail + 0x0C) * 1e-05F + a.at(tail + 0x0C) * c[coef + 0x2C] + 1e-08F;
        a.at(tail + 0x08) = h;
        a.at(out_slot) = h;
    };

    chain(0x40, 0x180, 0x0A, a.at(0x1FC) * c[0x0A] + 1e-08F, 0x1E4);
    chain(0x80, 0x190, 0x3B, c[0x3B] * a.at(0x1F8) + 1e-08F, 0x1DC);

    a.at(0x1F8) = in_left;
    float left = c[0x170] * a.at(0x1E4) + 1e-08F;
    const float left_in = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1D4) = left_in;
    left = c[0x173] * left + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1F8) = c[0x174] * left_in + 1e-08F;
    out_left = c[0x176] * left + 1e-08F;
}

/// `fx_algo_hexa_chorus` @ 0x180022B80 — dispatch 12, the six-voice chorus.
///
/// One delay line and one LFO, read six times at six phase offsets, then mixed twice with
/// different weights to make the stereo pair. The voices are literally one body at a coefficient
/// stride of **0x27** and an output slot four bytes apart, and the two output mixes are one body at
/// a stride of **0x22** — both checked across every coefficient each repetition reads rather than
/// extrapolated from the first.
///
/// The first voice is the odd one and not by much: its phase step *is* the shared accumulator, so
/// it reads `a(0x44)` — the previous sample's `a(0x40)` — and scales its offset by 0.00048828
/// where the other five read the finished accumulator and scale by 0.5. Everything after that is
/// identical, down to the abs and the fractional read.
///
/// The read is `wavetable_tap`, the same fractional tap Rotary uses, and the interpolation is
/// written the way the engine writes it: `sample * gain + fraction * next - fraction * sample`
/// rather than a lerp, because those are not the same in float.
void hexa_chorus_sample(float in_left,
                        float in_right,
                        float& out_left,
                        float& out_right,
                        Tape& a,
                        Tape& b,
                        const float* c) noexcept
{
    a.at(0x1F8) = in_right;
    float f5 = c[0] * a.at(0x1E0) + 1e-08F;
    const float f11 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x1D4) = f11;
    f5 = f5 * c[3] + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x1F8) = c[4] * f11 + 1e-08F;
    out_right = c[6] * f5 + 1e-08F;

    // What goes into the line: both inputs summed, one gain, then a one-pole whose state is the
    // pair 0x1C/0x20.
    const float sum = c[0x0A] * a.at(0x1FC) + c[0x0B] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = sum;
    float feed = c[0x0E] * sum + 1e-08F;
    a.at(0x1D4) = feed;
    feed = c[0x10] * a.at(0x20) + feed * 1e-05F + feed * c[0x12] + 1e-08F;
    a.at(0x1D8) = feed;
    a.at(0x1C) = c[0x14] * a.at(0x20) + feed * 1e-05F + feed * c[0x16] + 1e-08F;
    b.tap(0) = c[0x17] * feed + 1e-08F;

    // The shared LFO, advanced once and read six times.
    a.at(0x40) = phase_wrap(c[0x1B] * a.at(0x44) + 4.8828e-09F + c[0x1D] * 0.00048828F);

    const auto voice = [&a, &b, c](int base, int slot, float phase) noexcept {
        float depth = c[base + 0x05] * phase;
        if (depth <= 0.0F) {
            depth = -depth;
        }
        a.at(0x1D4) = depth + 1e-08F;
        const TableTap tap = wavetable_tap(
            phase_wrap((c[base + 0x07] + c[base + 0x0C]) * 0.5F
                       + (c[base + 0x09] + 1e-05F) * (depth + 1e-08F) + 1e-05F),
            b);
        a.at(0x1EC) = tap.next;
        a.at(0x1E8) = tap.sample;
        a.at(slot) = tap.sample * c[base + 0x22] + tap.fraction * tap.next
                     - tap.fraction * tap.sample + 1e-08F;
    };

    voice(0x1B, 0x24, a.at(0x40));
    for (int i = 1; i < 6; ++i) {
        const int base = 0x1B + 0x27 * i;
        const float phase = phase_wrap(c[base] * a.at(0x40) + 5e-06F + c[base + 0x02] * 0.5F);
        a.at(0x1D4) = phase;
        voice(base, 0x24 + 4 * i, phase);
    }

    const float v1 = a.at(0x24);
    const float v2 = a.at(0x28);
    const float v3 = a.at(0x2C);
    const float v4 = a.at(0x30);
    const float v5 = a.at(0x34);
    const float v6 = a.at(0x38);

    // One channel: the six voices at their own weights, a gain, then the two-stage tail that also
    // takes a share of the channel's own input.
    const auto mix = [&](int coef, int tail, int feed_slot, int out_slot) noexcept {
        float m = (c[coef] + 1e-05F) * v1 + v2 * 1e-05F + v2 * c[coef + 0x02] + v3 * 1e-05F
                  + v3 * c[coef + 0x04] + v4 * 1e-05F + v4 * c[coef + 0x06] + v5 * 1e-05F
                  + v5 * c[coef + 0x08] + v6 * 1e-05F + v6 * c[coef + 0x0A] + 1e-08F;
        a.at(0x1D4) = m;
        const float g = c[coef + 0x0D] * m + 1e-08F;
        a.at(0x1D4) = g;
        const float held = a.at(tail + 0x08);
        a.at(tail) = c[coef + 0x10] * g + c[coef + 0x0F] * a.at(feed_slot) + 1e-08F;
        float h = (c[coef + 0x12] + 1e-05F) * a.at(tail + 0x04) + a.at(tail) * 1e-05F
                  + a.at(tail) * c[coef + 0x14] + held * 1e-05F + held * c[coef + 0x16] + 1e-08F;
        a.at(tail + 0x04) = h;
        h = (c[coef + 0x18] + 1e-05F) * held + h * 1e-05F + h * c[coef + 0x1A]
            + a.at(tail + 0x0C) * 1e-05F + a.at(tail + 0x0C) * c[coef + 0x1C] + 1e-08F;
        a.at(tail + 0x08) = h;
        a.at(out_slot) = h;
    };

    mix(0x106, 0x180, 0x1FC, 0x1E4);
    mix(0x128, 0x190, 0x1F8, 0x1DC);

    a.at(0x1F8) = in_left;
    float left = c[0x170] * a.at(0x1E4) + 1e-08F;
    const float left_in = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1D4) = left_in;
    left = c[0x173] * left + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1F8) = c[0x174] * left_in + 1e-08F;
    out_left = c[0x176] * left + 1e-08F;
}

/// `fx_algo_space_d` @ 0x18003A840 — dispatch 14, Space D.
///
/// Two chorus voices, one per half of the delay line, feeding two output chains. The voices share
/// the Hexa Chorus's shape and its **0x27** coefficient stride — the first advancing the phase
/// accumulator, the second offsetting from it — with its own constants: 1.48828e-08 against
/// 4.8828e-09, 5.0099998e-06 against 5e-06, and a second wrap that adds 1.001e-05 rather than
/// 1e-05. Those are transcribed as printed rather than rounded together.
///
/// The two output chains are one shape at a stride of **0x18**, but the decompiler prints their
/// tails differently — `held * 1e-05 + held * c[k]` on one and `(c[k] + 1e-05) * held` on the
/// other. Those are equal in algebra and not in float, so each is written as printed instead of
/// being folded into a shared body.
void space_d_sample(float in_left,
                    float in_right,
                    float& out_left,
                    float& out_right,
                    Tape& a,
                    Tape& b,
                    const float* c) noexcept
{
    a.at(0x1F8) = in_right;
    float f6 = c[0] * a.at(0x1E0) + 1e-08F;
    float f9 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f6;
    a.at(0x1D4) = f9;
    f6 = f6 * c[3] + 1e-08F;
    a.at(0x1D4) = f6;
    a.at(0x1F8) = f9 * c[4] + 1e-08F;
    out_right = c[6] * f6 + 1e-08F;

    // One feed per half of the line, each through its own one-pole.
    f9 = c[0x0A] * a.at(0x1FC) + 1e-08F;
    float f10 = c[0x0B] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f9;
    a.at(0x1D4) = f10;
    const float f11 = (c[0x0E] + 1e-05F) * f9 + c[0x0C] * a.at(0x18) + 1e-08F;
    f10 = (c[0x11] + 1e-05F) * f10 + c[0x0F] * a.at(0x28) + 1e-08F;
    b.tap(0) = f11;
    const float held18 = a.at(0x18);
    a.at(0x1D4) = f11;
    a.at(0x1D4) = f10;
    b.tap(0x4000) = f10;
    a.at(0x24) = (c[0x17] + 1e-05F) * f10 + c[0x19] * a.at(0x28) + 1e-08F;
    a.at(0x14) = (c[0x14] + 1e-05F) * f11 + c[0x15] * held18 + 1e-08F;

    // The accumulator, then the voice that offsets from it. Same body, 0x27 apart.
    a.at(0x54) = phase_fold(a.at(0x58) * c[0x1D] + 1.48828e-08F + c[0x1F] * 0.00048828F);

    const auto voice = [&a, &b, c](int base, float phase) noexcept {
        float depth = c[base + 0x05] * phase;
        if (depth <= 0.0F) {
            depth = -depth;
        }
        a.at(0x1D4) = depth + 1e-08F;
        const TableTap tap = wavetable_tap(
            phase_fold((c[base + 0x09] + 1e-05F) * (depth + 1e-08F)
                       + (c[base + 0x07] + c[base + 0x0C]) * 0.5F + 1.001e-05F),
            b);
        a.at(0x1EC) = tap.next;
        a.at(0x1E8) = tap.sample;
        return (tap.sample * c[base + 0x22] + tap.fraction * tap.next)
               - tap.sample * tap.fraction + 1e-08F;
    };

    a.at(0x40) = voice(0x1D, a.at(0x54));

    const float phase2 = phase_fold(c[0x44] * a.at(0x54) + 5.0099998e-06F + c[0x46] * 0.5F);
    a.at(0x1D4) = phase2;
    const float wet2 = voice(0x44, phase2);
    a.at(0x44) = wet2;

    // The right chain. Its tail reads the held value as two products, which is how the engine
    // spells it.
    float f8 = a.at(0x40) * c[0x6B] + wet2 * c[0x6C] + 1e-08F;
    a.at(0x1D4) = f8;
    float g = c[0x6F] * f8 + 1e-08F;
    a.at(0x1D4) = g;
    a.at(0x180) = c[0x72] * g + c[0x71] * a.at(0x1FC) + 1e-08F;
    float held = a.at(0x188);
    f8 = (c[0x76] + 1e-05F) * a.at(0x180) + (c[0x74] + 1e-05F) * a.at(0x184) + held * 1e-05F
         + held * c[0x78] + 1e-08F;
    a.at(0x184) = f8;
    float tail = c[0x7A] * held + held * 1e-05F + (c[0x7C] + 1e-05F) * f8
                 + (c[0x7E] + 1e-05F) * a.at(0x18C) + 1e-08F;
    a.at(0x188) = tail;
    a.at(0x1E4) = tail;

    // The left chain, 0x18 along, and its tail folds the same term into one product instead.
    f8 = a.at(0x40) * c[0x83] + wet2 * c[0x84] + 1e-08F;
    a.at(0x1D4) = f8;
    g = c[0x87] * f8 + 1e-08F;
    a.at(0x1D4) = g;
    a.at(0x190) = c[0x8A] * g + c[0x89] * a.at(0x1F8) + 1e-08F;
    f8 = (c[0x8E] + 1e-05F) * a.at(0x190) + (c[0x8C] + 1e-05F) * a.at(0x194)
         + (c[0x90] + 1e-05F) * a.at(0x198) + 1e-08F;
    a.at(0x194) = f8;
    tail = (c[0x94] + 1e-05F) * f8 + (c[0x92] + 1e-05F) * a.at(0x198)
           + (c[0x96] + 1e-05F) * a.at(0x19C) + 1e-08F;
    a.at(0x198) = tail;
    a.at(0x1DC) = tail;

    a.at(0x1F8) = in_left;
    float left = c[0x170] * a.at(0x1E4) + 1e-08F;
    const float left_in = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1D4) = left_in;
    left = c[0x173] * left + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1F8) = c[0x174] * left_in + 1e-08F;
    out_left = c[0x176] * left + 1e-08F;
}

/// `fx_algo_guitar_multi_2` @ 0x1800205C0 — dispatch 58, GTR Multi 2.
///
/// The first of the multi-effect types, and the first algorithm here that is a *chain* rather than
/// one effect: compressor, overdrive with the same clipper Overdrive uses, an amp-simulator filter
/// bank, and a two-voice chorus into the output. Nothing repeats, so this is straight-line — the
/// shared bodies that made the Hexa Chorus short do not exist here.
///
/// Two details worth naming, because both are invisible in a defaults-only comparison:
///
/// The compressor's envelope branch (`f4 < 0`) takes its own path with its own constants, and the
/// gain it produces is fed by `b.tap(0x3020)` — a delay tap read *before* the line is written this
/// sample. That is the sidechain, and it is why the compressor's response is one buffer-length
/// behind its input rather than instantaneous.
///
/// The engine's `DAT_181a6f91c` scratch is a thread-local global the function writes and reads
/// several times over, and separately what `dsp_wavetable_lookup` returns its fraction in. It is a
/// local here because every read in the function is preceded by a write in the function — checked,
/// not assumed.
void guitar_multi_2_sample(float in_left,
                           float in_right,
                           float& out_left,
                           float& out_right,
                           Tape& a,
                           Tape& b,
                           const float* c) noexcept
{
    const auto clamp_unit = [](float x) noexcept {
        const float v = x + 1e-08F;
        return v > 1.0F ? 1.0F : (v < -1.0F ? -1.0F : v);
    };

    a.at(0x1F8) = in_right;
    float f4 = c[0] * a.at(0x1E0) + 1e-08F;
    float f6 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1D4) = f6;
    f4 = c[3] * f4 + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1F8) = f6 * c[4] + 1e-08F;
    out_right = c[6] * f4 + 1e-08F;

    // ---- compressor ---------------------------------------------------------------------------
    // Both inputs summed into 0x1FC, a gain, a one-pole, and the result into the sidechain line.
    float f5 = c[0x0A] * a.at(0x1FC) + c[0x0B] * a.at(0x1F8) + 1e-08F;
    a.at(0x1FC) = f5;
    f4 = c[0x0E] * f5 + 1e-08F;
    a.at(0x1D4) = f4;
    f6 = a.at(0x1C) * c[0x10] + f4 * 1e-05F + f4 * c[0x12] + 1e-08F;
    a.at(0x54) = f6;
    a.at(0x1E8) = b.tap(0x3020);
    a.at(0x18) = f6 * 1e-05F + a.at(0x1C) * c[0x14] + c[0x16] * f6 + 1e-08F;
    b.tap(0x3000) = f6 * c[0x17] + 1e-08F;

    // The detector: rectify, smooth, and branch on the sign of the smoothed value.
    float t = (c[0x1B] * a.at(0x4C) + 1.001e-05F) * a.at(0x54) + 1e-08F;
    a.at(0x1D4) = t;
    t = c[0x23] * t;
    if (t <= 0.0F) {
        t = -t;
    }
    a.at(0x1D4) = t + 1e-08F;
    f5 = (c[0x27] + 1e-05F) * (t + 1e-08F) + 1e-08F;
    a.at(0x1D4) = f5;
    f4 = c[0x2A] * f5 + 5e-06F + c[0x2C] * 0.5F;
    f5 = f4 + 1e-08F;
    a.at(0x1D4) = f5;
    float f7 = 0.0F;
    if (f4 < 0.0F) {
        t = c[0x35] * a.at(0x4C);
        if (t <= 0.0F) {
            t = -t;
        }
        f7 = c[0x37] * 0.00048828F + (t + 4.8828e-09F);
    } else {
        f7 = (c[0x2F] * f5 + c[0x2E] * 0.5F + 1.001e-05F) * a.at(0x4C);
    }
    a.at(0x48) = f7 + 1e-08F;

    // `g` stands in for the engine's `DAT_181a6f91c` scratch.
    float g = c[0x43] * a.at(0x50) + c[0x42] * a.at(0x48) + 1e-08F;
    a.at(0x4C) = g;

    // The gain applied, against the sidechain tap read above.
    f5 = a.at(0x1E8) * 4.0F * g + a.at(0x1E8) * 1e-05F + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x40) = (c[0x4D] + 1e-05F) * f5 + 1e-08F;
    f7 = c[0x50] * a.at(0x40) + c[0x4F] * a.at(0x44) + 1e-08F;
    a.at(0x1D4) = f7;
    f5 = c[0x53] * f7 + 1e-08F;
    a.at(0x1D4) = f5;
    f4 = c[0x56] * f5 + 1e-08F;
    a.at(0x1D4) = f4;
    f4 = c[0x5A] * f4 + c[0x59] * a.at(0x1FC) + 1e-08F;
    a.at(0x1D4) = f4;
    f4 = a.at(0x24) * c[0x5C] + f4 * 1e-05F + f4 * c[0x5E] + 1e-08F;
    a.at(0x104) = f4;
    a.at(0x20) = a.at(0x24) * c[0x60] + f4 * 1e-05F + f4 * c[0x62] + 1e-08F;

    // ---- overdrive ----------------------------------------------------------------------------
    // A three-pole into the gain ladder, then the same clip-and-knee shape Overdrive clips with.
    float f8 = f4 * c[0x66] + c[0x67] * a.at(0x108) + a.at(0x10C) * c[0x68] + 1e-08F;
    a.at(0x108) = f8;
    f7 = c[0x6B] * f8 + (a.at(0x110) * c[0x69] + a.at(0x10C) * c[0x6A]) + 1e-08F;
    a.at(0x10C) = f7;
    f7 = c[0x6E] * f7 + (c[0x6C] * a.at(0x114) + a.at(0x110) * c[0x6D]) + 1e-08F;
    a.at(0x110) = f7;
    for (const int k : {0x71, 0x74, 0x77, 0x7A, 0x7D}) {
        f7 = c[k] * f7 + 1e-08F;
        a.at(0x1D4) = f7;
    }
    a.at(0x134) = clamp_unit(c[0x80] * f7);
    t = c[0x83] * a.at(0x134);
    if (t <= 0.0F) {
        t = -t;
    }
    f7 = c[0x84] * 0.5F + t;
    a.at(0x1D4) = f7 + 1e-08F;
    if (f7 < 0.0F) {
        a.at(0x1D4) = c[0x8A] * 1.52588e-05F + 1e-08F;
    }
    f5 = c[0x8E] * a.at(0x1D4) + c[0x8F] * 0.5F + 1e-08F;
    a.at(0x1D4) = f5;
    g = c[0x92] * f5 + c[0x91] * 0.5F + 1e-08F;
    f4 = (a.at(0x134) * 1e-05F - g * a.at(0x134)) + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x118) = c[0x9A] * f4 + 1e-08F;
    f7 = a.at(0x120) * c[0x9B] + c[0x9C] * a.at(0x11C) + c[0x9D] * a.at(0x118) + 1e-08F;
    a.at(0x11C) = f7;
    f4 = c[0x9E] * a.at(0x124) + c[0x9F] * a.at(0x120) + c[0xA0] * f7 + c[0xA1] * a.at(0x128)
         + c[0xA2] * a.at(0x12C) + 1e-08F;
    a.at(0x124) = f4;

    // ---- amp simulator ------------------------------------------------------------------------
    // The cabinet bank: two chains that cross-feed, the second summing four of its own history
    // slots at 1e-05 apiece the way the OD / OD2 bank does.
    const float held_e8 = a.at(0xE8);
    a.at(0x58) = c[0xA5] * f4 + 1e-08F;
    f4 = a.at(0x58);
    float f9 = (c[0xA7] + 1e-05F) * a.at(0x5C) + f4 * 1e-05F + f4 * c[0xA9] + a.at(0x60) * 1e-05F
               + a.at(0x60) * c[0xAB] + 1e-08F;
    a.at(0x5C) = f9;
    f7 = a.at(0xF8);
    f9 = c[0xAF] * f9 + c[0xB0] * held_e8 + 1e-08F;
    a.at(0xEC) = (c[0xAD] + 1e-05F) * held_e8 + c[0xAE] * a.at(0xF0) + 1e-08F;
    a.at(0x1D4) = f9;
    a.at(0x64) = c[0xB3] * f9 + c[0xB2] * a.at(0xEC) + 1e-08F;
    f9 = a.at(0x64);
    a.at(0xE4) = f9 * 1e-05F + held_e8 * c[0xB5] + f9 * c[0xB7] + 1e-08F;
    const float f11 = c[0xC5] * a.at(0x100) + (c[0xC4] + 1e-05F) * f7 + 1e-08F;
    f9 = (c[0xB9] + 1e-05F) * f9 + c[0xBA] * a.at(0xE4) + a.at(0x68) * 1e-05F + a.at(0x68) * c[0xBC]
         + a.at(0x6C) * 1e-05F + a.at(0x6C) * c[0xBE] + a.at(0x70) * 1e-05F + a.at(0x70) * c[0xC0]
         + a.at(0x74) * 1e-05F + a.at(0x74) * c[0xC2] + 1e-08F;
    a.at(0x6C) = f9;
    a.at(0xFC) = f11;
    f6 = f7 * c[0xC7] + c[0xC6] * f9 + 1e-08F;
    a.at(0x1D4) = f6;
    f8 = c[0xCA] * f6 + c[0xC9] * a.at(0xFC) + 1e-08F;
    a.at(0x1D4) = f8;
    a.at(0x74) = f11;
    a.at(0xF4) = f8 * 1e-05F + f7 * c[0xCC] + f8 * c[0xCE] + 1e-08F;
    f6 = (c[0xD3] + 1e-05F) * f11 + a.at(0xE0) * 1e-05F + a.at(0xE0) * c[0xD5] + 1e-08F;
    a.at(0x1D4) = f6;
    f4 = c[0xD8] * f6 + f4 * c[0xD7] + 1e-08F;
    a.at(0x1D4) = f4;
    f7 = a.at(0x140);
    f4 = c[0xDB] * f4 + c[0xDA] * a.at(0x104) + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x138) = c[0xDE] * f4 + 1e-08F;
    f6 = a.at(0x144);
    f9 = (c[0xE0] + 1e-05F) * a.at(0x13C) + a.at(0x138) * 1e-05F + a.at(0x138) * c[0xE2]
         + f7 * 1e-05F + f7 * c[0xE4] + 1e-08F;
    a.at(0x13C) = f9;
    f8 = a.at(0x148);
    const float f10 = (c[0xE6] + 1e-05F) * f7 + f9 * 1e-05F + f9 * c[0xE8] + f6 * 1e-05F
                      + f6 * c[0xEA] + 1e-08F;
    a.at(0x140) = f10;
    a.at(0x14C) = c[0xEF] * a.at(0x150) + f8 * c[0xEE] + 1e-08F;

    // `(c[0xF1] + c[0xF0])` is one term the decompiler prints as a sum of two coefficients rather
    // than as two products, so it is kept that way — the two are not the same in float.
    f5 = (c[0xF1] + c[0xF0]) * f8 + (f10 * c[0xED] + f6 * c[0xEC]) + c[0xF2] * a.at(0x14C)
         + 1e-08F;
    a.at(0x1D4) = f5;
    f5 = c[0xF5] * f5 + f8 * c[0xF4] + 1e-08F;
    a.at(0x144) = f5;
    f7 = c[0xF8] * f5 + f10 * c[0xF7] + 1e-08F;
    a.at(0x1D4) = f7;

    // ---- chorus and output --------------------------------------------------------------------
    f8 = c[0xFD] * a.at(0x164) + 1e-08F;
    f6 = c[0xFB] * f7 + 1e-08F;
    a.at(0x1FC) = f6;
    a.at(0x1F8) = f6;
    a.at(0x1D4) = f8;
    f5 = c[0x100] * f8 + (c[0xFF] * f6 + c[0xFE] * f6) + 1e-08F;
    a.at(0x1D4) = f5;
    f8 = f5 * 1e-05F + a.at(0x2C) * c[0x102] + f5 * c[0x104] + 1e-08F;
    a.at(0x1D4) = f8;
    a.at(0x28) = f8 * 1e-05F + a.at(0x2C) * c[0x106] + f8 * c[0x108] + 1e-08F;
    b.tap(0) = f8 * c[0x109] + 1e-08F;

    // The chorus LFO, then two voices off it. Each squares its own rectified phase before the
    // table read, which the single-effect chorus types do not do.
    a.at(0x158) = phase_wrap(c[0x10C] * a.at(0x15C) + 4.8828e-09F + c[0x10E] * 0.00048828F);

    t = c[0x111] * a.at(0x158);
    if (t <= 0.0F) {
        t = -t;
    }
    f4 = t + 1e-08F;
    g = f4;
    a.at(0x1D4) = f4;
    a.at(0x1D8) = f4 * g + f4 * 1e-05F + 1e-08F;
    f7 = c[0x119] * a.at(0x1D8) + c[0x118] * f4 + 1e-08F;
    a.at(0x1D4) = f7;
    TableTap tap = wavetable_tap(phase_wrap(f7 * 1e-05F + c[0x11B] * 0.015625F + f7 * c[0x11D]), b);
    a.at(0x1EC) = tap.next;
    g = tap.fraction;
    f5 = g * a.at(0x1EC);
    a.at(0x1E8) = tap.sample;
    f8 = c[0x136] * 0.5F + 5.0099998e-06F;
    a.at(0x160) = a.at(0x1E8) * c[0x133] + f5 - g * a.at(0x1E8) + 1e-08F;
    a.at(0x1D4) = f8;
    a.at(0x1E4) = c[0x138] * a.at(0x160) + c[0x137] * a.at(0x1FC) + 1e-08F;

    // The second voice offsets from the first's phase, not from the accumulator.
    a.at(0x1D4) = phase_wrap(c[0x13A] * f8 + c[0x139] * a.at(0x158));
    t = c[0x13D] * a.at(0x1D4);
    if (t <= 0.0F) {
        t = -t;
    }
    f6 = t + 1e-08F;
    g = f6;
    a.at(0x1D4) = f6;
    f4 = f6 * g + f6 * 1e-05F + 1e-08F;
    a.at(0x1D8) = f4;
    f7 = c[0x145] * f4 + c[0x144] * f6 + 1e-08F;
    a.at(0x1D4) = f7;
    tap = wavetable_tap(phase_wrap(f7 * 1e-05F + c[0x147] * 0.015625F + f7 * c[0x149]), b);
    a.at(0x1EC) = tap.next;
    g = tap.fraction;
    f5 = g * a.at(0x1EC);
    a.at(0x1E8) = tap.sample;
    f5 = a.at(0x1E8) * c[0x15F] + f5 - g * a.at(0x1E8) + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x1DC) = c[0x163] * f5 + c[0x162] * a.at(0x1F8) + 1e-08F;

    a.at(0x1F8) = in_left;
    float left = c[0x170] * a.at(0x1E4) + 1e-08F;
    const float left_in = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1D4) = left_in;
    left = c[0x173] * left + 1e-08F;
    a.at(0x1D4) = left;
    a.at(0x1F8) = c[0x174] * left_in + 1e-08F;
    out_left = c[0x176] * left + 1e-08F;
}

/// `fx_algo_guitar_multi_3` @ 0x180021820 — dispatch 55, GTR Multi 3.
///
/// The second guitar multi, and a longer chain than GTR Multi 2: compressor, balance stage,
/// overdrive with the shared clipper, a phaser built from the allpass bank, and a two-voice
/// chorus/delay off one wavetable LFO pair. Straight-line like its sibling — nothing repeats.
///
/// Two things here are new against the other transcriptions:
///
/// The balance clamp after the compressor detector (`fx_stereo_balance_clamp` @ 0x18000A6E0)
/// caps each gain at 1.95 and then their sum at 2, in that order, and the second cap is written
/// `2 - g2 < g` rather than `g + g2 > 2` — the same inequality, but the subtraction is the form
/// the engine evaluates, so it is the form kept here.
///
/// The delay read index is a handler-set global in the engine (`DAT_181a0f0e4`: parameter 0x10's
/// curve value plus 0x4000). It arrives as `read_index`, and the line is written at the fixed
/// float index 0x4000, so the read is `read_index - 0x4000` samples behind the write.
void guitar_multi_3_sample(float in_left,
                           float in_right,
                           float& out_left,
                           float& out_right,
                           Tape& a,
                           Tape& b,
                           const float* c,
                           int read_index) noexcept
{
    const auto clamp_unit = [](float x) noexcept {
        const float v = x + 1e-08F;
        return v > 1.0F ? 1.0F : (v < -1.0F ? -1.0F : v);
    };

    a.at(0x1F8) = in_right;
    float f4 = c[0] * a.at(0x1E0) + 1e-08F;
    float f6 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1D4) = f6;
    f4 = f4 * c[3] + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1F8) = c[4] * f6 + 1e-08F;
    out_right = c[6] * f4 + 1e-08F;

    // ---- compressor detector ------------------------------------------------------------------
    float f5 = c[0x0B] * 0.5F + 5e-06F + c[0x0D] * 0.5F + c[0x0E] * 0.5F + 1e-08F;
    a.at(0x1D4) = f5;
    f5 = c[0x11] * f5 + c[0x12] * 0.5F + 1e-08F;
    a.at(0x1D4) = f5;
    float f7 = c[0x15] * f5 + c[0x14] * 0.5F + 1e-08F;
    a.at(0x1D8) = f7;
    float t = f7 * c[0x18];
    if (t <= 0.0F) {
        t = -t;
    }
    float ka = 0.0F;
    float kb = 0.0F;
    if (c[0x19] * 0.5F + t < 0.0F) {
        ka = c[0x1F];
        kb = c[0x22];
    } else {
        ka = c[0x29];
        kb = c[0x2C];
    }
    a.at(0x1D8) = (ka + 1e-05F) * f7 + 5e-06F + kb * 0.5F + 1e-08F;

    // `g` / `g2` stand in for the engine's `DAT_181a6f924` / `_DAT_181a6f92c` scratch pair.
    float g = (c[0x31] + 1e-05F) * a.at(0x1D8) + a.at(0x3C) * 1e-05F + a.at(0x3C) * c[0x33]
              + 1e-08F;
    a.at(0x38) = g;
    f7 = c[0x36] * a.at(0x38) + 1e-08F;
    a.at(0x1D4) = f7;
    f7 = (c[0x3A] + 1e-05F) * f7 + 5e-06F + c[0x3D] * 0.5F + 1e-08F;
    a.at(0x1D4) = f7;
    float f8 = c[0x44] * a.at(0x1FC) + c[0x45] * a.at(0x1F8) + 1e-08F;
    f5 = c[0x40] * f7 + 5e-06F + c[0x43] * 0.5F + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x1FC) = f8;
    float g2 = (c[0x47] + 1e-05F) * f5 + 1e-08F;
    g = std::clamp(g, 0.0F, 1.95F);
    g2 = std::clamp(g2, 0.0F, 1.95F);
    if (2.0F - g2 < g) {
        g2 = 2.0F - g;
    }

    // ---- balance stage ------------------------------------------------------------------------
    f5 = c[0x48] * f8 + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x40) = c[0x4B] * f5 + 1e-08F;
    const float old48 = a.at(0x48);
    const float old4c = a.at(0x4C);
    float f9 = c[0x4E] * a.at(0x40) + c[0x4F] * a.at(0x44) + old48 * 1e-05F + old48 * c[0x51]
               + 1e-08F;
    a.at(0x1D4) = f9;
    const float old20 = a.at(0x20);
    float f10 = c[0x53] * old4c + f9 * 1e-05F + f9 * g2 + 1e-08F;
    a.at(0x1D4) = f10;
    const float old110 = a.at(0x110);
    float f11 = old48 * c[0x57] + f10 * 1e-05F + f10 * g + 1e-08F;
    a.at(0x44) = f11;
    f5 = f11 * 1e-05F + old4c * c[0x5B] + f11 * g + 1e-08F;
    a.at(0x48) = f5;
    f8 = c[0x60] * f5 + f11 * c[0x5F] + 1e-08F;
    a.at(0x1D4) = f8;

    // ---- overdrive ----------------------------------------------------------------------------
    f9 = c[0x63] * f8 + 1e-08F;
    a.at(0x1D4) = f9;
    f10 = c[0x66] * f9 + c[0x65] * a.at(0x1FC) + 1e-08F;
    a.at(0x1D4) = f10;
    float f12 = f10 * 1e-05F + old20 * c[0x68] + f10 * c[0x6A] + 1e-08F;
    a.at(0x104) = f12;
    float f14 = f12 * c[0x6F] + c[0x70] * a.at(0x108) + a.at(0x10C) * c[0x71] + 1e-08F;
    a.at(0x108) = f14;
    f11 = c[0x74] * f14 + a.at(0x10C) * c[0x73] + old110 * c[0x72] + 1e-08F;
    a.at(0x10C) = f11;
    a.at(0x1C) = f12 * 1e-05F + old20 * c[0x6C] + f12 * c[0x6E] + 1e-08F;
    f11 = old110 * c[0x76] + c[0x75] * a.at(0x114) + c[0x77] * f11 + 1e-08F;
    a.at(0x110) = f11;
    for (const int k : {0x7A, 0x7D, 0x80, 0x83, 0x86}) {
        f11 = c[k] * f11 + 1e-08F;
        a.at(0x1D4) = f11;
    }
    a.at(0x134) = clamp_unit(c[0x89] * f11);
    t = c[0x8C] * a.at(0x134);
    if (t <= 0.0F) {
        t = -t;
    }
    f11 = c[0x8D] * 0.5F + t;
    a.at(0x1D4) = f11 + 1e-08F;
    if (f11 < 0.0F) {
        a.at(0x1D4) = c[0x92] * 1.52588e-05F + 1e-08F;
    }
    f5 = c[0x96] * a.at(0x1D4) + c[0x97] * 0.5F + 1e-08F;
    a.at(0x1D4) = f5;
    g = c[0x9A] * f5 + c[0x99] * 0.5F + 1e-08F;
    a.at(0x118) = (a.at(0x134) * 1e-05F - g * a.at(0x134)) + 1e-08F;

    // ---- phaser: the allpass bank ---------------------------------------------------------------
    f5 = c[0xA1] * a.at(0x11C) + c[0xA0] * a.at(0x120) + c[0xA2] * a.at(0x118) + 1e-08F;
    a.at(0x11C) = f5;
    f10 = c[0xA3] * a.at(0x124) + c[0xA4] * a.at(0x120) + c[0xA5] * f5 + c[0xA6] * a.at(0x128)
          + c[0xA7] * a.at(0x12C) + 1e-08F;
    a.at(0x124) = f10;
    const float old150 = a.at(0x150);
    a.at(0x148) = c[0xAA] * f10 + 1e-08F;
    f9 = (c[0xAC] + 1e-05F) * a.at(0x14C) + a.at(0x148) * 1e-05F + a.at(0x148) * c[0xAE]
         + old150 * 1e-05F + old150 * c[0xB0] + 1e-08F;
    a.at(0x14C) = f9;
    const float olde8 = a.at(0xE8);
    const float old60 = a.at(0x60);
    const float oldf8 = a.at(0xF8);
    f10 = old150 * c[0xB2] + old150 * 1e-05F + f9 * 1e-05F + f9 * c[0xB4]
          + a.at(0x154) * 1e-05F + a.at(0x154) * c[0xB6] + 1e-08F;
    a.at(0x1D4) = f10;
    f12 = c[0xB9] * f10 + 1e-08F;
    a.at(0x150) = f12;
    a.at(0x58) = f12;
    f5 = (c[0xBB] + 1e-05F) * a.at(0x5C) + c[0xBC] * f12 + a.at(0x58) * 1e-05F
         + a.at(0x58) * c[0xBE] + old60 * 1e-05F + old60 * c[0xC0] + 1e-08F;
    a.at(0x5C) = f5;
    a.at(0xEC) = (c[0xC2] + 1e-05F) * olde8 + c[0xC3] * a.at(0xF0) + 1e-08F;
    const float old6c = a.at(0x6C);
    f10 = olde8 * c[0xC5] + c[0xC4] * f5 + 1e-08F;
    a.at(0x1D4) = f10;
    a.at(0x64) = c[0xC8] * f10 + c[0xC7] * a.at(0xEC) + 1e-08F;
    f10 = a.at(0x64);
    a.at(0xE4) = f10 * 1e-05F + olde8 * c[0xCA] + f10 * c[0xCC] + 1e-08F;
    f12 = c[0xDA] * a.at(0x100) + (c[0xD9] + 1e-05F) * oldf8 + 1e-08F;
    f9 = c[0xCF] * a.at(0xE4) + (c[0xCE] + 1e-05F) * f10 + a.at(0x68) * 1e-05F
         + a.at(0x68) * c[0xD1] + old6c * 1e-05F + old6c * c[0xD3] + a.at(0x70) * 1e-05F
         + a.at(0x70) * c[0xD5] + a.at(0x74) * 1e-05F + a.at(0x74) * c[0xD7] + 1e-08F;
    a.at(0x6C) = f9;
    a.at(0xFC) = f12;
    f5 = oldf8 * c[0xDC] + c[0xDB] * f9 + 1e-08F;
    a.at(0x1D4) = f5;
    f8 = c[0xDF] * f5 + c[0xDE] * a.at(0xFC) + 1e-08F;
    a.at(0x1D4) = f8;
    a.at(0x74) = f12;
    a.at(0xF4) = f8 * 1e-05F + oldf8 * c[0xE1] + f8 * c[0xE3] + 1e-08F;
    f8 = (c[0xE5] + 1e-05F) * f12 + c[0xE6] * a.at(0xF4) + a.at(0xE0) * 1e-05F
         + a.at(0xE0) * c[0xE8] + 1e-08F;
    a.at(0x1D4) = f8;
    f5 = c[0xEB] * f8 + a.at(0x58) * c[0xEA] + 1e-08F;
    a.at(0x1D4) = f5;
    f5 = c[0xEE] * f5 + c[0xED] * a.at(0x104) + 1e-08F;
    a.at(0x1D4) = f5;
    f8 = c[0xF2] * f5 + 1e-08F;
    a.at(0x1FC) = f8;
    a.at(0x1F8) = f8;
    const float old28 = a.at(0x28);
    f6 = c[0xF4] * a.at(0x164) + 1e-08F;
    a.at(0x1D4) = f6;
    f5 = c[0xF7] * f6 + c[0xF6] * f8 + 1e-08F;
    a.at(0x1D4) = f5;
    f6 = f5 * 1e-05F + old28 * c[0xF9] + f5 * c[0xFB] + 1e-08F;
    a.at(0x1D4) = f6;
    a.at(0x24) = f6 * 1e-05F + old28 * c[0xFD] + f6 * c[0xFF] + 1e-08F;

    // ---- chorus / delay -------------------------------------------------------------------------
    // The LFO, then two voices off it, each squaring its own rectified phase before the table
    // read — the same shape GTR Multi 2's chorus uses.
    a.at(0x158) = phase_wrap(c[0x100] * a.at(0x15C) + 4.8828e-09F + c[0x102] * 0.00048828F);
    t = c[0x105] * a.at(0x158);
    if (t <= 0.0F) {
        t = -t;
    }
    f5 = t + 1e-08F;
    b.tap(0) = f6 * c[0x104] + 1e-08F;
    g = f5;
    a.at(0x1D4) = f5;
    f10 = f5 * g + f5 * 1e-05F + 1e-08F;
    a.at(0x1D8) = f10;
    f11 = c[0x10D] * f10 + c[0x10C] * f5 + 1e-08F;
    a.at(0x1D4) = f11;
    TableTap tap = wavetable_tap(phase_wrap(f11 * 1e-05F + c[0x10F] * 0.015625F + f11 * c[0x111]), b);
    a.at(0x1EC) = tap.next;
    g = tap.fraction;
    f10 = g * a.at(0x1EC);
    a.at(0x1E8) = tap.sample;
    const float half = c[0x12A] * 0.5F + 5.0099998e-06F;
    a.at(0x160) = a.at(0x1E8) * c[0x127] + f10 - g * a.at(0x1E8) + 1e-08F;
    a.at(0x1D4) = half;
    const float old1fc = a.at(0x1FC);
    a.at(0x1FC) = c[0x12B] * old1fc + c[0x12C] * a.at(0x160) + 1e-08F;

    // The second voice offsets from the first's phase, not from the accumulator.
    a.at(0x1D4) = phase_wrap(c[0x12E] * half + c[0x12D] * a.at(0x158));
    t = c[0x131] * a.at(0x1D4);
    if (t <= 0.0F) {
        t = -t;
    }
    f5 = t + 1e-08F;
    g = f5;
    a.at(0x1D4) = f5;
    f10 = f5 * g + f5 * 1e-05F + 1e-08F;
    a.at(0x1D8) = f10;
    f11 = c[0x139] * f10 + c[0x138] * f5 + 1e-08F;
    a.at(0x1D4) = f11;
    tap = wavetable_tap(phase_wrap(f11 * 1e-05F + c[0x13B] * 0.015625F + f11 * c[0x13D]), b);
    const float old30 = a.at(0x30);
    a.at(0x1EC) = tap.next;
    g = tap.fraction;
    f10 = g * a.at(0x1EC);
    a.at(0x1E8) = tap.sample;
    f11 = a.at(0x1E8) * c[0x153] + f10 - g * a.at(0x1E8) + 1e-08F;
    a.at(0x1D4) = f11;
    f11 = c[0x157] * f11 + c[0x156] * a.at(0x1F8) + 1e-08F;
    a.at(0x1F8) = f11;
    f5 = c[0x158] * a.at(0x184) + c[0x159] * a.at(0x1FC) + c[0x15A] * f11 + 1e-08F;
    a.at(0x1D4) = f5;
    f9 = old30 * c[0x15C] + f5 * 1e-05F + f5 * c[0x15E] + 1e-08F;
    a.at(0x1D4) = f9;
    a.at(0x2C) = old30 * c[0x160] + f9 * 1e-05F + c[0x162] * f9 + 1e-08F;
    b.tap(0x4000) = c[0x163] * f9 + 1e-08F;
    a.at(0x1E8) = b.tap(read_index);
    f6 = a.at(0x1E8) * c[0x166] + 1e-08F;
    a.at(0x180) = f6;

    // ---- output mix -----------------------------------------------------------------------------
    // `dsp_store` and `dsp_mul` carry no epsilon; only the `dsp_add_eps` nodes do. The module keeps
    // TWO scratches here: the add_eps/store node (0x1D4) and the mul output, a separate slot kept
    // in a local. Each mul reads 0x1D4 *before* the next add_eps overwrites it, so the cross path
    // (0x1E4 * c[0x170]) runs through c[0x173] and c[0x176] to out_left, while the direct input
    // (in_left * c[0x171]) runs through c[0x174] to the right state. Storing both sums to 0x1D4
    // before reading it back lands the direct impulse on out_left and drops the c[0x176] gain.
    const float store = c[0x16A] * a.at(0x1F8) + f6 * c[0x16B];
    a.at(0x1E4) = f6 * c[0x169] + c[0x168] * a.at(0x1FC) + 1e-08F;
    a.at(0x1DC) = store + 1e-08F;
    const float cross = a.at(0x1E4) * c[0x170];
    a.at(0x1F8) = in_left;
    const float left_in = a.at(0x1F8) * c[0x171];
    a.at(0x1D4) = cross + 1e-08F;
    const float left = a.at(0x1D4) * c[0x173];
    a.at(0x1D4) = left_in + 1e-08F;
    const float right = a.at(0x1D4) * c[0x174];
    a.at(0x1D4) = left + 1e-08F;
    const float out_l = a.at(0x1D4) * c[0x176];
    a.at(0x1D4) = right + 1e-08F;
    a.at(0x1F8) = a.at(0x1D4);
    a.at(0x1D4) = out_l + 1e-08F;
    out_left = a.at(0x1D4);
}

/// `fx_algo_auto_wah` @ 0x18000CBE0 — dispatch 8, Auto Wah.
///
/// An envelope-followed wah: the input level drives a filter cutoff, an LFO can sweep it too,
/// and the result passes a balance stage (the same stereo clamp the multis use) into the output
/// conditioner. One effect, no delay line — buffer B is unused. The LFO phase is folded into
/// [-1, 1) with the nudge already in its constant (1.48828e-08 = 1e-08 + 4.8828e-09), so it uses
/// `phase_fold`, not `phase_wrap`.
void auto_wah_sample(float in_left,
                     float in_right,
                     float& out_left,
                     float& out_right,
                     Tape& a,
                     const float* c) noexcept
{
    a.at(0x1F8) = in_right;
    float f6 = c[0] * a.at(0x1E0) + 1e-08F;
    float f8 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f6;
    a.at(0x1D4) = f8;
    f6 = f6 * c[3] + 1e-08F;
    a.at(0x1D4) = f6;
    a.at(0x1F8) = c[4] * f8 + 1e-08F;
    out_right = c[6] * f6 + 1e-08F;

    // ---- envelope follower --------------------------------------------------------------------
    float f7 = a.at(0x1FC) * c[0x0A] + c[0x0B] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f7;
    f7 = c[0x0E] * f7 + 1e-08F;
    a.at(0x70) = f7;
    a.at(0x40) = f7;

    // ---- LFO ----------------------------------------------------------------------------------
    f7 = phase_fold(c[0x13] * a.at(0x6C) + 1.48828e-08F + c[0x15] * 0.00048828F);
    a.at(0x68) = f7;
    float t = c[0x18] * a.at(0x68);
    if (t <= 0.0F) {
        t = -t;
    }
    a.at(0x1D4) = t + 1e-08F;
    a.at(0x6C) = (c[0x1C] + 1e-05F) * (t + 1e-08F) + 1e-08F;

    // ---- wah filter ---------------------------------------------------------------------------
    a.at(0x50) = a.at(0x74) * c[0x21] + c[0x20] * a.at(0x70) + a.at(0x54) * c[0x22] + 1e-08F;
    f7 = c[0x24] * a.at(0x58) + a.at(0x54) * c[0x23] + c[0x25] * a.at(0x50) + 1e-08F;
    a.at(0x54) = f7;
    f7 = c[0x28] * f7 + 1e-08F;
    a.at(0x1D4) = f7;
    t = c[0x2B] * f7 + 1e-08F;
    a.at(0x1D4) = t;
    t = c[0x2E] * t;
    if (t <= 0.0F) {
        t = -t;
    }
    f7 = a.at(0x60);
    if (f7 * 1e-05F + t + f7 * c[0x30] < 0.0F) {
        f7 = (c[0x36] + 1e-05F) * f7;
    } else {
        t = f7 * c[0x3C];
        if (t <= 0.0F) {
            t = -t;
        }
        a.at(0x1D4) = t + 1e-08F;
        f7 = (c[0x40] + 1e-05F) * (t + 1e-08F) + c[0x3E] * 1.52588e-05F;
    }
    a.at(0x5C) = f7 + 1e-08F;

    f7 = a.at(0x5C);
    t = f7 * c[0x44];
    if (t <= 0.0F) {
        t = -t;
    }
    if (c[0x47] * 0.5F + t + 5e-06F < 0.0F) {
        f7 = f7 * c[0x4D] + 1e-08F;
        a.at(0x1D4) = f7;
        f7 = c[0x50] * f7 + 1e-08F;
    } else {
        f7 = (c[0x57] + 1e-05F) * f7 + 5.0099998e-06F + c[0x5A] * 0.5F;
    }
    a.at(0x1D8) = f7;

    // ---- balance stage ------------------------------------------------------------------------
    f6 = (c[0x5F] + c[0x5E] + c[0x62]) * 0.5F + c[0x60] * a.at(0x6C) + 5.0099998e-06F
         + c[99] * a.at(0x1D8);
    a.at(0x1D4) = f6;
    f7 = c[0x66] * f6 + c[0x65] * 0.5F + 1e-08F;
    a.at(0x1D4) = f7;
    f7 = c[0x69] * f7 + c[0x68] * 0.5F + 1e-08F;
    a.at(0x1D8) = f7;
    t = f7 * c[0x6C];
    if (t <= 0.0F) {
        t = -t;
    }
    float ka = 0.0F;
    float kb = 0.0F;
    if (c[0x6D] * 0.5F + t < 0.0F) {
        ka = c[0x74];
        kb = c[0x77];
    } else {
        ka = c[0x7F];
        kb = c[0x82];
    }
    a.at(0x1D8) = (ka + 1e-05F) * f7 + 5.0099998e-06F + kb * 0.5F;
    float g = (c[0x89] + 1e-05F) * a.at(0x64) + (c[0x87] + 1e-05F) * a.at(0x1D8) + 1e-08F;
    a.at(0x60) = g;
    f7 = c[0x8C] * g + 1e-08F;
    a.at(0x1D4) = f7;
    f7 = (c[0x90] + 1e-05F) * f7 + 5.0099998e-06F + c[0x93] * 0.5F;
    a.at(0x1D4) = f7;
    f7 = c[0x96] * f7 + 5.0099998e-06F + c[0x99] * 0.5F;
    a.at(0x1D4) = f7;
    float g2 = (c[0x9D] + 1e-05F) * f7 + 1e-08F;
    g = std::clamp(g, 0.0F, 1.95F);
    g2 = std::clamp(g2, 0.0F, 1.95F);
    if (2.0F - g2 < g) {
        g2 = 2.0F - g;
    }

    // ---- output stage -------------------------------------------------------------------------
    f8 = c[0xA2] * a.at(0x44) + c[0xA1] * a.at(0x40) + (c[0xA4] + 1e-05F) * a.at(0x48) + 1e-08F;
    a.at(0x1D4) = f8;
    const float old188 = a.at(0x188);
    f8 = a.at(0x4C) * c[0xA6] + f8 * 1e-05F + f8 * g2 + 1e-08F;
    a.at(0x1D4) = f8;
    f8 = a.at(0x48) * c[0xAA] + f8 * 1e-05F + f8 * g + 1e-08F;
    a.at(0x44) = f8;
    float f9 = a.at(0x4C) * c[0xAE] + f8 * 1e-05F + f8 * g + 1e-08F;
    a.at(0x48) = f9;
    a.at(0x180) = f8 * c[0xB4] + c[0xB3] * f9 + 1e-08F;
    f7 = (c[0xB8] + 1e-05F) * a.at(0x180) + (c[0xB6] + 1e-05F) * a.at(0x184)
         + old188 * 1e-05F + old188 * c[0xBA] + 1e-08F;
    a.at(0x184) = f7;
    f9 = (c[0xBE] + 1e-05F) * f7 + old188 * c[0xBC] + old188 * 1e-05F
         + (c[0xC0] + 1e-05F) * a.at(0x18C) + 1e-08F;
    a.at(0x188) = f9;
    a.at(0x1E4) = f9 * c[0xC3] + 1e-08F;
    a.at(0x1DC) = f9 * c[0xC4] + 1e-08F;

    // ---- output mix ---------------------------------------------------------------------------
    a.at(0x1F8) = in_left;
    f8 = c[0x170] * a.at(0x1E4) + 1e-08F;
    f6 = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f8;
    a.at(0x1D4) = f6;
    f8 = c[0x173] * f8 + 1e-08F;
    a.at(0x1D4) = f8;
    a.at(0x1F8) = c[0x174] * f6 + 1e-08F;
    out_left = c[0x176] * f8 + 1e-08F;
}

/// `fx_algo_gate_reverb` @ 0x18001E7C0 — dispatch 26, Gate Reverb.
///
/// A reverb with a gated early-reflection cluster feeding two twelve-tap diffuse sums, then the
/// shared output filters. The early reflections use fixed delay indices (0x1395/0x150F/0x157E/
/// 0x15CB read, 0x1000/0x1396/0x1510/0x157F/0x2000 written); the diffuse sums read the 25
/// handler-programmed taps `t[0..24]` (`DAT_181a0f07c…0f0dc`). `t[0]` is the LPF curve value,
/// `t[1..24]` the character tap tables plus 0x2000.
void gate_reverb_sample(float in_left,
                        float in_right,
                        float& out_left,
                        float& out_right,
                        Tape& a,
                        Tape& b,
                        const std::int32_t* t,
                        const float* c) noexcept
{
    a.at(0x1F8) = in_right;
    float f5 = c[0] * a.at(0x1E0) + 1e-08F;
    float f7 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x1D4) = f7;
    f5 = c[3] * f5 + 1e-08F;
    a.at(0x1D4) = f5;
    a.at(0x1F8) = c[4] * f7 + 1e-08F;
    out_right = c[6] * f5 + 1e-08F;

    // ---- early reflections --------------------------------------------------------------------
    float f6 = c[10] * a.at(0x1FC) + c[0x0B] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f6;
    f6 = (c[0x10] + 1e-05F) * f6 + c[0x11] * a.at(0x20) + 1e-08F;
    b.tap(0) = f6;
    a.at(0x1D4) = f6;
    a.at(0x1C) = (c[0x16] + 1e-05F) * f6 + c[0x17] * a.at(0x20) + 1e-08F;

    a.at(0x1E8) = b.tap(0x1395);
    a.at(0x1EC) = b.tap(t[0]);
    f7 = c[0x2A] * a.at(0x1EC) + c[0x24] * a.at(0x1E8) + 1e-08F;
    b.tap(0x1000) = f7;
    float carry = a.at(0x1E8);
    a.at(0x1D4) = f7;
    a.at(0x1E8) = b.tap(0x150F);
    f7 = c[0x2E] * f7 + c[0x2F] * carry + c[0x37] * a.at(0x1E8) + 1e-08F;
    b.tap(0x1396) = f7;
    carry = a.at(0x1E8);
    a.at(0x1D4) = f7;
    a.at(0x1E8) = b.tap(0x157E);
    f7 = c[0x3C] * carry + c[0x3B] * f7 + c[0x44] * a.at(0x1E8) + 1e-08F;
    b.tap(0x1510) = f7;
    a.at(0x1D4) = f7;
    carry = a.at(0x1E8);
    a.at(0x1E8) = b.tap(0x15CB);
    f6 = c[0x51] * a.at(0x1E8) + c[0x49] * carry + c[0x48] * f7 + 1e-08F;
    b.tap(0x157F) = f6;
    a.at(0x1D4) = f6;
    b.tap(0x2000) = c[0x55] * f6 + c[0x56] * a.at(0x1E8) + 1e-08F;

    // ---- first diffuse sum, twelve taps -------------------------------------------------------
    a.at(0x1E8) = b.tap(t[1]);
    const float d1 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[2]);
    const float d2 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[3]);
    const float d3 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[4]);
    const float d4 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[5]);
    const float d5 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[6]);
    const float d6 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[7]);
    const float d7 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[8]);
    const float d8 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[9]);
    const float d9 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[10]);
    const float d10 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[11]);
    const float d11 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[12]);
    float sum = c[0x67] * d1 + c[0x6D] * d2 + c[0x73] * d3 + c[0x79] * d4 + c[0x7F] * d5
                + c[0x85] * d6 + c[0x8B] * d7 + c[0x91] * d8 + c[0x97] * d9 + c[0x9D] * d10
                + c[0xA3] * d11 + c[0xA9] * a.at(0x1E8) + 1e-08F;
    a.at(0x1D4) = sum;
    sum = c[0xAC] * sum + 1e-08F;
    a.at(0x1D4) = sum;
    a.at(0x180) = c[0xAF] * sum + c[0xAE] * a.at(0x1FC) + 1e-08F;

    // ---- second diffuse sum, twelve taps ------------------------------------------------------
    a.at(0x1E8) = b.tap(t[13]);
    const float e1 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[14]);
    const float e2 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[15]);
    const float e3 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[16]);
    const float e4 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[17]);
    const float e5 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[18]);
    const float e6 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[19]);
    const float e7 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[20]);
    const float e8 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[21]);
    const float e9 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[22]);
    const float e10 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[23]);
    const float e11 = a.at(0x1E8);
    a.at(0x1E8) = b.tap(t[24]);
    sum = c[0xBF] * e1 + c[0xC5] * e2 + c[0xCB] * e3 + c[0xD1] * e4 + c[0xD7] * e5
          + c[0xDD] * e6 + c[0xE3] * e7 + c[0xE9] * e8 + c[0xEF] * e9 + c[0xF5] * e10
          + c[0xFB] * e11 + c[0x101] * a.at(0x1E8) + 1e-08F;
    a.at(0x1D4) = sum;
    sum = c[0x104] * sum + 1e-08F;
    a.at(0x1D4) = sum;
    const float old188 = a.at(0x188);
    a.at(0x190) = c[0x107] * sum + c[0x106] * a.at(0x1F8) + 1e-08F;

    // ---- output filters -----------------------------------------------------------------------
    const float old198 = a.at(0x198);
    f7 = (c[0x10C] + 1e-05F) * a.at(0x184) + a.at(0x180) * 1e-05F + a.at(0x180) * c[0x10E]
         + old188 * 1e-05F + old188 * c[0x110] + 1e-08F;
    a.at(0x184) = f7;
    f6 = (c[0x112] + 1e-05F) * old188 + f7 * 1e-05F + f7 * c[0x114] + a.at(0x18C) * 1e-05F
         + a.at(0x18C) * c[0x116] + 1e-08F;
    a.at(0x188) = f6;
    a.at(0x1E4) = c[0x119] * f6 + 1e-08F;
    f7 = (c[0x11E] + 1e-05F) * a.at(0x194) + a.at(0x190) * 1e-05F + a.at(0x190) * c[0x120]
         + old198 * 1e-05F + old198 * c[0x122] + 1e-08F;
    a.at(0x194) = f7;
    f6 = (c[0x124] + 1e-05F) * old198 + f7 * 1e-05F + f7 * c[0x126] + a.at(0x19C) * 1e-05F
         + a.at(0x19C) * c[0x128] + 1e-08F;
    a.at(0x198) = f6;
    a.at(0x1DC) = c[0x12B] * f6 + 1e-08F;

    // ---- output mix ---------------------------------------------------------------------------
    a.at(0x1F8) = in_left;
    f7 = c[0x170] * a.at(0x1E4) + 1e-08F;
    f5 = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f7;
    a.at(0x1D4) = f5;
    f7 = c[0x173] * f7 + 1e-08F;
    a.at(0x1D4) = f7;
    a.at(0x1F8) = c[0x174] * f5 + 1e-08F;
    out_left = c[0x176] * f7 + 1e-08F;
}

/// `fx_algo_compressor` @ 0x180014B40 — dispatch 10, Compressor.
///
/// Unlike the other types, the compressor clamps every intermediate to [-1, 1] — the module
/// inlines a plain clamp (no extra epsilon) after nearly every node, and reads the clamped value
/// back through the 0x1D4 scratch. `cl` is that clamp; the epsilon lives in each node's own sum.
/// One delay tap (buffer B index 0x20) feeds the detector; the rest is straight-line.
void compressor_sample(float in_left,
                       float in_right,
                       float& out_left,
                       float& out_right,
                       Tape& a,
                       Tape& b,
                       const float* c) noexcept
{
    const auto cl = [](float x) noexcept { return std::clamp(x, -1.0F, 1.0F); };

    // The 0x1D4 scratch is read back into a temp *before* the next store overwrites it; the read
    // points below mirror the module's exactly, so out_right comes off the left input path.
    a.at(0x1F8) = in_right;
    float f4 = cl(c[0] * a.at(0x1E0) + 1e-08F);
    a.at(0x1D4) = f4;
    float f6 = c[1] * a.at(0x1F8) + 1e-08F;
    float f5 = a.at(0x1D4);
    f6 = cl(f6);
    a.at(0x1D4) = f6;
    f6 = cl(c[3] * f5 + 1e-08F);
    f5 = a.at(0x1D4);
    a.at(0x1D4) = f6;
    f4 = cl(c[4] * f5 + 1e-08F);
    f5 = cl(c[6] * a.at(0x1D4) + 1e-08F);
    a.at(0x1F8) = f4;
    out_right = f5;

    // ---- detector -----------------------------------------------------------------------------
    f4 = cl(c[10] * a.at(0x1FC) + c[0x0B] * a.at(0x1F8) + 1e-08F);
    a.at(0x1D4) = f4;
    f5 = cl(c[0x0E] * a.at(0x1D4) + 1e-08F);
    a.at(0x1D4) = f5;
    f4 = cl(f5 * 1e-05F + a.at(0x3C) * c[0x10] + f5 * c[0x12] + 1e-08F);
    a.at(0x54) = f4;
    a.at(0x1E8) = b.tap(0x20);
    f5 = cl(f4 * 1e-05F + a.at(0x3C) * c[0x14] + c[0x16] * f4 + 1e-08F);
    f4 = cl(f4 * c[0x17] + 1e-08F);
    a.at(0x38) = f5;
    b.tap(0) = f4;

    f4 = cl(c[0x1B] * a.at(0x4C) + 1e-08F);
    f4 = cl((f4 + 1e-05F) * a.at(0x54) + 1e-08F);
    a.at(0x1D4) = f4;
    float t = c[0x23] * a.at(0x1D4);
    if (t <= 0.0F) {
        t = -t;
    }
    t = cl(t + 1e-08F);
    a.at(0x1D4) = t;
    f4 = cl((c[0x27] + 1e-05F) * a.at(0x1D4) + 1e-08F);
    a.at(0x1D4) = f4;
    float f6b = c[0x2A] * a.at(0x1D4) + 5e-06F + c[0x2C] * 0.5F;
    f5 = cl(f6b + 1e-08F);
    a.at(0x1D4) = f5;
    f4 = cl(c[0x2F] * a.at(0x1D4) + c[0x2E] * 0.5F + 1e-08F);
    if (f6b < 0.0F) {
        t = c[0x35] * a.at(0x4C);
        if (t <= 0.0F) {
            t = -t;
        }
        f4 = cl(c[0x37] * 0.00048828F + t + 4.8828e-09F + 1e-08F);
    } else {
        f4 = cl((f4 + 1e-05F) * a.at(0x4C) + 1e-08F);
    }
    a.at(0x48) = f4;

    // ---- gain ---------------------------------------------------------------------------------
    float g = c[0x43] * a.at(0x50) + c[0x42] * a.at(0x48) + 1e-08F;
    a.at(0x4C) = cl(g);
    g = cl(g);
    f4 = cl(a.at(0x1E8) * 4.0F * g + a.at(0x1E8) * 1e-05F + 1e-08F);
    a.at(0x1D4) = f4;
    f5 = cl((c[0x4D] + 1e-05F) * a.at(0x1D4) + 1e-08F);
    a.at(0x40) = f5;
    f4 = cl(c[0x50] * a.at(0x40) + c[0x4F] * a.at(0x44) + 1e-08F);
    a.at(0x1D4) = f4;
    f4 = cl(c[0x53] * a.at(0x1D4) + 1e-08F);
    a.at(0x1D4) = f4;
    f5 = cl(c[0x56] * a.at(0x1D4) + 1e-08F);
    a.at(0x1D4) = f5;
    f4 = cl(c[0x59] * a.at(0x1D4) + c[0x58] * a.at(0x54) + 1e-08F);
    const float old188 = a.at(0x188);
    a.at(0x180) = f4;
    f4 = cl(a.at(0x184) * (c[0x5B] + 1e-05F) + f4 * 1e-05F + f4 * c[0x5D] + old188 * 1e-05F
            + old188 * c[0x5F] + 1e-08F);
    a.at(0x184) = f4;
    f4 = cl(f4 * 1e-05F + old188 * c[0x61] + old188 * 1e-05F + f4 * c[99] + a.at(0x18C) * 1e-05F
            + a.at(0x18C) * c[0x65] + 1e-08F);
    a.at(0x188) = f4;

    // ---- output -------------------------------------------------------------------------------
    f6 = cl(f4 * c[0x68] + 1e-08F);
    a.at(0x1D4) = f6;
    f6 = f4 * c[0x69] + 1e-08F;
    f5 = a.at(0x1D4);
    f6 = cl(f6);
    a.at(0x1D4) = f6;
    f4 = cl(c[0x6B] * f5 + 1e-08F);
    f5 = cl(c[0x6C] * a.at(0x1D4) + 1e-08F);
    a.at(0x1E4) = f4;
    a.at(0x1DC) = f5;

    a.at(0x1F8) = in_left;
    f4 = cl(c[0x170] * a.at(0x1E4) + 1e-08F);
    a.at(0x1D4) = f4;
    f6 = c[0x171] * a.at(0x1F8) + 1e-08F;
    f5 = a.at(0x1D4);
    f6 = cl(f6);
    a.at(0x1D4) = f6;
    f6 = cl(c[0x173] * f5 + 1e-08F);
    f5 = a.at(0x1D4);
    a.at(0x1D4) = f6;
    f4 = cl(c[0x174] * f5 + 1e-08F);
    f5 = cl(c[0x176] * a.at(0x1D4) + 1e-08F);
    a.at(0x1F8) = f4;
    out_left = f5;
}

/// `fx_algo_phaser` @ 0x180034F30 — dispatch 5, Phaser.
///
/// Two four-stage allpass chains (left 0x48…0x60, right 0x88…0xA0) whose coefficients are
/// modulated by a shared LFO pair (`ph_a`/`ph_b`, the module's `DAT_181a6fa68`/`6c`). Each stage
/// is a long sum that reuses the previous stage's scaled temps; the order below mirrors the
/// module's exactly. Input and output filters flank the chains, then the standard output mix.
void phaser_sample(float in_left,
                   float in_right,
                   float& out_left,
                   float& out_right,
                   Tape& a,
                   const float* c) noexcept
{
    a.at(0x1F8) = in_right;
    float f4 = c[0] * a.at(0x1E0) + 1e-08F;
    float f6 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1D4) = f6;
    f4 = c[3] * f4 + 1e-08F;
    a.at(0x1D4) = f4;
    a.at(0x1F8) = c[4] * f6 + 1e-08F;
    out_right = c[6] * f4 + 1e-08F;

    // ---- input filters ------------------------------------------------------------------------
    f4 = c[10] * a.at(0x1FC) + 1e-08F;
    a.at(0x1D4) = f4;
    f4 = c[0x0D] * f4 + c[0x0C] * a.at(0xCC) + 1e-08F;
    a.at(0x1D4) = f4;
    float f8 = c[0x0F] * a.at(0x20) + f4 * 1e-05F + f4 * c[0x11] + 1e-08F;
    a.at(0xC0) = f8;
    a.at(0x1C) = f8 * 1e-05F + c[0x13] * a.at(0x20) + f8 * c[0x15] + 1e-08F;

    f4 = c[0x19] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f4;
    f4 = c[0x1C] * f4 + c[0x1B] * a.at(0xD4) + 1e-08F;
    a.at(0x1D4) = f4;
    f8 = c[0x1E] * a.at(0x28) + f4 * 1e-05F + f4 * c[0x20] + 1e-08F;
    a.at(0xC4) = f8;
    a.at(0x24) = c[0x22] * a.at(0x28) + f8 * 1e-05F + f8 * c[0x24] + 1e-08F;

    // ---- LFO ----------------------------------------------------------------------------------
    a.at(0x14) = phase_wrap(c[0x28] * a.at(0x18) + 4.8828e-09F + c[0x2A] * 0.00048828F);
    float t = c[0x2D] * a.at(0x14);
    if (t <= 0.0F) {
        t = -t;
    }
    a.at(0x1D4) = t + 1e-08F;
    float f5 = (c[0x31] + 1e-05F) * (t + 1e-08F) + 1e-08F;
    a.at(0x1D4) = f5;
    f5 = c[0x34] * f5 + 5e-06F + c[0x36] * 0.5F + 1e-08F;
    a.at(0x1D4) = f5;
    f8 = (c[0x3A] + 1e-05F) * f5 + 1e-08F;
    float ph_a = f8;
    a.at(0x1D4) = f8;
    f5 = f8 * ph_a;
    ph_a = c[0x40] * f8 + 1e-08F;
    const float ph_b = f5 + f8 * 1e-05F + 1e-08F;

    // ---- left allpass chain -------------------------------------------------------------------
    f5 = a.at(0x50);
    f8 = ph_a * a.at(0x44);
    a.at(0x40) = c[0x44] * a.at(0xC0) + 1e-08F;
    float f15 = -ph_a;
    float f9 = a.at(0x4C) * 4.0F;
    float f11 = a.at(0x4C) * 1e-05F;
    float f6b = a.at(0x54) * 4.0F;
    float f10 = a.at(0x54) * 1e-05F;
    float f13 = f8 * -4.0F + a.at(0x44) * 1e-05F + a.at(0x40) * 1e-05F + a.at(0x40) * ph_b
                + c[0x49] * a.at(0x48) + f11 + f9 * ph_a + f5 * 1e-05F + -ph_b * f5 + 1e-08F;
    a.at(0x48) = f13;
    float f14 = -ph_a;
    f8 = a.at(0x58);
    f4 = a.at(0x60);
    float f12 = a.at(0x5C) * 1e-05F;
    float f7 = a.at(0x5C) * 4.0F;
    f9 = f15 * f9 + f11 + f13 * 1e-05F + f13 * ph_b + f5 * c[0x52] + f10 + f6b * ph_a
         + f8 * 1e-05F + -ph_b * f8 + 1e-08F;
    a.at(0x50) = f9;
    f5 = -ph_a;
    f8 = f14 * f6b + f10 + f9 * 1e-05F + f9 * ph_b + f8 * c[0x5B] + f12 + f7 * ph_a
         + f4 * 1e-05F + -ph_b * f4 + 1e-08F;
    a.at(0x58) = f8;
    f5 = f12 + f5 * f7 + f8 * 1e-05F + f8 * ph_b + f4 * c[100] + a.at(0x64) * 1e-05F
         + a.at(0x64) * 4.0F * ph_a + a.at(0x68) * 1e-05F + -ph_b * a.at(0x68) + 1e-08F;
    a.at(0x60) = f5;
    a.at(0xC8) = f5;

    // ---- right allpass chain ------------------------------------------------------------------
    f6b = -ph_a;
    f5 = a.at(0x90);
    f8 = a.at(0x98);
    a.at(0x80) = c[0x6D] * a.at(0xC4) + 1e-08F;
    f15 = a.at(0x8C) * 1e-05F;
    f10 = -ph_a;
    f9 = a.at(0x8C) * 4.0F;
    f14 = a.at(0x94) * 1e-05F;
    f4 = a.at(0xA0);
    f7 = a.at(0x94) * 4.0F;
    f13 = a.at(0x84) * 1e-05F + a.at(0x84) * 4.0F * f6b + a.at(0x80) * 1e-05F + a.at(0x80) * ph_b
          + c[0x72] * a.at(0x88) + f15 + f9 * ph_a + f5 * 1e-05F + -ph_b * f5 + 1e-08F;
    a.at(0x88) = f13;
    f11 = -ph_a;
    f6b = a.at(0x9C) * 4.0F;
    f12 = a.at(0x9C) * 1e-05F;
    f9 = f15 + f10 * f9 + f13 * 1e-05F + f13 * ph_b + f5 * c[0x7B] + f14 + f7 * ph_a
         + f8 * 1e-05F + -ph_b * f8 + 1e-08F;
    a.at(0x90) = f9;
    f5 = -ph_a;
    f8 = f14 + f11 * f7 + f9 * 1e-05F + f9 * ph_b + f8 * c[0x84] + f12 + f6b * ph_a
         + f4 * 1e-05F + -ph_b * f4 + 1e-08F;
    a.at(0x98) = f8;
    f5 = f12 + f5 * f6b + f8 * 1e-05F + f8 * ph_b + f4 * c[0x8D] + a.at(0xA4) * 1e-05F
         + a.at(0xA4) * 4.0F * ph_a + a.at(0xA8) * 1e-05F + -ph_b * a.at(0xA8) + 1e-08F;
    a.at(0xA0) = f5;
    a.at(0xD0) = f5;

    // ---- output filters -----------------------------------------------------------------------
    f4 = c[0x96] * a.at(0xC8) + 1e-08F;
    a.at(0x1D4) = f4;
    f8 = a.at(0x188);
    a.at(0x180) = c[0x99] * f4 + c[0x98] * a.at(0x1FC) + 1e-08F;
    f4 = (c[0x9D] + 1e-05F) * a.at(0x180) + a.at(0x184) * 1e-05F + a.at(0x184) * c[0x9F]
         + f8 * 1e-05F + f8 * c[0xA1] + 1e-08F;
    a.at(0x184) = f4;
    f5 = (c[0xA3] + 1e-05F) * f8 + f4 * 1e-05F + f4 * c[0xA5] + a.at(0x18C) * 1e-05F
         + a.at(0x18C) * c[0xA7] + 1e-08F;
    a.at(0x1E4) = f5;
    a.at(0x188) = f5;

    f4 = c[0xAC] * a.at(0xD0) + 1e-08F;
    a.at(0x1D4) = f4;
    f8 = a.at(0x198);
    a.at(0x190) = c[0xAF] * f4 + c[0xAE] * a.at(0x1F8) + 1e-08F;
    f4 = (c[0xB3] + 1e-05F) * a.at(0x190) + a.at(0x194) * 1e-05F + a.at(0x194) * c[0xB5]
         + f8 * 1e-05F + f8 * c[0xB7] + 1e-08F;
    a.at(0x194) = f4;
    f5 = (c[0xB9] + 1e-05F) * f8 + f4 * 1e-05F + f4 * c[0xBB] + a.at(0x19C) * 1e-05F
         + a.at(0x19C) * c[0xBD] + 1e-08F;
    a.at(0x198) = f5;
    a.at(0x1DC) = f5;

    // ---- output mix ---------------------------------------------------------------------------
    a.at(0x1F8) = in_left;
    f6 = c[0x170] * a.at(0x1E4) + 1e-08F;
    f4 = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f6;
    a.at(0x1D4) = f4;
    f6 = c[0x173] * f6 + 1e-08F;
    a.at(0x1D4) = f6;
    a.at(0x1F8) = c[0x174] * f4 + 1e-08F;
    out_left = c[0x176] * f6 + 1e-08F;
}

/// `fx_algo_tremolo_chorus` @ 0x18003D440 — dispatch 13, Tremolo Chrs.
///
/// Four chorus voices off the wavetable (the same `wavetable_tap`/`phase_fold` the other chorus
/// types use), written into the line at 0x4000/0x6000, plus two tremolo LFOs (0x40, 0x48) that
/// modulate the left and right output stages. The voices' depth/phase coefficients are not a
/// uniform stride, so each is spelled out. All curves are shared with the other types.
void tremolo_chorus_sample(float in_left,
                           float in_right,
                           float& out_left,
                           float& out_right,
                           Tape& a,
                           Tape& b,
                           const float* c) noexcept
{
    float f7 = c[0] * a.at(0x1E0) + 1e-08F;
    a.at(0x1F8) = in_right;
    a.at(0x1D4) = f7;
    float f10 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f10;
    f7 = c[3] * f7 + 1e-08F;
    a.at(0x1D4) = f7;
    a.at(0x1F8) = c[4] * f10 + 1e-08F;
    out_right = c[6] * f7 + 1e-08F;

    float f8 = c[10] * a.at(0x1FC) + c[0x0B] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f8;
    f7 = c[0x0E] * f8 + 1e-08F;
    a.at(0x1D4) = f7;
    f7 = (c[0x12] + 1e-05F) * f7 + a.at(0x20) * c[0x10] + 1e-08F;
    a.at(0x1D8) = f7;
    a.at(0x1C) = (c[0x16] + 1e-05F) * f7 + a.at(0x20) * c[0x14] + 1e-08F;
    b.tap(0) = f7 * c[0x17] + 1e-08F;

    // ---- tremolo LFO 1 ------------------------------------------------------------------------
    a.at(0x40) = phase_fold(c[0x1B] * a.at(0x44) + 1.48828e-08F + c[0x1D] * 0.00048828F);

    // ---- voice 1 ------------------------------------------------------------------------------
    float t = c[0x20] * a.at(0x40);
    if (t <= 0.0F) {
        t = -t;
    }
    a.at(0x1D4) = t + 1e-08F;
    TableTap tap = wavetable_tap(
        phase_fold((c[0x22] + c[0x27]) * 0.5F + (c[0x24] + 1e-05F) * (t + 1e-08F) + 1.001e-05F), b);
    a.at(0x1EC) = tap.next;
    a.at(0x1E8) = tap.sample;
    a.at(0x24) = (tap.sample * c[0x3D] + tap.fraction * tap.next) - tap.sample * tap.fraction
                 + 1e-08F;
    b.tap(0x4000) = c[0x41] * a.at(0x24) + c[0x40] * a.at(0x1FC) + 1e-08F;

    // ---- voice 2 ------------------------------------------------------------------------------
    float phase = phase_fold(c[0x45] * a.at(0x40) + c[0x46] * 0.5F + 1e-08F);
    a.at(0x1D4) = phase;
    t = c[0x49] * a.at(0x1D4);
    if (t <= 0.0F) {
        t = -t;
    }
    a.at(0x1D4) = t + 1e-08F;
    tap = wavetable_tap(
        phase_fold((c[0x4D] + 1e-05F) * (t + 1e-08F) + (c[0x4B] + c[0x50]) * 0.5F + 1.001e-05F), b);
    a.at(0x1EC) = tap.next;
    a.at(0x1E8) = tap.sample;
    a.at(0x28) = (tap.sample * c[0x66] + tap.fraction * tap.next) - tap.sample * tap.fraction
                 + 1e-08F;
    b.tap(0x6000) = c[0x6A] * a.at(0x28) + c[0x69] * a.at(0x1F8) + 1e-08F;

    // ---- voice 3 ------------------------------------------------------------------------------
    phase = phase_fold(c[0x6E] * a.at(0x40) + c[0x6F] * 0.5F + 1e-08F);
    a.at(0x1D4) = phase;
    t = c[0x72] * a.at(0x1D4);
    if (t <= 0.0F) {
        t = -t;
    }
    a.at(0x1D4) = t + 1e-08F;
    tap = wavetable_tap(
        phase_fold((c[0x74] + c[0x79]) * 0.5F + (c[0x76] + 1e-05F) * (t + 1e-08F) + 1.001e-05F), b);
    a.at(0x1EC) = tap.next;
    a.at(0x1E8) = tap.sample;
    a.at(0x2C) = (tap.sample * c[0x8F] + tap.fraction * tap.next) - tap.sample * tap.fraction
                 + c[0x91] * a.at(0x24) + 1e-08F;

    // ---- voice 4 ------------------------------------------------------------------------------
    phase = phase_fold(c[0x95] * a.at(0x40) + c[0x96] * 0.5F + 1e-08F);
    a.at(0x1D4) = phase;
    t = c[0x99] * a.at(0x1D4);
    if (t <= 0.0F) {
        t = -t;
    }
    a.at(0x1D4) = t + 1e-08F;
    tap = wavetable_tap(
        phase_fold((c[0x9D] + 1e-05F) * (t + 1e-08F) + (c[0x9B] + c[0xA0]) * 0.5F + 1.001e-05F), b);
    a.at(0x1EC) = tap.next;
    a.at(0x1E8) = tap.sample;
    a.at(0x30) = (tap.sample * c[0xB6] + tap.fraction * tap.next) - tap.sample * tap.fraction
                 + c[0xB8] * a.at(0x28) + 1e-08F;

    // ---- tremolo LFO 2 + left output ----------------------------------------------------------
    a.at(0x48) = phase_fold(c[0xBC] * a.at(0x4C) + 1.48828e-08F + c[0xBE] * 0.00048828F);
    t = c[0xC1] * a.at(0x48);
    if (t <= 0.0F) {
        t = -t;
    }
    a.at(0x1D4) = t + 1e-08F;
    f8 = c[0xC3] * a.at(0x24) + c[0xC2] * a.at(0x2C) + 1e-08F;
    float g = c[0xC4] * (t + 1e-08F) + c[0xC6] * 0.5F + 1e-08F;
    a.at(0x1D4) = f8;
    f7 = (g + 1e-05F) * f8 + 1e-08F;
    a.at(0x1D4) = f7;
    f10 = c[0xCE] * f7 + 1e-08F;
    a.at(0x1D4) = f10;
    a.at(0x180) = c[0xD1] * f10 + c[0xD0] * a.at(0x1FC) + 1e-08F;
    float held = a.at(0x188);
    f7 = (c[0xD5] + 1e-05F) * a.at(0x180) + (c[0xD3] + 1e-05F) * a.at(0x184) + held * 1e-05F
         + held * c[0xD7] + 1e-08F;
    a.at(0x184) = f7;
    float f9 = (c[0xDB] + 1e-05F) * f7 + c[0xD9] * held + held * 1e-05F
               + (c[0xDD] + 1e-05F) * a.at(0x18C) + 1e-08F;
    a.at(0x188) = f9;
    a.at(0x1E4) = f9;

    // ---- right output -------------------------------------------------------------------------
    phase = phase_fold(c[0xE2] * a.at(0x48) + 5.0099998e-06F + c[0xE4] * 0.5F);
    a.at(0x1D4) = phase;
    t = c[0xE7] * a.at(0x1D4);
    if (t <= 0.0F) {
        t = -t;
    }
    a.at(0x1D4) = t + 1e-08F;
    f9 = c[0xE9] * a.at(0x28) + c[0xE8] * a.at(0x30) + 1e-08F;
    g = c[0xEA] * (t + 1e-08F) + c[0xEC] * 0.5F + 1e-08F;
    a.at(0x1D4) = f9;
    f8 = (g + 1e-05F) * f9 + 1e-08F;
    a.at(0x1D4) = f8;
    f7 = c[0xF4] * f8 + 1e-08F;
    a.at(0x1D4) = f7;
    a.at(0x190) = c[0xF7] * f7 + c[0xF6] * a.at(0x1F8) + 1e-08F;
    held = a.at(0x198);
    f8 = (c[0xFB] + 1e-05F) * a.at(0x190) + (c[0xF9] + 1e-05F) * a.at(0x194) + held * 1e-05F
         + held * c[0xFD] + 1e-08F;
    a.at(0x194) = f8;
    f9 = c[0xFF] * held + held * 1e-05F + (c[0x101] + 1e-05F) * f8
         + (c[0x103] + 1e-05F) * a.at(0x19C) + 1e-08F;
    a.at(0x198) = f9;
    a.at(0x1DC) = f9;

    // ---- output mix ---------------------------------------------------------------------------
    a.at(0x1F8) = in_left;
    f10 = c[0x170] * a.at(0x1E4) + 1e-08F;
    f7 = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f10;
    a.at(0x1D4) = f7;
    f10 = c[0x173] * f10 + 1e-08F;
    a.at(0x1D4) = f10;
    a.at(0x1F8) = c[0x174] * f7 + 1e-08F;
    out_left = c[0x176] * f10 + 1e-08F;
}

/// `fx_algo_stereo_chorus` @ 0x18000F340: two chorus voices, one per channel, off a shared delay
/// line. The input conditioner and two one-pole filters feed the line at 0 and 0x4000; each voice
/// has its own LFO (folded, the nudges riding in the constants) reading the line as a wavetable,
/// then a two-stage allpass tail. Voice 1 takes the left output through the output conditioner.
void stereo_chorus_sample(float in_left,
                          float in_right,
                          float& out_left,
                          float& out_right,
                          Tape& a,
                          Tape& b,
                          const float* c) noexcept
{
    a.at(0x1F8) = in_right;
    float f6 = c[0] * a.at(0x1E0) + 1e-08F;
    float f8 = c[1] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f6;
    a.at(0x1D4) = f8;
    f6 = c[3] * f6 + 1e-08F;
    a.at(0x1D4) = f6;
    a.at(0x1F8) = c[4] * f8 + 1e-08F;
    out_right = c[6] * f6 + 1e-08F;

    // Filter 1, state pair 0x80/0x1C.
    f6 = c[0x0A] * a.at(0x40) + c[0x0B] * a.at(0x1FC) + 1e-08F;
    a.at(0x1D4) = f6;
    f6 = (c[0x0F] + 1e-05F) * f6 + c[0x0D] * a.at(0x20) + 1e-08F;
    a.at(0x80) = f6;
    a.at(0x1C) = (c[0x13] + 1e-05F) * f6 + c[0x11] * a.at(0x20) + 1e-08F;

    // Filter 2, state pair 0x8C/0x24.
    f8 = c[0x17] * a.at(0x48) + c[0x18] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f8;
    a.at(0x8C) = (c[0x1C] + 1e-05F) * f8 + c[0x1A] * a.at(0x28) + 1e-08F;
    a.at(0x24) = (c[0x20] + 1e-05F) * a.at(0x8C) + c[0x1E] * a.at(0x28) + 1e-08F;

    // The line: two writes, at 0 and 0x4000.
    float f9 = c[0x24] * f6 + c[0x25] * a.at(0x84) + c[0x26] * a.at(0x88) + 1e-08F;
    a.at(0x84) = f9;
    b.tap(0) = c[0x29] * f9 + 1e-08F;
    f9 = c[0x2E] * a.at(0x90) + c[0x2D] * a.at(0x8C) + c[0x2F] * a.at(0x94) + 1e-08F;
    a.at(0x90) = f9;
    b.tap(0x4000) = c[0x32] * f9 + 1e-08F;

    // Voice 1: LFO at 0x54, wavetable, allpass tail 0x180/0x184/0x188.
    a.at(0x54) = phase_fold(c[0x36] * a.at(0x58) + 1.48828e-08F + c[0x38] * 0.00048828F);
    float t = c[0x3B] * a.at(0x54);
    if (t <= 0.0F) {
        t = -t;
    }
    t += 1e-08F;
    a.at(0x1D4) = t;
    a.at(0x1D8) = (t + 1e-05F) * t + 1e-08F;
    float f7 = c[0x43] * a.at(0x1D8) + c[0x42] * t + 1e-08F;
    a.at(0x1D4) = f7;
    const TableTap tap1 = wavetable_tap(
        phase_fold((c[0x45] + c[0x4A]) * 0.5F + (c[0x47] + 1e-05F) * f7 + 1.001e-05F), b);
    a.at(0x1EC) = tap1.next;
    a.at(0x1E8) = tap1.sample;
    f7 = tap1.sample * c[0x60] + tap1.fraction * tap1.next - tap1.sample * tap1.fraction + 1e-08F;
    a.at(0x1D4) = f7;
    a.at(0x3C) = c[0x64] * f7 + 1e-08F;
    const float held1 = a.at(0x188);
    a.at(0x180) = c[0x67] * a.at(0x3C) + c[0x66] * a.at(0x1FC) + 1e-08F;
    f7 = (c[0x6B] + 1e-05F) * a.at(0x180) + (c[0x69] + 1e-05F) * a.at(0x184)
         + held1 * 1e-05F + held1 * c[0x6D] + 1e-08F;
    a.at(0x184) = f7;
    f9 = c[0x6F] * held1 + held1 * 1e-05F + (c[0x71] + 1e-05F) * f7
         + (c[0x73] + 1e-05F) * a.at(0x18C) + 1e-08F;
    a.at(0x188) = f9;
    a.at(0x1E4) = f9;

    // Voice 2: LFO reads voice 1's phase, wavetable, allpass tail 0x190/0x194/0x198.
    a.at(0x1D4) = phase_fold(c[0x78] * a.at(0x54) + 5.0099998e-06F + c[0x7A] * 0.5F);
    t = c[0x7D] * a.at(0x1D4);
    if (t <= 0.0F) {
        t = -t;
    }
    t += 1e-08F;
    a.at(0x1D4) = t;
    a.at(0x1D8) = (t + 1e-05F) * t + 1e-08F;
    f7 = c[0x85] * a.at(0x1D8) + c[0x84] * t + 1e-08F;
    a.at(0x1D4) = f7;
    const TableTap tap2 = wavetable_tap(
        phase_fold((c[0x87] + c[0x8C]) * 0.5F + (c[0x89] + 1e-05F) * f7 + 1.001e-05F), b);
    a.at(0x1EC) = tap2.next;
    a.at(0x1E8) = tap2.sample;
    f7 = tap2.sample * c[0xA3] + tap2.fraction * tap2.next - tap2.sample * tap2.fraction + 1e-08F;
    a.at(0x1D4) = f7;
    a.at(0x44) = c[0xA7] * f7 + 1e-08F;
    const float held2 = a.at(0x198);
    a.at(0x190) = c[0xAA] * a.at(0x44) + c[0xA9] * a.at(0x1F8) + 1e-08F;
    f7 = (c[0xAE] + 1e-05F) * a.at(0x190) + (c[0xAC] + 1e-05F) * a.at(0x194)
         + held2 * 1e-05F + held2 * c[0xB0] + 1e-08F;
    a.at(0x194) = f7;
    f9 = (c[0xB4] + 1e-05F) * f7 + held2 * c[0xB2] + held2 * 1e-05F
         + (c[0xB6] + 1e-05F) * a.at(0x19C) + 1e-08F;
    a.at(0x198) = f9;
    a.at(0x1DC) = f9;

    // Output mix: voice 1 to the left, the input conditioner's right state onward.
    a.at(0x1F8) = in_left;
    float f10 = c[0x170] * a.at(0x1E4) + 1e-08F;
    a.at(0x1D4) = f10;
    f6 = c[0x171] * a.at(0x1F8) + 1e-08F;
    a.at(0x1D4) = f6;
    f10 = c[0x173] * f10 + 1e-08F;
    a.at(0x1D4) = f10;
    a.at(0x1F8) = c[0x174] * f6 + 1e-08F;
    out_left = c[0x176] * f10 + 1e-08F;
}

/// Which transcription serves a dispatch index.
enum class Processor {
    thru, ///< dispatch 0, and dispatch 1's cleared "no effect" state
    overdrive, ///< dispatch 3 and 4 — one dataflow, two presets
    od_od2, ///< dispatch 42 — two overdrive chains in parallel
    rotary, ///< dispatch 9 — the rotating speaker
    stereo_eq, ///< dispatch 2 — the four-band stereo EQ
    enhancer, ///< dispatch 7 — the Enhancer
    hexa_chorus, ///< dispatch 12 — six chorus voices off one delay line
    stereo_chorus, ///< dispatch 15 — two LFO/wavetable voices, one per channel
    space_d, ///< dispatch 14 — two voices, one per half of the line
    guitar_multi_2, ///< dispatch 58 — compressor, overdrive, amp simulator, chorus
    guitar_multi_3, ///< dispatch 55 — compressor, balance, overdrive, phaser, chorus/delay
    auto_wah, ///< dispatch 8 — envelope-followed wah with an LFO sweep
    gate_reverb, ///< dispatch 26 — gated early reflections into two twelve-tap diffuse sums
    compressor, ///< dispatch 10 — every node clamped to [-1, 1]
    phaser, ///< dispatch 5 — two LFO-modulated four-stage allpass chains
    tremolo_chorus, ///< dispatch 13 — four wavetable voices, two tremolo LFOs
    efx_reverb, ///< dispatch 0x19, with the inverted output routing
    passthrough, ///< not transcribed yet: signal passes unchanged
};

[[nodiscard]] Processor processor_for(int dispatch) noexcept
{
    switch (dispatch) {
    case 0:
    case 1:
        return Processor::thru;
    case 3:
    case 4:
        return Processor::overdrive;
    case 0x19:
        return Processor::efx_reverb;
    case 42:
        return Processor::od_od2;
    case 9:
        return Processor::rotary;
    case 2:
        return Processor::stereo_eq;
    case 7:
        return Processor::enhancer;
    case 12:
        return Processor::hexa_chorus;
    case 15:
        return Processor::stereo_chorus;
    case 14:
        return Processor::space_d;
    case 58:
        return Processor::guitar_multi_2;
    case 55:
        return Processor::guitar_multi_3;
    case 8:
        return Processor::auto_wah;
    case 26:
        return Processor::gate_reverb;
    case 10:
        return Processor::compressor;
    case 5:
        return Processor::phaser;
    case 13:
        return Processor::tremolo_chorus;
    default:
        return Processor::passthrough;
    }
}

} // namespace

// ---------------------------------------------------------------------------------------------

struct InsertionEffect::Impl {
    // Tables out of the DLL.
    std::vector<EfxRecord> directory;
    std::vector<std::array<std::uint8_t, RegisterFile::count>> width_maps;
    std::array<std::pair<std::uint16_t, std::uint16_t>, dispatch_count> preset_slices{};
    std::vector<std::uint32_t> preset_data;

    // Overdrive/Distortion curves.
    std::array<std::uint8_t, 128> drive_a{};
    std::array<std::uint8_t, 128> drive_b{};
    std::array<std::uint8_t, 128> pan_left{};
    std::array<std::uint8_t, 128> pan_right{};
    std::array<std::uint8_t, 128> level_curve{};
    std::array<std::uint8_t, 2> amp_switch_a{};
    std::array<std::uint8_t, 2> amp_switch_b{};
    std::array<std::uint16_t, 128> low_gain_f{};
    std::array<std::uint16_t, 128> low_gain_d{};
    std::array<std::uint16_t, 128> low_gain_h{};
    std::array<std::uint16_t, 128> high_gain_f{};
    std::array<std::uint16_t, 128> high_gain_d{};
    std::array<std::uint16_t, 128> high_gain_h{};
    std::array<std::uint16_t, amp_bank_register_count> amp_bank_registers{};

    // OD / OD2.
    std::array<std::array<std::uint8_t, 2>, 19> od2_bank{};
    std::array<std::uint8_t, 128> od2_drive_alt{};
    std::array<std::uint16_t, amp_bank_register_count> od2_amp_bank_a{};
    std::array<std::uint16_t, amp_bank_register_count> od2_amp_bank_b{};
    std::array<std::uint16_t, 128> eq_low_alt_f{};
    std::array<std::uint16_t, 128> eq_low_alt_d{};
    std::array<std::uint16_t, 128> eq_low_alt_h{};
    std::array<std::uint16_t, 128> eq_high_alt_f{};
    std::array<std::uint16_t, 128> eq_high_alt_d{};
    std::array<std::uint16_t, 128> eq_high_alt_h{};
    std::array<std::uint16_t, 128> chorus_depth{};
    std::array<std::uint16_t, 128> space_d_p3{};
    std::array<std::uint8_t, 2> eq_freq_latch{};
    std::array<std::uint8_t, 5> eq_q_latch{};
    std::array<std::vector<std::uint8_t>, 17> bank_tables;
    std::array<std::uint8_t, 64> bank_pairs{};
    std::array<std::array<std::uint16_t, bank_register_count>, 4> eq_mid_registers{};

    std::array<std::uint16_t, 128> rotary_rate{};
    std::array<std::uint8_t, 128> rotary_spread{};
    std::array<std::uint16_t, 128> rotary_speed{};

    // St. Chorus.
    std::array<std::uint8_t, 128> sc_type1_a{};
    std::array<std::uint8_t, 128> sc_type1_b{};
    std::array<std::uint8_t, 128> sc_type1_c{};
    std::array<std::uint8_t, 128> sc_type2_a{};
    std::array<std::uint8_t, 128> sc_type2_b{};
    std::array<std::uint8_t, 128> sc_type2_c{};
    std::array<std::uint16_t, 128> sc_p6_curve{};
    std::array<std::uint16_t, 128> sc_drive_curve{};
    std::uint8_t sc_type_latch = 0;

    // GTR Multi 2. Seven latched parameters, each the read-back-the-latch clamp the other
    // handlers use, at its own width.
    std::array<std::uint16_t, 128> gm2_p0_curve{};
    std::array<std::uint16_t, 128> gm2_p1_curve{};
    std::array<std::uint8_t, 128> gm2_p17_curve{};
    std::array<std::uint16_t, 128> gm2_p15_curve{};
    std::array<std::uint16_t, amp_bank_register_count> gm2_amp_bank{};
    std::array<std::uint16_t, bank_register_count> gm2_eq_bank{};
    std::uint8_t gm2_od_switch_latch = 0;
    std::uint8_t gm2_od_type_latch = 0;
    std::uint8_t gm2_amp_type_latch = 0;
    std::uint8_t gm2_amp_switch_latch = 0;
    std::uint8_t gm2_cab_switch_latch = 0;
    std::uint8_t gm2_eq_q_latch = 0;
    std::uint8_t gm2_chorus_switch_latch = 0;

    // GTR Multi 3.
    std::array<std::uint8_t, 2> gm3_comp_switch_a{};
    std::array<std::uint8_t, 2> gm3_comp_switch_b{};
    std::array<std::uint8_t, 2> gm3_comp_switch_c{};
    std::array<std::uint16_t, 2> gm3_comp_ratio{};
    std::array<std::uint16_t, 128> gm3_comp_curve_a{};
    std::array<std::uint16_t, 128> gm3_comp_curve_b{};
    std::array<std::uint16_t, amp_bank_register_count> gm3_chorus_bank{};
    std::array<std::uint16_t, 128> gm3_delay_tap{};
    std::array<std::uint8_t, 128> gm3_delay_level{};
    std::uint8_t gm3_comp_type_latch = 0;
    std::uint8_t gm3_od_switch_latch = 0;
    std::uint8_t gm3_amp_switch_latch = 0;
    std::uint8_t gm3_od_type_latch = 0;
    std::uint8_t gm3_chorus_type_latch = 0;
    std::uint8_t gm3_chorus_switch_latch = 0;
    std::uint8_t gm3_delay_switch_latch = 0;
    int gm3_delay_read_index = 0x4000;

    // Auto Wah.
    std::array<std::uint8_t, 2> aw_mode_switch{};
    std::array<std::uint16_t, 2> aw_mode_curve{};
    std::array<std::uint8_t, 2> aw_mode_byte{};
    std::uint8_t aw_type_latch = 0;
    std::uint8_t aw_mode_latch = 0;

    // Gate Reverb.
    std::array<std::uint16_t, 24> gr_bank_regs{};
    std::array<std::array<std::uint8_t, 24>, 4> gr_type_bytes{};
    std::array<std::array<std::uint16_t, 128>, 24> gr_tap_tables{};
    std::array<std::int32_t, gr_tap_count> gate_taps{};
    std::uint8_t gr_type_latch = 0;

    // Compressor.
    std::array<std::uint8_t, 4> comp_curve_a{};
    std::array<std::uint8_t, 4> comp_curve_b{};
    std::uint8_t comp_type_latch = 0;

    // Phaser.
    std::array<std::uint16_t, 128> ph_rate_curve{};
    std::array<std::uint8_t, 128> ph_depth_curve{};

    std::array<std::uint8_t, 2> od2_type_latch{};
    std::array<std::uint8_t, 2> od2_amp_type_latch{};
    std::array<std::uint8_t, 2> od2_amp_switch_latch{};
    std::array<std::array<std::uint16_t, 4>, 16> amp_bank_values{};

    // EFX Reverb tables.
    std::array<std::uint16_t, 2> rev_regs16{};
    std::array<std::uint16_t, 17> rev_regs8{};
    std::array<std::uint16_t, 19> rev_defaults{};
    std::array<std::uint16_t, 32> rev_default_taps{};
    std::array<std::array<std::uint16_t, 32>, 6> rev_char_taps{};
    std::array<std::array<std::uint16_t, 19>, 6> rev_char_values{};
    std::array<std::uint16_t, 32> rev_fallback_taps{};
    std::array<std::uint16_t, 19> rev_fallback_values{};
    std::array<std::uint16_t, 128> rev_lpf_curve{};
    std::array<std::uint16_t, 128> rev_time_curve{};
    std::array<std::uint16_t, 128> rev_feedback_a{};
    std::array<std::uint16_t, 128> rev_feedback_b{};
    std::array<std::uint8_t, 128> rev_p16_a{};
    std::array<std::uint8_t, 128> rev_p16_b{};

    /// The live tap program (`DAT_181a0f108`…), float indices into buffer B.
    std::array<std::int32_t, reverb_tap_count> reverb_taps{};

    RegisterFile registers;
    std::array<float, 0x80> state_snapshot{};
    Tape tape_a{1 << 15};
    Tape tape_b{1 << 17};

    std::array<std::uint8_t, parameter_bytes> params{};

    /// The persistent change-detection shadow — the engine's latch bytes. It survives type
    /// selects: a parameter whose new type's default equals the latched value does **not**
    /// re-apply, which is why a fresh selection's registers are the preset fill and not the
    /// curves (proven by poking `40 03 13` in the live engine and watching the pair register).
    std::array<std::uint8_t, parameter_bytes> shadow{};

    // The module's staging block (`dee8`) lags the live params by several blocks after a select,
    // so its handler compares the PRE-select parameters against the shadow, not the freshly-loaded
    // defaults. `staging` holds that pre-select snapshot; `staging_select` marks a user-facing
    // select (the power-on selects leave it clear so the verified tap-program foundation is
    // untouched). `changed_staging` consults it for the branches this governs; every other branch
    // keeps the live-param compare, which is what holds the sixteen already-verified types
    // word-for-word.
    std::array<std::uint8_t, parameter_bytes> staging{};
    bool staging_select = false;

    int record_index = 0;
    int dispatch = 0;
    Processor processor = Processor::thru;

    // The apply handlers' clamped-mode latches (`DAT_181a1dea0/dea1/dea2/deb8`). The slots are
    // shared between effects, exactly as the engine's globals are: Overdrive's drive byte lands
    // in the slot the reverb reads as its character latch, and the reverb's time byte lands in
    // the slot Overdrive reads as its amp-simulator switch. Faithful, if surprising.
    std::uint8_t latch_dea0 = 0;
    std::uint8_t amp_type_latch = 0;
    std::uint8_t hexa_rate_spread_latch = 0;
    std::uint8_t hexa_depth_spread_latch = 0x40;
    std::uint8_t hexa_spread_latch = 0;
    std::uint8_t amp_switch_latch = 0;
    std::uint8_t output_latch = 1;

    /// The `40 03 17`–`19` common sends, as the engine stores them: byte << 7 into a Q15 gain.
    std::uint16_t send_reverb = 0;
    std::uint16_t send_chorus = 0;
    std::uint16_t send_delay = 0;

    /// The internal output toggle behind params[0x1A]; net unity here, pending an A/B calibration
    /// of the engine's ramp target (2.0) against its send-matrix input tap.
    bool output_enabled = true;

    explicit Impl(const RomImage& rom) { load_tables(rom); }

    void load_tables(const RomImage& rom);
    void select_key(std::uint16_t key);
    void select_algorithm(int index);
    void apply(bool on_select);
    void apply_common_tail();
    void apply_overdrive();
    void amp_bank_program(const std::array<std::uint16_t, amp_bank_register_count>& bank,
                          std::uint8_t type,
                          std::uint8_t simulator);
    void apply_od_od2();
    void apply_rotary(bool on_select);
    void apply_stereo_eq();
    void apply_enhancer();
    void apply_hexa_chorus(bool on_select);
    void apply_stereo_chorus();
    void apply_space_d();
    void apply_guitar_multi_2();
    void gm2_drive_pair();
    void gm2_chorus_level();
    void apply_guitar_multi_3();
    void gm3_drive_pair();
    void apply_auto_wah();
    void apply_gate_reverb();
    void apply_compressor();
    void apply_phaser();
    void apply_tremolo_chorus();
    void bank_load(const std::array<std::uint16_t, bank_register_count>& registers_,
                   std::uint8_t frequency,
                   std::uint8_t q,
                   std::uint8_t gain);
    void od2_chain(int chain, int type_param, int drive_param, int control_offset);
    void apply_efx_reverb();
    void reverb_character_program();

    [[nodiscard]] bool changed(int index) const noexcept
    {
        return params[static_cast<std::size_t>(index)] != shadow[static_cast<std::size_t>(index)];
    }

    // Change detection for the branches whose select-time behaviour the staging block governs.
    // The module compares the lagging staging byte against the shadow, so on a fresh select these
    // branches see staging == shadow (both still the previous type's value) and stay quiet, leaving
    // the preset fill — where the live-param compare would fire them against the factory latches.
    // Outside a select the staging snapshot is stale, so fall back to the live-param compare.
    [[nodiscard]] bool changed_staging(int index) const noexcept
    {
        const auto i = static_cast<std::size_t>(index);
        const auto live = staging_select ? staging[i] : params[i];
        return live != shadow[i];
    }
};

void InsertionEffect::Impl::load_tables(const RomImage& rom)
{
    const auto read_u16s = [&rom](std::int64_t offset, std::span<std::uint16_t> out) {
        std::vector<std::uint8_t> raw = rom.read(offset, out.size() * 2);
        for (std::size_t i = 0; i < out.size(); ++i) {
            out[i] = static_cast<std::uint16_t>(raw[i * 2] | (raw[i * 2 + 1] << 8));
        }
    };
    const auto read_u8s = [&rom](std::int64_t offset, std::span<std::uint8_t> out) {
        std::vector<std::uint8_t> raw = rom.read(offset, out.size());
        std::copy(raw.begin(), raw.end(), out.begin());
    };

    // The directory.
    {
        const std::vector<std::uint8_t> raw =
            rom.read(directory_offset, directory_records * directory_stride);
        directory.reserve(directory_records);
        for (int i = 0; i < directory_records; ++i) {
            const std::uint8_t* rec = raw.data() + static_cast<std::size_t>(i) * directory_stride;
            EfxRecord record;
            record.name.assign(reinterpret_cast<const char*>(rec), 12);
            while (!record.name.empty() && record.name.back() == ' ') {
                record.name.pop_back();
            }
            record.type_key = static_cast<std::uint16_t>(rec[0x0C] | (rec[0x0D] << 8));
            record.dispatch = static_cast<std::uint16_t>(rec[0x0E] | (rec[0x0F] << 8));
            // The defaults handler is `movups` from a static block whose +0x0C holds the bytes;
            // rather than follow code, the block's address is recovered the same way the dump
            // tool does — but here the defaults were verified to sit at the handler's source
            // block, so they are read via the per-record accessor table below.
            directory.push_back(std::move(record));
        }
    }

    // Defaults. Each record's `param_defaults` handler copies a static 0x1C-byte block; the block
    // addresses are recovered from the handler code by the dump tool. Reading code out of `.text`
    // needs its own section adjustment (-0xC00), and following two instructions is all it takes:
    // `movups xmm0, [rip+src]` at the entry names the block (Thru's plain `lea` names it
    // directly).
    {
        const std::vector<std::uint8_t> raw =
            rom.read(directory_offset, directory_records * directory_stride);
        constexpr std::int64_t text_adjust = 0xC00;
        for (int i = 0; i < directory_records; ++i) {
            const std::uint8_t* rec = raw.data() + static_cast<std::size_t>(i) * directory_stride;
            std::int64_t handler = 0;
            std::memcpy(&handler, rec + 0x18, 8);
            const std::vector<std::uint8_t> code =
                rom.read(handler - image_base - text_adjust, 16);
            std::int64_t block = 0;
            std::int32_t displacement = 0;
            if (code[0] == 0x48 && code[1] == 0x8D && code[2] == 0x05) {
                std::memcpy(&displacement, code.data() + 3, 4);
                block = handler + 7 + displacement;
            } else if (code[0] == 0x0F && code[1] == 0x10 && code[2] == 0x05) {
                std::memcpy(&displacement, code.data() + 3, 4);
                block = handler + 7 + displacement;
            } else {
                throw std::runtime_error(
                    "An EFX defaults handler does not look like this build's.");
            }
            const std::vector<std::uint8_t> defaults = rom.read(file_offset(block) + 0x0C, 0x1C);
            std::copy(defaults.begin(), defaults.end(), directory[static_cast<std::size_t>(i)]
                                                            .defaults.begin());
        }
    }

    // Width maps: 67 pointers, each to a 0x180-byte map in `.data` — read what the file backs,
    // zero what BSS would have zeroed.
    {
        std::vector<std::uint8_t> raw = rom.read(width_map_pointers_offset, dispatch_count * 8);
        width_maps.resize(dispatch_count);
        for (int i = 0; i < dispatch_count; ++i) {
            std::int64_t pointer = 0;
            std::memcpy(&pointer, raw.data() + static_cast<std::size_t>(i) * 8, 8);
            auto& map = width_maps[static_cast<std::size_t>(i)];
            map.fill(0);
            const std::int64_t from = pointer - data_virtual;
            if (from < 0) {
                throw std::runtime_error("An EFX width map is outside this build's .data.");
            }
            const std::int64_t backed =
                std::clamp<std::int64_t>(data_raw_size - from, 0, RegisterFile::count);
            if (backed > 0) {
                const std::vector<std::uint8_t> bytes =
                    rom.read(data_raw + from, static_cast<std::size_t>(backed));
                std::copy(bytes.begin(), bytes.end(), map.begin());
            }
        }
    }

    // Preset slices and the packed data they index.
    {
        std::vector<std::uint8_t> raw = rom.read(preset_slices_offset, dispatch_count * 4);
        std::size_t end = 0;
        for (int i = 0; i < dispatch_count; ++i) {
            const auto offset = static_cast<std::uint16_t>(
                raw[static_cast<std::size_t>(i) * 4] | (raw[static_cast<std::size_t>(i) * 4 + 1] << 8));
            const auto length = static_cast<std::uint16_t>(
                raw[static_cast<std::size_t>(i) * 4 + 2]
                | (raw[static_cast<std::size_t>(i) * 4 + 3] << 8));
            preset_slices[static_cast<std::size_t>(i)] = {offset, length};
            end = std::max(end, static_cast<std::size_t>(offset) + length);
        }
        const std::vector<std::uint8_t> data = rom.read(preset_data_offset, end * 4);
        preset_data.resize(end);
        std::memcpy(preset_data.data(), data.data(), end * 4);
    }

    // Overdrive/Distortion curves.
    read_u8s(drive_curve_a_offset, drive_a);
    read_u8s(drive_curve_b_offset, drive_b);
    read_u8s(pan_left_offset, pan_left);
    read_u8s(pan_right_offset, pan_right);
    read_u8s(level_curve_offset, level_curve);
    read_u8s(amp_switch_a_offset, amp_switch_a);
    read_u8s(amp_switch_b_offset, amp_switch_b);
    read_u16s(low_gain_f_offset, low_gain_f);
    read_u16s(low_gain_d_offset, low_gain_d);
    read_u16s(low_gain_h_offset, low_gain_h);
    read_u16s(high_gain_f_offset, high_gain_f);
    read_u16s(high_gain_d_offset, high_gain_d);
    read_u16s(high_gain_h_offset, high_gain_h);
    read_u16s(amp_bank_registers_offset, amp_bank_registers);
    {
        // The sixteen amp-bank value tables, in the order the routine reads them.
        constexpr std::array<std::int64_t, 16> tables{
            0x181989E38, 0x181988CB8, 0x181988018, 0x181987D98, 0x181988F38, 0x181989438,
            0x181989938, 0x181989BB8, 0x181988298, 0x1819896B8, 0x1819891B8, 0x18198A0B8,
            0x181988518, 0x181988A38, 0x181986858, 0x181897364,
        };
        for (std::size_t i = 0; i < tables.size(); ++i) {
            read_u16s(file_offset(tables[i]), amp_bank_values[i]);
        }
    }

    // OD / OD2: the nineteen two-entry bank tables, the alternate drive curve, and the two
    // amp-simulator register banks.
    for (std::size_t i = 0; i < od2_bank_tables.size(); ++i) {
        read_u8s(file_offset(od2_bank_tables[i]), od2_bank[i]);
    }
    read_u8s(od2_drive_alt_offset, od2_drive_alt);
    for (std::size_t i = 0; i < bank_coef_tables.size(); ++i) {
        bank_tables[i] = rom.read(file_offset(bank_coef_tables[i]),
                                  static_cast<std::size_t>(bank_table_rows) * bank_row_bytes);
    }
    read_u8s(bank_pair_offset, bank_pairs);
    for (std::size_t i = 0; i < eq_mid_banks.size(); ++i) {
        read_u16s(file_offset(eq_mid_banks[i]), eq_mid_registers[i]);
    }
    read_u16s(eq_low_alt_f_offset, eq_low_alt_f);
    read_u16s(eq_low_alt_d_offset, eq_low_alt_d);
    read_u16s(eq_low_alt_h_offset, eq_low_alt_h);
    read_u16s(eq_high_alt_f_offset, eq_high_alt_f);
    read_u16s(eq_high_alt_d_offset, eq_high_alt_d);
    read_u16s(eq_high_alt_h_offset, eq_high_alt_h);
    read_u16s(rotary_rate_offset, rotary_rate);
    read_u8s(rotary_spread_offset, rotary_spread);
    read_u16s(rotary_speed_offset, rotary_speed);
    read_u8s(sc_type1_a_offset, sc_type1_a);
    read_u8s(sc_type1_b_offset, sc_type1_b);
    read_u8s(sc_type1_c_offset, sc_type1_c);
    read_u8s(sc_type2_a_offset, sc_type2_a);
    read_u8s(sc_type2_b_offset, sc_type2_b);
    read_u8s(sc_type2_c_offset, sc_type2_c);
    read_u16s(sc_p6_curve_offset, sc_p6_curve);
    read_u16s(sc_drive_curve_offset, sc_drive_curve);
    read_u16s(od2_amp_bank_a_offset, od2_amp_bank_a);
    read_u16s(od2_amp_bank_b_offset, od2_amp_bank_b);

    // EFX Reverb: register bank, defaults, the six character tables reached through their two
    // pointer arrays, and the parameter curves.
    read_u16s(reverb_bank_regs16_offset, rev_regs16);
    read_u16s(reverb_bank_regs8_offset, rev_regs8);
    read_u16s(reverb_bank_defaults_offset, rev_defaults);
    read_u16s(reverb_default_taps_offset, rev_default_taps);
    read_u16s(reverb_fallback_taps_offset, rev_fallback_taps);
    read_u16s(reverb_fallback_values_offset, rev_fallback_values);
    {
        const std::vector<std::uint8_t> tap_pointers = rom.read(reverb_char_tap_pointers, 6 * 8);
        const std::vector<std::uint8_t> value_pointers =
            rom.read(reverb_char_value_pointers, 6 * 8);
        for (std::size_t i = 0; i < 6; ++i) {
            std::int64_t pointer = 0;
            std::memcpy(&pointer, tap_pointers.data() + i * 8, 8);
            read_u16s(file_offset(pointer), rev_char_taps[i]);
            std::memcpy(&pointer, value_pointers.data() + i * 8, 8);
            read_u16s(file_offset(pointer), rev_char_values[i]);
        }
    }
    read_u16s(reverb_lpf_curve_offset, rev_lpf_curve);
    read_u16s(chorus_depth_offset, chorus_depth);
    read_u16s(space_d_p3_offset, space_d_p3);
    read_u16s(gm2_p0_curve_offset, gm2_p0_curve);
    read_u16s(gm2_p1_curve_offset, gm2_p1_curve);
    read_u8s(gm2_p17_curve_offset, gm2_p17_curve);
    read_u16s(gm2_p15_curve_offset, gm2_p15_curve);
    read_u16s(gm2_amp_bank_offset, gm2_amp_bank);
    read_u16s(gm2_eq_bank_offset, gm2_eq_bank);
    read_u8s(gm3_comp_switch_a_offset, gm3_comp_switch_a);
    read_u8s(gm3_comp_switch_b_offset, gm3_comp_switch_b);
    read_u8s(gm3_comp_switch_c_offset, gm3_comp_switch_c);
    read_u16s(gm3_comp_ratio_offset, gm3_comp_ratio);
    read_u16s(gm3_comp_curve_a_offset, gm3_comp_curve_a);
    read_u16s(gm3_comp_curve_b_offset, gm3_comp_curve_b);
    read_u16s(gm3_chorus_bank_offset, gm3_chorus_bank);
    read_u16s(gm3_delay_tap_offset, gm3_delay_tap);
    read_u8s(gm3_delay_level_offset, gm3_delay_level);
    read_u8s(aw_mode_switch_offset, aw_mode_switch);
    read_u16s(aw_mode_curve_offset, aw_mode_curve);
    read_u8s(aw_mode_byte_offset, aw_mode_byte);
    {
        // The bank is (reg, 0) u16 pairs; the handler reads the reg of each pair (stride 4).
        const std::vector<std::uint8_t> raw = rom.read(gr_bank_regs_offset, 24 * 4);
        for (std::size_t i = 0; i < 24; ++i) {
            gr_bank_regs[i] = static_cast<std::uint16_t>(raw[i * 4] | (raw[i * 4 + 1] << 8));
        }
        const std::vector<std::uint8_t> type_ptrs = rom.read(gr_type_bytes_pointers, 4 * 8);
        const std::vector<std::uint8_t> tap_ptrs = rom.read(gr_tap_table_pointers, 24 * 8);
        for (std::size_t i = 0; i < 4; ++i) {
            std::int64_t pointer = 0;
            std::memcpy(&pointer, type_ptrs.data() + i * 8, 8);
            read_u8s(file_offset(pointer), gr_type_bytes[i]);
        }
        for (std::size_t i = 0; i < 24; ++i) {
            std::int64_t pointer = 0;
            std::memcpy(&pointer, tap_ptrs.data() + i * 8, 8);
            read_u16s(file_offset(pointer), gr_tap_tables[i]);
        }
    }
    read_u8s(comp_curve_a_offset, comp_curve_a);
    read_u8s(comp_curve_b_offset, comp_curve_b);
    read_u16s(ph_rate_curve_offset, ph_rate_curve);
    read_u8s(ph_depth_curve_offset, ph_depth_curve);
    read_u16s(reverb_time_curve_offset, rev_time_curve);
    read_u16s(reverb_feedback_a_offset, rev_feedback_a);
    read_u16s(reverb_feedback_b_offset, rev_feedback_b);
    read_u8s(reverb_p16_a_offset, rev_p16_a);
    read_u8s(reverb_p16_b_offset, rev_p16_b);
}

void InsertionEffect::Impl::select_key(std::uint16_t key)
{
    // The engine scans 0x42 records and leaves the dispatch at 0 (Thru) when nothing matches —
    // an unknown key is a working Thru, not silence.
    int found = -1;
    for (std::size_t i = 0; i < directory.size(); ++i) {
        if (directory[i].type_key == key) {
            found = static_cast<int>(i);
            break;
        }
    }
    record_index = found >= 0 ? found : 0;
    const EfxRecord& record = directory[static_cast<std::size_t>(record_index)];

    // The staging block (`dee8`) still holds the previous type's parameters when a select lands;
    // snapshot it before the defaults overwrite the live block.
    staging = params;

    // `fx_get_default_params_for_type`: the type's defaults become the live block. The control
    // bytes past 0x1B are SysEx state of their own and survive a type change.
    std::copy(record.defaults.begin(), record.defaults.end(), params.begin());

    // The select poisons these shadow bytes to 0xFF, so the level, the three sends and the
    // routing toggle always re-fire; everything else compares against the persistent latches.
    shadow[0x13] = 0xFF;
    shadow[0x14] = 0xFF;
    shadow[0x15] = 0xFF;
    shadow[0x16] = 0xFF;
    shadow[0x1A] = 0xFF;

    select_algorithm(found >= 0 ? record.dispatch : 0);
    apply(true);
}

void InsertionEffect::Impl::select_algorithm(int index)
{
    dispatch = index == 1 ? 0 : index;
    processor = processor_for(index);
    registers.set_width_map(width_maps[static_cast<std::size_t>(dispatch)].data());
    if (index == 1) {
        registers.clear_coefficients();
    } else {
        // The preset region starts from the factory anti-denormal zero on every select, the basis
        // `GsReset` gives the module before its preset fill. A width map that leaves a slot
        // unwritten (GTR Multi 3's reg 0x8A is a high byte, its coefficient landing one slot on)
        // then reads that zero rather than a stale value carried over from the previous type.
        for (int i = 0x0A; i < 0x170; ++i) {
            registers.coef[static_cast<std::size_t>(i)] = anti_denormal;
        }
    }
    const auto [offset, length] = preset_slices[static_cast<std::size_t>(index)];
    registers.fill_preset(
        std::span<const std::uint32_t>{preset_data}.subspan(offset, length));

    // `fx_output_routing_set` @ 0x180061E60 runs on every selection: the block's two routing
    // pairs sit at registers 0x83/0x84 and 0x1F3/0x1F4, normally 0x7F/0x20, and the EFX Reverb
    // (dispatch 0x19) and Lo-Fi 2 (0x41) swap them.
    const bool inverted = index == 0x19 || index == 0x41;
    registers.write_slew(0x84, inverted ? 0x7F : 0x20);
    registers.write_slew(0x1F4, inverted ? 0x7F : 0x20);
    registers.write_slew(0x83, inverted ? 0x20 : 0x7F);
    registers.write_slew(0x1F3, inverted ? 0x20 : 0x7F);

    // `fx_transition_commit_params` restores the block's wet levels after every switch.
    registers.write_slew(0x86, 0x7F);
    registers.write_slew(0x1F6, 0x7F);
    registers.write_slew(0x81, 0x7F);
    registers.write_slew(0x1F1, 0x7F);
}

void InsertionEffect::Impl::apply(bool on_select)
{
    switch (processor) {
    case Processor::overdrive:
        apply_overdrive();
        break;
    case Processor::od_od2:
        apply_od_od2();
        break;
    case Processor::rotary:
        apply_rotary(on_select);
        break;
    case Processor::stereo_eq:
        apply_stereo_eq();
        break;
    case Processor::enhancer:
        apply_enhancer();
        break;
    case Processor::hexa_chorus:
        apply_hexa_chorus(on_select);
        break;
    case Processor::stereo_chorus:
        apply_stereo_chorus();
        break;
    case Processor::space_d:
        apply_space_d();
        break;
    case Processor::guitar_multi_2:
        apply_guitar_multi_2();
        break;
    case Processor::guitar_multi_3:
        apply_guitar_multi_3();
        break;
    case Processor::auto_wah:
        apply_auto_wah();
        break;
    case Processor::gate_reverb:
        apply_gate_reverb();
        break;
    case Processor::compressor:
        apply_compressor();
        break;
    case Processor::phaser:
        apply_phaser();
        break;
    case Processor::tremolo_chorus:
        apply_tremolo_chorus();
        break;
    case Processor::efx_reverb:
        apply_efx_reverb();
        break;
    case Processor::thru:
    case Processor::passthrough:
        // Reached only by types with no transcription. **A hard-coded level here is what hid a
        // missing handler for two commits.** The Enhancer
        // fell through to this branch, and its own default level is `0x7F` with `level_curve[127]`
        // equal to 127 — the same value written below — so the register file matched the module at
        // the default and nowhere else. A comparison taken only at a type's defaults cannot tell a
        // handler that computes the right answer from one that is a constant; sweep the parameter.
        //
        // Thru's handler (`fx_param_apply_5aab0`) sets its two level registers on the select
        // commit only, and runs the common tail either way; types without a transcription still
        // get the tail, so their sends and routing stay live.
        if (on_select) {
            registers.write_slew(0x80, 0x7F);
            registers.write_slew(0x1F0, 0x7F);
        }
        apply_common_tail();
        break;
    }
}

/// The send and routing bytes every apply handler ends with. Only fired branches update the
/// shadow — that is the engine's latch behaviour, and it is what keeps a later type select from
/// re-applying parameters whose defaults match the latched state.
void InsertionEffect::Impl::apply_common_tail()
{
    send_reverb = static_cast<std::uint16_t>(params[0x14] << 7);
    send_chorus = static_cast<std::uint16_t>(params[0x15] << 7);
    send_delay = static_cast<std::uint16_t>(params[0x16] << 7);
    shadow[0x14] = params[0x14];
    shadow[0x15] = params[0x15];
    shadow[0x16] = params[0x16];
    if (params[0x1A] < 2) {
        output_latch = params[0x1A];
    } else {
        params[0x1A] = output_latch;
    }
    output_enabled = output_latch != 0;
    shadow[0x1A] = output_latch;
}

/// `fx_param_apply_53a10`, the Overdrive/Distortion handler.
/// `fx_param_apply_47340` @ 0x180047340 — the Enhancer's twenty parameters.
///
/// It shares the Overdrive's curves and spends them on different registers: the same low and high
/// gain triples, the same drive curve, the same level curve. Two bands, a sens and a mix, each
/// written to a pair of registers because the algorithm runs a chain per channel.
///
/// The two always-refreshed parameters carry the block's control offsets in the engine — the
/// handler adds a latched byte to each before clamping to 0–127. Control sources are not modulated
/// here, so those offsets are zero, exactly as in `apply_overdrive`.
void InsertionEffect::Impl::apply_enhancer()
{
    apply_common_tail();

    // The low band, one triple per channel.
    if (changed(0x10)) {
        const std::size_t v = params[0x10];
        registers.write16(0xAD, low_gain_f[v]);
        registers.write16(0xAB, low_gain_d[v]);
        registers.write16(0xAF, low_gain_h[v]);
        registers.write16(0xDE, low_gain_f[v]);
        registers.write16(0xDC, low_gain_d[v]);
        registers.write16(0xE0, low_gain_h[v]);
        shadow[0x10] = params[0x10];
    }

    // The high band, bracketed by muting and restoring the level the way the Overdrive's is.
    if (changed(0x11)) {
        registers.write_slew(0x80, 0);
        registers.write_slew(0x1F0, 0);
        const std::size_t v = params[0x11];
        registers.write16(0xB3, high_gain_f[v]);
        registers.write16(0xB1, high_gain_d[v]);
        registers.write16(0xB5, high_gain_h[v]);
        registers.write16(0xE4, high_gain_f[v]);
        registers.write16(0xE2, high_gain_d[v]);
        registers.write16(0xE6, high_gain_h[v]);
        shadow[0x11] = params[0x11];
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
    }

    if (changed(0x13)) {
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x13] = params[0x13];
    }

    // Sens and mix, always refreshed, because this is where the control offsets ride in.
    const auto sens = static_cast<std::size_t>(std::clamp<int>(params[0], 0, 0x7F));
    registers.write_slew(0x9B, drive_a[sens]);
    registers.write_slew(0xCC, drive_a[sens]);
    shadow[0] = params[0];

    const auto mix = static_cast<std::size_t>(std::clamp<int>(params[1], 0, 0x7F));
    registers.write_slew(0xAA, level_curve[mix]);
    registers.write_slew(0xDB, level_curve[mix]);
    shadow[1] = params[1];
}

/// `fx_param_apply_4b980` @ 0x18004B980 — the Hexa Chorus's parameters.
///
/// Six voices programmed from four numbers: a rate and its spread, a depth and its spread. Each
/// spread is added once per voice, so the registers march — the rate's in steps of `0x20` and the
/// depth's by re-indexing the curve at `depth + k * offset`, clamped each time. `params[5]` is the
/// stereo spread and writes twelve registers as a mirrored pair around 0x2000.
///
/// Three parameters are latched rather than clamped, which is the engine's way of refusing a value
/// instead of folding it: rate spread above 0x14, depth spread outside 0x2C–0x54, and spread above
/// 0x14 all restore the last accepted byte into the parameter block itself.
void InsertionEffect::Impl::apply_hexa_chorus(bool on_select)
{
    apply_common_tail();

    if (changed(0x10)) {
        const std::size_t v = params[0x10];
        registers.write16(0x199, low_gain_f[v]);
        registers.write16(0x197, low_gain_d[v]);
        registers.write16(0x19B, low_gain_h[v]);
        registers.write16(0x1BB, low_gain_f[v]);
        registers.write16(0x1B9, low_gain_d[v]);
        registers.write16(0x1BD, low_gain_h[v]);
        shadow[0x10] = params[0x10];
    }
    if (changed(0x11)) {
        registers.write_slew(0x80, 0);
        registers.write_slew(0x1F0, 0);
        const std::size_t v = params[0x11];
        registers.write16(0x19F, high_gain_f[v]);
        registers.write16(0x19D, high_gain_d[v]);
        registers.write16(0x1A1, high_gain_h[v]);
        registers.write16(0x1C1, high_gain_f[v]);
        registers.write16(0x1BF, high_gain_d[v]);
        registers.write16(0x1C3, high_gain_h[v]);
        shadow[0x11] = params[0x11];
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
    }
    if (changed(0x13)) {
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x13] = params[0x13];
    }

    // Rate and its spread. A refused spread is written back into the block, not clamped.
    if (params[3] > 0x14) {
        params[3] = hexa_rate_spread_latch;
    }
    hexa_rate_spread_latch = params[3];
    if (changed(0) || changed(3)) {
        registers.write_slew(0x193, 0);
        registers.write_slew(0x1B5, 0);
        const auto base = static_cast<std::int16_t>(rev_lpf_curve[params[0]]);
        const auto step = static_cast<std::int16_t>(params[3]);
        registers.write16(0x0A1, static_cast<std::uint16_t>(base));
        registers.write16(0x0A6, static_cast<std::uint16_t>(base));
        registers.write16(0x0C8, static_cast<std::uint16_t>(base + step * 0x20));
        registers.write16(0x0CD, static_cast<std::uint16_t>(base + step * 0x20));
        registers.write16(0x0EF, static_cast<std::uint16_t>(base + step * 0x40));
        registers.write16(0x0F4, static_cast<std::uint16_t>(base + step * 0x40));
        registers.write16(0x116, static_cast<std::uint16_t>(base + step * 0x60));
        registers.write16(0x11B, static_cast<std::uint16_t>(base + step * 0x60));
        registers.write16(0x13D, static_cast<std::uint16_t>(base + step * 0x80));
        registers.write16(0x142, static_cast<std::uint16_t>(base + step * 0x80));
        registers.write16(0x164, static_cast<std::uint16_t>(base + step * 0xA0));
        registers.write16(0x169, static_cast<std::uint16_t>(base + step * 0xA0));
        shadow[0] = params[0];
        shadow[3] = params[3];
        registers.write_slew(0x193, 0x20);
        registers.write_slew(0x1B5, 0x20);
    }

    // Depth and its spread, the spread 0x40-centred and re-indexing the curve per voice.
    if (static_cast<std::uint8_t>(params[4] - 0x2C) > 0x28) {
        params[4] = hexa_depth_spread_latch;
    }
    hexa_depth_spread_latch = params[4];
    if (changed(2) || changed(4)) {
        registers.write_slew(0x193, 0);
        registers.write_slew(0x1B5, 0);
        const int offset = static_cast<int>(static_cast<std::int8_t>(params[4] - 0x40));
        const auto depth_at = [&](int steps) {
            const int index = std::clamp<int>(params[2] + steps * offset, 0, 0x7F);
            return static_cast<std::uint16_t>(chorus_depth[static_cast<std::size_t>(index)] >> 4);
        };
        registers.write16(0x0A3, static_cast<std::uint16_t>(chorus_depth[params[2]] >> 4));
        registers.write16(0x0CA, depth_at(1));
        registers.write16(0x0F1, depth_at(2));
        registers.write16(0x118, depth_at(3));
        registers.write16(0x13F, depth_at(4));
        registers.write16(0x166, depth_at(5));
        shadow[2] = params[2];
        shadow[4] = params[4];
        registers.write_slew(0x193, 0x20);
        registers.write_slew(0x1B5, 0x20);
    }

    // The stereo spread: six mirrored pairs around 0x2000. The slopes are confirmed by sweeping the
    // module at 0x00, 0x05, 0x0A and 0x14 — registers 0x186, 0x188 and 0x18A come out as exactly
    // `0x2000 + 0x198 * v`, `+ 0x110 * v` and `+ 0x88 * v`.
    //
    // **It does not run on the select, and its latch agrees with the default from then on.** Both
    // halves are measured. At this type's default the live block holds values the formula does not
    // produce — five registers carry what `v = 0x14` would give and a sixth carries 3 — so writing
    // the formula's answer at select moves twelve registers away from the module, and the preset
    // fill has already put the right ones there. And the module does not write them when some
    // *other* parameter changes either: swept across every address this handler reads, the twelve
    // stay put until `0x08` itself moves, at which point they take the formula exactly.
    //
    // Seeding the latch on the select is what reproduces both. Seeding the whole shadow that way
    // also works for this type and is the wrong generalisation: it stops the EFX Reverb building
    // its tap program, which the module plainly does build. Why this one parameter starts latched
    // at its default is the open question; that it does is not.
    if (params[5] < 0x15) {
        hexa_spread_latch = params[5];
    } else {
        params[5] = hexa_spread_latch;
    }
    if (on_select) {
        shadow[5] = hexa_spread_latch;
    } else if (hexa_spread_latch != shadow[5]) {
        registers.write_slew(0x193, 0);
        registers.write_slew(0x1B5, 0);
        const auto v = static_cast<std::int16_t>(hexa_spread_latch);
        const auto wide = static_cast<std::uint16_t>(v * 0x198 + 0x2000);
        const auto wide_neg = static_cast<std::uint16_t>(v * -0x198 + 0x2000);
        const auto mid = static_cast<std::uint16_t>(v * 0x110 + 0x2000);
        const auto mid_neg = static_cast<std::uint16_t>(v * -0x110 + 0x2000);
        const auto near = static_cast<std::uint16_t>(v * 0x88 + 0x2000);
        const auto near_neg = static_cast<std::uint16_t>(v * -0x88 + 0x2000);
        registers.write16(0x185, wide);
        registers.write16(0x1A7, wide_neg);
        registers.write16(0x187, mid);
        registers.write16(0x1A9, mid_neg);
        registers.write16(0x189, near);
        registers.write16(0x1AB, near_neg);
        registers.write16(0x18B, near_neg);
        registers.write16(0x1AD, near);
        registers.write16(0x18D, mid_neg);
        registers.write16(0x1AF, mid);
        registers.write16(0x18F, wide_neg);
        registers.write16(0x1B1, wide);
        shadow[5] = hexa_spread_latch;
        registers.write_slew(0x193, 0x20);
        registers.write_slew(0x1B5, 0x20);
    }

    // Always refreshed: the control offsets ride in here, and are zero.
    const auto pre = static_cast<std::size_t>(std::clamp<int>(params[1], 0, 0x7F));
    registers.write16(0x09C, rotary_speed[pre]);
    shadow[1] = params[1];

    const auto feedback = static_cast<std::size_t>(std::clamp<int>(params[0x0F], 0, 0x7F));
    registers.write_slew(0x196, rev_p16_a[feedback]);
    registers.write_slew(0x1B8, rev_p16_a[feedback]);
    registers.write_slew(0x195, rev_p16_b[feedback]);
    registers.write_slew(0x1B7, rev_p16_b[feedback]);
    shadow[0x0F] = params[0x0F];
}

/// `fx_param_apply_58f40` @ 0x180058F40 — St. Chorus's parameters.
///
/// The gain triples and level are the shared curves on the Enhancer's register pairs; the chorus
/// type (0/1/2) spends three u8 banks on six registers, type 0 hard-wiring them. Depth, rate and the
/// p6 curve each mute and restore the pair 0xE4/0x127 around their write. The drive and the p16 pair
/// are always refreshed, each adding a latched control offset before the 0–127 clamp.
void InsertionEffect::Impl::apply_stereo_chorus()
{
    apply_common_tail();

    if (changed(0x10)) {
        const std::size_t v = params[0x10];
        registers.write16(0xEA, low_gain_f[v]);
        registers.write16(0xE8, low_gain_d[v]);
        registers.write16(0xEC, low_gain_h[v]);
        registers.write16(0x12D, low_gain_f[v]);
        registers.write16(0x12B, low_gain_d[v]);
        registers.write16(0x12F, low_gain_h[v]);
        shadow[0x10] = params[0x10];
    }
    if (changed(0x11)) {
        registers.write_slew(0x80, 0);
        registers.write_slew(0x1F0, 0);
        const std::size_t v = params[0x11];
        registers.write16(0xF0, high_gain_f[v]);
        registers.write16(0xEE, high_gain_d[v]);
        registers.write16(0xF2, high_gain_h[v]);
        registers.write16(0x133, high_gain_f[v]);
        registers.write16(0x131, high_gain_d[v]);
        registers.write16(0x135, high_gain_h[v]);
        shadow[0x11] = params[0x11];
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
    }
    if (changed(0x13)) {
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x13] = params[0x13];
    }

    // The chorus type, latched: a value above 2 restores the last accepted byte.
    if (params[0] < 3) {
        sc_type_latch = params[0];
    } else {
        params[0] = sc_type_latch;
    }
    if (changed(1) || changed(0)) {
        registers.write_slew(0xE4, 0);
        registers.write_slew(0x127, 0);
        registers.write_slew(0xA9, 0);
        registers.write_slew(0xB2, 0);
        const std::size_t d = params[1];
        if (sc_type_latch == 0) {
            registers.write_slew(0xA4, 0x7F);
            registers.write_slew(0xAD, 0x7F);
            registers.write_slew(0xA5, 0);
            registers.write_slew(0xAE, 0);
            registers.write_slew(0xA6, 0);
            registers.write_slew(0xAF, 0);
        } else if (sc_type_latch == 1) {
            registers.write_slew(0xA4, sc_type1_a[d]);
            registers.write_slew(0xAD, sc_type1_a[d]);
            registers.write_slew(0xA5, sc_type1_b[d]);
            registers.write_slew(0xAE, sc_type1_b[d]);
            registers.write_slew(0xA6, sc_type1_c[d]);
            registers.write_slew(0xAF, sc_type1_c[d]);
        } else {
            registers.write_slew(0xA4, sc_type2_a[d]);
            registers.write_slew(0xAD, sc_type2_a[d]);
            registers.write_slew(0xA5, sc_type2_b[d]);
            registers.write_slew(0xAE, sc_type2_b[d]);
            registers.write_slew(0xA6, sc_type2_c[d]);
            registers.write_slew(0xAF, sc_type2_c[d]);
        }
        shadow[1] = params[1];
        shadow[0] = sc_type_latch;
        registers.write_slew(0xA9, 0x7F);
        registers.write_slew(0xB2, 0x7F);
        registers.write_slew(0xE4, 0x20);
        registers.write_slew(0x127, 0x20);
    }

    // Depth: the b8e0 curve, the second pair offset by 0x4000.
    if (changed(2)) {
        registers.write_slew(0xE4, 0);
        registers.write_slew(0x127, 0);
        const auto d = static_cast<std::int16_t>(rev_lpf_curve[params[2]]);
        registers.write16(0xC4, static_cast<std::uint16_t>(d));
        registers.write16(0xC9, static_cast<std::uint16_t>(d));
        registers.write16(0x106, static_cast<std::uint16_t>(d + 0x4000));
        registers.write16(0x10B, static_cast<std::uint16_t>(d + 0x4000));
        shadow[2] = params[2];
        registers.write_slew(0xE4, 0x20);
        registers.write_slew(0x127, 0x20);
    }
    // Rate: the chorus depth curve >> 4.
    if (changed(4)) {
        registers.write_slew(0xE4, 0);
        registers.write_slew(0x127, 0);
        const std::uint16_t d = chorus_depth[params[4]] >> 4;
        registers.write16(0xC6, d);
        registers.write16(0x108, d);
        shadow[4] = params[4];
        registers.write_slew(0xE4, 0x20);
        registers.write_slew(0x127, 0x20);
    }
    if (changed(6)) {
        registers.write_slew(0xE4, 0);
        registers.write_slew(0x127, 0);
        registers.write16(0xF9, sc_p6_curve[params[6]]);
        shadow[6] = params[6];
        registers.write_slew(0xE4, 0x20);
        registers.write_slew(0x127, 0x20);
    }

    // Drive and the p16 pair, always refreshed, each with its latched control offset.
    const auto drive = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x18]) + static_cast<std::int8_t>(params[3]), 0, 0x7F));
    registers.write16(0xB7, sc_drive_curve[drive]);
    shadow[3] = params[3];
    const auto p15 = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x19]) + static_cast<std::int8_t>(params[0x0F]), 0, 0x7F));
    registers.write_slew(0xE7, rev_p16_a[p15]);
    registers.write_slew(0x12A, rev_p16_a[p15]);
    registers.write_slew(0xE6, rev_p16_b[p15]);
    registers.write_slew(0x129, rev_p16_b[p15]);
    shadow[0x0F] = params[0x0F];
}

/// `fx_param_apply_580c0` @ 0x1800580C0 — Space D's parameters.
///
/// The same four-band shape as the Enhancer's on different registers, plus three of its own: rate,
/// depth and a third that indexes a table of its own. Its two voices take the rate at a fixed
/// `0x4010` apart rather than at a programmable spread, which is what makes it the fixed-width
/// sibling of the Hexa Chorus.
void InsertionEffect::Impl::apply_space_d()
{
    apply_common_tail();

    if (changed(0x10)) {
        const std::size_t v = params[0x10];
        registers.write16(0x0F5, low_gain_f[v]);
        registers.write16(0x0F3, low_gain_d[v]);
        registers.write16(0x0F7, low_gain_h[v]);
        registers.write16(0x10D, low_gain_f[v]);
        registers.write16(0x10B, low_gain_d[v]);
        registers.write16(0x10F, low_gain_h[v]);
        shadow[0x10] = params[0x10];
    }
    if (changed(0x11)) {
        registers.write_slew(0x80, 0);
        registers.write_slew(0x1F0, 0);
        const std::size_t v = params[0x11];
        registers.write16(0x0FB, high_gain_f[v]);
        registers.write16(0x0F9, high_gain_d[v]);
        registers.write16(0x0FD, high_gain_h[v]);
        registers.write16(0x113, high_gain_f[v]);
        registers.write16(0x111, high_gain_d[v]);
        registers.write16(0x115, high_gain_h[v]);
        shadow[0x11] = params[0x11];
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
    }
    if (changed(0x13)) {
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x13] = params[0x13];
    }

    if (changed(0)) {
        registers.write_slew(0x0EF, 0);
        registers.write_slew(0x107, 0);
        const auto base = static_cast<std::int16_t>(rev_lpf_curve[params[0]]);
        registers.write16(0x0A3, static_cast<std::uint16_t>(base));
        registers.write16(0x0A8, static_cast<std::uint16_t>(base));
        registers.write16(0x0CA, static_cast<std::uint16_t>(base + 0x4010));
        registers.write16(0x0CF, static_cast<std::uint16_t>(base + 0x4010));
        shadow[0] = params[0];
        registers.write_slew(0x0EF, 0x20);
        registers.write_slew(0x107, 0x20);
    }
    if (changed(2)) {
        registers.write_slew(0x0EF, 0);
        registers.write_slew(0x107, 0);
        const auto depth = static_cast<std::uint16_t>(chorus_depth[params[2]] >> 6);
        registers.write16(0x0A5, depth);
        registers.write16(0x0CC, depth);
        shadow[2] = params[2];
        registers.write_slew(0x0EF, 0x20);
        registers.write_slew(0x107, 0x20);
    }
    if (changed(3)) {
        registers.write_slew(0x0EF, 0);
        registers.write_slew(0x107, 0);
        registers.write16(0x0C5, space_d_p3[params[3]]);
        shadow[3] = params[3];
        registers.write_slew(0x0EF, 0x20);
        registers.write_slew(0x107, 0x20);
    }

    const auto pre = static_cast<std::size_t>(std::clamp<int>(params[1], 0, 0x7F));
    registers.write16(0x09E, rotary_speed[pre]);
    shadow[1] = params[1];

    const auto feedback = static_cast<std::size_t>(std::clamp<int>(params[0x0F], 0, 0x7F));
    registers.write_slew(0x0F2, rev_p16_a[feedback]);
    registers.write_slew(0x10A, rev_p16_a[feedback]);
    registers.write_slew(0x0F1, rev_p16_b[feedback]);
    registers.write_slew(0x109, rev_p16_b[feedback]);
    shadow[0x0F] = params[0x0F];
}

/// `fx_param_apply_49e40` @ 0x180049E40 — GTR Multi 2's parameters.
///
/// The widest handler here, because the type is four effects: parameters 0–5 are the compressor and
/// the overdrive, 6–9 the amp simulator and its low shelf, 10–13 a mid band and a high shelf, and
/// 14–17 the chorus. Seven of the twenty are latched rather than clamped, each at its own width —
/// 2, 2, 4, 2, 2, 5 and 2 — and a refused value is written back into the parameter block.
///
/// Almost nothing here is new machinery. It reuses the Overdrive's gain and level curves, the OD /
/// OD2 nineteen-value bank (same tables, same order, different destinations), `amp_bank_program`
/// and `bank_load` — the whole type is those pieces on other registers, plus four curves of its own.
///
/// Two shapes to watch. The OD type's branch is a mute-program-restore that ends by rewriting the
/// block level from parameter 0x13, so a type change and a level change interleave correctly. And
/// the drive curve select is the *opposite* way round from the OD / OD2 chain it borrows the tables
/// from: this one takes the alternate curve when its type is anything **but** 1.
void InsertionEffect::Impl::apply_guitar_multi_2()
{
    apply_common_tail();

    if (changed(0x13)) {
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x13] = params[0x13];
    }

    // ---- compressor -----------------------------------------------------------------------
    if (changed(0)) {
        registers.write16(0xB6, gm2_p0_curve[params[0]]);
        shadow[0] = params[0];
    }

    // The overdrive's amp switch, latched. Its register pair is bracketed by the two writes the
    // next two branches mute with, which is why it is programmed before them.
    if (params[3] < 2) {
        gm2_od_switch_latch = params[3];
    } else {
        params[3] = gm2_od_switch_latch;
    }
    if (changed(3)) {
        registers.write_slew(0xDA, amp_switch_a[gm2_od_switch_latch]);
        registers.write_slew(0xD9, amp_switch_b[params[3]]);
        shadow[3] = gm2_od_switch_latch;
    }

    if (changed(1)) {
        registers.write_slew(0xDA, 0);
        registers.write16(0xA6, gm2_p1_curve[params[1]]);
        registers.write16(0xCC, gm2_p1_curve[params[1]]);
        shadow[1] = params[1];
        registers.write_slew(0xDA, amp_switch_a[params[3]]);
    }
    if (changed(2)) {
        registers.write_slew(0xDA, 0);
        registers.write_index_byte(0x56, level_curve[params[2]]);
        shadow[2] = params[2];
        registers.write_slew(0xDA, amp_switch_a[params[3]]);
    }

    // ---- overdrive type -------------------------------------------------------------------
    if (params[4] < 2) {
        gm2_od_type_latch = params[4];
    } else {
        params[4] = gm2_od_type_latch;
    }
    if (changed(4)) {
        registers.write_slew(0x80, 0);
        registers.write_slew(0x1F0, 0);
        registers.write_index_byte(0x5A, 0);
        registers.write_index_byte(0x59, 0);
        for (std::size_t i = 0; i < gm2_bank_registers.size(); ++i) {
            registers.write_index_byte(gm2_bank_registers[i], od2_bank[i][gm2_od_type_latch]);
        }
        gm2_drive_pair();
        registers.write_index_byte(0x5A, amp_switch_a[params[3]]);
        registers.write_index_byte(0x59, amp_switch_b[params[3]]);
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[4] = gm2_od_type_latch;
    }

    // ---- amp simulator --------------------------------------------------------------------
    if (params[7] < 2) {
        gm2_amp_switch_latch = params[7];
    } else {
        params[7] = gm2_amp_switch_latch;
    }
    if (changed(7)) {
        registers.write_slew(0x158, amp_switch_a[gm2_amp_switch_latch]);
        registers.write_slew(0x157, amp_switch_b[params[7]]);
        shadow[7] = gm2_amp_switch_latch;
    }
    if (params[6] < 4) {
        gm2_amp_type_latch = params[6];
    } else {
        params[6] = gm2_amp_type_latch;
    }
    if (changed(6)) {
        amp_bank_program(gm2_amp_bank, gm2_amp_type_latch, params[7]);
        shadow[6] = gm2_amp_type_latch;
    }
    if (params[8] < 2) {
        gm2_cab_switch_latch = params[8];
    } else {
        params[8] = gm2_cab_switch_latch;
    }
    if (changed(8)) {
        registers.write_slew(0x15B, amp_switch_a[gm2_cab_switch_latch]);
        registers.write_slew(0x15A, amp_switch_b[params[8]]);
        shadow[8] = gm2_cab_switch_latch;
    }

    // ---- the three tone bands -------------------------------------------------------------
    if (changed(9)) {
        const std::size_t v = params[9];
        registers.write16(0x161, low_gain_f[v]);
        registers.write16(0x15F, low_gain_d[v]);
        registers.write16(0x163, low_gain_h[v]);
        shadow[9] = params[9];
    }
    if (params[0x0B] < 5) {
        gm2_eq_q_latch = params[0x0B];
    } else {
        params[0x0B] = gm2_eq_q_latch;
    }
    if (changed(0x0B) || changed(0x0C) || changed(0x0A)) {
        bank_load(gm2_eq_bank, params[0x0A], gm2_eq_q_latch, params[0x0C]);
        shadow[0x0A] = params[0x0A];
        shadow[0x0B] = gm2_eq_q_latch;
        shadow[0x0C] = params[0x0C];
    }
    if (changed(0x0D)) {
        const std::size_t v = params[0x0D];
        registers.write_slew(0x17B, 0);
        registers.write16(0x167, high_gain_f[v]);
        registers.write16(0x165, high_gain_d[v]);
        registers.write16(0x169, high_gain_h[v]);
        shadow[0x0D] = params[0x0D];
        registers.write_slew(0x17B, 0x7F);
    }

    // ---- chorus ---------------------------------------------------------------------------
    if (params[0x0E] < 2) {
        gm2_chorus_switch_latch = params[0x0E];
    } else {
        params[0x0E] = gm2_chorus_switch_latch;
    }
    if (changed(0x0E)) {
        registers.write_slew(0x1B8, 0);
        registers.write_slew(0x1E3, 0);
        registers.write_slew(0x180, 0);
        for (const int index : {0xFD, 0x119, 0x145}) {
            registers.write_index_byte(index, amp_switch_a[params[0x0E]]);
        }
        for (const int index : {0x118, 0x13A, 0x144}) {
            registers.write_index_byte(index, amp_switch_b[params[0x0E]]);
        }
        shadow[0x0E] = gm2_chorus_switch_latch;
        registers.write_slew(0x180, gm2_p17_curve[params[0x11]]);
        gm2_chorus_level();
    }
    if (changed(0x0F)) {
        registers.write16(0x18D, gm2_p15_curve[params[0x0F]]);
        shadow[0x0F] = params[0x0F];
    }
    if (changed(0x10)) {
        registers.write_slew(0x80, 0);
        registers.write_slew(0x1F0, 0);
        registers.write_slew(0x180, 0);
        const auto depth = static_cast<std::uint16_t>(chorus_depth[params[0x10]] >> 4);
        registers.write16(0x19C, depth);
        registers.write16(0x1C8, depth);
        shadow[0x10] = params[0x10];
        registers.write_slew(0x180, gm2_p17_curve[params[0x11]]);
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
    }
    if (changed(0x11)) {
        registers.write_slew(0x180, gm2_p17_curve[params[0x11]]);
        shadow[0x11] = params[0x11];
    }

    // Always refreshed: the drive and the chorus level carry the block's control offsets, which
    // are zero here for the same reason they are in every other handler.
    gm2_drive_pair();
    shadow[5] = params[5];
    gm2_chorus_level();
    shadow[0x12] = params[0x12];
}

/// The drive pair, `0xF1` and `0x125`. Which second curve it uses turns on the OD type, and the
/// test is inverted against the OD / OD2 chain that shares the tables: alternate unless type is 1.
void InsertionEffect::Impl::gm2_drive_pair()
{
    const auto v = static_cast<std::size_t>(
        std::clamp<int>(static_cast<std::int8_t>(shadow[0x18]) + static_cast<std::int8_t>(params[5]),
                        0,
                        0x7F));
    const std::uint8_t second = params[4] != 1 ? od2_drive_alt[v] : drive_b[v];
    registers.write_pair(0xF1, drive_a[v], 0x125, second);
}

/// The chorus return level, `0x1B8` and `0x1E3`, from parameter 0x12 plus its control offset.
void InsertionEffect::Impl::gm2_chorus_level()
{
    const auto v = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x19]) + static_cast<std::int8_t>(params[0x12]), 0, 0x7F));
    registers.write_slew(0x1B8, level_curve[v]);
    registers.write_slew(0x1E3, level_curve[v]);
}

/// `fx_param_apply_4ab60` @ 0x18004AB60 — GTR Multi 3's twenty parameters.
///
/// The chain is compressor, balance, overdrive, phaser, chorus/delay, and the handler spends the
/// shared curves on its own registers: the same level curve, drive pair, gain triples, amp
/// switches and OD type bank the other types use, plus the compressor's own switch/ratio tables
/// and the delay's tap and level curves. The OD type bank's destinations are `gm3_od_bank_registers`;
/// the tables themselves are the OD / OD2 pair's.
///
/// The drive pair's second curve is chosen **inverted against GTR Multi 2**: alternate when the
/// OD type is 1, the Overdrive curve otherwise. Both the type branch and the always-refreshed
/// tail use that same test.
void InsertionEffect::Impl::apply_guitar_multi_3()
{
    apply_common_tail();

    if (changed_staging(0x13)) {
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x13] = params[0x13];
    }

    // ---- compressor ---------------------------------------------------------------------------
    if (params[0] < 2) {
        gm3_comp_type_latch = params[0];
    } else {
        params[0] = gm3_comp_type_latch;
    }
    if (changed_staging(0)) {
        registers.write_slew(0xDF, gm3_comp_switch_a[params[0]]);
        registers.write_slew(0xE0, gm3_comp_switch_b[params[0]]);
        registers.write_slew(0xC0, gm3_comp_switch_c[params[0]]);
        registers.write16(0xC2, gm3_comp_ratio[params[0]]);
        if (params[0] == 0) {
            registers.write16(0xC6, 0x2000);
            registers.write16(0xD0, gm3_comp_curve_a[params[2]]);
        } else {
            registers.write16(0xD0, 0x8000);
            registers.write16(0xC6, gm3_comp_curve_b[params[2]]);
        }
        shadow[0] = gm3_comp_type_latch;
    }
    if (changed_staging(2)) {
        if (params[0] == 0) {
            registers.write16(0xC6, 0x2000);
            registers.write16(0xD0, gm3_comp_curve_a[params[2]]);
        } else {
            registers.write16(0xD0, 0x8000);
            registers.write16(0xC6, gm3_comp_curve_b[params[2]]);
        }
        shadow[2] = params[2];
    }

    // ---- overdrive switches -------------------------------------------------------------------
    if (params[3] < 2) {
        gm3_od_switch_latch = params[3];
    } else {
        params[3] = gm3_od_switch_latch;
    }
    if (changed_staging(3)) {
        registers.write_slew(0xE6, amp_switch_a[params[3]]);
        registers.write_slew(0xE5, amp_switch_b[params[3]]);
        shadow[3] = gm3_od_switch_latch;
    }
    if (params[7] < 2) {
        gm3_amp_switch_latch = params[7];
    } else {
        params[7] = gm3_amp_switch_latch;
    }
    if (changed_staging(7)) {
        registers.write_slew(0x16B, amp_switch_a[params[7]]);
        registers.write_slew(0x16A, amp_switch_b[params[7]]);
        shadow[7] = gm3_amp_switch_latch;
    }

    // ---- overdrive type -------------------------------------------------------------------------
    if (params[4] < 2) {
        gm3_od_type_latch = params[4];
    } else {
        params[4] = gm3_od_type_latch;
    }
    if (changed_staging(4)) {
        registers.write_slew(0x16E, 0);
        registers.write_slew(0x16D, 0);
        registers.write_index_byte(0x66, 0);
        registers.write_index_byte(0x65, 0);
        for (std::size_t i = 0; i < gm3_od_bank_registers.size(); ++i) {
            registers.write_index_byte(gm3_od_bank_registers[i], od2_bank[i][gm3_od_type_latch]);
        }
        gm3_drive_pair();
        registers.write_index_byte(0x66, amp_switch_a[params[3]]);
        registers.write_index_byte(0x65, amp_switch_b[params[3]]);
        registers.write_slew(0x16E, amp_switch_a[params[0x0A]]);
        registers.write_slew(0x16D, amp_switch_b[params[0x0A]]);
        shadow[4] = gm3_od_type_latch;
    }

    // ---- phaser: the chorus-type bank and the two gain triples ----------------------------------
    if (params[6] < 4) {
        gm3_chorus_type_latch = params[6];
    } else {
        params[6] = gm3_chorus_type_latch;
    }
    if (changed_staging(6)) {
        amp_bank_program(gm3_chorus_bank, gm3_chorus_type_latch, params[7]);
        shadow[6] = gm3_chorus_type_latch;
    }
    if (changed_staging(8)) {
        const std::size_t v = params[8];
        registers.write16(0x12D, low_gain_f[v]);
        registers.write16(0x12B, low_gain_d[v]);
        registers.write16(0x12F, low_gain_h[v]);
        shadow[8] = params[8];
    }
    if (changed_staging(9)) {
        const std::size_t v = params[9];
        registers.write_slew(0x139, 0);
        registers.write16(0x133, high_gain_f[v]);
        registers.write16(0x131, high_gain_d[v]);
        registers.write16(0x135, high_gain_h[v]);
        shadow[9] = params[9];
        registers.write_slew(0x139, 0x7F);
    }

    // ---- chorus ---------------------------------------------------------------------------------
    if (params[0x0A] < 2) {
        gm3_chorus_switch_latch = params[0x0A];
    } else {
        params[0x0A] = gm3_chorus_switch_latch;
    }
    if (changed_staging(0x0A)) {
        registers.write_slew(0x16E, amp_switch_a[params[0x0A]]);
        registers.write_slew(0x16D, amp_switch_b[params[0x0A]]);
        shadow[0x0A] = gm3_chorus_switch_latch;
    }

    // ---- delay ----------------------------------------------------------------------------------
    if (params[0x0B] < 2) {
        gm3_delay_switch_latch = params[0x0B];
    } else {
        params[0x0B] = gm3_delay_switch_latch;
    }
    if (changed_staging(0x0B)) {
        registers.write_slew(0x1AC, 0);
        registers.write_slew(0x1D7, 0);
        registers.write_slew(0x177, 0);
        for (const int index : {0xF4, 0x10D, 0x139}) {
            registers.write_index_byte(index, amp_switch_a[params[0x0B]]);
        }
        for (const int index : {0x10C, 0x12E, 0x138}) {
            registers.write_index_byte(index, amp_switch_b[params[0x0B]]);
        }
        shadow[0x0B] = gm3_delay_switch_latch;
        registers.write_slew(0x177, gm2_p17_curve[params[0x0E]]);
        registers.write_slew(0x1AC, level_curve[params[0x0F]]);
        registers.write_slew(0x1D7, level_curve[params[0x0F]]);
    }
    if (changed_staging(0x0C)) {
        registers.write16(0x181, gm2_p15_curve[params[0x0C]]);
        shadow[0x0C] = params[0x0C];
    }
    if (changed_staging(0x0D)) {
        registers.write_slew(0x1AC, 0);
        registers.write_slew(0x1D7, 0);
        registers.write_slew(0x177, 0);
        const auto depth = static_cast<std::uint16_t>(chorus_depth[params[0x0D]] >> 4);
        registers.write16(0x190, depth);
        registers.write16(0x1BC, depth);
        shadow[0x0D] = params[0x0D];
        registers.write_slew(0x177, gm2_p17_curve[params[0x0E]]);
        registers.write_slew(0x1AC, level_curve[params[0x0F]]);
        registers.write_slew(0x1D7, level_curve[params[0x0F]]);
    }
    if (changed_staging(0x0E)) {
        registers.write_slew(0x177, gm2_p17_curve[params[0x0E]]);
        shadow[0x0E] = params[0x0E];
    }
    if (changed_staging(0x0F)) {
        registers.write_slew(0x1AC, level_curve[params[0x0F]]);
        registers.write_slew(0x1D7, level_curve[params[0x0F]]);
        shadow[0x0F] = params[0x0F];
    }
    if (changed_staging(0x10)) {
        registers.write_slew(0x1E9, 0);
        registers.write_slew(0x1EB, 0);
        registers.write_slew(0x1D8, 0);
        shadow[0x10] = params[0x10];
        gm3_delay_read_index = gm3_delay_tap[params[0x10]] + 0x4000;
        registers.write_slew(0x1D8, gm3_delay_level[params[0x11]]);
        registers.write_slew(0x1E9, level_curve[params[0x12]]);
        registers.write_slew(0x1EB, level_curve[params[0x12]]);
    }
    if (changed_staging(0x11)) {
        registers.write_slew(0x1D8, gm3_delay_level[params[0x11]]);
        shadow[0x11] = params[0x11];
    }
    if (changed_staging(0x12)) {
        registers.write_slew(0x1E9, level_curve[params[0x12]]);
        registers.write_slew(0x1EB, level_curve[params[0x12]]);
        shadow[0x12] = params[0x12];
    }

    // Always refreshed: the compressor makeup and the drive pair carry the block's control
    // offsets, which are zero here for the same reason they are in every other handler.
    const auto v = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x18]) + static_cast<std::int8_t>(params[1]), 0, 0x7F));
    registers.write_slew(0x8D, level_curve[v]);
    registers.write_slew(0x8E, level_curve[v]);
    shadow[1] = params[1];
    gm3_drive_pair();
    shadow[5] = params[5];
}

/// The drive pair, `0xFA` and `0x12A`. The second curve's test is inverted against GTR Multi 2:
/// alternate when the OD type is 1, the Overdrive curve otherwise.
void InsertionEffect::Impl::gm3_drive_pair()
{
    const auto v = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x19]) + static_cast<std::int8_t>(params[5]), 0, 0x7F));
    const std::uint8_t second = params[4] == 1 ? od2_drive_alt[v] : drive_b[v];
    registers.write_pair(0xFA, drive_a[v], 0x12A, second);
}

/// `fx_param_apply_41c90` @ 0x180041C90 — Auto Wah's parameters.
///
/// The compressor type switch (parameter 0) and its curve (parameter 3) are the same tables and
/// the same 0x11C/0x123 register pair the multis use; the mode (parameter 6) latches to 0/1 and
/// programs three two-entry tables. The gain triples, level, pan and the tail's rotary-speed
/// curve are all shared. The tail's two sums carry the block's control offsets, zero here.
void InsertionEffect::Impl::apply_auto_wah()
{
    apply_common_tail();

    if (changed(0x10)) {
        const std::size_t v = params[0x10];
        registers.write16(0x137, low_gain_f[v]);
        registers.write16(0x135, low_gain_d[v]);
        registers.write16(0x139, low_gain_h[v]);
        shadow[0x10] = params[0x10];
    }
    if (changed(0x11)) {
        registers.write_slew(0x80, 0);
        registers.write_slew(0x1F0, 0);
        const std::size_t v = params[0x11];
        registers.write16(0x13D, high_gain_f[v]);
        registers.write16(0x13B, high_gain_d[v]);
        registers.write16(0x13F, high_gain_h[v]);
        shadow[0x11] = params[0x11];
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
    }
    if (changed(0x13)) {
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x13] = params[0x13];
    }

    // ---- compressor type ----------------------------------------------------------------------
    if (params[0] < 2) {
        aw_type_latch = params[0];
    } else {
        params[0] = aw_type_latch;
    }
    if (changed(0)) {
        registers.write_slew(0x134, gm3_comp_switch_a[params[0]]);
        registers.write_slew(0x133, gm3_comp_switch_b[params[0]]);
        registers.write_slew(0x116, gm3_comp_switch_c[params[0]]);
        registers.write16(0x118, gm3_comp_ratio[params[0]]);
        if (params[0] == 0) {
            registers.write16(0x11C, 0x2000);
            registers.write16(0x123, gm3_comp_curve_a[params[3]]);
        } else {
            registers.write16(0x123, 0x8000);
            registers.write16(0x11C, gm3_comp_curve_b[params[3]]);
        }
        shadow[0] = aw_type_latch;
    }
    if (changed(1)) {
        registers.write_index_byte(0x2B, level_curve[params[1]]);
        shadow[1] = params[1];
    }
    if (changed(3)) {
        if (params[0] == 0) {
            registers.write16(0x11C, 0x2000);
            registers.write16(0x123, gm3_comp_curve_a[params[3]]);
        } else {
            registers.write16(0x123, 0x8000);
            registers.write16(0x11C, gm3_comp_curve_b[params[3]]);
        }
        shadow[3] = params[3];
    }
    if (changed(5)) {
        registers.write16(0x9B, chorus_depth[params[5]]);
        shadow[5] = params[5];
    }

    // ---- mode ---------------------------------------------------------------------------------
    if (params[6] < 2) {
        aw_mode_latch = params[6];
    } else {
        params[6] = aw_mode_latch;
    }
    if (changed(6)) {
        registers.write_index_byte(0x63, aw_mode_switch[params[6]]);
        registers.write16(0xE1, aw_mode_curve[params[6]]);
        registers.write_index_byte(0x60, aw_mode_byte[params[6]]);
        shadow[6] = aw_mode_latch;
    }
    if (changed(0x12)) {
        registers.write_slew(0x143, pan_left[params[0x12]]);
        registers.write_slew(0x144, pan_right[params[0x12]]);
        shadow[0x12] = params[0x12];
    }

    // Always refreshed: the wah level and the LFO rate carry the block's control offsets.
    const auto level = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x18]) + static_cast<std::int8_t>(params[2]), 0, 0x7F));
    registers.write_slew(0xDE, level_curve[level]);
    registers.write_slew(0xDF, level_curve[level]);
    shadow[2] = params[2];
    const auto rate = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x19]) + static_cast<std::int8_t>(params[4]), 0, 0x7F));
    registers.write16(0x94, rotary_speed[rate]);
    shadow[4] = params[4];
}

/// `fx_param_apply_48b40` @ 0x180048B40 — Gate Reverb's parameters.
///
/// The gain triples program two register sets each (the diffuse sums run per channel). The type
/// (parameter 0, latched 0–3) programs a 24-register bank from a per-type byte table; parameter 1
/// sets the first tap from the LPF curve and parameter 2 the 24 character taps (+0x2000). The
/// tail's p16 pair and level carry the block's control offsets, zero here.
void InsertionEffect::Impl::apply_gate_reverb()
{
    apply_common_tail();

    if (changed(0x10)) {
        const std::size_t v = params[0x10];
        registers.write16(0x18D, low_gain_f[v]);
        registers.write16(0x18B, low_gain_d[v]);
        registers.write16(0x18F, low_gain_h[v]);
        registers.write16(0x19F, low_gain_f[v]);
        registers.write16(0x19D, low_gain_d[v]);
        registers.write16(0x1A1, low_gain_h[v]);
        shadow[0x10] = params[0x10];
    }
    if (changed(0x11)) {
        registers.write_slew(0x199, 0);
        registers.write_slew(0x1AB, 0);
        const std::size_t v = params[0x11];
        registers.write16(0x193, high_gain_f[v]);
        registers.write16(0x191, high_gain_d[v]);
        registers.write16(0x195, high_gain_h[v]);
        registers.write16(0x1A5, high_gain_f[v]);
        registers.write16(0x1A3, high_gain_d[v]);
        registers.write16(0x1A7, high_gain_h[v]);
        shadow[0x11] = params[0x11];
        registers.write_slew(0x199, 0x20);
        registers.write_slew(0x1AB, 0x20);
    }

    // ---- type: the 24-register bank -----------------------------------------------------------
    if (params[0] < 4) {
        gr_type_latch = params[0];
    } else {
        params[0] = gr_type_latch;
    }
    if (changed(0)) {
        registers.write_slew(0x12F, 0);
        registers.write_slew(0x187, 0);
        for (std::size_t i = 0; i < gr_bank_regs.size(); ++i) {
            // The bank stores 0x80-based register numbers; write_index_byte takes a 0-based index
            // (the module's `fx_reg_write(*puVar15 - 0x80, …)`).
            registers.write_index_byte(gr_bank_regs[i] - 0x80, gr_type_bytes[params[0]][i]);
        }
        shadow[0] = gr_type_latch;
    }

    // ---- taps ---------------------------------------------------------------------------------
    if (changed(1)) {
        registers.write_slew(0xAA, 0);
        shadow[1] = params[1];
        gate_taps[0] = rev_lpf_curve[params[1]];
        registers.write_slew(0xAA, 0x7F);
    }
    if (changed(2)) {
        registers.write_slew(0x12C, 0);
        registers.write_slew(0x184, 0);
        shadow[2] = params[2];
        for (std::size_t i = 0; i < 24; ++i) {
            gate_taps[1 + i] = gr_tap_tables[i][params[2]] + 0x2000;
        }
        registers.write_slew(0x12C, 0x20);
        registers.write_slew(0x184, 0x20);
    }

    // Always refreshed: the p16 pair and the level carry the block's control offsets.
    const auto p16 = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x18]) + static_cast<std::int8_t>(params[0x0F]), 0, 0x7F));
    registers.write_slew(0x12F, rev_p16_a[p16]);
    registers.write_slew(0x187, rev_p16_a[p16]);
    registers.write_slew(0x12E, rev_p16_b[p16]);
    registers.write_slew(0x186, rev_p16_b[p16]);
    shadow[0x0F] = params[0x0F];
    const auto level = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x19]) + static_cast<std::int8_t>(params[0x13]), 0, 0x7F));
    registers.write_slew(0x80, level_curve[level]);
    registers.write_slew(0x1F0, level_curve[level]);
    shadow[0x13] = params[0x13];
}

/// `fx_param_apply_46640` @ 0x180046640 — Compressor's parameters.
///
/// The gain triples, the GM2 p0/p1 curves, pan and level are shared; the type (parameter 2,
/// latched 0–3) selects from two four-entry byte tables. The tail's pan and level carry the
/// block's control offsets, zero here.
void InsertionEffect::Impl::apply_compressor()
{
    apply_common_tail();

    if (changed(0x10)) {
        const std::size_t v = params[0x10];
        registers.write16(0xDC, low_gain_f[v]);
        registers.write16(0xDA, low_gain_d[v]);
        registers.write16(0xDE, low_gain_h[v]);
        shadow[0x10] = params[0x10];
    }
    if (changed(0x11)) {
        registers.write_slew(0xEB, 0);
        registers.write_slew(0xEC, 0);
        const std::size_t v = params[0x11];
        registers.write16(0xE2, high_gain_f[v]);
        registers.write16(0xE0, high_gain_d[v]);
        registers.write16(0xE4, high_gain_h[v]);
        shadow[0x11] = params[0x11];
        registers.write_slew(0xEB, 0x20);
        registers.write_slew(0xEC, 0x20);
    }
    if (changed(0)) {
        registers.write16(0xB6, gm2_p0_curve[params[0]]);
        shadow[0] = params[0];
    }
    if (changed(1)) {
        registers.write16(0xA6, gm2_p1_curve[params[1]]);
        registers.write16(0xCC, gm2_p1_curve[params[1]]);
        shadow[1] = params[1];
    }
    if (params[2] < 4) {
        comp_type_latch = params[2];
    } else {
        params[2] = comp_type_latch;
    }
    if (changed(2)) {
        registers.write_slew(0xD3, comp_curve_a[params[2]]);
        registers.write_slew(0xD6, comp_curve_b[params[2]]);
        shadow[2] = comp_type_latch;
    }

    // Always refreshed: the pan and the level carry the block's control offsets.
    const auto pan = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x18]) + static_cast<std::int8_t>(params[0x12]), 0, 0x7F));
    registers.write_slew(0xE8, pan_left[pan]);
    registers.write_slew(0xE9, pan_right[pan]);
    shadow[0x12] = params[0x12];
    const auto level = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x19]) + static_cast<std::int8_t>(params[0x13]), 0, 0x7F));
    registers.write_slew(0x80, level_curve[level]);
    registers.write_slew(0x1F0, level_curve[level]);
    shadow[0x13] = params[0x13];
}

/// `fx_param_apply_53d90` @ 0x180053D90 — Phaser's parameters.
///
/// The gain triples program two register sets each (the chains run per channel); depth, the
/// delay-level curve, level and rotary speed are shared. The tail's rate and depth carry the
/// block's control offsets, zero here.
void InsertionEffect::Impl::apply_phaser()
{
    apply_common_tail();

    if (changed(2)) {
        registers.write16(0xB0, chorus_depth[params[2]]);
        shadow[2] = params[2];
    }
    if (changed(3)) {
        registers.write_slew(0x8C, gm3_delay_level[params[3]]);
        registers.write_slew(0x9B, gm3_delay_level[params[3]]);
        shadow[3] = params[3];
    }
    if (changed(4)) {
        registers.write_slew(0x119, level_curve[params[4]]);
        registers.write_slew(0x12F, level_curve[params[4]]);
        shadow[4] = params[4];
    }
    if (changed(0x10)) {
        const std::size_t v = params[0x10];
        registers.write16(0x11C, low_gain_f[v]);
        registers.write16(0x11E, low_gain_d[v]);
        registers.write16(0x120, low_gain_h[v]);
        registers.write16(0x132, low_gain_f[v]);
        registers.write16(0x134, low_gain_d[v]);
        registers.write16(0x136, low_gain_h[v]);
        shadow[0x10] = params[0x10];
    }
    if (changed(0x11)) {
        registers.write_slew(0x80, 0);
        registers.write_slew(0x1F0, 0);
        const std::size_t v = params[0x11];
        registers.write16(0x124, high_gain_f[v]);
        registers.write16(0x122, high_gain_d[v]);
        registers.write16(0x126, high_gain_h[v]);
        registers.write16(0x13A, high_gain_f[v]);
        registers.write16(0x138, high_gain_d[v]);
        registers.write16(0x13C, high_gain_h[v]);
        shadow[0x11] = params[0x11];
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
    }
    if (changed(0x13)) {
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x13] = params[0x13];
    }

    // Always refreshed: the rate and the depth carry the block's control offsets.
    const auto rate = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x18]) + static_cast<std::int8_t>(params[0]), 0, 0x7F));
    registers.write16(0xB5, ph_rate_curve[rate]);
    registers.write_slew(0xB4, ph_depth_curve[rate]);
    shadow[0] = params[0];
    const auto speed = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x19]) + static_cast<std::int8_t>(params[1]), 0, 0x7F));
    registers.write16(0xA9, rotary_speed[speed]);
    shadow[1] = params[1];
}

/// `fx_param_apply_5b230` @ 0x18005B230 — Tremolo Chrs's parameters. All curves are shared.
void InsertionEffect::Impl::apply_tremolo_chorus()
{
    apply_common_tail();

    if (changed(0x10)) {
        const std::size_t v = params[0x10];
        registers.write16(0x154, low_gain_f[v]);
        registers.write16(0x152, low_gain_d[v]);
        registers.write16(0x156, low_gain_h[v]);
        registers.write16(0x17A, low_gain_f[v]);
        registers.write16(0x178, low_gain_d[v]);
        registers.write16(0x17C, low_gain_h[v]);
        shadow[0x10] = params[0x10];
    }
    if (changed(0x11)) {
        registers.write_slew(0x80, 0);
        registers.write_slew(0x1F0, 0);
        const std::size_t v = params[0x11];
        registers.write16(0x15A, high_gain_f[v]);
        registers.write16(0x158, high_gain_d[v]);
        registers.write16(0x15C, high_gain_h[v]);
        registers.write16(0x180, high_gain_f[v]);
        registers.write16(0x17E, high_gain_d[v]);
        registers.write16(0x182, high_gain_h[v]);
        shadow[0x11] = params[0x11];
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
    }
    if (changed(0x13)) {
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x13] = params[0x13];
    }
    if (changed(0)) {
        registers.write_slew(0x14E, 0);
        registers.write_slew(0x174, 0);
        const std::size_t v = params[0];
        registers.write16(0xA1, rev_lpf_curve[v]);
        registers.write16(0xA6, rev_lpf_curve[v]);
        registers.write16(0xCA, rev_lpf_curve[v]);
        registers.write16(0xCF, rev_lpf_curve[v]);
        shadow[0] = params[0];
        registers.write_slew(0x14E, 0x20);
        registers.write_slew(0x174, 0x20);
    }
    if (changed(1)) {
        registers.write16(0x9C, rotary_speed[params[1]]);
        shadow[1] = params[1];
    }
    if (changed(2)) {
        registers.write_slew(0x14E, 0);
        registers.write_slew(0x174, 0);
        const auto depth = static_cast<std::uint16_t>(chorus_depth[params[2]] >> 4);
        registers.write16(0xA3, depth);
        registers.write16(0xCC, depth);
        registers.write16(0xF5, depth);
        registers.write16(0x11C, depth);
        shadow[2] = params[2];
        registers.write_slew(0x14E, 0x20);
        registers.write_slew(0x174, 0x20);
    }
    if (changed(3)) {
        registers.write16(0x163, space_d_p3[params[3]]);
        shadow[3] = params[3];
    }
    if (changed(5)) {
        const std::size_t v = params[5];
        registers.write_slew(0x144, level_curve[v]);
        registers.write_slew(0x16A, level_curve[v]);
        registers.write_slew(0x146, rotary_spread[v]);
        registers.write_slew(0x16C, rotary_spread[v]);
        shadow[5] = params[5];
    }

    // Always refreshed: the rate and the p16 pair carry the block's control offsets.
    const auto rate = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x18]) + static_cast<std::int8_t>(params[4]), 0, 0x7F));
    registers.write16(0x13D, rotary_speed[rate]);
    shadow[4] = params[4];
    const auto p16 = static_cast<std::size_t>(std::clamp<int>(
        static_cast<std::int8_t>(shadow[0x19]) + static_cast<std::int8_t>(params[0x0F]), 0, 0x7F));
    registers.write_slew(0x151, rev_p16_a[p16]);
    registers.write_slew(0x177, rev_p16_a[p16]);
    registers.write_slew(0x150, rev_p16_b[p16]);
    registers.write_slew(0x176, rev_p16_b[p16]);
    shadow[0x0F] = params[0x0F];
}

void InsertionEffect::Impl::apply_overdrive()
{
    apply_common_tail();

    // Tone shelves, 16-bit filter coefficients from the gain curves.
    if (changed(0x10)) {
        const std::size_t v = params[0x10];
        registers.write16(0x10F, low_gain_f[v]);
        registers.write16(0x10D, low_gain_d[v]);
        registers.write16(0x111, low_gain_h[v]);
        shadow[0x10] = params[0x10];
    }
    if (changed(0x11)) {
        registers.write_slew(0x80, 0);
        registers.write_slew(0x1F0, 0);
        const std::size_t v = params[0x11];
        registers.write16(0x115, high_gain_f[v]);
        registers.write16(0x113, high_gain_d[v]);
        registers.write16(0x117, high_gain_h[v]);
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x11] = params[0x11];
    }
    if (changed(0x13)) {
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x13] = params[0x13];
    }

    // Amp simulator switch (0/1, latched) and amp type (0–3, latched).
    if (params[2] < 2) {
        amp_switch_latch = params[2];
    } else {
        params[2] = amp_switch_latch;
    }
    if (changed(2)) {
        registers.write_slew(0x10C, amp_switch_a[amp_switch_latch]);
        registers.write_slew(0x10B, amp_switch_b[amp_switch_latch]);
        shadow[2] = amp_switch_latch;
    }
    if (params[1] < 4) {
        amp_type_latch = params[1];
    } else {
        params[1] = amp_type_latch;
    }
    if (changed(1)) {
        amp_bank_program(amp_bank_registers, amp_type_latch, amp_switch_latch);
        shadow[1] = amp_type_latch;
    }

    // Drive and pan, always refreshed — in the engine the EFX control offsets ride in here, which
    // is why these two run even in the control-only mode. Control sources are not modulated yet,
    // so the offsets are zero.
    const auto drive = static_cast<std::size_t>(std::clamp<int>(params[0], 0, 0x7F));
    registers.write_pair(0xA5, drive_a[drive], 0xD9, drive_b[drive]);
    latch_dea0 = params[0];
    shadow[0] = params[0];
    const auto pan = static_cast<std::size_t>(std::clamp<int>(params[0x12], 0, 0x7F));
    registers.write_slew(0x11B, pan_left[pan]);
    registers.write_slew(0x11C, pan_right[pan]);
    shadow[0x12] = params[0x12];
}

/// `chorus_load_algo_regs` @ 0x180005860, programming the amp-simulator register bank.
void InsertionEffect::Impl::amp_bank_program(
    const std::array<std::uint16_t, amp_bank_register_count>& bank,
    std::uint8_t type,
    std::uint8_t simulator)
{
    if (type >= 4) {
        return;
    }
    const std::uint8_t sw = std::min<std::uint8_t>(simulator, 1);
    const auto& r = bank;
    const auto value = [this, type](int table) {
        return amp_bank_values[static_cast<std::size_t>(table)][type];
    };
    const auto low_byte = [this, type](int table) {
        return static_cast<std::uint8_t>(
            amp_bank_values[static_cast<std::size_t>(table)][type] & 0xFF);
    };

    registers.write_slew(r[0], 0);
    registers.write16(r[0x11], value(0));
    registers.write16(r[0x10], value(1));
    registers.write16(r[0xF], value(2));
    registers.write16(r[0xE], value(2));
    registers.write_slew(r[0xD], low_byte(3));
    registers.write_slew(r[0x12], low_byte(4));
    registers.write16(r[0xC], value(5));
    registers.write16(r[0xB], value(6));
    registers.write16(r[10], value(7));
    registers.write16(r[9], value(8));
    registers.write16(r[8], value(9));
    registers.write16(r[7], value(10));
    registers.write16(r[6], value(10));
    registers.write_slew(r[5], low_byte(11));
    registers.write16(r[4], value(12));
    registers.write16(r[3], value(13));
    registers.write16(r[2], value(14));
    registers.write_slew(r[0], amp_switch_a[sw]);
    registers.write_slew(r[1], amp_switch_b[sw]);
}

/// `reverb_load_algo_regs` @ 0x1800053E0. Frequency selects a coefficient table and a byte pair;
/// gain and Q select a five-byte row inside it; the row's fifth byte holds four flags, one per
/// register group, that set the wide-scale bit. Each of the first four bytes is written twice —
/// once merging the value alone, once with its flag — which is the engine's own order and matters
/// because the second write reads the mirror the first one left.
void InsertionEffect::Impl::bank_load(
    const std::array<std::uint16_t, bank_register_count>& bank,
    std::uint8_t frequency,
    std::uint8_t q,
    std::uint8_t gain)
{
    registers.write_slew(bank[6], 0);

    const int clamped_q =
        static_cast<std::int8_t>(q) < 0 ? 0 : std::min<int>(static_cast<std::int8_t>(q), 4);
    // Gain is a window, not a scale: everything below 0x34 is the bottom of the table, 0x34-0x4C
    // maps straight through, and everything above pins to the top row.
    const int mapped_gain = gain < 0x34 ? 0 : (gain < 0x4D ? gain - 0x34 : 0x18);

    const std::size_t selector = static_cast<std::size_t>(frequency >> 3);
    const std::vector<std::uint8_t>& table =
        bank_tables[selector < bank_tables.size() ? selector : bank_default_table];
    const std::size_t pair = selector * 2;
    const std::uint8_t pair_value = bank_pairs[pair];
    const bool pair_flag = (bank_pairs[pair + 1] >> 7) != 0;

    const std::size_t row =
        static_cast<std::size_t>(((mapped_gain * 5) + clamped_q) * bank_row_bytes);
    if (row + 4 >= table.size()) {
        return;
    }
    const std::uint8_t flags = table[row + 4];
    const auto flag = [flags](int k) { return ((flags >> (7 - k)) & 1) != 0; };

    registers.write_slew(bank[2], pair_value);
    registers.write_flagged(bank[2], pair_value, pair_flag);

    registers.write_slew(bank[0], table[row]);
    registers.write_slew(bank[1], table[row]);
    registers.write_flagged(bank[0], table[row], flag(0));
    registers.write_flagged(bank[1], table[row], flag(0));

    registers.write_slew(bank[3], table[row + 1]);
    registers.write_slew(bank[4], table[row + 1]);
    registers.write_flagged(bank[3], table[row + 1], flag(1));
    registers.write_flagged(bank[4], table[row + 1], flag(1));

    registers.write_slew(bank[5], table[row + 2]);
    registers.write_flagged(bank[5], table[row + 2], flag(2));

    registers.write_flagged(bank[6], 0, flag(3));
    registers.write_slew(bank[6], table[row + 3]);
    registers.write_flagged(bank[6], table[row + 3], flag(3));
}

/// `fx_param_apply_48680`, the stereo EQ handler — the two shelving bands and the level.
///
/// **The two mid bands are not applied here.** They are programmed by a four-argument bank loader
/// (`reverb_load_algo_regs`) that unpacks a per-band coefficient table by frequency and Q, and it
/// is not transcribed yet. Editing `40 03 07`-`40 03 0C` therefore does nothing in this engine,
/// where the shelves and the level respond. The block's *default* state is unaffected — the
/// per-type preset fill programs all 384 registers correctly on selection, verified against the
/// live engine — so a file that selects the EQ and leaves it alone renders exactly right.
void InsertionEffect::Impl::apply_stereo_eq()
{
    apply_common_tail();

    // Low shelf: parameter 0 picks the frequency, latched to 0/1, and 1 is the gain. Both channels
    // are programmed from the same pair.
    if (params[0] < 2) {
        eq_freq_latch[0] = params[0];
    } else {
        params[0] = eq_freq_latch[0];
    }
    if (changed(0) || changed(1)) {
        const std::size_t g = params[1];
        const bool alternate = eq_freq_latch[0] != 0;
        const std::uint16_t f = alternate ? eq_low_alt_f[g] : low_gain_f[g];
        const std::uint16_t d = alternate ? eq_low_alt_d[g] : low_gain_d[g];
        const std::uint16_t h = alternate ? eq_low_alt_h[g] : low_gain_h[g];
        for (const int base : {0x8D, 0xC2}) {
            registers.write16(base, f);
            registers.write16(base + 2, d);
            registers.write16(base + 4, h);
        }
        shadow[0] = eq_freq_latch[0];
        shadow[1] = params[1];
    }

    // High shelf: parameter 2 the frequency, 3 the gain, bracketed by its two mute registers.
    if (params[2] < 2) {
        eq_freq_latch[1] = params[2];
    } else {
        params[2] = eq_freq_latch[1];
    }
    if (changed(2) || changed(3)) {
        registers.write_slew(0xBB, 0);
        registers.write_slew(0xF0, 0);
        const std::size_t g = params[3];
        const bool alternate = eq_freq_latch[1] != 0;
        const std::uint16_t f = alternate ? eq_high_alt_f[g] : high_gain_f[g];
        const std::uint16_t d = alternate ? eq_high_alt_d[g] : high_gain_d[g];
        const std::uint16_t h = alternate ? eq_high_alt_h[g] : high_gain_h[g];
        for (const int base : {0x95, 0xCA}) {
            registers.write16(base, f);
            registers.write16(base + 2, d);
            registers.write16(base + 4, h);
        }
        registers.write_slew(0xBB, 0x20);
        registers.write_slew(0xF0, 0x20);
        shadow[2] = eq_freq_latch[1];
        shadow[3] = params[3];
    }

    // The two mid bands. Each is programmed twice, once per channel, and the first of the pair
    // takes the latched Q while the second takes the raw byte — the engine's own asymmetry, and
    // it only shows when the Q byte is out of range.
    for (int band = 0; band < 2; ++band) {
        const int frequency_param = band == 0 ? 4 : 7;
        const int q_param = band == 0 ? 5 : 8;
        const int gain_param = band == 0 ? 6 : 9;
        auto& latch = eq_q_latch[static_cast<std::size_t>(band)];
        if (params[static_cast<std::size_t>(q_param)] < 5) {
            latch = params[static_cast<std::size_t>(q_param)];
        } else {
            params[static_cast<std::size_t>(q_param)] = latch;
        }
        if (!changed(frequency_param) && !changed(q_param) && !changed(gain_param)) {
            continue;
        }
        const std::uint8_t frequency = params[static_cast<std::size_t>(frequency_param)];
        const std::uint8_t gain = params[static_cast<std::size_t>(gain_param)];
        bank_load(eq_mid_registers[static_cast<std::size_t>(band * 2)], frequency, latch, gain);
        bank_load(eq_mid_registers[static_cast<std::size_t>((band * 2) + 1)],
                  frequency,
                  params[static_cast<std::size_t>(q_param)],
                  gain);
        shadow[static_cast<std::size_t>(frequency_param)] = frequency;
        shadow[static_cast<std::size_t>(q_param)] = latch;
        shadow[static_cast<std::size_t>(gain_param)] = gain;
    }

    const auto level = static_cast<std::size_t>(std::clamp<int>(params[0x13], 0, 0x7F));
    registers.write_slew(0x80, level_curve[level]);
    registers.write_slew(0x1F0, level_curve[level]);
    shadow[0x13] = params[0x13];
}

/// `fx_param_apply_57bc0`, the Rotary handler. Parameters 0/1 are the two rotors' slow and fast
/// speeds and 4/5 their fast counterparts; 10 selects which pair is live, so the *speed switch*
/// picks between two stored rates rather than sweeping one.
void InsertionEffect::Impl::apply_rotary(bool on_select)
{
    // Selecting the type poisons these two shadow bytes rather than leaving them at the defaults
    // just copied in, which is what makes both rotor rates re-apply on a fresh selection even
    // when the new defaults happen to match the latched values.
    if (on_select) {
        shadow[2] = 0xFF;
        shadow[6] = 0xFF;
    }

    apply_common_tail();

    if (changed(0x10)) {
        const std::size_t v = params[0x10];
        for (const int base : {0x17C, 0x195}) {
            registers.write16(base, low_gain_f[v]);
            registers.write16(base + 2, low_gain_d[v]);
            registers.write16(base + 4, low_gain_h[v]);
        }
        shadow[0x10] = params[0x10];
    }
    if (changed(0x11)) {
        registers.write_slew(0x18A, 0);
        registers.write_slew(0x1A3, 0);
        const std::size_t v = params[0x11];
        registers.write16(0x184, high_gain_f[v]);
        registers.write16(0x182, high_gain_d[v]);
        registers.write16(0x186, high_gain_h[v]);
        registers.write16(0x19D, high_gain_f[v]);
        registers.write16(0x19B, high_gain_d[v]);
        registers.write16(0x19F, high_gain_h[v]);
        registers.write_slew(0x18A, 0x20);
        registers.write_slew(0x1A3, 0x20);
        shadow[0x11] = params[0x11];
    }

    // The two rotors' rate registers and their depths.
    if (changed(2)) {
        registers.write16(0x139, rotary_rate[params[2]]);
        shadow[2] = params[2];
    }
    if (changed(3)) {
        registers.write_slew(0xB2, level_curve[params[3]]);
        shadow[3] = params[3];
    }
    if (changed(6)) {
        registers.write16(0xBE, rotary_rate[params[6]]);
        shadow[6] = params[6];
    }
    if (changed(7)) {
        registers.write_slew(0xA6, level_curve[params[7]]);
        shadow[7] = params[7];
    }
    if (changed(8)) {
        registers.write_slew(0xF1, level_curve[params[8]]);
        registers.write_slew(0x125, level_curve[params[8]]);
        registers.write_slew(0xF2, rotary_spread[params[8]]);
        registers.write_slew(0x126, rotary_spread[params[8]]);
        shadow[8] = params[8];
    }

    // The speed switch, which also runs in the control-only mode. Below the midpoint the slow
    // pair is live, at or above it the fast pair -- and the two rotors take their speed from
    // different parameters, which is why the horn and the drum change over together but not by
    // the same amount.
    const int selected = std::clamp(static_cast<int>(params[10]), 0, 0x7F);
    const std::size_t horn = selected < 0x40 ? params[4] : params[5];
    const std::size_t drum = selected < 0x40 ? params[0] : params[1];
    registers.write16(0xB6, rotary_speed[horn]);
    registers.write16(0xBA, rotary_speed[horn]);
    registers.write16(0x131, rotary_speed[drum]);
    registers.write16(0x135, rotary_speed[drum]);
    shadow[10] = params[10];

    const auto level = static_cast<std::size_t>(std::clamp<int>(params[0x13], 0, 0x7F));
    registers.write_slew(0x80, level_curve[level]);
    registers.write_slew(0x1F0, level_curve[level]);
    shadow[0x13] = params[0x13];
}

/// `fx_param_apply_51be0`, the OD / OD2 handler. Two chains, laid out identically in the GS
/// parameter block: chain one takes params 0/1/2/3 (type, drive, amp type, amp switch) with pan at
/// 0x0F and level at 0x10, chain two takes 5/6/7/8 with pan 0x11 and level 0x12.
void InsertionEffect::Impl::apply_od_od2()
{
    apply_common_tail();

    if (changed(0x13)) {
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x13] = params[0x13];
    }

    // Chain one, then chain two. The OD type is latched to 0/1 and the amp type to 0-3, the same
    // read-back-the-latch clamp the other handlers use.
    od2_chain(0, 0, 1, 0x18);
    od2_chain(1, 5, 6, 0x19);

    // Amp switch and amp type, per chain.
    for (const int chain : {0, 1}) {
        const int switch_param = chain == 0 ? 3 : 8;
        const int type_param = chain == 0 ? 2 : 7;
        auto& switch_latch = od2_amp_switch_latch[static_cast<std::size_t>(chain)];
        auto& type_latch = od2_amp_type_latch[static_cast<std::size_t>(chain)];
        if (params[static_cast<std::size_t>(switch_param)] < 2) {
            switch_latch = params[static_cast<std::size_t>(switch_param)];
        } else {
            params[static_cast<std::size_t>(switch_param)] = switch_latch;
        }
        if (changed(switch_param)) {
            registers.write_slew(chain == 0 ? 0x108 : 0x18A, amp_switch_a[switch_latch]);
            registers.write_slew(chain == 0 ? 0x107 : 0x189, amp_switch_b[switch_latch]);
            shadow[static_cast<std::size_t>(switch_param)] = switch_latch;
        }
        if (params[static_cast<std::size_t>(type_param)] < 4) {
            type_latch = params[static_cast<std::size_t>(type_param)];
        } else {
            params[static_cast<std::size_t>(type_param)] = type_latch;
        }
        if (changed(type_param)) {
            amp_bank_program(chain == 0 ? od2_amp_bank_a : od2_amp_bank_b, type_latch, switch_latch);
            shadow[static_cast<std::size_t>(type_param)] = type_latch;
        }
    }

    // Pan and level, per chain.
    if (changed(0x0F)) {
        registers.write_slew(0x191, pan_left[params[0x0F]]);
        registers.write_slew(0x196, pan_right[params[0x0F]]);
        shadow[0x0F] = params[0x0F];
    }
    if (changed(0x10)) {
        registers.write_slew(0x18E, level_curve[params[0x10]]);
        shadow[0x10] = params[0x10];
    }
    if (changed(0x11)) {
        registers.write_slew(0x192, pan_left[params[0x11]]);
        registers.write_slew(0x197, pan_right[params[0x11]]);
        shadow[0x11] = params[0x11];
    }
    if (changed(0x12)) {
        registers.write_slew(0x18F, level_curve[params[0x12]]);
        shadow[0x12] = params[0x12];
    }

    // The drive pair runs in the control-only mode too, carrying the EFX control offsets -- zero
    // here until control sources are modelled. Which second curve it uses depends on the chain's
    // OD type, and the two chains disagree about which way round that test goes.
    const auto drive_pair = [&](int chain, int drive_param) {
        const auto v = static_cast<std::size_t>(
            std::clamp<int>(params[static_cast<std::size_t>(drive_param)], 0, 0x7F));
        // Which second drive curve the chain uses turns on its OD type -- and the two chains
        // test it opposite ways round: chain one takes the alternate curve when its type is 1,
        // chain two whenever its type is anything but 0.
        const std::uint8_t type = od2_type_latch[static_cast<std::size_t>(chain)];
        const bool alternate = chain == 0 ? type == 1 : type != 0;
        const std::uint8_t second = alternate ? od2_drive_alt[v] : drive_b[v];
        registers.write_pair(chain == 0 ? 0xA1 : 0x123, drive_a[v], chain == 0 ? 0xD5 : 0x157,
                             second);
        shadow[static_cast<std::size_t>(drive_param)] = params[static_cast<std::size_t>(drive_param)];
    };
    drive_pair(0, 1);
    drive_pair(1, 6);
}

/// One chain's OD type: latched to 0/1, and on a change it programs that chain's nineteen-register
/// bank from the shared tables, brackets the change with the chain's mute registers, and refreshes
/// its drive pair and level.
void InsertionEffect::Impl::od2_chain(int chain, int type_param, int drive_param, int)
{
    auto& latch = od2_type_latch[static_cast<std::size_t>(chain)];
    if (params[static_cast<std::size_t>(type_param)] < 2) {
        latch = params[static_cast<std::size_t>(type_param)];
    } else {
        params[static_cast<std::size_t>(type_param)] = latch;
    }
    if (!changed(type_param)) {
        return;
    }

    const int mute_level = chain == 0 ? 0x18E : 0x18F;
    const int mute_bank = chain == 0 ? 0x8A : 0x10C;
    registers.write_slew(mute_level, 0);
    registers.write_slew(mute_bank, 0);

    const auto& bank_registers = chain == 0 ? od2_bank_registers_a : od2_bank_registers_b;
    for (std::size_t i = 0; i < bank_registers.size(); ++i) {
        // These are raw `fx_reg_write` indices, so they carry no 0x80 bias.
        const std::uint8_t value = od2_bank[i][latch];
        registers.write_index_byte(bank_registers[i], value);
    }

    const auto v = static_cast<std::size_t>(
        std::clamp<int>(params[static_cast<std::size_t>(drive_param)], 0, 0x7F));
    const bool alternate = chain == 0 ? latch == 1 : latch != 0;
    const std::uint8_t second = alternate ? od2_drive_alt[v] : drive_b[v];
    registers.write_pair(chain == 0 ? 0xA1 : 0x123, drive_a[v], chain == 0 ? 0xD5 : 0x157, second);
    registers.write_slew(mute_bank, 0x20);
    registers.write_slew(mute_level, level_curve[params[chain == 0 ? 0x10 : 0x12]]);
    shadow[static_cast<std::size_t>(type_param)] = latch;
}

/// `fx_process` @ 0x180056560, the EFX Reverb's apply handler. The 20 GS parameters: 1 is the
/// Character (0–5, latched), 2 the pre-LPF, 3 the time (control-modulated in the engine), 4 the
/// delay feedback, 16 a second control-modulated pair, 17/18 the gain shelves shared with
/// Overdrive's curves, 20 the level.
void InsertionEffect::Impl::apply_efx_reverb()
{
    apply_common_tail();

    if (changed(0x10)) {
        const std::size_t v = params[0x10];
        registers.write16(0x1BA, low_gain_f[v]);
        registers.write16(0x1B8, low_gain_d[v]);
        registers.write16(0x1BC, low_gain_h[v]);
        registers.write16(0x1CA, low_gain_f[v]);
        registers.write16(0x1C8, low_gain_d[v]);
        registers.write16(0x1CC, low_gain_h[v]);
        shadow[0x10] = params[0x10];
    }
    if (changed(0x11)) {
        registers.write_slew(0x80, 0);
        registers.write_slew(0x1F0, 0);
        const std::size_t v = params[0x11];
        registers.write16(0x1C0, high_gain_f[v]);
        registers.write16(0x1BE, high_gain_d[v]);
        registers.write16(0x1C2, high_gain_h[v]);
        registers.write16(0x1D0, high_gain_f[v]);
        registers.write16(0x1CE, high_gain_d[v]);
        registers.write16(0x1D2, high_gain_h[v]);
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x11] = params[0x11];
    }
    if (changed(0x13)) {
        registers.write_slew(0x80, level_curve[params[0x13]]);
        registers.write_slew(0x1F0, level_curve[params[0x13]]);
        shadow[0x13] = params[0x13];
    }

    // The Character, 0–5 and latched — out-of-range writes read back the latch.
    if (params[0] < 6) {
        latch_dea0 = params[0];
    } else {
        params[0] = latch_dea0;
    }
    if (changed(0)) {
        reverb_character_program();
        shadow[0] = latch_dea0;
    }

    if (changed(1)) {
        registers.write_slew(0xB5, 0);
        registers.write_lfo5(0xA9,
                             static_cast<std::uint16_t>(rev_lpf_curve[params[1]] + 0x6000));
        amp_type_latch = params[1];
        registers.write_slew(0xB5, 0x7F);
        // The staircase the lfo5 fields encode slews the pre-delay tap toward this position; the
        // end state is the position itself, which is also the factory seed (curve[0x70]+0x6000).
        reverb_taps[0] = rev_lpf_curve[params[1]] + 0x6000;
        shadow[1] = params[1];
    }
    if (changed(3)) {
        registers.write16(0xF5, 0);
        registers.write16(0x137, 0);
        const std::size_t v = params[3];
        registers.write16(0xF1, rev_feedback_a[v]);
        registers.write16(0x133, rev_feedback_a[v]);
        registers.write16(0xEE, rev_feedback_b[v]);
        registers.write16(0x130, rev_feedback_b[v]);
        const auto tv = static_cast<std::size_t>(std::clamp<int>(params[2], 0, 0x7F));
        registers.write16(0xF5, rev_time_curve[tv]);
        registers.write16(0x137, rev_time_curve[tv]);
        shadow[3] = params[3];
    }

    // The tail runs in the control-only mode too: time and the p16 pair carry the EFX control
    // offsets in the engine, zero here until control sources are modelled.
    const auto tv = static_cast<std::size_t>(std::clamp<int>(params[2], 0, 0x7F));
    registers.write16(0xF5, rev_time_curve[tv]);
    registers.write16(0x137, rev_time_curve[tv]);
    amp_switch_latch = params[2];
    shadow[2] = params[2];
    const auto pv = static_cast<std::size_t>(std::clamp<int>(params[0xF], 0, 0x7F));
    registers.write_slew(0x18C, rev_p16_a[pv]);
    registers.write_slew(0x1B4, rev_p16_a[pv]);
    registers.write_slew(0x18B, rev_p16_b[pv]);
    registers.write_slew(0x1B3, rev_p16_b[pv]);
    shadow[0xF] = params[0xF];
}

/// The Character branch: bank defaults, then the character's own values and tap program over the
/// top. A latch past 5 falls back to the spare tables and pins the character at 3.
void InsertionEffect::Impl::reverb_character_program()
{
    registers.write_slew(0x9F, 0);
    registers.write_slew(0x189, 0);
    registers.write_slew(0x1B1, 0);
    reverb_taps[0] = 0x6001;

    registers.write16(rev_regs16[0], rev_defaults[0]);
    registers.write16(rev_regs16[1], rev_defaults[1]);
    for (int j = 0; j < 17; ++j) {
        registers.write_low(rev_regs8[static_cast<std::size_t>(j)],
                            static_cast<std::uint8_t>(rev_defaults[static_cast<std::size_t>(2 + j)]
                                                      & 0xFF));
    }
    for (int j = 0; j < 32; ++j) {
        reverb_taps[static_cast<std::size_t>(2 + j)] =
            rev_default_taps[static_cast<std::size_t>(j)];
    }

    const std::uint8_t character = latch_dea0;
    const std::uint16_t* taps = rev_fallback_taps.data();
    const std::uint16_t* values = rev_fallback_values.data();
    if (character < 6) {
        taps = rev_char_taps[character].data();
        values = rev_char_values[character].data();
    } else {
        params[0] = 3;
        latch_dea0 = 3;
    }
    registers.write16(rev_regs16[0], values[0]);
    registers.write16(rev_regs16[1], values[1]);
    for (int j = 0; j < 16; ++j) {
        registers.write_low(rev_regs8[static_cast<std::size_t>(j)],
                            static_cast<std::uint8_t>(values[2 + j] & 0xFF));
    }
    for (int j = 0; j < 32; ++j) {
        reverb_taps[static_cast<std::size_t>(2 + j)] = taps[j];
    }

    registers.write_slew(0xB5, 0);
    registers.write_lfo5(0xA9, static_cast<std::uint16_t>(rev_lpf_curve[params[1]] + 0x6000));
    registers.write_slew(0xB5, 0x7F);
    reverb_taps[0] = rev_lpf_curve[params[1]] + 0x6000;
    registers.write_slew(0x9F, static_cast<std::uint8_t>(values[18] & 0xFF));
    registers.write_slew(0x189, 0x20);
    registers.write_slew(0x1B1, 0x20);
}

// ---------------------------------------------------------------------------------------------

InsertionEffect::InsertionEffect(const RomImage& rom) : impl_(std::make_unique<Impl>(rom))
{
    // Power-on. The engine's factory state is the EFX Reverb's: its character-3 tap program and
    // pre-delay sit in `.data`, and the parameter latches hold its defaults — which is what makes
    // a later `01 55` selection leave the gain registers at their preset values. Selecting the
    // reverb against the zeroed latches and then Thru on top reproduces that state exactly
    // (register file verified word-for-word against `scdec efxdump` for Thru, Overdrive and the
    // reverb).
    impl_->registers.set_width_map(impl_->width_maps[0].data());
    impl_->registers.seed_startup();
    impl_->reverb_taps[1] = 4800;
    impl_->select_key(0x0155);
    impl_->select_key(0x0000);
    // The factory parameter latches (shadow) hold the EFX Reverb's defaults, not the Thru params
    // the power-on select just left. Restore them after the selects so the register file and tap
    // program stay as verified, but a fresh type select compares its defaults against the factory
    // latches — which is what keeps GTR Multi 3's type/mode bank branches quiet on select.
    for (const auto& rec : impl_->directory) {
        if (rec.type_key == 0x0155) {
            std::copy(rec.defaults.begin(), rec.defaults.end(), impl_->shadow.begin());
            break;
        }
    }
}

InsertionEffect::~InsertionEffect() = default;
InsertionEffect::InsertionEffect(InsertionEffect&&) noexcept = default;
InsertionEffect& InsertionEffect::operator=(InsertionEffect&&) noexcept = default;

const std::vector<EfxRecord>& InsertionEffect::directory() const
{
    return impl_->directory;
}

void InsertionEffect::select_type(int msb, int lsb)
{
    impl_->staging_select = true;
    impl_->select_key(static_cast<std::uint16_t>(((msb & 0xFF) << 8) | (lsb & 0xFF)));
    impl_->staging_select = false;
}

void InsertionEffect::set_parameter(int address, int value)
{
    const auto byte = static_cast<std::uint8_t>(std::clamp(value, 0, 0x7F));
    int index = -1;
    if (address >= 0x03 && address <= 0x16) {
        index = address - 0x03; // the 20 parameters
    } else if (address >= 0x17 && address <= 0x1A) {
        index = address - 0x17 + 0x14; // sends and the routing byte
    } else if (address >= 0x1B && address <= 0x1E) {
        index = address - 0x1B + 0x1C; // control sources and depths
    }
    if (index < 0) {
        return;
    }
    impl_->params[static_cast<std::size_t>(index)] = byte;
    impl_->apply(false);
}

const EfxRecord& InsertionEffect::current() const
{
    return impl_->directory[static_cast<std::size_t>(impl_->record_index)];
}

bool InsertionEffect::implemented() const
{
    return impl_->processor != Processor::passthrough;
}

// The send ramps convert their u16 targets as `value × 3.0517578e-05 × 2` — target/16384, so a
// full-scale send byte is 16256/16384 ≈ 0.992 on the block's stereo sum (`fx_process_block`, the
// ramp loop ahead of the accumulates, where the source is `out_left + out_right`).
//
// Tapping the *sum* rather than a mono signal is the block's own behaviour and is measurable: in
// the live engine an EFX send scales with the part's pan — centre/hard = 1.1825 against the pan
// table's centre sum of 2×75/127 = 1.1811 — where a part send is pan-independent (1.0000), since
// that one is fed pre-pan. The gain law and the tap are therefore both traced.
//
// What the raw fraction is *not* is a gain in this engine's units. Each network here carries its
// own input constant (`ReverbPresets::send_at_full_scale` and friends), so an engine bus value
// has to be converted per network. The reverb conversion below is measured rather than derived:
// with a level-transparent Thru block in the path, the live engine puts 0.980 of a part send's
// wet on the reverb bus for the same byte, where this engine put 1.144 — so the raw fraction is
// scaled to bring the two into the engine's ratio.
//
// It is a ratio against the part send rather than a constant fitted to render levels, because a
// ratio between two paths through the same network cancels everything the two share. That matters:
// the wet level measured off a rendered note also carries the dry signal that fed the reverb, which
// differs a little between engines and varies with the patch (+-11% across four), so an absolute
// constant fitted that way would be fitting the voice path as much as the send. The ratio measured
// flat across the whole send sweep where absolute levels did not, which is the sign it is the right
// quantity.
//
// The network itself is not in question: its impulse response, taken from the live engine by
// calling the module's own reverb processor (`scdec revir`), matches this one to 1.0000 in every
// window of a 32000-sample response, peaks agreeing to five figures.
double InsertionEffect::reverb_send() const noexcept
{
    constexpr double bus_conversion = 0.857;
    return (impl_->send_reverb / 16384.0) * bus_conversion;
}

// No conversion on these two: the delay bus lands within 5% of the live engine on the raw
// fraction, and the chorus bus has no measurement behind it at all — the GS default chorus is
// silent on the probes that pinned the other two, so a constant here would be invention.
double InsertionEffect::chorus_send() const noexcept
{
    return impl_->send_chorus / 16384.0;
}

double InsertionEffect::delay_send() const noexcept
{
    return impl_->send_delay / 16384.0;
}

void InsertionEffect::process(std::span<const float> in_left,
                              std::span<const float> in_right,
                              std::span<float> out_left,
                              std::span<float> out_right)
{
    Impl& impl = *impl_;
    const float* coef = impl.registers.coef.data();
    // No make-up gain: the ×4 an earlier revision calibrated here turned out to live in the
    // registers themselves — the startup words give the routing pair at 0x83/0x1F3 the wide
    // scale, so the normal routing byte 0x7F means ×3.97 inside the algorithm. With the register
    // file matching the live engine word-for-word, a Thru-routed part is level-transparent at
    // unity return.
    //
    // The routing byte is a crossfade pair, not a mute: its two u16 ramp targets swap between
    // (return 1.0, bypass 0) and (return 0, bypass 1.0), so EFX-off passes the input through dry.
    const float wet = impl.output_enabled ? 1.0F : 0.0F;
    const float bypass = impl.output_enabled ? 0.0F : 1.0F;

    for (std::size_t n = 0; n < in_left.size(); ++n) {
        if (impl.processor == Processor::passthrough) {
            // An untranscribed type is a unity bypass either way.
            out_left[n] = in_left[n];
            out_right[n] = in_right[n];
            continue;
        }
        // The engine wraps both delay lines, then runs the algorithm on doubled inputs and halves
        // what comes back.
        impl.tape_a.step();
        impl.tape_b.step();
        float left = 0.0F;
        float right = 0.0F;
        if (impl.processor == Processor::thru) {
            thru_sample(in_left[n] + in_left[n],
                        in_right[n] + in_right[n],
                        left,
                        right,
                        impl.tape_a,
                        coef);
        } else if (impl.processor == Processor::stereo_eq) {
            stereo_eq_sample(in_left[n] + in_left[n],
                             in_right[n] + in_right[n],
                             left,
                             right,
                             impl.tape_a,
                             coef);
        } else if (impl.processor == Processor::enhancer) {
            enhancer_sample(in_left[n] + in_left[n],
                            in_right[n] + in_right[n],
                            left,
                            right,
                            impl.tape_a,
                            coef);
        } else if (impl.processor == Processor::hexa_chorus) {
            hexa_chorus_sample(in_left[n] + in_left[n],
                               in_right[n] + in_right[n],
                               left,
                               right,
                               impl.tape_a,
                               impl.tape_b,
                               coef);
        } else if (impl.processor == Processor::stereo_chorus) {
            stereo_chorus_sample(in_left[n] + in_left[n],
                                 in_right[n] + in_right[n],
                                 left,
                                 right,
                                 impl.tape_a,
                                 impl.tape_b,
                                 coef);
        } else if (impl.processor == Processor::space_d) {
            space_d_sample(in_left[n] + in_left[n],
                           in_right[n] + in_right[n],
                           left,
                           right,
                           impl.tape_a,
                           impl.tape_b,
                           coef);
        } else if (impl.processor == Processor::guitar_multi_2) {
            guitar_multi_2_sample(in_left[n] + in_left[n],
                                  in_right[n] + in_right[n],
                                  left,
                                  right,
                                  impl.tape_a,
                                  impl.tape_b,
                                  coef);
        } else if (impl.processor == Processor::guitar_multi_3) {
            guitar_multi_3_sample(in_left[n] + in_left[n],
                                  in_right[n] + in_right[n],
                                  left,
                                  right,
                                  impl.tape_a,
                                  impl.tape_b,
                                  coef,
                                  impl.gm3_delay_read_index);
        } else if (impl.processor == Processor::auto_wah) {
            auto_wah_sample(in_left[n] + in_left[n],
                            in_right[n] + in_right[n],
                            left,
                            right,
                            impl.tape_a,
                            coef);
        } else if (impl.processor == Processor::gate_reverb) {
            gate_reverb_sample(in_left[n] + in_left[n],
                               in_right[n] + in_right[n],
                               left,
                               right,
                               impl.tape_a,
                               impl.tape_b,
                               impl.gate_taps.data(),
                               coef);
        } else if (impl.processor == Processor::compressor) {
            compressor_sample(in_left[n] + in_left[n],
                              in_right[n] + in_right[n],
                              left,
                              right,
                              impl.tape_a,
                              impl.tape_b,
                              coef);
        } else if (impl.processor == Processor::phaser) {
            phaser_sample(in_left[n] + in_left[n],
                          in_right[n] + in_right[n],
                          left,
                          right,
                          impl.tape_a,
                          coef);
        } else if (impl.processor == Processor::tremolo_chorus) {
            tremolo_chorus_sample(in_left[n] + in_left[n],
                                  in_right[n] + in_right[n],
                                  left,
                                  right,
                                  impl.tape_a,
                                  impl.tape_b,
                                  coef);
        } else if (impl.processor == Processor::rotary) {
            rotary_sample(in_left[n] + in_left[n],
                          in_right[n] + in_right[n],
                          left,
                          right,
                          impl.tape_a,
                          impl.tape_b,
                          coef);
        } else if (impl.processor == Processor::od_od2) {
            od_od2_sample(in_left[n] + in_left[n],
                          in_right[n] + in_right[n],
                          left,
                          right,
                          impl.tape_a,
                          coef);
        } else if (impl.processor == Processor::efx_reverb) {
            reverb_sample(in_left[n] + in_left[n],
                          in_right[n] + in_right[n],
                          left,
                          right,
                          impl.tape_a,
                          impl.tape_b,
                          impl.reverb_taps.data(),
                          coef);
        } else {
            overdrive_sample(in_left[n] + in_left[n],
                             in_right[n] + in_right[n],
                             left,
                             right,
                             impl.tape_a,
                             coef);
        }
        out_left[n] = left * 0.5F * wet + in_left[n] * bypass;
        out_right[n] = right * 0.5F * wet + in_right[n] * bypass;
    }
    impl.tape_a.snapshot(impl.state_snapshot);
}

void InsertionEffect::reset()
{
    impl_->tape_a.clear();
    impl_->tape_b.clear();
}

std::span<const float> InsertionEffect::coefficients() const
{
    return {impl_->registers.coef.data(), static_cast<std::size_t>(register_count)};
}

std::span<const std::int32_t> InsertionEffect::tap_program() const
{
    return {impl_->reverb_taps.data(), impl_->reverb_taps.size()};
}

std::span<const std::uint32_t> InsertionEffect::register_mirror() const
{
    return {impl_->registers.mirror_data(), static_cast<std::size_t>(register_count)};
}

std::span<const std::int32_t> InsertionEffect::gate_tap_program() const
{
    return {impl_->gate_taps.data(), impl_->gate_taps.size()};
}

std::span<const float> InsertionEffect::state_window() const
{
    return {impl_->state_snapshot.data(), impl_->state_snapshot.size()};
}

} // namespace ts
