#pragma once

#include "rules.hpp"

namespace duckdb {
namespace eggsweeper {

//! Plays full-screen on the controlling terminal until the player quits, and returns the rows of
//! `eggsweeper.games` for the games that were on screen.
//!
//! The game holds no state of its own: every move is a PRAGMA run on a second connection to the database of
//! `context`, and the screen is drawn from the `eggsweeper` views. With `board` it starts a new game; without, it
//! continues the game in the tables, or starts one of the same size when that game is over.
//! Throws when the process has no terminal, and when `context` is inside a transaction that the caller began.
vector<vector<Value>> PlayInTerminal(ClientContext &context, optional_ptr<const Config> board);

} // namespace eggsweeper
} // namespace duckdb
