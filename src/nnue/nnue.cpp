module;

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>

#include <immintrin.h>

module nnue.nnue;

import core.attacks.lookup;
import types.squares;

namespace chess::nnue {

namespace {

constexpr int target_map[5][6] = {
    {-1, 0, -1, 1, -1, -1},
    {0, 1, 2, 3, 4, -1},
    {0, 1, 2, 3, -1, -1},
    {0, 1, 2, 3, -1, -1},
    {0, 1, 2, 3, 4, -1}
};
constexpr uint32_t target_counts[] = {0, 4, 10, 8, 8, 10};
constexpr uint32_t attack_counts[] = {0, 84, 336, 560, 896, 1456};
constexpr uint32_t attack_offsets[] = {0, 0, 336, 3696, 8176, 15344};

uint8_t orientation(const square_t king, const side_t perspective) noexcept {
    return (king.file() < e ? 7 : 0) ^ (56 * perspective);
}

squares_t attacks(const type_t type, const square_t from, const squares_t occupied,
                  const side_t color) noexcept {
    using namespace attacks::lookup;
    switch (type) {
        case P: return pawn(from, color);
        case N: return knight(from);
        case B: return bishop(from, occupied);
        case R: return rook(from, occupied);
        case Q: return queen(from, occupied);
        default: return {};
    }
}

struct threat_table_t {
    uint16_t index[6][64][64]{};

    threat_table_t() noexcept {
        for (const type_t type : {P, N, B, R, Q}) {
            uint32_t offset = 0;
            for (square_t from = a1; from <= h8; ++from) {
                if (type == P && (from.rank() == _1 || from.rank() == _8))
                    continue;
                for (square_t to = a1; to <= h8; ++to) {
                    const auto destinations = attacks(type, from, {}, to < from ? BLACK : WHITE);
                    const auto preceding = (uint64_t{1} << to) - 1;
                    index[type][from][to] =
                        static_cast<uint16_t>(offset + std::popcount(uint64_t(destinations) & preceding));
                }
                offset += attacks(type, from, {}, WHITE).size();
            }
        }
    }
};

const threat_table_t threat_table;

// Four reflected geometries share a group; rank reflection also swaps both colors.
struct threat_rows_t {
    uint16_t geometry[6][64][64]{};
    std::array<uint16_t, THREAT_INPUTS> from_feature{};

    threat_rows_t() noexcept {
        for (uint32_t slot = 0; slot < attack_offsets[N]; ++slot) {
            from_feature[slot] = slot;
            from_feature[THREAT_INPUTS / 2 + slot] = attack_offsets[N] + slot;
        }
        for (const type_t type : {N, B, R, Q}) {
            uint32_t base = 2 * attack_offsets[type];
            for (square_t from = a1; from <= d4; ++from) {
                if (from.file() >= e)
                    continue;
                for (const auto to : attacks(type, from, {}, WHITE)) {
                    for (const uint8_t mirror : {0, 7})
                        for (const auto side : {WHITE, BLACK}) {
                            const auto flip = mirror ^ (56 * side);
                            geometry[type][uint8_t(from) ^ flip][uint8_t(to) ^ flip] =
                                base + side + 2 * (mirror != 0);
                        }
                    base += 8 * target_counts[type];
                }
            }
            assert(base == 2 * (attack_offsets[type] + target_counts[type] * attack_counts[type]));

            for (square_t from = a1; from <= h8; ++from) {
                for (const auto to : attacks(type, from, {}, WHITE))
                    for (uint32_t slot = 0; slot < target_counts[type]; ++slot)
                        for (const auto color : {WHITE, BLACK}) {
                            const auto canonical = attack_offsets[type] + 29904 * color +
                                slot * attack_counts[type] + threat_table.index[type][from][to];
                            const auto color_count = target_counts[type] / 2;
                            const auto colors = (2 * color + slot / color_count) ^
                                (3 * (uint8_t(from) >> 5));
                            from_feature[canonical] = geometry[type][from][to] +
                                16 * (slot % color_count) + 4 * colors;
                        }
            }
        }
    }
};

const threat_rows_t threat_rows;

uint32_t threat_row_color(const square_t from, const piece_t attacker,
                          const piece_t target) noexcept {
    return 4 * ((2 * attacker.side() + target.side()) ^ (3 * (uint8_t(from) >> 5)));
}

uint32_t direct_threat_row(const square_t from, const piece_t attacker,
                           const piece_t target, const int mapped, const int oriented_from,
                           const int oriented_to, const side_t perspective) noexcept {
    const auto type = attacker.type();
    if (type == P) {
        const auto slot = 4 * (attacker.side() != perspective) +
            2 * (target.side() != perspective) + mapped;
        return attack_counts[P] * slot + threat_table.index[P][oriented_from][oriented_to];
    }
    return threat_rows.geometry[type][oriented_from][oriented_to] + 16 * mapped +
        threat_row_color(from, attacker, target);
}

struct threat_edge_t {
    uint32_t base[2] = {THREAT_INPUTS, THREAT_INPUTS};
    bool deduplicate = false;
};

threat_edge_t threat_edge(const piece_t attacker, const piece_t target) noexcept {
    const auto type = attacker.type();
    const auto target_type = target.type();
    if (type == NO_TYPE || type == K || target_type == NO_TYPE)
        return {};
    const auto mapped = target_map[type - 1][target_type - 1];
    if (mapped < 0)
        return {};
    const uint32_t base = attack_offsets[type] + attack_counts[type] * mapped;
    const uint32_t target_stride = target_counts[type] / 2 * attack_counts[type];
    const uint32_t color_offset = 29904 * (attacker.side() == BLACK) +
        target_stride * (target.side() == BLACK);
    // Both color offsets are complemented for the black perspective.
    return {{base + color_offset, base + 29904 + target_stride - color_offset},
            type == target_type && (attacker.side() != target.side() || type != P)};
}

uint32_t oriented_threat_index(const threat_edge_t& edge, const type_t type,
                               const square_t from, const square_t to,
                               const uint8_t flip, const side_t perspective) noexcept {
    const auto oriented_from = uint8_t(from) ^ flip;
    const auto oriented_to = uint8_t(to) ^ flip;
    if (edge.deduplicate && oriented_from < oriented_to)
        return THREAT_INPUTS;
    return edge.base[perspective] + threat_table.index[type][oriented_from][oriented_to];
}

constexpr squares_t pawn_pair_files[] = {
    {a, b}, {a, b, c}, {b, c, d}, {c, d, e},
    {d, e, f}, {e, f, g}, {f, g, h}, {g, h}
};

// Squares whose enemy pawns form trio features with a knight or bishop, from its color's view
struct trio_zones_t {
    uint64_t knight[2][64]{};
    uint64_t bishop[2][64]{};

    trio_zones_t() noexcept {
        struct offset_t { int file, rank; };
        // The first knight offset is the blockade, the others cover its destinations
        constexpr offset_t knight_offsets[] = {{0, 1}, {0, -1}, {-1, 0}, {1, 0}, {-3, 0}, {3, 0},
            {-3, 2}, {3, 2}, {-2, 3}, {0, 3}, {2, 3}};
        constexpr offset_t bishop_offsets[] = {{0, 1}, {-1, 2}, {0, 2}, {1, 2}};
        for (int color = 0; color < 2; ++color)
            for (int square = 0; square < 64; ++square) {
                const auto add = [&](uint64_t& zone, const offset_t offset) {
                    const int file = square % 8 + offset.file;
                    const int rank = square / 8 + (color == 0 ? offset.rank : -offset.rank);
                    if (file >= 0 && file < 8 && rank >= 1 && rank <= 6)
                        zone |= uint64_t{1} << (8 * rank + file);
                };
                for (const auto offset : knight_offsets) {
                    // Side by side, the square the pawn attacks must be on the board
                    const int attacked = square % 8 + 2 * offset.file;
                    if (offset.rank == 0 && std::abs(offset.file) == 1 && (attacked < 0 || attacked > 7))
                        continue;
                    add(knight[color][square], offset);
                }
                for (const auto offset : bishop_offsets)
                    add(bishop[color][square], offset);
            }
    }
};

const trio_zones_t trio_zones;

uint64_t trio_pawns(const piece_t piece, const square_t square, const squares_t white_pawns,
                    const squares_t black_pawns) noexcept {
    const auto type = piece.type();
    if (type != N && type != B)
        return 0;
    const auto enemy = uint64_t(piece.side() == WHITE ? black_pawns : white_pawns);
    return enemy & (type == N ? trio_zones.knight : trio_zones.bishop)[piece.side()][square];
}

// Emits the features of a knight or bishop for the given enemy pawns of its zone
template <typename Emit>
void trio_features(const piece_t piece, const square_t square, uint64_t pawns,
                   const uint8_t flip, const side_t perspective, const Emit& emit) noexcept {
    if (pawns == 0)
        return;
    const uint32_t color = piece.side() != perspective;
    const uint32_t oriented = uint8_t(square) ^ flip;
    const int forward = piece.side() == WHITE ? 8 : -8;
    if (piece.type() == N) {
        for (; pawns; pawns &= pawns - 1) {
            const int pawn = std::countr_zero(pawns);
            const uint32_t slot = (pawn ^ flip) - 8;
            emit(static_cast<uint32_t>(TRIO_OFFSET + (pawn == int(uint8_t(square)) + forward
                ? MOB_COVER_INPUTS + 48 * (color ^ 1) + slot
                : 48 * (64 * color + oriented) + slot)));
        }
    } else {
        // Bit 0: one ahead. Two ahead: bit 1 middle, bits 2 and 3 the oriented files beside it
        constexpr uint32_t two_ahead[] = {2, 1, 3};
        uint32_t pattern = 0;
        for (; pawns; pawns &= pawns - 1) {
            const int pawn = std::countr_zero(pawns);
            const int distance = (pawn - int(uint8_t(square))) * (forward / 8);
            const int file = ((pawn ^ flip) & 7) - int(oriented & 7);
            pattern |= 1u << (distance == 8 ? 0 : two_ahead[file + 1]);
        }
        emit(static_cast<uint32_t>(TRIO_OFFSET + MOB_COVER_INPUTS + BLOCKADE_INPUTS +
            16 * (64 * color + oriented) + pattern));
    }
}

void read_bytes(std::istream& stream, void* destination, const size_t size) {
    if (!stream.read(static_cast<char*>(destination), static_cast<std::streamsize>(size)))
        throw std::runtime_error{"truncated NNUE network"};
}

template <typename T>
T read_integer(std::istream& stream) {
    static_assert(std::endian::native == std::endian::little);
    T value;
    read_bytes(stream, &value, sizeof(value));
    return value;
}

template <size_t Inputs>
void read_affine(std::istream& stream, int32_t (&biases)[32],
                 int8_t (&weights)[Inputs / 4][32][4]) {
    read_bytes(stream, biases, sizeof(biases));
    std::array<int8_t, Inputs> row;
    for (size_t out = 0; out < 32; ++out) {
        read_bytes(stream, row.data(), row.size());
        for (size_t in = 0; in < Inputs; ++in)
            weights[in / 4][out][in % 4] = row[in];
    }
}

template <size_t Inputs>
void affine(const uint8_t (&input)[Inputs], const int8_t (&weights)[Inputs / 4][32][4],
            const int32_t (&biases)[32], int32_t (&output)[32]) noexcept {
    auto low = _mm512_load_si512(biases);
    auto high = _mm512_load_si512(biases + 16);
    const auto accumulate = [&](const size_t i, const uint32_t word,
                                __m512i& sum_low, __m512i& sum_high) {
        const auto value = _mm512_set1_epi32(std::bit_cast<int32_t>(word));
        sum_low = _mm512_dpbusd_epi32(sum_low, value, _mm512_load_si512(weights[i][0]));
        sum_high = _mm512_dpbusd_epi32(sum_high, value, _mm512_load_si512(weights[i][16]));
    };
    if constexpr (Inputs == L1) {
        auto low_second = _mm512_setzero_si512();
        auto high_second = _mm512_setzero_si512();
        std::array<uint32_t, Inputs / 4> indices;
        size_t count = 0;
        auto group_indices = _mm512_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7,
                                              8, 9, 10, 11, 12, 13, 14, 15);
        // Each mask bit selects one nonzero four-byte VNNI input group.
        for (size_t base = 0; base < Inputs / 4; base += 16) {
            const auto nonzero = _mm512_cmpneq_epi32_mask(
                _mm512_load_si512(input + 4 * base), _mm512_setzero_si512());
            _mm512_mask_compressstoreu_epi32(indices.data() + count, nonzero, group_indices);
            count += std::popcount(nonzero);
            group_indices = _mm512_add_epi32(group_indices, _mm512_set1_epi32(16));
        }
        const auto next = [&](const size_t index, __m512i& sum_low, __m512i& sum_high) {
            const size_t i = indices[index];
            uint32_t word;
            std::memcpy(&word, input + 4 * i, sizeof(word));
            accumulate(i, word, sum_low, sum_high);
        };
        size_t index = 0;
        for (; index + 1 < count; index += 2) {
            next(index, low, high);
            next(index + 1, low_second, high_second);
        }
        if (index < count)
            next(index, low, high);
        low = _mm512_add_epi32(low, low_second);
        high = _mm512_add_epi32(high, high_second);
    } else {
        for (size_t i = 0; i < Inputs / 4; ++i) {
            uint32_t word;
            std::memcpy(&word, input + 4 * i, sizeof(word));
            if (word != 0)
                accumulate(i, word, low, high);
        }
    }
    _mm512_store_si512(output, low);
    _mm512_store_si512(output + 16, high);
}

void activate(const int32_t (&input)[32], uint8_t* output, const int shift) noexcept {
    for (size_t i = 0; i < 32; ++i) {
        const int64_t value = input[i];
        output[i] = static_cast<uint8_t>(std::min((value * value) >> (2 * shift + 7), int64_t{127}));
        output[i + 32] = static_cast<uint8_t>(std::clamp(input[i] >> shift, 0, 127));
    }
}

}

uint32_t make_index(const square_t king, const square_t square, const piece_t piece,
                    const side_t perspective, const size_t psq_block) noexcept {
    const auto relative_king = uint8_t(king) ^ (56 * perspective);
    const uint32_t bucket = (7 - relative_king / 8) * 4 +
        std::min(relative_king % 8, 7 - relative_king % 8);
    const uint32_t piece_offset = piece.type() == K ? 640 :
        128 * (piece.type() - P) + 64 * (piece.side() != perspective);
    return PSQ_OFFSET + psq_block * PSQ_BLOCK_DIMENSIONS +
        (uint32_t(square) ^ (bucket * 704 + piece_offset + orientation(king, perspective)));
}

uint32_t threat_index(const square_t king, const square_t from, const square_t to,
                      const piece_t attacker, const piece_t target, const side_t perspective) noexcept {
    const auto edge = threat_edge(attacker, target);
    if (edge.base[perspective] == THREAT_INPUTS)
        return THREAT_INPUTS;
    return oriented_threat_index(edge, attacker.type(), from, to, orientation(king, perspective),
                                 perspective);
}

static uint32_t oriented_pair_index(const uint8_t flip, const square_t from, const square_t to,
                                    const side_t color, const side_t paired_color,
                                    const side_t perspective) noexcept {
    const uint32_t first = 48 * (color != perspective) + (uint8_t(from) ^ flip) - 8;
    const uint32_t second = 48 * (paired_color != perspective) + (uint8_t(to) ^ flip) - 8;
    const auto high = std::max(first, second);
    const auto low = std::min(first, second);
    return THREAT_INPUTS + high * (high - 1) / 2 + low;
}

uint32_t pair_index(const square_t king, const square_t from, const square_t to,
                    const side_t color, const side_t paired_color, const side_t perspective) noexcept {
    return oriented_pair_index(orientation(king, perspective), from, to, color, paired_color, perspective);
}

template<bool Physical, size_t Perspectives>
static std::array<std::span<uint32_t>, 2> enumerate_features(
    const position_t& position, const std::array<side_t, Perspectives>& perspectives,
    const std::array<std::span<uint32_t>, 2>& buffers) noexcept {
    std::array<size_t, 2> counts{};
    const square_t kings[] = {position.by(WHITE, K).front(), position.by(BLACK, K).front()};
    const uint8_t flips[] = {
        orientation(kings[WHITE], WHITE),
        orientation(kings[BLACK], BLACK)
    };
    const bool queens[] = {!position.by(WHITE, Q).empty(), !position.by(BLACK, Q).empty()};
    const bool any_heavy_pieces = !position.by(R).empty() || !position.by(Q).empty();
    const size_t psq_blocks[] = {
        queens[BLACK] ? size_t{2} : any_heavy_pieces ? size_t{1} : size_t{0},
        queens[WHITE] ? size_t{2} : any_heavy_pieces ? size_t{1} : size_t{0}
    };
    const auto occupied = position.by();
    const auto targets_for = [&]<type_e Attacker>() {
        squares_t targets;
        for (const type_t target : {P, N, B, R, Q, K})
            if (target_map[Attacker - 1][target - 1] >= 0)
                targets |= position.by(target);
        return targets;
    };
    const auto valid_targets = [&] {
        if constexpr (Perspectives == 1)
            return std::array{squares_t{}, targets_for.template operator()<P>(),
                targets_for.template operator()<N>(), targets_for.template operator()<B>(),
                targets_for.template operator()<R>(), targets_for.template operator()<Q>()};
        else
            return std::array<squares_t, 0>{};
    }();
    assert(occupied.size() <= 32 && position.by(P).size() <= 16);
    for (const square_t from : occupied) {
        const auto piece = position.at(from);
        for (const auto side : perspectives)
            buffers[side][counts[side]++] =
                make_index(kings[side], from, piece, side, psq_blocks[side]);
        if (piece.type() == K)
            continue;

        const auto type = piece.type();
        const uint8_t oriented_from[] = {
            static_cast<uint8_t>(uint8_t(from) ^ flips[WHITE]),
            static_cast<uint8_t>(uint8_t(from) ^ flips[BLACK])
        };
        const uint32_t attacker_bases[] = {
            attack_offsets[type] + 29904 * (piece.side() != WHITE),
            attack_offsets[type] + 29904 * (piece.side() != BLACK)
        };
        // Ineligible targets still block sliding attacks.
        auto targets = attacks(type, from, occupied, piece.side());
        if constexpr (Perspectives == 1)
            targets &= valid_targets[type];
        else
            targets &= occupied;
        for (const square_t to : targets) {
            const auto target = position.at(to);
            const int mapped = target_map[type - 1][target.type() - 1];
            if constexpr (Perspectives != 1)
                if (mapped < 0)
                    continue;
            for (const auto side : perspectives) {
                const auto oriented_to = uint8_t(to) ^ flips[side];
                if (oriented_from[side] < oriented_to && type == target.type() &&
                    (piece.side() != target.side() || type != P))
                    continue;
                if constexpr (Physical) {
                    buffers[side][counts[side]++] = direct_threat_row(
                        from, piece, target, mapped, oriented_from[side], oriented_to, side);
                } else {
                    const uint32_t target_block = target_counts[type] / 2 *
                        (target.side() != side) + mapped;
                    buffers[side][counts[side]++] = attacker_bases[side] +
                        target_block * attack_counts[type] +
                        threat_table.index[type][oriented_from[side]][oriented_to];
                }
            }
        }
    }

    auto pawns = position.by(P);
    for (const square_t from : position.by(P)) {
        pawns.reset(from);
        for (const square_t to : pawns & pawn_pair_files[from.file()])
            for (const auto side : perspectives)
                buffers[side][counts[side]++] = pair_index(
                    kings[side], from, to, position.at(from).side(), position.at(to).side(), side);
    }

    const auto white_pawns = position.by(WHITE, P);
    const auto black_pawns = position.by(BLACK, P);
    for (const square_t square : position.by(N) | position.by(B)) {
        const auto piece = position.at(square);
        const auto zone = trio_pawns(piece, square, white_pawns, black_pawns);
        for (const auto side : perspectives)
            trio_features(piece, square, zone, flips[side], side,
                          [&](const uint32_t index) { buffers[side][counts[side]++] = index; });
    }
    return {buffers[WHITE].first(counts[WHITE]), buffers[BLACK].first(counts[BLACK])};
}

std::array<std::span<uint32_t>, 2> active_features(
    const position_t& position, const std::span<feature_buffer_t, 2> buffers) noexcept {
    return enumerate_features<false>(position, std::array<side_t, 2>{WHITE, BLACK},
                                     {buffers[WHITE], buffers[BLACK]});
}

std::span<uint32_t> active_features(const position_t& position, const side_t side,
                                    feature_buffer_t& buffer) noexcept {
    std::array<std::span<uint32_t>, 2> buffers{};
    buffers[side] = buffer;
    return enumerate_features<false>(position, std::array{side}, buffers)[side];
}

std::array<std::span<uint32_t>, 2> active_rows(
    const position_t& position, const std::span<feature_buffer_t, 2> buffers) noexcept {
    return enumerate_features<true>(position, std::array<side_t, 2>{WHITE, BLACK},
                                    {buffers[WHITE], buffers[BLACK]});
}

std::span<uint32_t> active_rows(const position_t& position, const side_t side,
                                feature_buffer_t& buffer) noexcept {
    std::array<std::span<uint32_t>, 2> buffers{};
    buffers[side] = buffer;
    return enumerate_features<true>(position, std::array{side}, buffers)[side];
}

feature_state_t::feature_state_t(const position_t& position) noexcept
    : pieces(position.pieces()), occupied(position.by()),
      kings{position.by(WHITE, K).front(), position.by(BLACK, K).front()} {
    for (const type_t type : {P, N, B, R, Q, K})
        by_type[type] = position.by(type);
    const bool heavy = !(by_type[R] | by_type[Q]).empty();
    for (const side_t side : {WHITE, BLACK})
        blocks[side] = !position.by(~side, Q).empty() ? 2 : heavy ? 1 : 0;
}

bool compatible(const feature_state_t& before, const feature_state_t& after,
                const side_t perspective) noexcept {
    return before.kings[perspective] == after.kings[perspective] &&
        before.blocks[perspective] == after.blocks[perspective];
}

namespace {

#if defined(__AVX512VBMI__)
constexpr uint64_t knight_lanes = 0x0101010101010101ULL;
constexpr uint64_t orthogonal_lanes = 0x00fe00fe00fe00feULL;
constexpr uint64_t diagonal_lanes = 0xfe00fe00fe00fe00ULL;
constexpr uint64_t north_pawns = (1ULL << 9) | (1ULL << 57);
constexpr uint64_t south_pawns = (1ULL << 25) | (1ULL << 41);

struct threat_masks_t {
    std::array<uint8_t, 16> piece_bits{};
    std::array<uint8_t, MAX_TYPE> outgoing{};
    std::array<uint8_t, MAX_TYPE> incoming{};
};

constexpr auto threat_masks = [] {
    threat_masks_t masks;
    for (const side_t side : {WHITE, BLACK})
        for (const type_t type : {P, N, B, R, Q, K})
            masks.piece_bits[piece_t{side, type}] = 1u << type;
    for (const type_t attacker : {P, N, B, R, Q})
        for (const type_t target : {P, N, B, R, Q})
            if (target_map[attacker - 1][target - 1] >= 0) {
                masks.outgoing[attacker] |= 1u << target;
                masks.incoming[target] |= 1u << attacker;
            }
    return masks;
}();

struct alignas(64) ray_layout_t {
    std::array<uint8_t, 64> squares{};
};

constexpr auto ray_layouts = [] {
    constexpr int rays[][2] = {{0, 1}, {1, 1}, {1, 0}, {1, -1},
                              {0, -1}, {-1, -1}, {-1, 0}, {-1, 1}};
    constexpr int jumps[][2] = {{-1, 2}, {1, 2}, {2, 1}, {2, -1},
                               {1, -2}, {-1, -2}, {-2, -1}, {-2, 1}};
    std::array<ray_layout_t, 64> result{};
    for (int focus = 0; focus < 64; ++focus)
        for (int direction = 0; direction < 8; ++direction)
            for (int distance = 0; distance < 8; ++distance) {
                const int file = focus % 8 + (distance ? rays[direction][0] * distance : jumps[direction][0]);
                const int rank = focus / 8 + (distance ? rays[direction][1] * distance : jumps[direction][1]);
                result[focus].squares[8 * direction + distance] =
                    file >= 0 && file < 8 && rank >= 0 && rank < 8
                        ? static_cast<uint8_t>(8 * rank + file) : uint8_t{0x80};
            }
    return result;
}();

uint64_t nearest_on_rays(const uint64_t occupied) noexcept {
    // Each byte is one direction. Ignore its knight slot and isolate its lowest set bit.
    const auto rays = _mm_cvtsi64_si128(std::bit_cast<int64_t>(occupied & ~knight_lanes));
    const auto negative = _mm_sub_epi8(_mm_setzero_si128(), rays);
    return static_cast<uint64_t>(_mm_cvtsi128_si64(_mm_and_si128(rays, negative)));
}

template<typename Emit>
void rayspace_threats(const feature_state_t& state, const __m512i board,
                      const square_t focus, const squares_t changed,
                      const Emit& emit) noexcept {
    const auto& layout = ray_layouts[focus].squares;
    const auto indices = _mm512_load_si512(layout.data());
    const auto zero = _mm512_setzero_si512();
    const auto pieces = _mm512_maskz_permutexvar_epi8(
        ~_mm512_movepi8_mask(indices), indices, board);
    const uint64_t occupied = _mm512_cmpneq_epi8_mask(pieces, zero);
    const uint64_t nearest = nearest_on_rays(occupied);
    const auto types = _mm512_shuffle_epi8(
        _mm512_broadcast_i32x4(std::bit_cast<__m128i>(threat_masks.piece_bits)), pieces);
    const auto matches = [&](const uint8_t mask) -> uint64_t {
        return _mm512_test_epi8_mask(types, _mm512_set1_epi8(mask));
    };
    const auto square_at = [&](const int lane) { return square_t{square_e(layout[lane])}; };
    const auto piece = state.pieces[focus];
    const auto sliders = [&] {
        return nearest & ((matches((1u << Q) | (1u << R)) & orthogonal_lanes) |
                          (matches((1u << Q) | (1u << B)) & diagonal_lanes));
    };
    if (piece == NO_PIECE) {
        // An empty changed square opens a line between the nearest pieces on opposite rays.
            const uint64_t opposite = std::rotl(nearest, 32);
            // Broadcast the presence of an opposite blocker to all seven ray lanes.
        const uint64_t opposite_rays = ((opposite | (opposite >> 1) | (opposite >> 2) |
            (opposite >> 3) | (opposite >> 4) | (opposite >> 5) | (opposite >> 6)) &
            (knight_lanes << 1)) * 0x7f;
        const auto earlier = changed.front();
        for (uint64_t from_mask = sliders() & opposite_rays; from_mask; from_mask &= from_mask - 1) {
            const int lane = std::countr_zero(from_mask);
            const auto from = square_at(lane);
            const int reverse = (lane ^ 32) & ~7;
            const auto to = square_at(std::countr_zero(nearest & (uint64_t{0xfe} << reverse)));
            if (changed[from] || changed[to])
                continue;
            // Two changed blockers on the same line can expose the same edge.
            if (earlier != focus && state.pieces[earlier] == NO_PIECE &&
                attacks::lookup::line(from, to)[earlier])
                continue;
            emit(from, to, state.pieces[from], state.pieces[to]);
        }
        return;
    }

    uint64_t outgoing = 0;
    switch (piece.type()) {
        case P: outgoing = occupied & (piece.side() == WHITE ? north_pawns : south_pawns); break;
        case N: outgoing = occupied & knight_lanes; break;
        case B: outgoing = nearest & diagonal_lanes; break;
        case R: outgoing = nearest & orthogonal_lanes; break;
        case Q: outgoing = nearest; break;
        default: break;
    }
    outgoing &= matches(threat_masks.outgoing[piece.type()]);
    for (; outgoing; outgoing &= outgoing - 1) {
        const auto to = square_at(std::countr_zero(outgoing));
        if (!changed[to] || focus < to)
            emit(focus, to, piece, state.pieces[to]);
    }
    if (piece.type() == K)
        return;
    uint64_t incoming = sliders() | (matches(1u << N) & knight_lanes) |
        (_mm512_cmpeq_epi8_mask(pieces, _mm512_set1_epi8(WP)) & south_pawns) |
        (_mm512_cmpeq_epi8_mask(pieces, _mm512_set1_epi8(BP)) & north_pawns);
    incoming &= matches(threat_masks.incoming[piece.type()]);
    for (; incoming; incoming &= incoming - 1) {
        const auto from = square_at(std::countr_zero(incoming));
        if (!changed[from] || focus < from)
            emit(from, focus, state.pieces[from], piece);
    }
}

constexpr uint8_t white_pawn_contact = 1u << 0;
constexpr uint8_t black_pawn_contact = 1u << 7;

struct alignas(16) contact_mask_t {
    std::array<uint8_t, 16> outgoing{};
    std::array<uint8_t, 16> incoming{};
};

constexpr auto contact_masks = [] {
    std::array<contact_mask_t, MAX_PIECE> masks{};
    for (unsigned ray = 0; ray < 8; ++ray) {
        const auto slider = ray % 2 ? B : R;
        const auto sliders = uint8_t((1u << slider) | (1u << Q));
        const bool north = ray == 1 || ray == 7;
        const bool south = ray == 3 || ray == 5;
        masks[NO_PIECE].incoming[2 * ray + 1] = sliders;
        for (const side_t side : {WHITE, BLACK})
            for (const type_t type : {P, N, B, R, Q}) {
                auto& mask = masks[piece_t{side, type}];
                const auto outgoing = threat_masks.outgoing[type];
                const auto incoming = threat_masks.incoming[type];
                if (type == N)
                    mask.outgoing[2 * ray] = outgoing;
                if (type == slider || type == Q || (type == P && (side == WHITE ? north : south)))
                    mask.outgoing[2 * ray + 1] = outgoing;
                mask.incoming[2 * ray] = incoming & (1u << N);
                mask.incoming[2 * ray + 1] = (incoming & sliders) |
                    ((incoming & (1u << P)) ?
                        (north ? black_pawn_contact : south ? white_pawn_contact : 0) : 0);
    }
        }
    return masks;
}();

template<typename Emit>
void rayspace_pair_threats(const feature_state_t& before, const feature_state_t& after,
                           const __m512i old_board, const __m512i new_board,
                           const squares_t changed, const Emit& emit) noexcept {
    const square_t first = changed.front(), second = changed.back();
    const auto first_layout = _mm512_load_si512(ray_layouts[first].squares.data());
    const auto second_layout = _mm512_load_si512(ray_layouts[second].squares.data());
    // Tag the first ray lane in each direction before packing the contact square IDs.
    const auto adjacent_flag = _mm512_set1_epi64(0x8000);
    struct slots_t {
        __m128i pieces, squares;
    };
    const auto contacts = [](__m512i layout, __m512i tagged, __m512i board) -> slots_t {
        const auto pieces = _mm512_maskz_permutexvar_epi8(~_mm512_movepi8_mask(layout), layout, board);
        const auto occupied = _mm512_test_epi8_mask(pieces, pieces);
        // One jump and one ray contact per direction, using the last lane for an empty ray.
        const auto slots = knight_lanes | nearest_on_rays(occupied | (knight_lanes << 7));
        return {_mm512_castsi512_si128(_mm512_maskz_compress_epi8(slots, pieces)),
                _mm512_castsi512_si128(_mm512_maskz_compress_epi8(slots, tagged))};
    };
    const auto first_tagged = _mm512_or_si512(first_layout, adjacent_flag);
    const auto second_tagged = _mm512_or_si512(second_layout, adjacent_flag);
    const auto old_first = contacts(first_layout, first_tagged, old_board);
    const auto old_second = contacts(second_layout, second_tagged, old_board);
    const auto new_first = contacts(first_layout, first_tagged, new_board);
    const auto new_second = contacts(second_layout, second_tagged, new_board);
    const auto pack = [](__m128i lo, __m128i mid_lo, __m128i mid_hi, __m128i hi) {
        auto result = _mm512_castsi128_si512(lo);
        result = _mm512_inserti32x4(result, mid_lo, 1);
        result = _mm512_inserti32x4(result, mid_hi, 2);
        return _mm512_inserti32x4(result, hi, 3);
    };
    constexpr auto types = [] {
        auto bits = threat_masks.piece_bits;
        bits[WP] |= white_pawn_contact;
        bits[BP] |= black_pawn_contact;
        return bits;
    }();
    const auto pieces = pack(old_first.pieces, old_second.pieces, new_first.pieces, new_second.pieces);
    auto bits = _mm512_shuffle_epi8(_mm512_broadcast_i32x4(std::bit_cast<__m128i>(types)), pieces);
    const auto tagged_squares = pack(old_first.squares, old_second.squares,
                                    new_first.squares, new_second.squares);
    const uint64_t adjacent = _mm512_movepi8_mask(tagged_squares);
    constexpr auto non_directional = uint8_t(~(white_pawn_contact | black_pawn_contact));
    bits = _mm512_mask_blend_epi8(adjacent,
        _mm512_and_si512(bits, _mm512_set1_epi8(non_directional)), bits);
    const auto& ma = contact_masks[before.pieces[first]];
    const auto& mb = contact_masks[before.pieces[second]];
    const auto& mc = contact_masks[after.pieces[first]];
    const auto& md = contact_masks[after.pieces[second]];
    const auto outgoing = _mm512_test_epi8_mask(bits, pack(
        std::bit_cast<__m128i>(ma.outgoing), std::bit_cast<__m128i>(mb.outgoing),
        std::bit_cast<__m128i>(mc.outgoing), std::bit_cast<__m128i>(md.outgoing)));
    const auto incoming = _mm512_test_epi8_mask(bits, pack(
        std::bit_cast<__m128i>(ma.incoming), std::bit_cast<__m128i>(mb.incoming),
        std::bit_cast<__m128i>(mc.incoming), std::bit_cast<__m128i>(md.incoming)));
    alignas(64) std::array<uint8_t, 64> squares;
    _mm512_store_si512(squares.data(), _mm512_and_si512(tagged_squares, _mm512_set1_epi8(63)));
    const uint64_t occupied = _mm512_test_epi8_mask(pieces, pieces);
    const auto emit_slots = [&](const feature_state_t& state, const square_t focus,
                                const unsigned offset, const bool is_after) {
        const auto piece = state.pieces[focus];
        const auto square_at = [&](const unsigned slot) { return square_t{square_e(squares[offset + slot])}; };
        const auto visit = [](uint16_t mask, const auto& visit_slot) {
            for (; mask; mask &= mask - 1)
                visit_slot(std::countr_zero(mask));
        };
        if (piece != NO_PIECE) {
            const auto reachable = piece.type() == P ? outgoing & adjacent : outgoing;
            visit(uint16_t(reachable >> offset), [&](const unsigned slot) {
                const auto to = square_at(slot);
                if (focus != second || to != first)
                    emit(focus, to, piece, state.pieces[to], is_after);
            });
            visit(uint16_t(incoming >> offset), [&](const unsigned slot) {
                const auto from = square_at(slot);
                if (focus != second || from != first)
                    emit(from, focus, state.pieces[from], piece, is_after);
            });
        } else {
            const auto opposite = uint16_t(occupied >> offset);
            visit(uint16_t(incoming >> offset) & std::rotl(opposite, 8),
                [&](const unsigned slot) {
                    const auto from = square_at(slot), to = square_at(slot ^ 8);
                    if (changed[from] || changed[to])
                        return;
                    // Both vacated squares can expose the same line.
                    if (focus == second && state.pieces[first] == NO_PIECE &&
                        attacks::lookup::line(from, to)[first])
                        return;
                    emit(from, to, state.pieces[from], state.pieces[to], is_after);
                });
        }
    };
    emit_slots(before, first, 0, false);
    emit_slots(after, first, 32, true);
    emit_slots(before, second, 16, false);
    emit_slots(after, second, 48, true);
}
#endif

} // namespace

std::array<std::array<std::span<uint32_t>, 2>, 2> nnue_t::changed_features(
    const feature_state_t& before, const feature_state_t& after,
    const std::span<feature_buffer_t, 2> removed,
    const std::span<feature_buffer_t, 2> added) const noexcept {
    return changed<false>(before, after, removed, added);
}

std::array<std::array<std::span<uint32_t>, 2>, 2> nnue_t::changed_rows(
    const feature_state_t& before, const feature_state_t& after,
    const std::span<feature_buffer_t, 2> removed,
    const std::span<feature_buffer_t, 2> added) const noexcept {
    return changed<true>(before, after, removed, added);
}

template<bool Physical>
std::array<std::array<std::span<uint32_t>, 2>, 2> nnue_t::changed(
    const feature_state_t& before, const feature_state_t& after,
    const std::span<feature_buffer_t, 2> removed,
    const std::span<feature_buffer_t, 2> added) const noexcept {
    const bool incremental[] = {compatible(before, after, WHITE), compatible(before, after, BLACK)};
#if defined(__AVX512VBMI__)
    static_assert(sizeof(piece_t) == 1 && sizeof(before.pieces) == 64);
    const auto old_board = _mm512_loadu_si512(before.pieces.data());
    const auto new_board = _mm512_loadu_si512(after.pieces.data());
    const squares_t changed{squares_e(_mm512_cmpneq_epi8_mask(old_board, new_board))};
#else
    squares_t changed;
    for (const square_t square : before.occupied | after.occupied)
        if (before.pieces[square] != after.pieces[square])
            changed.set(square);
#endif

    std::array<size_t, 2> removed_count{};
    std::array<size_t, 2> added_count{};
    const auto prefetch_row = [&](const uint32_t index) {
        const auto* row = feature_layer.weights[
            !Physical && index < THREAT_INPUTS ? threat_rows.from_feature[index] : index];
        for (size_t offset = 0; offset < 256; offset += 64)
            __builtin_prefetch(row + offset);
    };
    const auto append = [&](const auto buffers, auto& counts, const side_t side,
                            const uint32_t index) {
        prefetch_row(index);
        buffers[side][counts[side]++] = index;
    };
    for (const square_t square : changed) {
        for (const side_t side : {WHITE, BLACK}) {
            if (!incremental[side])
                continue;
            if (before.pieces[square] != NO_PIECE)
                append(removed, removed_count, side, make_index(
                    after.kings[side], square, before.pieces[square], side, before.blocks[side]));
            if (after.pieces[square] != NO_PIECE)
                append(added, added_count, side, make_index(
                    after.kings[side], square, after.pieces[square], side, after.blocks[side]));
        }
    }

    // Blocker and target changes can affect stationary attackers, including x-rays.
    using namespace attacks::lookup;
    const auto pawns = before.by_type[P] | after.by_type[P];
    const uint8_t flips[] = {orientation(after.kings[WHITE], WHITE),
                             orientation(after.kings[BLACK], BLACK)};
    const auto append_threat = [&](const square_t from, const square_t to,
                                   const piece_t attacker, const piece_t target,
                                   const std::span<feature_buffer_t, 2> buffers,
                                   std::array<size_t, 2>& counts) {
        if constexpr (Physical) {
            const auto type = attacker.type();
            const auto target_type = target.type();
            if (type == NO_TYPE || type == K || target_type == NO_TYPE)
                return;
            const int mapped = target_map[type - 1][target_type - 1];
            if (mapped < 0)
                return;
            const bool deduplicate = type == target_type &&
                (attacker.side() != target.side() || type != P);
            const auto offset = 16 * mapped + threat_row_color(from, attacker, target);
            for (const side_t side : {WHITE, BLACK}) {
                if (!incremental[side])
                    continue;
                const auto oriented_from = uint8_t(from) ^ flips[side];
                const auto oriented_to = uint8_t(to) ^ flips[side];
                if (deduplicate && oriented_from < oriented_to)
                    continue;
                const auto row = type == P
                    ? direct_threat_row(from, attacker, target, mapped, oriented_from, oriented_to, side)
                    : threat_rows.geometry[type][oriented_from][oriented_to] + offset;
                append(buffers, counts, side, row);
            }
        } else {
            const auto edge = threat_edge(attacker, target);
            if (edge.base[WHITE] == THREAT_INPUTS)
                return;
            for (const side_t side : {WHITE, BLACK}) {
                if (!incremental[side])
                    continue;
                const auto index = oriented_threat_index(edge, attacker.type(), from, to, flips[side], side);
                if (index < THREAT_INPUTS)
                    append(buffers, counts, side, index);
            }
        }
    };
#if defined(__AVX512VBMI__)
    if (changed.size() == 2) {
        rayspace_pair_threats(before, after, old_board, new_board, changed,
            [&](auto from, auto to, auto attacker, auto target, bool is_after) {
                if (is_after)
                    append_threat(from, to, attacker, target, added, added_count);
                else
                    append_threat(from, to, attacker, target, removed, removed_count);
            });
    } else if (changed.size() == 1) {
        for (const square_t square : changed) {
            rayspace_threats(before, old_board, square, changed,
                [&](auto from, auto to, auto attacker, auto target) {
                    append_threat(from, to, attacker, target, removed, removed_count);
                });
            rayspace_threats(after, new_board, square, changed,
                [&](auto from, auto to, auto attacker, auto target) {
                    append_threat(from, to, attacker, target, added, added_count);
                });
        }
    } else
#endif
    {
        const auto rooks = before.by_type[R] | after.by_type[R] |
            before.by_type[Q] | after.by_type[Q];
        const auto bishops = before.by_type[B] | after.by_type[B] |
            before.by_type[Q] | after.by_type[Q];
        const auto knights = before.by_type[N] | after.by_type[N];
        auto affected = changed;
        for (const square_t square : changed) {
            affected |= rook(square, {}) & rooks;
            affected |= bishop(square, {}) & bishops;
            affected |= knight(square) & knights;
            affected |= (pawn(square, WHITE) | pawn(square, BLACK)) & pawns;
        }
        for (const square_t from : affected) {
            const auto old_piece = before.pieces[from];
            const auto new_piece = after.pieces[from];
            const auto old_targets = attacks(old_piece.type(), from, before.occupied,
                                             old_piece.side()) & before.occupied;
            const auto new_targets = attacks(new_piece.type(), from, after.occupied,
                                             new_piece.side()) & after.occupied;
            const bool same = old_piece == new_piece;
            const auto old_changed = same ? (old_targets & ~new_targets) | (old_targets & changed) :
                old_targets;
            const auto new_changed = same ? (new_targets & ~old_targets) | (new_targets & changed) :
                new_targets;
            for (const square_t to : old_changed)
                append_threat(from, to, old_piece, before.pieces[to], removed, removed_count);
            for (const square_t to : new_changed)
                append_threat(from, to, new_piece, after.pieces[to], added, added_count);
        }
    }

    const auto append_pairs = [&](const feature_state_t& state,
                                  const std::span<feature_buffer_t, 2> buffers,
                                  std::array<size_t, 2>& counts) {
        auto remaining = state.by_type[P];
        // Keep unchanged partners, but visit pairs with two changed endpoints only once.
        for (const square_t from : remaining & changed) {
            remaining.reset(from);
            const auto color = state.pieces[from].side();
            for (const square_t to : remaining & pawn_pair_files[from.file()])
                for (const side_t side : {WHITE, BLACK})
                    if (incremental[side])
                        append(buffers, counts, side, oriented_pair_index(
                            flips[side], from, to, color, state.pieces[to].side(), side));
        }
    };
    if (!(changed & pawns).empty()) {
        append_pairs(before, removed, removed_count);
        append_pairs(after, added, added_count);
    }

    const auto minors = before.by_type[N] | after.by_type[N] | before.by_type[B] | after.by_type[B];
    if (!minors.empty() && (!(changed & pawns).empty() || !(changed & minors).empty())) {
        const auto white_pawn = _mm512_set1_epi8(std::bit_cast<char>(piece_t{WHITE, P}));
        const auto pawns_of = [&](const feature_state_t& state) {
            const squares_t white{squares_e(_mm512_cmpeq_epi8_mask(
                _mm512_loadu_si512(state.pieces.data()), white_pawn))};
            return std::array{white, state.by_type[P] & ~white};
        };
        const auto old_pawns = pawns_of(before);
        const auto new_pawns = pawns_of(after);
        const auto changed_pawns = uint64_t(changed & pawns);
        for (const square_t square : minors) {
            const auto old_piece = before.pieces[square];
            const auto new_piece = after.pieces[square];
            // An unchanged piece keeps its features unless a pawn in its zone changed
            if (old_piece == new_piece && (changed_pawns &
                    (old_piece.type() == N ? trio_zones.knight : trio_zones.bishop)
                        [old_piece.side()][square]) == 0)
                continue;
            auto old_zone = trio_pawns(old_piece, square, old_pawns[WHITE], old_pawns[BLACK]);
            auto new_zone = trio_pawns(new_piece, square, new_pawns[WHITE], new_pawns[BLACK]);
            if (old_piece == new_piece) {
                if (old_zone == new_zone)
                    continue;
                // A knight has one feature per pawn, so common pawns stay
                if (old_piece.type() == N) {
                    const auto common = old_zone & new_zone;
                    old_zone ^= common;
                    new_zone ^= common;
                }
            }
            for (const side_t side : {WHITE, BLACK}) {
                if (!incremental[side])
                    continue;
                trio_features(old_piece, square, old_zone, flips[side], side,
                    [&](const uint32_t index) { append(removed, removed_count, side, index); });
                trio_features(new_piece, square, new_zone, flips[side], side,
                    [&](const uint32_t index) { append(added, added_count, side, index); });
            }
        }
    }
    std::array<std::array<std::span<uint32_t>, 2>, 2> result;
    for (const side_t side : {WHITE, BLACK}) {
        assert(removed_count[side] <= MAX_ACTIVE && added_count[side] <= MAX_ACTIVE);
        result[side] = {std::span{removed[side]}.first(removed_count[side]),
                        std::span{added[side]}.first(added_count[side])};
    }
    return result;
}

std::unique_ptr<nnue_t> load(const std::string_view filename) {
    return std::unique_ptr<nnue_t>(new nnue_t(filename));
}

nnue_t::nnue_t(const std::string_view filename) {
    std::ifstream stream{std::string{filename}, std::ios::binary};
    if (!stream)
        throw std::runtime_error{"unable to open NNUE network: " + std::string{filename}};
    if (read_integer<uint32_t>(stream) != 0x6A448AFA ||
        read_integer<uint32_t>(stream) != 0x21B0FEF5)
        throw std::runtime_error{"unsupported NNUE network format: " + std::string{filename}};
    const auto description_size = read_integer<uint32_t>(stream);
    if (description_size > 4096)
        throw std::runtime_error{"invalid NNUE network description length"};
    std::array<char, 4096> description;
    read_bytes(stream, description.data(), description_size);
    if (read_integer<uint32_t>(stream) != 0x5A7AB1E5 ||
        read_integer<uint32_t>(stream) != SLOTS)
        throw std::runtime_error{"unsupported NNUE stack table"};
    const auto stored_stacks = read_integer<uint32_t>(stream);
    if (stored_stacks == 0 || stored_stacks > SLOTS)
        throw std::runtime_error{"invalid NNUE stack count"};
    std::array<uint16_t, SLOTS> fallbacks;
    for (auto& fallback : fallbacks) {
        fallback = read_integer<uint16_t>(stream);
        if (fallback >= SLOTS)
            throw std::runtime_error{"invalid NNUE stack fallback"};
    }
    size_t count = 0;
    for (size_t raw = 0; raw < SLOTS; ++raw)
        if (fallbacks[raw] == raw)
            stack_indices[raw] = static_cast<uint16_t>(count++);
    if (count != stored_stacks)
        throw std::runtime_error{"inconsistent NNUE stack count"};
    for (size_t raw = 0; raw < SLOTS; ++raw) {
        const auto fallback = fallbacks[raw];
        if (fallbacks[fallback] != fallback)
            throw std::runtime_error{"invalid NNUE stack fallback chain"};
        stack_indices[raw] = stack_indices[fallback];
    }
    if (read_integer<uint32_t>(stream) != 0x18F93E06)
        throw std::runtime_error{"unsupported NNUE feature transformer"};
    read_bytes(stream, feature_layer.biases, sizeof(feature_layer.biases));
    read_bytes(stream, feature_layer.weights, sizeof(feature_layer.weights));
    auto destinations = std::make_unique<decltype(threat_rows.from_feature)>(threat_rows.from_feature);
    std::array<bool, THREAT_INPUTS> seen{};
    for (const auto row : *destinations) {
        if (row >= THREAT_INPUTS || seen[row])
            throw std::logic_error{"invalid NNUE threat row layout"};
        seen[row] = true;
    }
    for (size_t index = 0; index < THREAT_INPUTS; ++index)
        while ((*destinations)[index] != index) {
            const auto other = (*destinations)[index];
            std::ranges::swap_ranges(feature_layer.weights[index], feature_layer.weights[other]);
            std::swap((*destinations)[index], (*destinations)[other]);
        }
    // Lane-local byte unpacks must produce consecutive int16 accumulator lanes.
    const auto order = _mm512_setr_epi64(0, 4, 1, 5, 2, 6, 3, 7);
    for (auto& row : feature_layer.weights)
        for (size_t offset = 0; offset < L1; offset += 64)
            _mm512_store_si512(row + offset,
                _mm512_permutexvar_epi64(order, _mm512_load_si512(row + offset)));
    for (auto& layer : std::span{hidden_layers}.first(stored_stacks)) {
        if (read_integer<uint32_t>(stream) != 0x63337116)
            throw std::runtime_error{"unsupported NNUE layer stack"};
        read_affine<L1>(stream, layer.biases1, layer.weights1);
        read_affine<2 * L2>(stream, layer.biases2, layer.weights2);
        layer.bias3 = read_integer<int32_t>(stream);
        read_bytes(stream, layer.weights3, sizeof(layer.weights3));
    }
    if (stream.peek() != std::ios::traits_type::eof())
        throw std::runtime_error{"unexpected trailing data in NNUE network: " + std::string{filename}};
}

void nnue_t::initialize(accumulator_t& entry) const noexcept {
    std::ranges::copy(feature_layer.biases, entry.accumulation);
}

void nnue_t::initialize(entry_t& entry) const noexcept {
    initialize(static_cast<accumulator_t&>(entry));
    entry.feature_count = 0;
}

void nnue_t::update(accumulator_t& entry, const std::span<const uint32_t> removed,
                    const std::span<const uint32_t> added) const noexcept {
    update_impl<false>(entry, removed, added);
}

void nnue_t::update_rows(accumulator_t& entry, const std::span<const uint32_t> removed,
                         const std::span<const uint32_t> added) const noexcept {
    update_impl<true>(entry, removed, added);
}

template<bool Physical>
void nnue_t::update_impl(accumulator_t& entry, const std::span<const uint32_t> removed,
                         const std::span<const uint32_t> added) const noexcept {
    if (removed.empty() && added.empty())
        return;
    const auto weight = [&](const uint32_t index) {
        return feature_layer.weights[
            !Physical && index < THREAT_INPUTS ? threat_rows.from_feature[index] : index];
    };
    constexpr size_t registers = 16;
    const auto ones = _mm512_set1_epi8(1);
    const auto zero = _mm512_setzero_si512();
    const auto bias = _mm512_set1_epi8(-128);
    const auto signs = _mm512_set1_epi16(-255);
    for (size_t base = 0; base < L1; base += registers * 32) {
        __m512i accumulation[registers];
        for (size_t i = 0; i < registers; ++i)
            accumulation[i] = _mm512_load_si512(entry.accumulation + base + i * 32);
        const auto apply_pairs = [&]<bool Add>(const std::span<const uint32_t> features) {
            for (size_t index = 0; index + 1 < features.size(); index += 2) {
                const auto* first = weight(features[index]) + base;
                const auto* second = weight(features[index + 1]) + base;
                for (size_t i = 0; i < registers; i += 2) {
                    const auto a = _mm512_load_si512(first + i * 32);
                    const auto b = _mm512_load_si512(second + i * 32);
                    const auto low = _mm512_maddubs_epi16(ones, _mm512_unpacklo_epi8(a, b));
                    const auto high = _mm512_maddubs_epi16(ones, _mm512_unpackhi_epi8(a, b));
                    if constexpr (Add) {
                        accumulation[i] = _mm512_add_epi16(accumulation[i], low);
                        accumulation[i + 1] = _mm512_add_epi16(accumulation[i + 1], high);
                    } else {
                        accumulation[i] = _mm512_sub_epi16(accumulation[i], low);
                        accumulation[i + 1] = _mm512_sub_epi16(accumulation[i + 1], high);
                    }
                }
            }
        };
        apply_pairs.template operator()<false>(removed);
        apply_pairs.template operator()<true>(added);
        const bool odd_removed = removed.size() % 2;
        const bool odd_added = added.size() % 2;
        if (odd_removed && odd_added) {
            const auto* remove = weight(removed.back()) + base;
            const auto* add = weight(added.back()) + base;
            // Unsigned byte biases cancel in the (+1, -1) dot product.
            for (size_t i = 0; i < registers; i += 2) {
                const auto a = _mm512_xor_si512(_mm512_load_si512(add + i * 32), bias);
                const auto b = _mm512_xor_si512(_mm512_load_si512(remove + i * 32), bias);
                accumulation[i] = _mm512_add_epi16(accumulation[i],
                    _mm512_maddubs_epi16(_mm512_unpacklo_epi8(a, b), signs));
                accumulation[i + 1] = _mm512_add_epi16(accumulation[i + 1],
                    _mm512_maddubs_epi16(_mm512_unpackhi_epi8(a, b), signs));
            }
        } else if (odd_removed || odd_added) {
            const auto* row = weight(odd_added ? added.back() : removed.back()) + base;
            for (size_t i = 0; i < registers; i += 2) {
                const auto weight = _mm512_load_si512(row + i * 32);
                const auto low = _mm512_srai_epi16(_mm512_unpacklo_epi8(zero, weight), 8);
                const auto high = _mm512_srai_epi16(_mm512_unpackhi_epi8(zero, weight), 8);
                if (odd_added) {
                    accumulation[i] = _mm512_add_epi16(accumulation[i], low);
                    accumulation[i + 1] = _mm512_add_epi16(accumulation[i + 1], high);
                } else {
                    accumulation[i] = _mm512_sub_epi16(accumulation[i], low);
                    accumulation[i + 1] = _mm512_sub_epi16(accumulation[i + 1], high);
                }
            }
        }
        for (size_t i = 0; i < registers; ++i)
            _mm512_store_si512(entry.accumulation + base + i * 32, accumulation[i]);
    }
}

size_t stack_index(const position_t& position) noexcept {
    const auto side = position.side();
    const size_t queens = 2 * !position.by(side, Q).empty() + !position.by(~side, Q).empty();
    const auto pawns = position.by(P);
    constexpr squares_t queen_side{a, b, c, d};
    const size_t layout = pawns.empty() ? 2 :
        !(pawns & queen_side).empty() && !(pawns & ~queen_side).empty() ? 0 : 1;
    const auto non_officers = position.by(P, K);
    const bool many = (position.by(WHITE) & ~non_officers).size() >= 2 ||
        (position.by(BLACK) & ~non_officers).size() >= 2;
    const size_t count = position.by().size();
    assert(count >= 2 && count <= 32);
    return (((count - 1) / 4 * 4 + queens) * 3 + layout) * 2 + many;
}

int16_t nnue_t::evaluate(const accumulator_t& us, const accumulator_t& them,
                        const position_t& position) const noexcept {
    const size_t bucket = layer_stack(position);
    alignas(64) uint8_t transformed[L1];
    const accumulator_t* perspectives[] = {&us, &them};
    for (size_t p = 0; p < 2; ++p)
        for (size_t i = 0; i < L1 / 2; ++i) {
            const int first = std::clamp(int(perspectives[p]->accumulation[i]), 0, 255);
            const int second = std::clamp(int(perspectives[p]->accumulation[i + L1 / 2]), 0, 255);
            transformed[p * (L1 / 2) + i] = static_cast<uint8_t>(first * second / 512);
        }

    const auto& layer = hidden_layers[bucket];
    alignas(64) int32_t first[32];
    alignas(64) int32_t second[32];
    alignas(64) uint8_t first_activations[64];
    alignas(64) uint8_t second_activations[128];
    affine(transformed, layer.weights1, layer.biases1, first);
    activate(first, first_activations, 7);
    affine(first_activations, layer.weights2, layer.biases2, second);
    std::ranges::copy(first_activations, second_activations);
    activate(second, second_activations + 64, 6);
    auto sum = _mm512_setzero_si512();
    for (size_t i = 0; i < 128; i += 64)
        sum = _mm512_dpbusd_epi32(sum, _mm512_load_si512(second_activations + i),
                                 _mm512_load_si512(layer.weights3 + i));
    const int64_t output = int64_t(layer.bias3) + _mm512_reduce_add_epi32(sum) +
        int64_t(first[30]) - first[31];
    return static_cast<int16_t>((output * 9600 / 16384) / 16);
}

size_t nnue_t::layer_stack(const position_t& position) const noexcept {
    return stack_indices[stack_index(position)];
}

}
