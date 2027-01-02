module;

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <chrono>
#include <stop_token>
#include <limits>

export module engine.engine;

export import core.move;
export import types.square;
export import types.score;
export import types.ply;
export import types.side;
import core.position;
import engine.transposition;
import engine.killer;
import engine.history;
import engine.evaluator;

export namespace chess {

// Factor for the soft limit: less time while the best move stays the same,
// more after it changed or the score fell since the previous iteration.
constexpr double soft_limit_scale(const int stable_iterations, const int score_drop) noexcept {
    const double stability = 1.4 - 0.1 * std::min(stable_iterations, 8);
    const double falling = 1.0 + std::clamp(score_drop, 0, 100) / 200.0;
    return stability * falling;
}

struct engine_t final {
    explicit engine_t(const std::string_view fen) noexcept;
    score_t operator()(const ply_t depth, const std::chrono::steady_clock::duration duration) noexcept;
    score_t run(ply_t depth, std::chrono::steady_clock::duration hard_limit,
                std::chrono::steady_clock::duration soft_limit, size_t node_limit,
                std::stop_token stop, bool wait_for_stop = false,
                std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now()) noexcept;
    size_t nodes() const noexcept;
    size_t full() const noexcept;
    std::span<move_t> extract_pv(const std::span<move_t, MAX_PLY> buffer, ply_t max_length) noexcept;

    void setup(const std::string_view fen, const std::string_view moves) noexcept;
    void reset() noexcept;
    void clear() noexcept;

    side_t side() const noexcept;

private:
    score_t asearch(const score_t eval, const ply_t depth) noexcept;
    template <bool PV>
    score_t search(ply_t depth, ply_t height, score_t alpha, score_t beta) noexcept;
    score_t qsearch(ply_t height, score_t alpha, score_t beta) noexcept;
    score_t evaluate() noexcept;
    void update_eval_history(ply_t height, score_t static_eval) noexcept;
    bool interrupted() const noexcept;

    position_t _position;
    transposition_t _transposition;
    killer_t _killer;
    history_t _history;
    continuation_history_t _continuation;
    // Static eval of the node at each height, if it is not in check and its current move is quiet
    std::array<std::optional<score_t>, MAX_PLY> _quiet_parent_evals{};
    evaluator_t _evaluator;
    size_t _nodes;
    std::chrono::steady_clock::time_point _end;
    size_t _node_limit = std::numeric_limits<size_t>::max();
    std::stop_token _stop;
#ifdef CHESS_MOVEGEN_STATS
    struct {
        size_t full_lists{};
        size_t in_check{};
        size_t reverse_futility{};
        size_t null_attempts{};
        size_t null_cutoffs{};
        size_t tt_move_cutoffs{};
        size_t tactical_cutoffs{};
        size_t killer_cutoffs{};
    } _movegen_stats;
#endif
};

} // namespace chess
