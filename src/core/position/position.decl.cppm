module;

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>

export module core.position:decl;

export import types.hash;
export import types.square;
export import types.type;
export import types.piece;
export import types.side;
export import types.squares;
export import types.score;
export import core.move;

export namespace chess {

struct position_t final {
  struct state_t final {
    squares_t checkers;
    squares_t special;
    hash_t hash;
    move_t last_move;
    piece_t captured;
    square_t captured_square;
    uint8_t halfmove;
    uint8_t repetition;
  };
  struct stack_t final {
    constexpr stack_t() noexcept;
    constexpr void clear() noexcept;
    constexpr void push(const state_t& state) noexcept;
    constexpr void pop() noexcept;
    constexpr const state_t& top() const noexcept;
    constexpr std::span<const state_t> data() const noexcept;
  private:
      std::array<state_t, 1024> _data;
      size_t _size;
  };
  constexpr position_t() noexcept;
  constexpr position_t(const std::string_view fen) noexcept;
  constexpr void setup(const std::string_view fen) noexcept;
  constexpr piece_t at(const square_t square) const noexcept;
  constexpr const std::array<piece_t, MAX_SQUARE>& pieces() const noexcept;
  constexpr squares_t by() const noexcept;
  constexpr squares_t by(const side_t side) const noexcept;
  constexpr squares_t by(const type_t type) const noexcept;
  constexpr squares_t by(const piece_t piece) const noexcept;
  constexpr squares_t by(const side_t side, const type_t type) const noexcept;
  constexpr squares_t by(const type_t type1, const type_t type2) const noexcept;
  constexpr squares_t by(const side_t side, const type_t type1, const type_t type2) const noexcept;
  constexpr side_t side() const noexcept;
  constexpr hash_t hash() const noexcept;
  constexpr move_t last_move() const noexcept;
  constexpr squares_t checkers() const noexcept;
  constexpr squares_t en_passant() const noexcept;
  constexpr squares_t castling() const noexcept;
  constexpr squares_t attacked_by(const side_t side) const noexcept;
  constexpr squares_t attackers_of(const square_t square) const noexcept;
  constexpr bool check() const noexcept;
  constexpr bool check(const move_t move) const noexcept;
  constexpr bool tactical(const move_t move) const noexcept;
  constexpr int mvv_lva(const move_t move) const noexcept;
  constexpr score_t see(const move_t move) const noexcept;
  constexpr bool threefold_repetition() const noexcept;
  // Threefold, or a single repetition of a position less than `height` plies ago.
  constexpr bool repetition_draw(const int height) const noexcept;
  constexpr bool fifty_move_rule() const noexcept;
  constexpr bool insufficient_material() const noexcept;
  constexpr uint8_t repetition() const noexcept;
  constexpr uint8_t halfmove() const noexcept;

  std::span<move_t> generate_all_moves(const std::span<move_t, 256> buffer) const noexcept;
  std::span<move_t> generate_tactical_moves(const std::span<move_t, 256> buffer) const noexcept;
  bool has_legal_move() const noexcept;
  std::tuple<squares_t, squares_t> find_snipers_and_blockers(const side_t side) const noexcept;

  constexpr void do_move(const move_t move) noexcept;
  constexpr void undo_move(const move_t move) noexcept;
  constexpr void do_null_move() noexcept;
  constexpr void undo_null_move() noexcept;

private:
  constexpr uint8_t find_repetitions(const hash_t hash, const uint8_t halfmove) const noexcept;
  template<bool FirstOnly>
  size_t generate_moves(squares_t filter, squares_t pawn_filter, std::span<move_t> buffer) const noexcept;

  std::array<piece_t, MAX_SQUARE> _piece_at_square;
  std::array<squares_t, MAX_TYPE> _occupied_by_type;
  std::array<squares_t, MAX_SIDE> _occupied_by_side;
  squares_t _checkers;
  squares_t _special; // castle and ep
  hash_t _hash;
  move_t _last_move;
  side_t _side;
  uint8_t _halfmove;
  uint8_t _repetition;
  stack_t _stack;
};

} // namespace chess
