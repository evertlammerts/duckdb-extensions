# Eggsweeper for DuckDB

Minesweeper with eggs: find every egg without breaking one, and they hatch. DuckDB is the game engine. The
board is two tables, a move is a few `UPDATE` statements, and the terminal game is a front end that runs those
statements and redraws from the tables.

```sql
CALL eggsweeper();
```

```
 ╭──────────────────╮
 │ 009    🦆    000 │
 ├──────────────────┤
 │                  │
 │     1 1 1   1 1 1│
 │     1   1   2    │
 │ 1 1 1 1 1   2    │
 │🚩 1         2    │
 │   1 1 1 1   2    │
 │         1   2    │
 │         2 2 2    │
 │                  │
 ╰──────────────────╯
beginner 9x9, 10 eggs
```

The header shows the eggs left to flag, a face and the seconds. The face is a duck while you play, a duckling
when you win and a fried egg when you lose.

## The terminal game

`CALL eggsweeper()` takes over the terminal until you quit, then returns the games of that session as they
stand in `eggsweeper.games`.

| Key | Does |
| --- | --- |
| arrows, `hjkl`, `wasd` | move |
| space, enter | open: reveal a hidden cell, or on a number open the cells around it |
| `f` | flag |
| `n` | new game of the same size |
| `1` `2` `3` | new beginner, intermediate or expert game |
| `q`, Ctrl-C | quit |

The mouse works too: left button opens, right button flags, middle button opens around a number, and a click
on the face starts a new game.

Without arguments it continues the game that is in the tables, or starts one of the same size when that game is
over. With arguments it starts a new game:

```sql
CALL eggsweeper('expert');
CALL eggsweeper(width = 20, height = 12, eggs = 40);
CALL eggsweeper(seed = 42);
```

The presets are beginner (9x9, 10 eggs), intermediate (16x16, 40) and expert (30x16, 99). `width` (8 to 40),
`height` (8 to 30) and `eggs` override the preset. In one version of DuckDB, the same `seed` and the same
first reveal give the same eggs.

## Playing with SQL

Every move the terminal game makes is a PRAGMA you can type yourself. `x` is the column from the left, `y` the
row from the top, both from 1.

| Statement | Does |
| --- | --- |
| `PRAGMA eggsweeper_new` | starts a new game; it takes the arguments of `eggsweeper()` |
| `PRAGMA eggsweeper_reveal(5, 5)` | reveals a hidden cell |
| `PRAGMA eggsweeper_flag(1, 5)` | sets or removes a flag |
| `PRAGMA eggsweeper_chord(2, 6)` | opens the cells around a number that has its flags |

Each returns the board:

```
┌─────────────────────────────────────────────┐
│                    board                    │
│                   varchar                   │
├─────────────────────────────────────────────┤
│ beginner 9x9, 10 eggs: playing, 9 eggs left │
│     1 2 3 4 5 6 7 8 9                       │
│  1  · · · · · · · · ·                       │
│  2  · · 1 1 1 · 1 1 1                       │
│  3  · · 1 ■ 1 · 2 ■ ■                       │
│  4  1 1 1 1 1 · 2 ■ ■                       │
│  5 🚩 1 · · · · 2 ■ ■                       │
│  6  ■ 1 1 1 1 · 2 ■ ■                       │
│  7  ■ ■ ■ ■ 1 · 2 ■ ■                       │
│  8  ■ ■ ■ ■ 2 2 2 ■ ■                       │
│  9  ■ ■ ■ ■ ■ ■ ■ ■ ■                       │
└─────────────────────────────────────────────┘
```

A hidden cell is `■`, an open cell a number or `·` when no egg is next to it, and a flag `🚩`. A lost board
shows the egg you broke as `🍳`, the eggs you had not flagged as `🥚` and a wrong flag as `❌`; a flag on an egg
stays `🚩`. On a won board every egg has hatched: each one shows as `🐥`.

Both ways of playing act on the same game. Leave the terminal game, flag a cell with a PRAGMA, call
`eggsweeper()` again, and the flag is there.

## The tables

Everything lives in the schema `eggsweeper` of the database you are in, created by the first new game. In a
database file a game survives a restart. If the database is itself called eggsweeper, write
`eggsweeper.eggsweeper.games` in your own queries; the game does so too.

| | |
| --- | --- |
| `eggsweeper.games` | Every game: board, seed, status (`ready`, `playing`, `won`, `lost`, `abandoned`), when the first cell was revealed, and the seconds it took. The last row is the current game. |
| `eggsweeper.cells` | The current board: for each `x, y` whether it holds an egg, how many eggs are next to it, and its state (`hidden`, `flagged`, `revealed`). |
| `eggsweeper.game` | View: the current game, with the eggs left to flag. |
| `eggsweeper.tiles` | View: what each cell shows to a player. It gives a number only for open cells, an egg only once the game is lost and a duckling only once it is won. |
| `eggsweeper.board` | View: the board as text. |

Your best times:

```sql
SELECT difficulty, min(seconds) AS best, count(*) AS wins
FROM eggsweeper.games
WHERE status = 'won'
GROUP BY difficulty;
```

Hidden cells that must hold an egg, from what a player can see: a number with exactly as many closed cells
around it as its value.

```sql
WITH closed AS (
    SELECT t.x, t.y, t.adjacent, n.x AS near_x, n.y AS near_y, n.tile,
           count(*) OVER (PARTITION BY t.x, t.y) AS closed
    FROM eggsweeper.tiles AS t
    JOIN eggsweeper.tiles AS n
      ON n.x BETWEEN t.x - 1 AND t.x + 1 AND n.y BETWEEN t.y - 1 AND t.y + 1 AND n.tile IN ('hidden', 'flag')
    WHERE t.tile = 'open'
)
SELECT DISTINCT near_x AS x, near_y AS y
FROM closed
WHERE closed = adjacent AND tile = 'hidden'
ORDER BY y, x;
```

`eggsweeper.cells` shows where the eggs are. Nothing stops you from looking.

## Transactions

A PRAGMA expands into plain SQL that runs in your transaction, as one unit: a refused move changes nothing, and
a rollback takes a move back.

```sql
BEGIN;
PRAGMA eggsweeper_reveal(4, 3);
ROLLBACK;
```

If (4, 3) held an egg, it never happened.

The terminal game runs its moves on a connection of its own and commits each one, so it refuses to start
inside a transaction you began.

## Differences from the classic game

- The first reveal always opens a region: no egg is on or next to its cell. For that, a board holds at most
  width x height - 9 eggs.
- There are no question marks.
- The clock starts at the first reveal and runs until the game ends, also while you are away from it.
- The hidden things are eggs, and a win hatches them into ducklings.

## Installing

Eggsweeper is published in the extension repository of this GitHub repository; its [README](../../README.md)
says how to register that repository. Then:

```sql
INSTALL AND LOAD eggsweeper FROM extras;
CALL eggsweeper();
```

## Building

The extension uses DuckDB's C++ extension API, so a build is for one DuckDB version: v2.0.1. The build needs the
DuckDB sources and DuckDB's extension build tools next to the extension:

```sh
cd extensions/eggsweeper
git clone --depth 1 --branch v2.0.1 https://github.com/duckdb/duckdb
git clone --depth 1 --branch v2.0-cyanoptera https://github.com/duckdb/extension-ci-tools
OVERRIDE_GIT_DESCRIBE=v2.0.1 GEN=ninja make release
./build/release/duckdb
```

That last line starts a DuckDB CLI with the extension built in. `OVERRIDE_GIT_DESCRIBE=v2.0.1` makes the build
report itself as the release; with it the extension file,
`build/release/extension/eggsweeper/eggsweeper.duckdb_extension`, also loads into a released DuckDB 2.0.1 that
was started with `-unsigned`.

The terminal game needs a POSIX terminal. On Windows and in DuckDB-Wasm, the DuckDB that runs in a browser, only
the PRAGMAs work. No Windows build is published.

## Tests

```sh
make test          # the SQL tests in test/sql
make test_python   # needs uv
```

`test/python/test_rules.py` plays random games and compares every position with a second implementation of the
rules in Python. It loads the extension file into the `duckdb` 2.0.1 package, so it needs the build above with
`OVERRIDE_GIT_DESCRIBE=v2.0.1`. `test/python/test_terminal.py` loads the extension file into a DuckDB CLI and plays
the terminal game through a pseudo terminal. That CLI is the one built next to the extension, or the one that
`EGGSWEEPER_CLI` names: the release workflow runs both files on Linux and macOS with the released DuckDB CLI.
