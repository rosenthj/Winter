#include "benchmark.h"
#include "board.h"
#include "commands.h"
#include "net_evaluation.h"
#include "search.h"

#include <vector>
#include <string>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>

namespace commands {

void PrintBoard(Board &board, const StrArgs) {
  board.Print();
}

void PrintMoves(Board &board, const StrArgs) {
  std::vector<Move> moves = board.GetMoves<kNonQuiescent>();
  for (unsigned int i = 0; i < moves.size(); i++) {
    std::cout << parse::MoveToString(moves[i]) << std::endl;
  }
}

void PrintMovesSorted(Board &board, const StrArgs) {
  std::vector<Move> moves = search::GetSortedMovesML(board);
  for (unsigned int i = 0; i < moves.size(); i++) {
    std::cout << parse::MoveToString(moves[i]) << std::endl;
  }
}

void CheckIfDraw(Board &board, const StrArgs) {
  std::cout << board.IsDraw() << std::endl;
}

void PerftTest(Board &board, const StrArgs tokens) {
  benchmark::PerftSuite(tokens[1]);
}

void SymmetryTest(Board &board, const StrArgs) {
  benchmark::SymmetrySuite();
}

void SEE(Board &board, const StrArgs tokens) {
  Move move = parse::StringToMove(tokens[1]);
  std::cout << board.NonNegativeSEE(move) << std::endl;
}

void SEEValueCommand(Board &board, const StrArgs tokens) {
  for (Move move : board.GetMoves<kNonQuiescent>()) {
    if (parse::MoveToString(move) == tokens[1]) {
      std::cout << board.SEEValue(move) << std::endl;
      return;
    }
  }
  std::cout << "no such legal move" << std::endl;
}

void Perft(Board &board, const StrArgs tokens) {
  int index = 1;
  Depth depth = atoi(tokens[index++].c_str());
  std::vector<Move> moves = board.GetMoves<kNonQuiescent>();
  uint64_t sum = 0;
  Time begin = now();
  for (Move move : moves) {
    board.Make(move);
    long perft_result = search::Perft(board, depth-1);
    board.UnMake();
    std::cout << parse::MoveToString(move) << " depth: " << (depth-1)
        << " perft: " << perft_result << std::endl;
    sum += perft_result;
  }
  std::cout << "Ended perft" << std::endl;
  Time end = now();
  auto time_used = std::chrono::duration_cast<Milliseconds>(end-begin);
  std::cout << "depth: " << depth << " perft: " << sum << " time: " << time_used.count()
      << " nps: " << ((sum * 1000) / (time_used.count() + 1)) << std::endl;
}

void GetFEN(Board &board, const StrArgs) {
  std::vector<std::string> fen = board.GetFen();
  for (std::string fen_token : fen) {
    std::cout << fen_token << " ";
  }
  std::cout << std::endl;
}

void CheckIfRepetitionPossible(Board &board, const StrArgs) {
  std::vector<Move> moves = board.GetMoves<kNonQuiescent>();
  if (board.MoveInListCanRepeat(moves)) {
    std::cout << "yes" << std::endl;
  }
  else {
    std::cout << "no" << std::endl;
  }
}

void PrintBitboards(Board &board, const StrArgs) {
  board.PrintBitBoards();
}

void EvaluateBoard(Board &board, const StrArgs) {
  std::cout << net_evaluation::ScoreBoard(board).to_wpct() << std::endl;
}

namespace {

// Rebuilds the board of one training row from its feature columns: 64 * piece_type + square for
// white pieces (pawn = 0 ... king = 5, a1 = 0), 384 more for black, then the castling rights
// WQ, WK, BQ, BK at 768..771. Rows are standardized to white to move and carry no en passant
// square. The rights say which wing but not which rook, so each one goes to the outermost rook
// of its wing on the back rank, and a right with no such rook is dropped.
std::vector<std::string> row_to_fen_tokens(const std::vector<uint16_t> &cols, const bool white_to_move) {
  std::array<char, 64> squares;
  squares.fill(0);
  const char kPieceChars[] = "PNBRQKpnbrqk";
  bool rights[4] = { false, false, false, false };
  for (uint16_t col : cols) {
    if (col >= 768) {
      rights[col - 768] = true;
    }
    else {
      squares[col % 64] = kPieceChars[col / 64];
    }
  }
  std::string placement;
  for (int rank = 7; rank >= 0; --rank) {
    int empty = 0;
    for (int file = 0; file < 8; ++file) {
      char c = squares[rank * 8 + file];
      if (!c) {
        ++empty;
        continue;
      }
      if (empty) placement += std::to_string(empty);
      empty = 0;
      placement += c;
    }
    if (empty) placement += std::to_string(empty);
    if (rank) placement += '/';
  }
  std::string castling;
  for (int color = 0; color < 2; ++color) {
    const int rank = color ? 7 : 0;
    const char king = color ? 'k' : 'K', rook = color ? 'r' : 'R', base = color ? 'a' : 'A';
    int king_file = -1;
    for (int file = 0; file < 8; ++file) {
      if (squares[rank * 8 + file] == king) king_file = file;
    }
    if (king_file < 0) continue;
    // Kingside first, matching the order Winter's own FEN output uses.
    if (rights[2 * color + 1]) {
      for (int file = 7; file > king_file; --file) {
        if (squares[rank * 8 + file] == rook) { castling += char(base + file); break; }
      }
    }
    if (rights[2 * color]) {
      for (int file = 0; file < king_file; ++file) {
        if (squares[rank * 8 + file] == rook) { castling += char(base + file); break; }
      }
    }
  }
  if (castling.empty()) castling = "-";
  return { placement, white_to_move ? "w" : "b", castling, "-" };
}

}

namespace {

// What QS's own SEE filter says about one position: whether any move QS would search passes
// it, the best SEEValue among those moves, and how many there are.
struct SEESummary {
  float any, best, moves;
};

SEESummary SummarizeSEE(Board &board) {
  if (board.InCheck()) {
    // QS searches every evasion here, so nothing can be ruled out.
    return { 1, 10000, static_cast<float>(board.GetMoves<kQuiescent>().size()) };
  }
  std::vector<Move> moves = board.GetMoves<kQuiescent>();
  SEESummary s = { 0, -10000, static_cast<float>(moves.size()) };
  for (Move move : moves) {
    // The filter QuiescentSearch applies before searching a move.
    if (GetMoveType(move) == kEnPassant || board.NonNegativeSEE(move)) {
      s.any = 1;
    }
    s.best = std::max(s.best, static_cast<float>(board.SEEValue(move)));
  }
  return s;
}

// The cheapest form of the quiet test: stop at the first move QS would search.
bool AnySEEMove(Board &board) {
  if (board.InCheck()) {
    return true;
  }
  for (Move move : board.GetMoves<kQuiescent>()) {
    if (GetMoveType(move) == kEnPassant || board.NonNegativeSEE(move)) {
      return true;
    }
  }
  return false;
}

}

// seelabel <in> <out>: for every row of <in> (the qslabel input format), appends six float32
// to <out>: SummarizeSEE of the row (white to move), then of the row with black to move as if
// white had passed (all NaN when white is in check). A row whose position has no move passing
// QS's SEE filter gets QS's static score back, so its gap is zero.
// Prints the mean time per position of the early-exit quiet test and of a full evaluation
// from scratch, for comparing costs.
void SEELabel(Board &, const StrArgs tokens) {
  if (tokens.size() < 3) {
    std::cout << "usage: seelabel <in> <out>" << std::endl;
    return;
  }
  const bool chess960 = settings::get_chess960_mode();
  settings::set_chess960_mode(true);
  std::ifstream in(tokens[1], std::ios::binary);
  std::ofstream out(tokens[2], std::ios::binary);
  std::vector<uint16_t> cols;
  size_t rows = 0, timed = 0;
  double quiet_ns = 0, eval_ns = 0, empty_ns = 0;
  volatile bool sink_b = false;
  volatile float sink_f = 0;
  uint8_t n;
  while (in.read(reinterpret_cast<char*>(&n), 1)) {
    cols.resize(n);
    in.read(reinterpret_cast<char*>(cols.data()), 2 * n);
    std::array<float, 6> result;
    result.fill(std::nanf(""));
    Board board;
    board.SetBoard(row_to_fen_tokens(cols, true));
    SEESummary s = SummarizeSEE(board);
    result[0] = s.any; result[1] = s.best; result[2] = s.moves;
    if (!board.InCheck()) {
      Board passed;
      passed.SetBoard(row_to_fen_tokens(cols, false));
      SEESummary p = SummarizeSEE(passed);
      result[3] = p.any; result[4] = p.best; result[5] = p.moves;
    }
    // Timing, on the row as stored: an empty interval, the quiet test, an evaluation.
    Time t0 = now();
    Time t1 = now();
    sink_b = AnySEEMove(board);
    Time t2 = now();
    sink_f = net_evaluation::ScoreBoard(board).to_wpct();
    Time t3 = now();
    empty_ns += std::chrono::duration<double, std::nano>(t1 - t0).count();
    quiet_ns += std::chrono::duration<double, std::nano>(t2 - t1).count();
    eval_ns += std::chrono::duration<double, std::nano>(t3 - t2).count();
    ++timed;
    out.write(reinterpret_cast<const char*>(result.data()), sizeof(result));
    ++rows;
  }
  (void)sink_b; (void)sink_f;
  settings::set_chess960_mode(chess960);
  std::cout << "seelabel " << rows << " ns_per_position quiet_test " << quiet_ns / timed
            << " eval_from_scratch " << eval_ns / timed << " timer " << empty_ns / timed << std::endl;
}

// qslabel <in> <out>: for every training row in <in>, written by WinterTraining's qs_label.py
// as a uint8 column count followed by that many uint16 feature columns, appends four float32
// to <out>: the static evaluation and the quiescence search score of the row (white to move),
// then the same two with black to move instead, as if white had passed. All four are expected
// scores for the side to move. The pass is skipped (NaN) when white is in check.
// Only quiescence searches run, so the correction history stays empty and every static score
// is the raw network output.
// qslabel <in> <out> nosee: the same with QS searching every capture rather than only those
// with non-negative SEE, so a capture SEE misjudges cannot hide a gain.
// Prints the rows and the QS nodes searched: in total and the most for one row.
void QSLabel(Board &, const StrArgs tokens) {
  if (tokens.size() < 3) {
    std::cout << "usage: qslabel <in> <out> [nosee]" << std::endl;
    return;
  }
  const bool nosee = tokens.size() > 3 && tokens[3] == "nosee";
  search::SetQSSEEPruning(!nosee);
  size_t max_nodes = 0;
  const size_t nodes_at_start = search::MainThreadNodes();
  const bool chess960 = settings::get_chess960_mode();
  settings::set_chess960_mode(true);
  std::ifstream in(tokens[1], std::ios::binary);
  std::ofstream out(tokens[2], std::ios::binary);
  std::vector<uint16_t> cols;
  size_t rows = 0;
  uint8_t n;
  while (in.read(reinterpret_cast<char*>(&n), 1)) {
    cols.resize(n);
    in.read(reinterpret_cast<char*>(cols.data()), 2 * n);
    std::array<float, 4> result;
    result.fill(std::nanf(""));
    Board board;
    board.SetBoard(row_to_fen_tokens(cols, true));
    const size_t row_start = search::MainThreadNodes();
    result[0] = net_evaluation::ScoreBoard(board).to_wpct();
    result[1] = search::QSearch(board).to_wpct();
    if (!board.InCheck()) {
      Board passed;
      passed.SetBoard(row_to_fen_tokens(cols, false));
      result[2] = net_evaluation::ScoreBoard(passed).to_wpct();
      result[3] = search::QSearch(passed).to_wpct();
    }
    max_nodes = std::max(max_nodes, search::MainThreadNodes() - row_start);
    out.write(reinterpret_cast<const char*>(result.data()), sizeof(result));
    ++rows;
  }
  settings::set_chess960_mode(chess960);
  search::SetQSSEEPruning(true);
  std::cout << "qslabel " << rows << " nodes " << search::MainThreadNodes() - nodes_at_start
            << " max_nodes_per_row " << max_nodes << std::endl;
}

}
