module;

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <immintrin.h>
#include <limits>
#include <span>
#include <type_traits>

module engine.ordering;

namespace chess {
namespace {

constexpr size_t lanes = 16;
constexpr size_t network_capacity = 4 * lanes;
constexpr int index_bits = std::bit_width(network_capacity - 1);

__mmask16 active_lanes(const size_t count) noexcept {
    return static_cast<__mmask16>((1u << count) - 1);
}

template<size_t Width, size_t Stride, size_t Blocks>
void bitonic_stage(std::array<__m512i, Blocks>& keys) noexcept {
    if constexpr (Stride < lanes) {
        constexpr auto partners = [] {
            std::array<int, lanes> indices{};
            for (size_t i = 0; i < lanes; ++i)
                indices[i] = static_cast<int>(i ^ Stride);
            return indices;
        }();
        constexpr auto maxima = [] {
            unsigned mask = 0;
            for (size_t i = 0; i < lanes; ++i)
                if (((i & Width) == 0) == ((i & Stride) == 0))
                    mask |= 1u << i;
            return static_cast<__mmask16>(mask);
        }();
        for (size_t block = 0; block < Blocks; ++block) {
            const __m512i a = keys[block];
            const __m512i b = _mm512_permutexvar_epi32(_mm512_loadu_si512(partners.data()), a);
            const auto mask = ((block * lanes) & Width) == 0
                ? maxima : static_cast<__mmask16>(~maxima);
            keys[block] = _mm512_mask_max_epi32(_mm512_min_epi32(a, b), mask, a, b);
        }
    } else {
        for (size_t block = 0; block < Blocks; ++block) {
            const size_t partner = block ^ (Stride / lanes);
            if (block < partner) {
                const __m512i a = keys[block];
                const __m512i b = keys[partner];
                const __m512i high = _mm512_max_epi32(a, b);
                const __m512i low = _mm512_min_epi32(a, b);
                const bool descending = ((block * lanes) & Width) == 0;
                keys[block] = descending ? high : low;
                keys[partner] = descending ? low : high;
            }
        }
    }

    if constexpr (Stride > 1)
        bitonic_stage<Width, Stride / 2>(keys);
    else if constexpr (Width < Blocks * lanes)
        bitonic_stage<Width * 2, Width>(keys);
}

template<size_t Blocks>
void sort_network(const std::span<scored_move_t> moves) noexcept {
    const __m512i lane = _mm512_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7,
                                          8, 9, 10, 11, 12, 13, 14, 15);
    const __m512i padding = _mm512_set1_epi32(std::numeric_limits<int32_t>::min());
    std::array<__m512i, Blocks> records{}, keys;
    for (size_t block = 0; block < Blocks; ++block) {
        const size_t offset = block * lanes;
        if (offset >= moves.size()) {
            keys[block] = padding;
            continue;
        }
        const auto active = active_lanes(std::min(lanes, moves.size() - offset));
        records[block] = _mm512_maskz_loadu_epi32(active, moves.data() + offset);
        // The signed score orders the keys; a lower input index wins ties.
        const __m512i score = _mm512_and_si512(records[block], _mm512_set1_epi32(-65536));
        const __m512i tie = _mm512_sub_epi32(
            _mm512_set1_epi32(static_cast<int>(network_capacity - 1 - offset)), lane);
        keys[block] = _mm512_mask_mov_epi32(padding, active,
            _mm512_or_si512(_mm512_srai_epi32(score, 16 - index_bits), tie));
    }

    bitonic_stage<2, 1>(keys);

    for (size_t offset = 0; offset < moves.size(); offset += lanes) {
        const __m512i index = _mm512_xor_si512(
            keys[offset / lanes], _mm512_set1_epi32(static_cast<int>(network_capacity - 1)));
        __m512i sorted;
        if constexpr (Blocks == 1) {
            sorted = _mm512_permutexvar_epi32(index, records[0]);
        } else {
            sorted = _mm512_permutex2var_epi32(records[0], index, records[1]);
            if constexpr (Blocks == 4) {
                const auto upper = _mm512_test_epi32_mask(index, _mm512_set1_epi32(32));
                const __m512i high = _mm512_permutex2var_epi32(records[2], index, records[3]);
                sorted = _mm512_mask_mov_epi32(sorted, upper, high);
            }
        }
        _mm512_mask_storeu_epi32(moves.data() + offset,
                                 active_lanes(std::min(lanes, moves.size() - offset)), sorted);
    }
}

void sort_small(const std::span<scored_move_t> moves) noexcept {
    __m512i sorted = _mm512_set1_epi32(std::bit_cast<int32_t>(moves.front()));
    for (size_t i = 1; i < moves.size(); ++i) {
        const __m512i move = _mm512_set1_epi32(std::bit_cast<int32_t>(moves[i]));
        // Compare only the signed score; move bits must not break ties.
        const __m512i scores = _mm512_srai_epi32(sorted, 16);
        const __mmask16 inactive = static_cast<__mmask16>(0xffffu << i);
        const __mmask16 less = _mm512_cmplt_epi32_mask(
            scores, _mm512_set1_epi32(moves[i].score)) | inactive;
        sorted = _mm512_mask_expand_epi32(move, static_cast<__mmask16>(less - 1), sorted);
    }
    _mm512_mask_storeu_epi32(moves.data(), active_lanes(moves.size()), sorted);
}

} // namespace

void sort_scored_moves(const std::span<scored_move_t> moves) noexcept {
    if (moves.size() <= 1)
        return;

    static_assert(sizeof(move_t) == sizeof(uint16_t));
    static_assert(std::is_standard_layout_v<scored_move_t>);
    static_assert(std::is_trivially_copyable_v<scored_move_t>);
    static_assert(sizeof(scored_move_t) == sizeof(int32_t));
    static_assert(offsetof(scored_move_t, move) == 0);
    static_assert(offsetof(scored_move_t, score) == 2);
    static_assert(std::endian::native == std::endian::little);

    const size_t count = std::min(moves.size(), network_capacity);
    const auto prefix = moves.first(count);
    if (count <= 8)
        sort_small(prefix);
    else if (count <= lanes)
        sort_network<1>(prefix);
    else if (count <= 2 * lanes)
        sort_network<2>(prefix);
    else
        sort_network<4>(prefix);

    for (size_t i = count; i < moves.size(); ++i) {
        const scored_move_t move = moves[i];
        size_t j = i;
        while (j > 0 && moves[j - 1].score < move.score) {
            moves[j] = moves[j - 1];
            --j;
        }
        moves[j] = move;
    }
}

} // namespace chess
