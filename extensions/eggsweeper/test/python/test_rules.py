"""Random games played through the extension, checked after every move against the rules of eggsweeper.

The rules are written out a second time here, in plain Python, as `Reference`. The extension places the eggs; from
then on the reference and the extension get the same moves and must agree on every cell and on the status.
"""

import random
import time

import duckdb
import pytest
import wcwidth


@pytest.fixture
def con(extension):
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{extension}'")
    yield con
    con.close()


class Reference:
    def __init__(self, width, height, eggs, flags):
        self.width = width
        self.height = height
        self.eggs = set(eggs)
        self.state = {(x, y): "hidden" for x in range(1, width + 1) for y in range(1, height + 1)}
        for cell in flags:
            self.state[cell] = "flagged"
        self.status = "ready"

    def neighbors(self, x, y):
        return [
            (x + dx, y + dy)
            for dx in (-1, 0, 1)
            for dy in (-1, 0, 1)
            if (dx, dy) != (0, 0) and (x + dx, y + dy) in self.state
        ]

    def adjacent(self, x, y):
        return sum(cell in self.eggs for cell in self.neighbors(x, y))

    def over(self):
        return self.status in ("won", "lost")

    def open(self, cells):
        pending = list(cells)
        while pending:
            cell = pending.pop()
            if self.state[cell] != "hidden":
                continue
            self.state[cell] = "revealed"
            if cell not in self.eggs and self.adjacent(*cell) == 0:
                pending.extend(self.neighbors(*cell))
        if any(self.state[egg] == "revealed" for egg in self.eggs):
            self.status = "lost"
        elif all(state == "revealed" for cell, state in self.state.items() if cell not in self.eggs):
            self.status = "won"
            for egg in self.eggs:
                self.state[egg] = "flagged"
        elif "revealed" in self.state.values():
            self.status = "playing"

    def reveal(self, x, y):
        self.open([(x, y)])

    def flag(self, x, y):
        toggled = {"hidden": "flagged", "flagged": "hidden"}
        self.state[x, y] = toggled.get(self.state[x, y], "revealed")

    def chord(self, x, y):
        around = self.neighbors(x, y)
        flags = sum(self.state[cell] == "flagged" for cell in around)
        if self.state[x, y] == "revealed" and self.adjacent(x, y) == flags > 0:
            self.open(around)

    def tile(self, cell):
        state = self.state[cell]
        egg = cell in self.eggs
        if state == "revealed":
            return ("broken", None) if egg else ("open", self.adjacent(*cell))
        if state == "flagged":
            if self.status == "won":
                return ("duckling", None)
            return ("wrong flag" if self.status == "lost" and not egg else "flag", None)
        return ("egg" if self.status == "lost" and egg else "hidden", None)


def move(con, kind, x, y):
    con.execute(f"PRAGMA eggsweeper_{kind}({x}, {y})")


def check(con, reference, after):
    states = {(x, y): state for x, y, state in con.execute("SELECT x, y, state FROM eggsweeper.cells").fetchall()}
    wrong = {cell: (states.get(cell), state) for cell, state in reference.state.items() if states.get(cell) != state}
    assert not wrong and len(states) == len(reference.state), f"after {after}: cells (extension, reference): {wrong}"

    status, eggs_left, seconds = con.execute("SELECT status, eggs_left, seconds FROM eggsweeper.game").fetchone()
    assert status == reference.status, f"after {after}"
    assert eggs_left == len(reference.eggs) - list(reference.state.values()).count("flagged"), f"after {after}"
    assert (seconds is not None) == reference.over(), f"after {after}"

    shown = con.execute("SELECT x, y, tile, adjacent FROM eggsweeper.tiles").fetchall()
    tiles = {(x, y): (tile, adjacent) for x, y, tile, adjacent in shown}
    assert tiles == {cell: reference.tile(cell) for cell in reference.state}, f"after {after}"


def start(con, rng, width, height, eggs, seed):
    """Starts a game, sets a few flags, makes the first reveal, and returns the reference in the same position."""
    con.execute(f"PRAGMA eggsweeper_new(width = {width}, height = {height}, eggs = {eggs}, seed = {seed})")
    cells = [(x, y) for x in range(1, width + 1) for y in range(1, height + 1)]
    flags = rng.sample(cells, rng.randint(0, 3))
    for cell in flags:
        move(con, "flag", *cell)
    first = rng.choice([cell for cell in cells if cell not in flags])
    move(con, "reveal", *first)

    placed = con.execute("SELECT x, y FROM eggsweeper.cells WHERE egg").fetchall()
    assert len(placed) == len(set(placed)) == eggs
    assert all(abs(x - first[0]) > 1 or abs(y - first[1]) > 1 for x, y in placed), "an egg next to the first reveal"

    reference = Reference(width, height, placed, flags)
    stored = con.execute("SELECT x, y, adjacent FROM eggsweeper.cells WHERE NOT egg").fetchall()
    assert all(adjacent == reference.adjacent(x, y) for x, y, adjacent in stored)
    reference.reveal(*first)
    check(con, reference, f"the first reveal at {first}")
    return reference


def careful_move(rng, reference):
    """A move that cannot lose: flags only on eggs, reveals only on safe cells."""
    hidden_safe = [c for c, s in reference.state.items() if s == "hidden" and c not in reference.eggs]
    hidden_eggs = [c for c, s in reference.state.items() if s == "hidden" and c in reference.eggs]
    wrong_flags = [c for c, s in reference.state.items() if s == "flagged" and c not in reference.eggs]
    numbers = [c for c, s in reference.state.items() if s == "revealed" and reference.adjacent(*c) > 0]
    roll = rng.random()
    if wrong_flags:
        return "flag", rng.choice(wrong_flags)
    if roll < 0.25 and hidden_eggs:
        return "flag", rng.choice(hidden_eggs)
    if roll < 0.55 and numbers:
        return "chord", rng.choice(numbers)
    return "reveal", rng.choice(hidden_safe)


def reckless_move(rng, reference):
    """Any move on any cell, also the ones the game ignores and the ones that lose."""
    return rng.choice(["reveal", "reveal", "flag", "chord", "chord"]), rng.choice(list(reference.state))


BOARDS = [
    pytest.param(9, 9, 10, id="beginner"),
    pytest.param(16, 16, 40, id="intermediate"),
    pytest.param(30, 16, 99, id="expert"),
    pytest.param(8, 8, 1, id="one egg"),
    pytest.param(8, 8, 55, id="as many eggs as fit"),
    pytest.param(40, 8, 60, id="wide"),
]


@pytest.mark.parametrize(("width", "height", "eggs"), BOARDS)
@pytest.mark.parametrize("seed", [1, 2, 3])
def test_careful_play_follows_the_rules_and_wins(con, width, height, eggs, seed):
    rng = random.Random(seed)
    reference = start(con, rng, width, height, eggs, seed)
    while not reference.over():
        kind, cell = careful_move(rng, reference)
        move(con, kind, *cell)
        getattr(reference, kind)(*cell)
        check(con, reference, f"{kind} at {cell}")
    assert reference.status == "won"
    with pytest.raises(duckdb.Error, match="The game is over, you won"):
        move(con, "reveal", 1, 1)


@pytest.mark.parametrize(("width", "height", "eggs"), BOARDS)
@pytest.mark.parametrize("seed", [11, 12, 13, 14])
def test_reckless_play_follows_the_rules(con, width, height, eggs, seed):
    rng = random.Random(seed)
    reference = start(con, rng, width, height, eggs, seed)
    for _ in range(400):
        if reference.over():
            break
        kind, cell = reckless_move(rng, reference)
        move(con, kind, *cell)
        getattr(reference, kind)(*cell)
        check(con, reference, f"{kind} at {cell}")
    if reference.over():
        with pytest.raises(duckdb.Error, match=f"The game is over, you {reference.status}"):
            move(con, "flag", 1, 1)


def test_reckless_play_ends_both_ways(con):
    """The reckless games above are only a test of both endings if both occur."""
    endings = set()
    for seed in range(40):
        rng = random.Random(seed)
        reference = start(con, rng, 8, 8, 3, seed)
        while not reference.over():
            kind, cell = reckless_move(rng, reference)
            move(con, kind, *cell)
            getattr(reference, kind)(*cell)
        check(con, reference, "the last move")
        endings.add(reference.status)
    assert endings == {"won", "lost"}


def eggs_after(con, seed, first, board="'beginner'"):
    con.execute(f"PRAGMA eggsweeper_new({board}, seed = {seed})")
    move(con, "reveal", *first)
    return frozenset(con.execute("SELECT x, y FROM eggsweeper.cells WHERE egg").fetchall())


def test_seed_and_first_reveal_fix_the_eggs(con):
    assert eggs_after(con, 7, (5, 5)) == eggs_after(con, 7, (5, 5))
    assert eggs_after(con, 7, (5, 5)) != eggs_after(con, 8, (5, 5))
    assert len({eggs_after(con, seed, (5, 5)) for seed in range(30)}) == 30


@pytest.mark.parametrize("first", [(1, 1), (9, 1), (1, 9), (9, 9), (5, 1), (1, 5), (9, 5), (5, 9)])
def test_first_reveal_on_an_edge_is_safe(con, first):
    for seed in range(10):
        # 72 eggs is every cell a first reveal in the middle leaves free, so on an edge the eggs have room to
        # crowd the first cell if the rule were wrong.
        eggs = eggs_after(con, seed, first, "eggs = 72")
        assert len(eggs) == 72
        assert all(abs(x - first[0]) > 1 or abs(y - first[1]) > 1 for x, y in eggs)
        assert con.execute("SELECT status FROM eggsweeper.game").fetchone() == ("playing",)


def test_eggs_fall_evenly(con):
    """Over many seeds every cell away from the first reveal holds an egg about as often as any other."""
    games = 300
    counts = {}
    for seed in range(games):
        for cell in eggs_after(con, seed, (1, 1)):
            counts[cell] = counts.get(cell, 0) + 1
    cells = [(x, y) for x in range(1, 10) for y in range(1, 10) if x > 2 or y > 2]
    expected = games * 10 / len(cells)
    assert set(counts) == set(cells)
    # 4.5 standard deviations of a binomial count, a bound wide enough for these fixed seeds.
    spread = 4.5 * (expected * (1 - 10 / len(cells))) ** 0.5
    assert all(expected - spread < counts[cell] < expected + spread for cell in cells), counts


def test_the_clock_runs_inside_a_transaction(con):
    """now() stands still inside a transaction; the time of a game must not."""
    con.execute("BEGIN")
    con.execute("PRAGMA eggsweeper_new")
    move(con, "reveal", 5, 5)
    egg = con.execute("SELECT x, y FROM eggsweeper.cells WHERE egg LIMIT 1").fetchone()
    time.sleep(0.3)
    move(con, "reveal", *egg)
    con.execute("COMMIT")
    status, seconds = con.execute("SELECT status, seconds FROM eggsweeper.game").fetchone()
    assert status == "lost"
    assert 0.3 <= seconds < 30


def board_widths(con):
    """The display width of each line of the board from the column labels on, and the tiles it shows."""
    lines = [line for (line,) in con.execute("SELECT board FROM eggsweeper.board").fetchall()[1:]]
    tiles = {tile for (tile,) in con.execute("SELECT DISTINCT tile FROM eggsweeper.tiles").fetchall()}
    return [wcwidth.wcswidth(line) for line in lines], tiles


def test_board_lines_are_equally_wide(con):
    """Every board line of a game is equally wide on screen, whatever its cells show."""
    con.execute("PRAGMA eggsweeper_new(seed = 42)")
    move(con, "reveal", 5, 5)
    eggs = con.execute("SELECT x, y FROM eggsweeper.cells WHERE egg ORDER BY y, x").fetchall()
    safe = con.execute("SELECT x, y FROM eggsweeper.cells WHERE NOT egg AND state = 'hidden' ORDER BY y, x").fetchone()
    move(con, "flag", *eggs[0])
    move(con, "flag", *safe)
    move(con, "reveal", *eggs[1])
    widths, tiles = board_widths(con)
    assert tiles == {"hidden", "open", "flag", "wrong flag", "egg", "broken"}
    assert len(set(widths)) == 1, f"lost: {widths}"

    con.execute("PRAGMA eggsweeper_new(seed = 42)")
    move(con, "reveal", 5, 5)
    for _ in range(81):
        hidden = con.execute("SELECT x, y FROM eggsweeper.cells WHERE NOT egg AND state = 'hidden'").fetchone()
        if hidden is None:
            break
        move(con, "reveal", *hidden)
    widths, tiles = board_widths(con)
    assert tiles == {"open", "duckling"}
    assert len(set(widths)) == 1, f"won: {widths}"
