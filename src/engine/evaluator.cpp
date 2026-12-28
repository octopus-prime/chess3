module;

#include <cstdint>
#include <algorithm>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <cassert>

module engine.evaluator;

import types.square;
import types.score;
import types.side;
import types.piece;
import types.squares;
import core.attacks.lookup;
import nnue.nnue;

namespace chess {

namespace {

constexpr int square_color(square_t square) noexcept {
    return (int(square.file()) + int(square.rank())) & 1;
}

int king_distance(square_t from, square_t to) noexcept {
    return std::max(std::abs(from.file() - to.file()), std::abs(from.rank() - to.rank()));
}

int corner_distance(square_t king, square_t bishop) noexcept {
    const int file = king.file();
    const int rank = king.rank();
    // Manhattan distance gives a gradient along the edge from the wrong corner.
    return square_color(bishop) == square_color(a1)
        ? std::min(file + rank, 14 - file - rank)
        : std::min(file + 7 - rank, 7 - file + rank);
}

int box_area(square_t king, square_t major) noexcept {
    const auto span = [](int king_axis, int piece_axis) {
        return king_axis < piece_axis ? piece_axis : king_axis > piece_axis ? 7 - piece_axis : 8;
    };
    return span(king.file(), major.file()) * span(king.rank(), major.rank());
}

}

std::optional<score_t> evaluate_endgame(const position_t& position) noexcept {
    const auto occupied = position.by();
    const auto count = occupied.size();
    if (count != 3 && count != 4)
        return std::nullopt;

    const auto pieces = occupied & ~position.by(K);
    const side_t weak = (pieces & position.by(WHITE)).empty() ? WHITE : BLACK;
    if (pieces & position.by(weak))
        return std::nullopt;

    const auto bishops = position.by(B);
    const bool bishop_knight = count == 4 && bishops.size() == 1 && !position.by(N).empty();
    if (count == 3) {
        if (position.by(R, Q).empty())
            return std::nullopt;
    } else if (bishops.size() == 2) {
        if (square_color(bishops.front()) == square_color(bishops.back()))
            return DRAW;
    } else if (!bishop_knight) {
        return std::nullopt;
    }

    const auto strong = ~weak;
    const auto defender = position.by(weak, K).front();
    const auto attacker = position.by(strong, K).front();
    const auto escapes = attacks::lookup::king(defender) & ~position.attacked_by(strong);
    if (position.side() == weak &&
        ((escapes & pieces) || (escapes.empty() && !position.check())))
        return DRAW;

    const int file = defender.file();
    const int rank = defender.rank();
    const int file_edge = std::min(file, 7 - file);
    const int rank_edge = std::min(rank, 7 - rank);
    const int edge = 3 - std::min(file_edge, rank_edge);
    int drive = 128 * edge;
    if (bishop_knight) {
        const int distance = corner_distance(defender, bishops.front());
        drive = 96 * (7 - distance) + 192 * std::max(0, 3 - distance) + 40 * edge;
    } else if (!bishops.empty()) {
        drive += 64 * (6 - file_edge - rank_edge);
    } else {
        drive += 6 * (64 - box_area(defender, pieces.front()));
    }
    const int approach = 8 * (7 - king_distance(attacker, defender));
    const int restriction = 12 * (8 - int(escapes.size()));
    const int knight_support = bishop_knight
        ? 6 * (7 - king_distance(position.by(N).front(), defender)) : 0;
    const auto score = score_e(10000 + drive + approach + restriction + knight_support);
    return position.side() == strong ? score : score_e(-score);
}

evaluator_t::evaluator_t()
    : _nnue(nnue::load()), _entries(std::make_unique<nnue::entry_t[]>(MAX_SIDE * MAX_SQUARE)),
      _stack(std::make_unique<frame_t[]>(MAX_PLY)) {
    for (size_t index = 0; index < MAX_SIDE * MAX_SQUARE; ++index)
        _nnue->initialize(_entries[index]);
}

void evaluator_t::reset_stack() noexcept {
    _height = 0;
    _stack[0].state.reset();
}

void evaluator_t::push() noexcept {
    assert(_height + 1 < MAX_PLY);
    _stack[++_height].state.reset();
}

void evaluator_t::pop() noexcept {
    assert(_height > 0);
    --_height;
}

score_t evaluator_t::evaluate_incremental(const position_t& position) noexcept {
    if (const auto endgame = evaluate_endgame(position))
        return *endgame;

    auto& current = _stack[_height];
    if (!current.state) {
        size_t ancestor = _height;
        while (ancestor > 0 && !_stack[--ancestor].state) {}
        const auto& previous = _stack[ancestor];
        current.state.emplace(position);
        const auto& state = *current.state;
        std::array<bool, 2> incremental{};
        for (const side_t side : {WHITE, BLACK})
            incremental[side] = ancestor < _height && previous.state &&
                nnue::compatible(*previous.state, state, side);
        std::array<std::span<uint32_t>, 2> features;
        if (incremental[WHITE] != incremental[BLACK]) {
            const auto side = incremental[WHITE] ? BLACK : WHITE;
            features[side] = nnue::active_rows(position, side, _features[side]);
        } else if (!incremental[WHITE])
            features = nnue::active_rows(position, _features);
        std::array<std::array<std::span<uint32_t>, 2>, 2> changes;
        if (incremental[WHITE] || incremental[BLACK])
            changes = _nnue->changed_rows(*previous.state, state, _removed, _added);
        for (const side_t side : {WHITE, BLACK}) {
            auto& entry = current.entries[side];
            if (incremental[side]) {
                std::ranges::copy(previous.entries[side].accumulation, entry.accumulation);
                _nnue->update_rows(entry, changes[side][0], changes[side][1]);
            } else {
                const auto& cached = refresh(position, side, features[side]);
                std::ranges::copy(cached.accumulation, entry.accumulation);
            }
        }
    }
    const auto side = position.side();
    return score_e(_nnue->evaluate(current.entries[side], current.entries[~side], position));
}

score_t evaluator_t::evaluate(const position_t& position) noexcept {
    if (const auto endgame = evaluate_endgame(position))
        return *endgame;

    const auto features = nnue::active_rows(position, _features);
    const nnue::entry_t& t = refresh(position, position.side(), features[position.side()]);
    const nnue::entry_t& o = refresh(position, ~position.side(), features[~position.side()]);
    auto score = _nnue->evaluate(t, o, position);
    // score -= score * position.halfmove() / 212;
    return score_e(score);
}

const nnue::entry_t& evaluator_t::refresh(const position_t& position, const side_e side,
                                        const std::span<const uint32_t> features) noexcept {
    auto king = position.by(side, K).front();
    auto& entry = _entries[static_cast<size_t>(side) * MAX_SQUARE + static_cast<size_t>(king)];
    size_t removed_count = 0;
    size_t added_count = 0;
    const auto previous = std::span{entry.features}.first(entry.feature_count);
    // Mark cached features, then clear those still present in the new position.
    for (const auto feature : previous)
        _membership[feature] = 1;
    for (const auto feature : features) {
        _added[side][added_count] = feature;
        added_count += !_membership[feature];
        _membership[feature] = 0;
    }
    for (const auto feature : previous) {
        _removed[side][removed_count] = feature;
        removed_count += _membership[feature];
        _membership[feature] = 0;
    }
    _nnue->update_rows(entry, std::span{_removed[side]}.first(removed_count),
                  std::span{_added[side]}.first(added_count));
    std::ranges::copy(features, entry.features.begin());
    entry.feature_count = features.size();

    return entry;
}

} // namespace chess
