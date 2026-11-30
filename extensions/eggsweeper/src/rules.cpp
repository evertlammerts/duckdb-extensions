#include "rules.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/common/types/timestamp.hpp"
#include "duckdb/main/database_manager.hpp"

#include <random>

namespace duckdb {
namespace eggsweeper {

const Preset PRESETS[3] = {{"beginner", 9, 9, 10}, {"intermediate", 16, 16, 40}, {"expert", 30, 16, 99}};

namespace {

constexpr int32_t MIN_WIDTH = 8;
constexpr int32_t MAX_WIDTH = 40;
constexpr int32_t MIN_HEIGHT = 8;
constexpr int32_t MAX_HEIGHT = 30;
// The first reveal keeps its cell and the eight around it free of eggs.
constexpr int32_t SAFE_ZONE = 9;

// The views name their tables without a schema: a view looks in its own schema first, and a path that named the
// database would break when the file is attached under another name.
const char *const SETUP = R"SQL(
CREATE SCHEMA IF NOT EXISTS $schema;

CREATE TABLE IF NOT EXISTS $schema.games (
    game INTEGER NOT NULL,
    difficulty VARCHAR NOT NULL,
    width INTEGER NOT NULL,
    height INTEGER NOT NULL,
    eggs INTEGER NOT NULL,
    seed BIGINT NOT NULL,
    status VARCHAR NOT NULL,
    started_at TIMESTAMPTZ,
    seconds DOUBLE
);

CREATE TABLE IF NOT EXISTS $schema.cells (
    x INTEGER NOT NULL,
    y INTEGER NOT NULL,
    egg BOOLEAN NOT NULL,
    adjacent INTEGER NOT NULL,
    state VARCHAR NOT NULL
);

CREATE OR REPLACE VIEW $schema.game AS
SELECT g.*,
       g.eggs - (SELECT count(*) FROM cells WHERE state = 'flagged') AS eggs_left,
       format('{} {}x{}, {} {}', difficulty, width, height, eggs, CASE eggs WHEN 1 THEN 'egg' ELSE 'eggs' END)
           AS title
FROM games AS g
ORDER BY g.game DESC
LIMIT 1;

CREATE OR REPLACE VIEW $schema.tiles AS
SELECT x, y, tile, adjacent,
       CASE tile
           WHEN 'hidden' THEN ' ■'
           WHEN 'flag' THEN '🚩'
           WHEN 'duckling' THEN '🐥'
           WHEN 'wrong flag' THEN '❌'
           WHEN 'egg' THEN '🥚'
           WHEN 'broken' THEN '🍳'
           WHEN 'open' THEN CASE adjacent WHEN 0 THEN ' ·' ELSE ' ' || adjacent::VARCHAR END
       END AS glyph
FROM (
    SELECT c.x, c.y,
           CASE
               WHEN c.state = 'revealed' AND c.egg THEN 'broken'
               WHEN c.state = 'revealed' THEN 'open'
               WHEN c.state = 'flagged' AND g.status = 'won' THEN 'duckling'
               WHEN c.state = 'flagged' AND g.status = 'lost' AND NOT c.egg THEN 'wrong flag'
               WHEN c.state = 'flagged' THEN 'flag'
               WHEN g.status = 'lost' AND c.egg THEN 'egg'
               ELSE 'hidden'
           END AS tile,
           CASE WHEN c.state = 'revealed' AND NOT c.egg THEN c.adjacent END AS adjacent
    FROM cells AS c, game AS g
);

CREATE OR REPLACE VIEW $schema.board AS
WITH lines AS (
    SELECT -2 AS line,
           title || ': ' ||
           CASE status
               WHEN 'ready' THEN 'ready, reveal a cell to start'
               WHEN 'playing' THEN format('playing, {} {} left', eggs_left,
                                          CASE eggs_left WHEN 1 THEN 'egg' ELSE 'eggs' END)
               WHEN 'won' THEN 'won in ' || format('{:.1f}', seconds) || ' s'
               ELSE 'lost after ' || format('{:.1f}', seconds) || ' s'
           END AS board
    FROM game
    UNION ALL
    SELECT -1, '   ' || string_agg(CASE WHEN x < 10 THEN '  ' ELSE ' ' || x // 10 END, '' ORDER BY x)
    FROM (SELECT DISTINCT x FROM cells)
    HAVING max(x) > 9
    UNION ALL
    SELECT 0, '   ' || string_agg(' ' || x % 10, '' ORDER BY x)
    FROM (SELECT DISTINCT x FROM cells)
    UNION ALL
    SELECT y, lpad(y::VARCHAR, 2, ' ') || ' ' || string_agg(glyph, '' ORDER BY x)
    FROM tiles
    GROUP BY y
)
SELECT board FROM lines ORDER BY line;
)SQL";

const char *const NEW_GAME = R"SQL(
DELETE FROM $schema.games WHERE status = 'ready';

UPDATE $schema.games SET status = 'abandoned' WHERE status = 'playing';

INSERT INTO $schema.games (game, difficulty, width, height, eggs, seed, status)
SELECT coalesce(max(game), 0) + 1, '$difficulty', $width, $height, $eggs, $seed, 'ready'
FROM $schema.games;

DELETE FROM $schema.cells;

INSERT INTO $schema.cells (x, y, egg, adjacent, state)
SELECT x, y, false, 0, 'hidden'
FROM range(1, $width + 1) AS a(x), range(1, $height + 1) AS b(y);
)SQL";

// Only the last statement a PRAGMA expands into may return rows, so the check is an UPDATE: it never changes a row,
// and its error stops the move before any change.
const char *const CHECK_MOVE = R"SQL(
UPDATE $schema.games
SET status = status
WHERE CASE
          WHEN game <> (SELECT max(game) FROM $schema.games) THEN false
          WHEN status IN ('won', 'lost')
              THEN error('The game is over, you ' || status || '. Start a new one with PRAGMA eggsweeper_new.')
          WHEN NOT ($x BETWEEN 1 AND width AND $y BETWEEN 1 AND height)
              THEN error(format('Cell ($x, $y) is outside the board: x runs from 1 to {}, y from 1 to {}.',
                                width, height))
          ELSE false
      END;
)SQL";

// Ordering by a hash of the seed and the cell makes one seed and one first reveal always give one layout.
const char *const PLACE_EGGS = R"SQL(
UPDATE $schema.cells AS c
SET egg = p.egg, adjacent = p.adjacent
FROM (
    WITH placed AS (
        SELECT c.x, c.y,
               c.far AND row_number() OVER (PARTITION BY c.far ORDER BY hash(g.seed, c.x, c.y), c.x, c.y) <= g.eggs
                   AS egg
        FROM (SELECT x, y, abs(x - $x) > 1 OR abs(y - $y) > 1 AS far FROM $schema.cells) AS c,
             $schema.game AS g
    )
    SELECT p.x, p.y, p.egg, count(*) FILTER (n.egg AND (n.x <> p.x OR n.y <> p.y)) AS adjacent
    FROM placed AS p
    JOIN placed AS n ON n.x BETWEEN p.x - 1 AND p.x + 1 AND n.y BETWEEN p.y - 1 AND p.y + 1
    GROUP BY p.x, p.y, p.egg
) AS p
WHERE c.x = p.x AND c.y = p.y
  AND (SELECT status FROM $schema.game) = 'ready'
  AND EXISTS (SELECT 1 FROM $schema.cells AS t WHERE t.x = $x AND t.y = $y AND t.state = 'hidden');
)SQL";

// A flagged cell is not hidden, so the region stops at flags.
const char *const OPEN_REGION = R"SQL(
UPDATE $schema.cells AS c
SET state = 'revealed'
FROM (
    WITH RECURSIVE region(x, y) AS (
        $start
        UNION
        SELECT n.x, n.y
        FROM region AS r
        JOIN $schema.cells AS o ON o.x = r.x AND o.y = r.y AND o.adjacent = 0 AND NOT o.egg
        JOIN $schema.cells AS n
          ON n.x BETWEEN r.x - 1 AND r.x + 1 AND n.y BETWEEN r.y - 1 AND r.y + 1 AND n.state = 'hidden'
    )
    SELECT x, y FROM region
) AS r
WHERE c.x = r.x AND c.y = r.y;
)SQL";

const char *const REVEAL_START = "SELECT x, y FROM $schema.cells WHERE x = $x AND y = $y AND state = 'hidden'";

const char *const CHORD_START = R"SQL(SELECT n.x, n.y
        FROM $schema.cells AS n
        WHERE n.x BETWEEN $x - 1 AND $x + 1 AND n.y BETWEEN $y - 1 AND $y + 1 AND n.state = 'hidden'
          AND (SELECT t.state = 'revealed' AND t.adjacent > 0 AND t.adjacent = (
                          SELECT count(*)
                          FROM $schema.cells AS f
                          WHERE f.x BETWEEN $x - 1 AND $x + 1 AND f.y BETWEEN $y - 1 AND $y + 1
                            AND f.state = 'flagged')
               FROM $schema.cells AS t
               WHERE t.x = $x AND t.y = $y))SQL";

const char *const TOGGLE_FLAG = R"SQL(
UPDATE $schema.cells
SET state = CASE state WHEN 'hidden' THEN 'flagged' ELSE 'hidden' END
WHERE x = $x AND y = $y AND state <> 'revealed';
)SQL";

// The status follows from the cells alone. $now is the clock at the move, in microseconds: now() is the start of
// the transaction, so a game played inside one would take no time. The difference goes through epoch_us, because
// subtracting two instants needs the ICU extension.
const char *const SETTLE = R"SQL(
UPDATE $schema.games AS g
SET status = s.status,
    started_at = CASE WHEN s.status <> 'ready' THEN coalesce(g.started_at, to_timestamp($now / 1e6)) END,
    seconds = CASE WHEN s.status IN ('won', 'lost') THEN coalesce(($now - epoch_us(g.started_at)) / 1e6, 0) END
FROM (
    SELECT CASE
               WHEN count(*) FILTER (egg AND state = 'revealed') > 0 THEN 'lost'
               WHEN count(*) FILTER (NOT egg AND state <> 'revealed') = 0 THEN 'won'
               WHEN count(*) FILTER (state = 'revealed') > 0 THEN 'playing'
               ELSE 'ready'
           END AS status
    FROM $schema.cells
) AS s
WHERE g.game = (SELECT max(game) FROM $schema.games);

UPDATE $schema.cells
SET state = 'flagged'
WHERE state = 'hidden' AND (SELECT status FROM $schema.game) = 'won';
)SQL";

const char *const SHOW_BOARD = "\nFROM $schema.board;\n";

string InSchema(const string &sql, const string &schema) {
	return StringUtil::Replace(sql, "$schema", schema);
}

string AtCell(string sql, int32_t x, int32_t y) {
	sql = StringUtil::Replace(sql, "$x", to_string(x));
	return StringUtil::Replace(sql, "$y", to_string(y));
}

string Settle() {
	return StringUtil::Replace(SETTLE, "$now", to_string(Timestamp::GetCurrentTimestamp().value));
}

} // namespace

string Config::Difficulty() const {
	for (const auto &preset : PRESETS) {
		if (preset.width == width && preset.height == height && preset.eggs == eggs) {
			return preset.name;
		}
	}
	return "custom";
}

void ApplyPreset(const string &name, Config &config) {
	for (const auto &preset : PRESETS) {
		if (StringUtil::CIEquals(name, preset.name)) {
			config.width = preset.width;
			config.height = preset.height;
			config.eggs = preset.eggs;
			return;
		}
	}
	throw InvalidInputException("Unknown difficulty '%s'. Choose beginner, intermediate or expert.", name);
}

void Validate(const Config &config) {
	if (config.width < MIN_WIDTH || config.width > MAX_WIDTH) {
		throw InvalidInputException("width must be between %d and %d, got %d", MIN_WIDTH, MAX_WIDTH, config.width);
	}
	if (config.height < MIN_HEIGHT || config.height > MAX_HEIGHT) {
		throw InvalidInputException("height must be between %d and %d, got %d", MIN_HEIGHT, MAX_HEIGHT, config.height);
	}
	const int32_t max_eggs = config.width * config.height - SAFE_ZONE;
	if (config.eggs < 1 || config.eggs > max_eggs) {
		throw InvalidInputException("eggs must be between 1 and %d on a %dx%d board, got %d", max_eggs, config.width,
		                            config.height, config.eggs);
	}
}

string GameSchema(ClientContext &context) {
	const auto database = DatabaseManager::GetDefaultDatabase(context).GetIdentifierName();
	return StringUtil::Format("%s.eggsweeper", SQLIdentifier(database));
}

string SetupSql(const string &schema) {
	return InSchema(SETUP, schema);
}

string NewGameSql(const string &schema, const Config &config) {
	int64_t seed = config.seed;
	if (!config.has_seed) {
		// Kept short, so that a player can read a seed off eggsweeper.games and type it in again.
		seed = static_cast<int64_t>(std::random_device()() >> 1);
	}
	string sql = NEW_GAME;
	sql = StringUtil::Replace(sql, "$difficulty", config.Difficulty());
	sql = StringUtil::Replace(sql, "$width", to_string(config.width));
	sql = StringUtil::Replace(sql, "$height", to_string(config.height));
	sql = StringUtil::Replace(sql, "$eggs", to_string(config.eggs));
	sql = StringUtil::Replace(sql, "$seed", to_string(seed));
	return InSchema(SETUP + sql + SHOW_BOARD, schema);
}

string RevealSql(const string &schema, int32_t x, int32_t y) {
	const string open = StringUtil::Replace(OPEN_REGION, "$start", REVEAL_START);
	return InSchema(AtCell(string(CHECK_MOVE) + PLACE_EGGS + open, x, y) + Settle() + SHOW_BOARD, schema);
}

string FlagSql(const string &schema, int32_t x, int32_t y) {
	return InSchema(AtCell(string(CHECK_MOVE) + TOGGLE_FLAG, x, y) + SHOW_BOARD, schema);
}

string ChordSql(const string &schema, int32_t x, int32_t y) {
	const string open = StringUtil::Replace(OPEN_REGION, "$start", CHORD_START);
	return InSchema(AtCell(string(CHECK_MOVE) + open, x, y) + Settle() + SHOW_BOARD, schema);
}

} // namespace eggsweeper
} // namespace duckdb
