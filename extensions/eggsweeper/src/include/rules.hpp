#pragma once

#include "duckdb.hpp"

namespace duckdb {
namespace eggsweeper {

struct Preset {
	const char *name;
	int32_t width;
	int32_t height;
	int32_t eggs;
};

//! In the order of the keys 1, 2 and 3 of the terminal game.
extern const Preset PRESETS[3];

struct Config {
	int32_t width = PRESETS[0].width;
	int32_t height = PRESETS[0].height;
	int32_t eggs = PRESETS[0].eggs;
	//! Together with the first reveal, the seed fixes where the eggs are.
	int64_t seed = 0;
	bool has_seed = false;

	//! Name of the preset with this size and number of eggs, or "custom".
	string Difficulty() const;
};

void ApplyPreset(const string &name, Config &config);
void Validate(const Config &config);

//! The game's schema in the default database of `context`, as written in SQL. It names the database, because
//! `eggsweeper.games` alone is ambiguous once a database is itself called eggsweeper.
string GameSchema(ClientContext &context);

//! Each function below returns the SQL statements, separated by semicolons, that do its work on the tables of
//! `schema`. A new game and a move end with a query for the board.
string SetupSql(const string &schema);
string NewGameSql(const string &schema, const Config &config);
string RevealSql(const string &schema, int32_t x, int32_t y);
string FlagSql(const string &schema, int32_t x, int32_t y);
string ChordSql(const string &schema, int32_t x, int32_t y);

} // namespace eggsweeper
} // namespace duckdb
