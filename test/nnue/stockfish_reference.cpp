#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>
#include <string_view>
#include "position.h"
#include "nnue/network.h"
#include "nnue/nnue_accumulator.h"
#include "nnue/nnue_misc.h"

// Build against Stockfish, not chess3, to generate independent evaluation references.
int main(int argc, char** argv) {
    using namespace Stockfish;
    using namespace Stockfish::Eval::NNUE;
    if (argc != 2)
        return 2;
    auto network = std::make_unique<Network>();
    EvalFile file;
    const auto path = std::filesystem::absolute(argv[1]);
    network->load_external(path.parent_path(), path.filename(), file);
    if (!file.current) {
        std::cerr << "Stockfish could not load " << path << '\n';
        return 3;
    }
    auto cache = std::make_unique<AccumulatorCaches>(*network);
    auto stack = std::make_unique<AccumulatorStack>();
    std::string fen;
    while (std::getline(std::cin, fen)) {
        Position position;
        const auto error = position.set(fen, false);
        // Synthetic routing positions can fail this legality check after setup is complete.
        if (error && std::string_view(error->what()) != "Unsupported position. King can be captured.") {
            std::cerr << "Stockfish could not set " << fen << ": " << error->what() << '\n';
            return 4;
        }
        stack->reset();
        const auto score = network->evaluate(position, *stack, *cache);
        const auto trace = network->trace_evaluate(position, *stack, *cache);
        std::cout << score << ' ' << trace.correctBucket;
        for (const Color side : {WHITE, BLACK}) {
            std::vector<uint32_t> indices;
            const auto king = position.square<KING>(side);
            for (Bitboard pieces = position.pieces(); pieces;) {
                const auto square = pop_lsb(pieces);
                indices.push_back(59808 + 4560 + TrioFeatureSet::Dimensions +
                    PSQFeatureSet::block_offset(PSQFeatureSet::block(position, side)) +
                    PSQFeatureSet::make_index(side, square, position.piece_on(square), king));
            }
            // Stockfish lists the other features as weight pointers, so map them back to indices
            static const auto features = [] {
                auto all = ThreatFeatureSet::features_of_rows();
                std::vector<uint32_t> result(all.begin(), all.end());
                for (const auto feature : PairFeatureSet::features_of_rows())
                    result.push_back(59808 + feature);
                for (const auto feature : TrioFeatureSet::features_of_rows())
                    result.push_back(59808 + 4560 + feature);
                return result;
            }();
            static const std::vector<ThreatWeightType> weights(features.size() * L1);
            RowLists lists;
            ThreatFeatureSet::list_active_rows(side, position, weights.data(), lists);
            PairFeatureSet::list_active_rows(side, position, weights.data(), lists);
            TrioFeatureSet::list_active_rows(side, position, weights.data(), lists);
            for (auto row = &lists.rows[RowLists::MaxRows]; row != lists.added; ++row) {
                const auto memory = size_t(reinterpret_cast<const ThreatWeightType*>(*row) -
                                           weights.data()) / L1;
                indices.push_back(features.at(memory));
            }
            std::sort(indices.begin(), indices.end());
            uint64_t hash = 14695981039346656037ULL;
            for (const auto index : indices)
                hash = (hash ^ index) * 1099511628211ULL;
            std::cout << ' ' << hash;
        }
        std::cout << '\n';
    }
}
