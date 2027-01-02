#include <iostream>
#include <sstream>
#include <string>
#include <chrono>
#include <limits>
#include <cstdint>

#include "test_support.hpp"

import engine.uci;

namespace {

constexpr bool test_clock_budget() {
    using namespace std::chrono_literals;
    const auto initial = chess::clock_budget(1000, 0, 40, 20);
    const auto late = chess::clock_budget(40, 0, 3, 20);
    const auto last = chess::clock_budget(100, 0, 1, 20);
    const auto increment = chess::clock_budget(1000, 100, 25, 20);
    const auto huge = chess::clock_budget(1000, 0, std::numeric_limits<int64_t>::max(), 5000);
    const auto no_reserve = chess::clock_budget(1000, 0, 40, 0);
    const auto low_clock = chess::clock_budget(500, 2000, 25, 20);
    const auto flagging = chess::clock_budget(1, 0, 25, 20);
    const auto small_increment = chess::clock_budget(1000, 10, 25, 20);
    return initial.soft == 5ms && initial.hard == 15ms &&
        small_increment.soft == 35ms && small_increment.hard == 105ms &&
        late.soft == 5ms && late.hard == 5ms &&
        last.soft == 80ms && last.hard == 80ms &&
        increment.soft == 111ms && increment.hard == 333ms &&
        low_clock.soft == 400ms && low_clock.hard == 400ms &&
        flagging.soft == 0ms && flagging.hard == 0ms &&
        huge.soft == 5ms && huge.hard == 5ms &&
        no_reserve.soft == 25ms && no_reserve.hard == 75ms;
}

static_assert(test_clock_budget());

struct cout_capture_t final {
    std::ostringstream output;
    std::streambuf* previous = std::cout.rdbuf(output.rdbuf());

    ~cout_capture_t() {
        std::cout.rdbuf(previous);
    }
};

}

bool run_uci_tests() {
    cout_capture_t capture;
    chess::uci_t uci;
    std::istringstream commands{
        "uci\n"
        "isready\n"
        "ucinewgame\n"
        "isready\n"
        "unknown\n"
        "uci\n"
        "isready\n"
    };
    uci(commands);
    bool passed = test_support::check(test_clock_budget(),
                                      "clock budgets reserve overhead not covered by increment and always allow a search");
    passed &= test_support::check(commands.eof(), "UCI returns at end of input");

    std::istringstream empty;
    uci(empty);
    passed &= test_support::check(empty.eof(), "UCI accepts empty input");

    std::istringstream quit{"quit\nisready\n"};
    uci(quit);
    std::string remaining;
    std::getline(quit, remaining);
    passed &= test_support::check(remaining == "isready", "UCI quit stops consuming commands");

    const std::string identification =
        "id name chess3\nid author me\n"
        "option name Hash type spin default 16 min 1 max 65536\n"
        "option name Clear Hash type button\n"
        "option name Move Overhead type spin default 20 min 0 max 5000\nuciok\n";
    passed &= test_support::check(
        capture.output.str() == identification + "readyok\nreadyok\n" + identification + "readyok\n",
        "UCI identification and readiness responses; new game, unknown commands and quit are silent");
    return passed;
}
