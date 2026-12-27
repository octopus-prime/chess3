module;

#include <cassert>
#include <span>
#include <immintrin.h>
#include <cstdint>
#include <cstring>
#include <tuple>
#include <functional>

module core.position;

import :decl;
import core.attacks.lookup;

namespace chess {

constexpr __v64qu AllSquares = {
  0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63};

size_t splat_leapers(const square_t from, const squares_t to, const std::span<move_t> buffer) noexcept {
    if (to.empty())
        return 0;
    // assert(count <= 8);  // max 8 attacks
    constexpr square_e placeholder{0};
    const __v8hu vec_from = _mm_set1_epi16(move_t(from, placeholder));
    const __v8hu vec_to = _mm_cvtepi8_epi16(_mm512_castsi512_si128(_mm512_maskz_compress_epi8(to, AllSquares)));
    const __v8hu moves = vec_from | vec_to << 6;// move_t::TO_SQ_SHIFT;
    _mm_storeu_si128(reinterpret_cast<__m128i*>(buffer.data()), moves);
    return to.size();
}

size_t splat_sliders(const square_t from, const squares_t to, const std::span<move_t> buffer) noexcept {
    if (to.empty())
        return 0;
    // assert(count <= 16);  // max 16 attacks
    constexpr square_e placeholder{0};
    const __v16hu vec_from = _mm256_set1_epi16(move_t(from, placeholder));
    const __v16hu vec_to = _mm256_cvtepi8_epi16(_mm512_castsi512_si128(_mm512_maskz_compress_epi8(to, AllSquares)));
    const __v16hu moves = vec_from | vec_to << 6; //move_t::TO_SQ_SHIFT;
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(buffer.data()), moves);
    return to.size();
}

size_t splat_queens(const square_t from, const squares_t to, const std::span<move_t> buffer) noexcept {
    if (to.empty())
        return 0;
    // assert(count <= 32);  // max 32 attacks
    constexpr square_e placeholder{0};
    const __v32hu vec_from = _mm512_set1_epi16(move_t(from, placeholder));
    const __v32hu vec_to = _mm512_cvtepi8_epi16(_mm512_castsi512_si256(_mm512_maskz_compress_epi8(to, AllSquares)));
    const __v32hu moves = vec_from | vec_to << 6; //move_t::TO_SQ_SHIFT;
    _mm512_storeu_si512(reinterpret_cast<__m512i*>(buffer.data()), moves);
    return to.size();
}

size_t splat_pawns(const int16_t offset, const squares_t to, const std::span<move_t> buffer) noexcept {
    if (to.empty())
        return 0;
    // assert(count <= 8);  // max 8 attacks
    const __v8hu vec_to    = _mm_cvtepi8_epi16(_mm512_castsi512_si128(_mm512_maskz_compress_epi8(to, AllSquares)));
    const __v8hu vec_from  = vec_to + offset;
    const __v8hu moves = vec_from | vec_to << 6;
    _mm_storeu_si128(reinterpret_cast<__m128i*>(buffer.data()), moves);
    return to.size();
}

size_t splat_promotions(const int16_t offset, const square_t to, const std::span<move_t> buffer) noexcept {
    constexpr __v8hu vec_promo{Q, R, B, N, 0, 0, 0, 0};
    // assert(from >= 0 && from < MAX_SQUARE);
    // assert(buffer.size() >= 4);
    const __v8hu vec_to = _mm_set1_epi16(to);
    const __v8hu vec_from = vec_to + offset;
    const __v8hu moves = vec_from | vec_to << 6 | vec_promo << 12;
    _mm_storel_epi64(reinterpret_cast<__m128i*>(buffer.data()), moves);
    return 4;
}

std::span<move_t> position_t::generate_all_moves(const std::span<move_t, 256> buffer) const noexcept {
    const squares_t all_targets = ~by(side());
    return buffer.first(generate_moves<false>(all_targets, all_targets, buffer));
}

std::span<move_t> position_t::generate_tactical_moves(const std::span<move_t, 256> buffer) const noexcept {
    const squares_t captures = by(~side());
    const squares_t promotion_rank{side() == WHITE ? _8 : _1};
    return buffer.first(generate_moves<false>(captures, captures | en_passant() | promotion_rank, buffer));
}

bool position_t::has_legal_move() const noexcept {
    const squares_t targets = ~by(side());
    return generate_moves<true>(targets, targets, {}) != 0;
}

template<bool FirstOnly>
size_t position_t::generate_moves(const squares_t filter, const squares_t pawn_filter,
                                  const std::span<move_t> buffer) const noexcept {
    using namespace attacks::lookup;

    const side_t side = this->side();
    const squares_t occupied = by();
    const squares_t empty = ~occupied;
    const squares_t enemies = by(~side);
    const squares_t us = by(side);
    const square_t ksq = by(side, K).front();
    squares_t targets = filter;
    squares_t pawn_targets = pawn_filter;
    size_t count{};
    const auto batch = [&](const auto splat, const auto origin, const squares_t destinations) {
        if constexpr (FirstOnly) {
            return !destinations.empty();
        } else {
            count += splat(origin, destinations, buffer.subspan(count));
            return false;
        }
    };
    const auto promotions = [&](const int16_t offset, const squares_t destinations) {
        for (const square_t to : destinations)
            count += splat_promotions(offset, to, buffer.subspan(count));
    };

    squares_t attacked;
    if constexpr (FirstOnly) {
        if (_checkers.empty()) {
            const squares_t pawns = by(side, P);
            const squares_t pushable = pawns & (side == WHITE ? empty >> 8 : empty << 8);
            if (pushable) {
                // Removing the pawn is a sufficient safety check; a push that
                // maintains a blocking line is handled by the normal pin logic.
                const squares_t without_pawn = occupied & ~squares_t{pushable.front()};
                if (!(rook(ksq, without_pawn) & by(~side, R, Q)) &&
                    !(bishop(ksq, without_pawn) & by(~side, B, Q)))
                    return 1;
            }
        }
        const squares_t without_king = occupied & ~squares_t{ksq};
        for (const square_t to : king(ksq) & targets)
            if (!(king(to) & by(~side, K)) && !(knight(to) & by(~side, N)) &&
                !(pawn(to, side) & by(~side, P)) &&
                !(rook(to, without_king) & by(~side, R, Q)) &&
                !(bishop(to, without_king) & by(~side, B, Q)))
                return 1;
    } else {
        attacked = attacked_by(~side);
        batch(splat_leapers, ksq, king(ksq) & targets & ~attacked);
    }

    if (_checkers.size() > 1)
        return count;

    if (_checkers.size() == 1) {
        targets &= line(ksq, _checkers.front());
        pawn_targets &= line(ksq, _checkers.front());
    } else if (!FirstOnly && filter == ~us) {
        // A legal orthodox castle already implies a legal king move to its transit square.
        if (side == WHITE) {
            if ((castling() & squares_t{h1}) && !(by() & squares_t{f1, g1}) && !(attacked & squares_t{e1, f1, g1}))
                buffer[count++] = {e1, g1};
            if ((castling() & squares_t{a1}) && !(by() & squares_t{b1, c1, d1}) && !(attacked & squares_t{e1, d1, c1}))
                buffer[count++] = {e1, c1};
        } else {
            if ((castling() & squares_t{h8}) && !(by() & squares_t{f8, g8}) && !(attacked & squares_t{e8, f8, g8}))
                buffer[count++] = {e8, g8};
            if ((castling() & squares_t{a8}) && !(by() & squares_t{b8, c8, d8}) && !(attacked & squares_t{e8, d8, c8}))
                buffer[count++] = {e8, c8};
        }
    }

    const auto [snipers, pinned] = find_snipers_and_blockers(side);

    for (const square_t from : by(side, N) & ~pinned)
        if (batch(splat_leapers, from, knight(from) & targets))
            return 1;

    const auto find_valid = [&](const square_t from, squares_t valid) {
        if (pinned[from]) {
            for (const square_t sniper : snipers) {
                const squares_t pin_line = line(ksq, sniper);
                if (pin_line[from]) {
                    valid &= pin_line;
                    break;
                }
            }
        }
        return valid;
    };

    for (const square_t from : by(side, B))
        if (batch(splat_sliders, from, bishop(from, occupied) & find_valid(from, targets)))
            return 1;

    for (const square_t from : by(side, R))
        if (batch(splat_sliders, from, rook(from, occupied) & find_valid(from, targets)))
            return 1;

    for (const square_t from : by(side, Q))
        if (batch(splat_queens, from, queen(from, occupied) & find_valid(from, targets)))
            return 1;

    const squares_t pawns = by(side, P) & ~pinned;

    if (side == WHITE) {
        const squares_t push1 = (pawns << 8) & empty & pawn_targets;
        const squares_t push2 = ((pawns & squares_t{_2}) << 8 & empty) << 8 & empty & pawn_targets;
        const squares_t left  = (pawns << 7) & ~squares_t{h} & enemies & pawn_targets;
        const squares_t right = (pawns << 9) & ~squares_t{a} & enemies & pawn_targets;
        if constexpr (FirstOnly) {
            if (left | right | push1 | push2)
                return 1;
        } else {
            batch(splat_pawns, -7, left & ~squares_t{_8});
            batch(splat_pawns, -9, right & ~squares_t{_8});
            batch(splat_pawns, -8, push1 & ~squares_t{_8});
            batch(splat_pawns, -16, push2);
            promotions(-7, left & squares_t{_8});
            promotions(-9, right & squares_t{_8});
            promotions(-8, push1 & squares_t{_8});
        }

        for (const square_t from : by(side, P) & pinned) {
            const squares_t pawns{from};
            const squares_t valid = find_valid(from, pawn_targets);
            const squares_t push1 = (pawns << 8) & empty;
            const squares_t push2 = ((pawns & squares_t{_2}) << 8 & empty) << 8 & empty;
            const squares_t left  = (pawns << 7) & ~squares_t{h} & enemies;
            const squares_t right = (pawns << 9) & ~squares_t{a} & enemies;
            const squares_t moves = (push1 | push2 | left | right) & valid;
            if constexpr (FirstOnly) {
                if (moves)
                    return 1;
            } else {
                batch(splat_leapers, from, moves & ~squares_t{_8});
                for (const square_t to : moves & squares_t{_8})
                    count += splat_promotions(from - to, to, buffer.subspan(count));
            }
        }
    } else {
        const squares_t push1 = (pawns >> 8) & empty & pawn_targets;
        const squares_t push2 = ((pawns & squares_t{_7}) >> 8 & empty) >> 8 & empty & pawn_targets;
        const squares_t left  = (pawns >> 9) & ~squares_t{h} & enemies & pawn_targets;
        const squares_t right = (pawns >> 7) & ~squares_t{a} & enemies & pawn_targets;
        if constexpr (FirstOnly) {
            if (left | right | push1 | push2)
                return 1;
        } else {
            batch(splat_pawns, +9, left & ~squares_t{_1});
            batch(splat_pawns, +7, right & ~squares_t{_1});
            batch(splat_pawns, +8, push1 & ~squares_t{_1});
            batch(splat_pawns, +16, push2);
            promotions(+9, left & squares_t{_1});
            promotions(+7, right & squares_t{_1});
            promotions(+8, push1 & squares_t{_1});
        }

        for (const square_t from : by(side, P) & pinned) {
            const squares_t pawns{from};
            const squares_t valid = find_valid(from, pawn_targets);
            const squares_t push1 = (pawns >> 8) & empty;
            const squares_t push2 = ((pawns & squares_t{_7}) >> 8 & empty) >> 8 & empty;
            const squares_t left  = (pawns >> 9) & ~squares_t{h} & enemies;
            const squares_t right = (pawns >> 7) & ~squares_t{a} & enemies;
            const squares_t moves = (push1 | push2 | left | right) & valid;
            if constexpr (FirstOnly) {
                if (moves)
                    return 1;
            } else {
                batch(splat_leapers, from, moves & ~squares_t{_1});
                for (const square_t to : moves & squares_t{_1})
                    count += splat_promotions(from - to, to, buffer.subspan(count));
            }
        }
    }

    for (const square_t to : en_passant()) {
        const square_t psq{to.file(), side == WHITE ? _5 : _4};
        // The checking pawn is captured on psq, not on the destination.
        if (_checkers.size() == 1 && !pawn_targets[to] && !_checkers[psq])
            continue;
        for (const square_t from : by(side, P) & pawn(to, ~side)) {
            if (find_valid(from, squares_t{to}).empty())
                continue;
            const squares_t occ = (occupied & ~squares_t{psq, from}) | squares_t{to};
            if (!(rook(ksq, occ) & by(~side, R, Q)).empty() || !(bishop(ksq, occ) & by(~side, B, Q)).empty())
                continue;
            if constexpr (FirstOnly)
                return 1;
            else
                buffer[count++] = {from, to};
        }
    }

    return count;
}

std::tuple<squares_t, squares_t> position_t::find_snipers_and_blockers(const side_t side) const noexcept {
    using namespace attacks::lookup;

    const square_t ksq = by(side, K).front();

    squares_t snipers{};
    squares_t blockers{};

    auto scan = [&](const direction_e direction, const squares_t candidates, auto&& find_nearest) {
        const squares_t sniper_candidates = ray(ksq, direction) & candidates;
        if (sniper_candidates.empty())
            return;
        const square_t sniper = std::invoke(find_nearest, sniper_candidates);
        const squares_t between = line(ksq, sniper) & by() & ~squares_t{ksq, sniper};
        const squares_t blocker_candidates = between & by(side);
        if (between.size() != 1 || blocker_candidates.empty())
            return;
        const square_t blocker = blocker_candidates.front();
        snipers.set(sniper);
        blockers.set(blocker);
    };

    const squares_t rooks = by(~side, R, Q);
    scan(NORTH, rooks, &squares_t::front);
    scan(SOUTH, rooks, &squares_t::back);
    scan(EAST, rooks, &squares_t::front);
    scan(WEST, rooks, &squares_t::back);
    const squares_t bishops = by(~side, B, Q);
    scan(NORTH_EAST, bishops, &squares_t::front);
    scan(NORTH_WEST, bishops, &squares_t::front);
    scan(SOUTH_EAST, bishops, &squares_t::back);
    scan(SOUTH_WEST, bishops, &squares_t::back);

    return {snipers, blockers};
}

} // namespace chess
