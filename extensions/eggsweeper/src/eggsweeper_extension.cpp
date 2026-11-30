#define DUCKDB_EXTENSION_MAIN

#include "eggsweeper_extension.hpp"

#include "rules.hpp"
#include "terminal_game.hpp"

#include "duckdb/catalog/catalog.hpp"
#include "duckdb/catalog/catalog_entry/table_catalog_entry.hpp"
#include "duckdb/common/exception.hpp"
#include "duckdb/function/pragma_function.hpp"
#include "duckdb/function/table_function.hpp"
#include "duckdb/main/database_manager.hpp"
#include "duckdb/main/extension/extension_loader.hpp"

namespace duckdb {

using eggsweeper::Config;

namespace {

FunctionSignature BoardSignature() {
	FunctionSignature signature;
	signature.AddParameter("difficulty", LogicalType::VARCHAR, Value(LogicalType::VARCHAR));
	signature.AddKeywordOnly("width", LogicalType::INTEGER, Value(LogicalType::INTEGER));
	signature.AddKeywordOnly("height", LogicalType::INTEGER, Value(LogicalType::INTEGER));
	signature.AddKeywordOnly("eggs", LogicalType::INTEGER, Value(LogicalType::INTEGER));
	signature.AddKeywordOnly("seed", LogicalType::BIGINT, Value(LogicalType::BIGINT));
	return signature;
}

//! Returns whether the call named any part of the board.
bool ReadBoard(const vector<Value> &values, const named_argument_map_t &named, Config &config) {
	bool given = false;
	if (!values.empty() && !values[0].IsNull()) {
		eggsweeper::ApplyPreset(values[0].GetValue<string>(), config);
		given = true;
	}
	for (const auto &entry : named) {
		if (entry.second.IsNull()) {
			continue;
		}
		given = true;
		const auto &name = entry.first.GetIdentifierName();
		if (name == "width") {
			config.width = entry.second.GetValue<int32_t>();
		} else if (name == "height") {
			config.height = entry.second.GetValue<int32_t>();
		} else if (name == "eggs") {
			config.eggs = entry.second.GetValue<int32_t>();
		} else if (name == "seed") {
			config.seed = entry.second.GetValue<int64_t>();
			config.has_seed = true;
		}
	}
	eggsweeper::Validate(config);
	return given;
}

string NewGamePragma(ClientContext &context, const FunctionParameters &parameters) {
	Config config;
	ReadBoard(parameters.values, parameters.named_parameters, config);
	return eggsweeper::NewGameSql(eggsweeper::GameSchema(context), config);
}

template <string (*MOVE)(const string &, int32_t, int32_t)>
string MovePragma(ClientContext &context, const FunctionParameters &parameters) {
	const QualifiedName cells(DatabaseManager::GetDefaultDatabase(context), Identifier("eggsweeper"),
	                          Identifier("cells"));
	if (!Catalog::GetEntry<TableCatalogEntry>(context, cells, OnEntryNotFound::RETURN_NULL)) {
		throw InvalidInputException("There is no game yet. Start one with PRAGMA eggsweeper_new.");
	}
	if (parameters.values[0].IsNull() || parameters.values[1].IsNull()) {
		throw InvalidInputException("x and y must not be NULL");
	}
	return MOVE(eggsweeper::GameSchema(context), parameters.values[0].GetValue<int32_t>(),
	            parameters.values[1].GetValue<int32_t>());
}

struct PlayBindData : public TableFunctionData {
	bool has_board = false;
	Config board;
};

struct PlayState : public GlobalTableFunctionState {
	bool played = false;
	vector<vector<Value>> rows;
	idx_t offset = 0;
};

unique_ptr<FunctionData> PlayBind(ClientContext &, TableFunctionBindInput &input, vector<LogicalType> &return_types,
                                  vector<Identifier> &names) {
	auto bind_data = make_uniq<PlayBindData>();
	bind_data->has_board = ReadBoard(input.inputs, input.named_parameters, bind_data->board);

	// The terminal game returns rows of eggsweeper.games as they are, so these follow its CREATE TABLE.
	names = {Identifier("game"),   Identifier("difficulty"), Identifier("width"),
	         Identifier("height"), Identifier("eggs"),       Identifier("seed"),
	         Identifier("status"), Identifier("started_at"), Identifier("seconds")};
	return_types = {LogicalType::INTEGER, LogicalType::VARCHAR,      LogicalType::INTEGER,
	                LogicalType::INTEGER, LogicalType::INTEGER,      LogicalType::BIGINT,
	                LogicalType::VARCHAR, LogicalType::TIMESTAMP_TZ, LogicalType::DOUBLE};
	return std::move(bind_data);
}

unique_ptr<GlobalTableFunctionState> PlayInit(ClientContext &, TableFunctionInitInput &) {
	return make_uniq<PlayState>();
}

// The game runs on the first scan, not at bind: EXPLAIN and PREPARE must not take over the terminal.
void PlayScan(ClientContext &context, TableFunctionInput &data, DataChunk &output) {
	auto &bind_data = data.bind_data->Cast<PlayBindData>();
	auto &state = data.global_state->Cast<PlayState>();
	if (!state.played) {
		state.played = true;
		state.rows = eggsweeper::PlayInTerminal(context, bind_data.has_board ? &bind_data.board : nullptr);
	}
	const idx_t count = MinValue<idx_t>(STANDARD_VECTOR_SIZE, state.rows.size() - state.offset);
	for (idx_t row = 0; row < count; row++) {
		for (idx_t column = 0; column < output.ColumnCount(); column++) {
			output.data[column].Append(state.rows[state.offset + row][column]);
		}
	}
	state.offset += count;
}

void LoadInternal(ExtensionLoader &loader) {
	loader.RegisterFunction(TableFunction("eggsweeper", BoardSignature(), PlayScan, PlayBind, PlayInit));
	loader.RegisterFunction(PragmaFunction::PragmaCall("eggsweeper_new", NewGamePragma, BoardSignature()));

	const auto cell =
	    FunctionSignature().AddParameter("x", LogicalType::INTEGER).AddParameter("y", LogicalType::INTEGER);
	loader.RegisterFunction(PragmaFunction::PragmaCall("eggsweeper_reveal", MovePragma<eggsweeper::RevealSql>, cell));
	loader.RegisterFunction(PragmaFunction::PragmaCall("eggsweeper_flag", MovePragma<eggsweeper::FlagSql>, cell));
	loader.RegisterFunction(PragmaFunction::PragmaCall("eggsweeper_chord", MovePragma<eggsweeper::ChordSql>, cell));
}

} // namespace

void EggsweeperExtension::Load(ExtensionLoader &loader) {
	LoadInternal(loader);
}

std::string EggsweeperExtension::Name() {
	return "eggsweeper";
}

std::string EggsweeperExtension::Version() const {
#ifdef EXT_VERSION_EGGSWEEPER
	return EXT_VERSION_EGGSWEEPER;
#else
	return "";
#endif
}

} // namespace duckdb

extern "C" {

DUCKDB_CPP_EXTENSION_ENTRY(eggsweeper, loader) {
	duckdb::LoadInternal(loader);
}
}
