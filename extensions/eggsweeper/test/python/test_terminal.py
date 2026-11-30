"""The terminal game, played in the real DuckDB CLI through a pseudo terminal.

`Shell` starts the CLI on a pseudo terminal and keeps a model of its screen (pyte). The tests type what a player
types and read what a player sees. Every game uses seed 42 on the beginner board with the first reveal at (5, 5),
where the cursor starts, so the eggs are at EGGS.
"""

import fcntl
import os
import re
import select
import struct
import subprocess
import termios
import time

import pyte
import pytest

EGGS = [(4, 3), (8, 3), (8, 4), (1, 5), (8, 6), (4, 7), (8, 7), (2, 8), (5, 9), (7, 9)]
ARROWS = {"up": "\x1b[A", "down": "\x1b[B", "right": "\x1b[C", "left": "\x1b[D"}
ENTER_SCREEN = b"\x1b[?1049h"
LEAVE_SCREEN = b"\x1b[?1049l"
# The CLI asks the terminal what it is before it shows a prompt, and waits for the answer.
DEVICE_QUERY = b"\x1b[c"
DEVICE_ANSWER = b"\x1b[?62;22c"
# A sanitizer build of the CLI is many times slower than a release build.
TIMEOUT = float(os.environ.get("EGGSWEEPER_TEST_TIMEOUT", "20"))
WON_LINE = re.compile(r"^ *Every egg hatched in \d+\.\d s\.$", re.MULTILINE)
LOST_LINE = re.compile(r"^ *You broke an egg after \d+\.\d s\.$", re.MULTILINE)


class Shell:
    def __init__(self, cli, database, columns=100, rows=40):
        self.screen = pyte.Screen(columns, rows)
        self.stream = pyte.ByteStream(self.screen)
        # Everything the CLI wrote, for what a screen cannot show: the modes it turned on and off.
        self.raw = b""
        # A line that holds only the prompt: the CLI waits for a statement.
        self.prompt = re.compile(rf"^{database.stem} D$", re.MULTILINE)
        self.master, slave = os.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))
        environment = {key: value for key, value in os.environ.items() if key != "AI_AGENT"}
        environment.update(TERM="xterm-256color", HOME=str(database.parent))
        self.process = subprocess.Popen(
            [str(cli), str(database)],
            stdin=slave,
            stdout=slave,
            stderr=slave,
            env=environment,
            start_new_session=True,
            # The game opens /dev/tty, which is the terminal that controls the session.
            preexec_fn=lambda: fcntl.ioctl(0, termios.TIOCSCTTY, 0),
        )
        os.close(slave)
        # The game starts with its cursor in the middle of the board.
        self.cursor = (5, 5)
        self.wait(self.prompt)

    def close(self):
        self.process.kill()
        self.process.wait()
        os.close(self.master)

    def text(self):
        return "\n".join(line.rstrip() for line in self.screen.display)

    def feed(self, data):
        self.raw += data
        if DEVICE_QUERY in data:
            os.write(self.master, DEVICE_ANSWER)
        # pyte keeps one screen. A real terminal shows the game on a second one, so clear at both switches.
        for marker in (ENTER_SCREEN, LEAVE_SCREEN):
            while marker in data:
                before, data = data.split(marker, 1)
                self.stream.feed(before)
                self.screen.reset()
        self.stream.feed(data)

    def settle(self, quiet=0.4):
        """Reads output until none has come for `quiet` seconds."""
        while select.select([self.master], [], [], quiet)[0]:
            self.feed(os.read(self.master, 65536))
        return self.text()

    def wait(self, wanted, timeout=TIMEOUT):
        """Reads output until the screen contains `wanted`, a string or a compiled pattern."""
        deadline = time.monotonic() + timeout
        while True:
            # A frame of the game can arrive in pieces, so look only once the output pauses.
            text = self.settle(0.05)
            if wanted.search(text) if isinstance(wanted, re.Pattern) else wanted in text:
                return text
            assert time.monotonic() < deadline, f"no {wanted!r} on the screen:\n{text}"

    def send(self, keys):
        os.write(self.master, keys.encode())

    def sql(self, statement):
        self.send(statement + "\r")

    def go(self, x, y):
        """Moves the game's cursor to the cell (x, y), counted from 1."""
        dx, dy = x - self.cursor[0], y - self.cursor[1]
        self.send(ARROWS["right" if dx > 0 else "left"] * abs(dx) + ARROWS["down" if dy > 0 else "up"] * abs(dy))
        self.cursor = (x, y)

    def board(self):
        """The rows of the board as they look, two columns per cell, and where its box sits on the screen.

        An emoji stands for its two columns as one character, so `"     1🚩 1   2    "` is a row of nine cells.
        """
        lines = self.screen.display
        top = next(index for index, line in enumerate(lines) if "╭" in line)
        left = lines[top].index("╭")
        right = lines[top].index("╮")
        height = next(index for index, line in enumerate(lines[top:]) if "╰" in line) - 3
        rows = []
        for y in range(top + 3, top + 3 + height):
            line = self.screen.buffer[y]
            assert line[left].data == line[right].data == "│", f"line {y} is out of the box:\n{self.text()}"
            # pyte keeps a wide character in its first column and leaves the data of the second one empty.
            rows.append("".join(line[column].data for column in range(left + 1, right)))
        return rows, left, top

    def click(self, button, x, y):
        """Presses and releases a mouse button (0 left, 1 middle, 2 right) on the cell (x, y), counted from 1."""
        _, left, top = self.board()
        column, row = left + 2 * x + 1, top + 3 + y
        self.send(f"\x1b[<{button};{column};{row}M\x1b[<{button};{column};{row}m")


@pytest.fixture
def shell(cli, tmp_path):
    shell = Shell(cli, tmp_path / "game.db")
    yield shell
    shell.close()


# The beginner board of seed 42 after the first reveal at (5, 5), as the game draws it.
OPENED = [
    "                  ",
    "     1 1 1   1 1 1",
    "     1   1   2    ",
    " 1 1 1 1 1   2    ",
    "   1         2    ",
    "   1 1 1 1   2    ",
    "         1   2    ",
    "         2 2 2    ",
    "                  ",
]


def test_a_game_won_with_the_keyboard(shell):
    shell.sql("CALL eggsweeper(seed := 42);")
    text = shell.wait("Open a cell to start.")
    assert "│ 010    🦆    000 │" in text

    shell.send(" ")
    shell.wait("beginner 9x9, 10 eggs")
    assert shell.board()[0] == OPENED

    for egg in EGGS:
        shell.go(*egg)
        shell.send("f")
    shell.wait("000    🦆")
    assert shell.board()[0][4] == "🚩 1         2    "

    # With every egg flagged, opening each other cell is safe: on a number it opens the cells around it.
    for y in range(1, 10):
        for x in range(1, 10):
            if (x, y) not in EGGS:
                shell.go(x, y)
                shell.send(" ")
    text = shell.wait(WON_LINE)
    assert re.search(r"│ 000 {4}🐥 {4}\d{3} │", text)
    assert shell.board()[0] == [
        "                  ",
        "     1 1 1   1 1 1",
        "     1🐥 1   2🐥 2",
        " 1 1 1 1 1   2🐥 2",
        "🐥 1         2 2 2",
        " 1 1 1 1 1   2🐥 2",
        " 1 1 2🐥 1   2🐥 2",
        " 1🐥 2 2 2 2 2 2 1",
        " 1 1 1 1🐥 2🐥 1  ",
    ]

    # Leaving the game returns to the prompt with the games that were played.
    shell.send("q")
    # The CLI leaves columns out when the table is wider than the terminal, so match only the ends of the row.
    shell.wait(re.compile(r"│\s+1 │ beginner\s+│.*│ won\s+│"))
    shell.sql("SELECT status || ' in the table' AS answer FROM eggsweeper.games;")
    shell.wait("won in the table")


def test_the_game_continues_what_is_in_the_tables(shell):
    shell.sql("PRAGMA eggsweeper_new(seed = 42);")
    shell.sql("PRAGMA eggsweeper_reveal(5, 5);")
    shell.sql("PRAGMA eggsweeper_flag(1, 5);")
    shell.wait("playing, 9 eggs left")

    shell.sql("CALL eggsweeper();")
    shell.wait("009    🦆")
    rows, _, _ = shell.board()
    assert rows == OPENED[:4] + ["🚩 1         2    "] + OPENED[5:]

    # A move made in the game is in the tables after leaving it: here the egg at (4, 3).
    shell.go(4, 3)
    shell.send("\r")
    text = shell.wait(LOST_LINE)
    assert re.search(r"│ 009 {4}🍳 {4}\d{3} │", text)
    assert shell.board()[0][2] == "     1🍳 1   2🥚  "
    shell.send("q")
    shell.wait(re.compile(r"│ lost\s+│"))
    shell.sql("SELECT 'broken at ' || x || ',' || y AS answer FROM eggsweeper.tiles WHERE tile = 'broken';")
    shell.wait("broken at 4,3")

    # After a game that is over, the next one has the same size.
    shell.sql("CALL eggsweeper();")
    shell.wait("Open a cell to start.")
    assert len(shell.board()[0]) == 9
    shell.send("q")
    shell.wait(re.compile(r"│\s+2 │ beginner\s+│\s+9 │.*│ ready\s+│"))


def test_the_lost_board_of_play_test(shell):
    """The lost game of test/sql/play.test, ended in the terminal, shows the same cells as its text board."""
    shell.sql("PRAGMA eggsweeper_new(seed = 42);")
    shell.sql("PRAGMA eggsweeper_reveal(5, 5);")
    shell.sql("PRAGMA eggsweeper_flag(1, 5);")
    shell.sql("PRAGMA eggsweeper_chord(2, 6);")
    shell.sql("PRAGMA eggsweeper_flag(4, 8);")
    shell.wait("playing, 8 eggs left")

    shell.sql("CALL eggsweeper();")
    shell.wait("008    🦆")
    # The flag at (4, 8) is wrong, so the chord on the 1 at (5, 7) reveals the egg at (4, 7).
    shell.go(5, 7)
    shell.send(" ")
    text = shell.wait(LOST_LINE)
    assert re.search(r"│ 008 {4}🍳 {4}\d{3} │", text)
    assert shell.board()[0] == [
        "                  ",
        "     1 1 1   1 1 1",
        "     1🥚 1   2🥚  ",
        " 1 1 1 1 1   2🥚  ",
        "🚩 1         2    ",
        " 1 1 1 1 1   2🥚  ",
        " 1 1 2🍳 1   2🥚  ",
        "  🥚  ❌ 2 2 2    ",
        "        🥚  🥚    ",
    ]
    shell.send("q")
    shell.wait(re.compile(r"│ lost\s+│"))


def test_the_best_time_is_told(shell):
    """With seed 1, the 8x8 board with one egg is won by a first reveal at (1, 1), in 0.0 s, as in play.test."""
    endings = [
        WON_LINE,
        re.compile(r"^ *Every egg hatched in 0\.0 s\. New best, it was 45\.0 s\.$", re.MULTILINE),
        re.compile(r"^ *Every egg hatched in 0\.0 s\. Your best is 0\.0 s\.$", re.MULTILINE),
    ]
    for game, ending in enumerate(endings):
        shell.sql("CALL eggsweeper(width := 8, height := 8, eggs := 1, seed := 1);")
        shell.wait("Open a cell to start.")
        shell.click(0, 1, 1)
        shell.wait(ending)
        shell.send("q")
        shell.wait(re.compile(rf"│\s+{game + 1} │ custom\s+│.*│ won\s+│"))
        if game == 0:
            shell.sql("UPDATE eggsweeper.games SET seconds = 45 WHERE status = 'won';")


def test_new_games_and_presets(shell):
    shell.sql("CALL eggsweeper(seed := 42);")
    shell.wait("Open a cell to start.")
    shell.send(" ")
    shell.wait("beginner 9x9, 10 eggs")

    shell.send("n")
    shell.wait("Open a cell to start.")
    assert shell.board()[0] == [" " * 18] * 9

    shell.send("2")
    shell.wait("╭" + "─" * 32 + "╮")
    shell.send(" ")
    shell.wait("intermediate 16x16, 40 eggs")

    shell.send("3")
    shell.wait("╭" + "─" * 60 + "╮")
    shell.send(" ")
    shell.wait("expert 30x16, 99 eggs")

    # Ctrl-C leaves the game, not the shell. The game that was being played first was abandoned by "n"; the
    # others stay as they are, to be continued.
    shell.send("\x03")
    shell.wait(re.compile(r"│ abandoned\s+│"))
    shell.sql("SELECT string_agg(difficulty || ' ' || status, ', ' ORDER BY game) AS games FROM eggsweeper.games;")
    shell.wait("beginner abandoned, intermediate abandoned, expert playing")


def test_the_mouse(shell):
    shell.sql("CALL eggsweeper(seed := 42);")
    shell.wait("Open a cell to start.")

    shell.click(0, 5, 5)
    shell.wait("beginner 9x9, 10 eggs")
    assert shell.board()[0] == OPENED

    shell.click(2, 1, 5)
    shell.wait("009    🦆")

    # The middle button on the 1 at (2, 6) opens the cells around it, now that its egg has a flag.
    shell.click(1, 2, 6)
    shell.wait(re.compile(r"│ 1 1 2 {3}1 {3}2 {4}│"))
    assert shell.board()[0][5:7] == [" 1 1 1 1 1   2    ", " 1 1 2   1   2    "]

    # The left button on a number does the same, and on the face it starts a new game.
    shell.click(2, 4, 7)
    shell.wait("008    🦆")
    shell.click(0, 5, 7)
    shell.wait(re.compile(r"│ 1 1 2🚩 1 {3}2 {4}│\n.*│ {7}2 2 2 2 {4}│"))

    _, left, top = shell.board()
    shell.send(f"\x1b[<0;{left + 10};{top + 2}M")
    shell.wait("Open a cell to start.")
    assert shell.board()[0] == [" " * 18] * 9
    shell.send("q")
    shell.wait(shell.prompt)


def test_the_letter_keys_move_the_cursor(shell):
    shell.sql("CALL eggsweeper(seed := 42);")
    shell.wait("Open a cell to start.")
    shell.send(" ")
    shell.wait("beginner 9x9, 10 eggs")

    # From (5, 5), each letter walks to an egg and the flag shows where the cursor went: h and a go left, l and d
    # right, k and w up, j and s down. Capitals do the same.
    shell.send("hhhhf")
    shell.wait("009    🦆")
    shell.send("dddssf")
    shell.wait("008    🦆")
    shell.send("kkwwf")
    shell.wait("007    🦆")
    shell.send("llllf")
    shell.wait("006    🦆")
    shell.send("jf")
    shell.wait("005    🦆")
    shell.send("SSF")
    shell.wait("004    🦆")
    shell.send("JF")
    shell.wait("003    🦆")
    shell.send("AAAHHHsf")
    shell.wait("002    🦆")
    assert shell.board()[0] == [
        "                  ",
        "     1 1 1   1 1 1",
        "     1🚩 1   2🚩  ",
        " 1 1 1 1 1   2🚩  ",
        "🚩 1         2    ",
        "   1 1 1 1   2🚩  ",
        "      🚩 1   2🚩  ",
        "  🚩     2 2 2    ",
        "                  ",
    ]


def test_a_click_from_a_terminal_without_sgr_mouse_mode(shell):
    """Such a terminal reports a click as ESC [ M and three bytes, which would be keys if the game took them so."""
    shell.sql("CALL eggsweeper(seed := 42);")
    shell.wait("Open a cell to start.")
    _, left, top = shell.board()

    # A click in the corner of the screen: its three bytes are a space, which opens a cell, and two "!".
    shell.send("\x1b[M !!")
    assert "Open a cell to start." in shell.settle()

    # A click at column 81: its column byte is "q", which quits.
    shell.send("\x1b[M q!")
    assert "Open a cell to start." in shell.settle()

    column, row = left + 2 * 5 + 1, top + 3 + 5
    shell.send("\x1b[M " + chr(32 + column) + chr(32 + row))
    shell.wait("beginner 9x9, 10 eggs")
    assert shell.board()[0] == OPENED


def test_a_mouse_report_that_arrives_in_two_pieces(shell):
    shell.sql("CALL eggsweeper(seed := 42);")
    shell.wait("Open a cell to start.")
    shell.send(" ")
    shell.wait("beginner 9x9, 10 eggs")

    # Read as keys, the digits of the second piece would start an intermediate, a beginner and an expert game.
    for first, second in [("\x1b[<0;1", "2;13M"), ("\x1b", "[<0;12;13M")]:
        shell.send(first)
        time.sleep(0.5)
        shell.send(second)
        assert "beginner 9x9, 10 eggs" in shell.settle(), repr(first)
        assert shell.board()[0] == OPENED, repr(first)

    # An Escape key waits for the byte after it, and a game key that comes after a pause still acts.
    shell.go(1, 5)
    shell.send("\x1b")
    time.sleep(0.5)
    shell.send("f")
    shell.wait("009    🦆")
    shell.send("q")
    shell.wait(shell.prompt)
    shell.sql("SELECT count(*) || ' game, ' || any_value(status) AS games FROM eggsweeper.games;")
    shell.wait("1 game, playing")


def test_a_database_called_eggsweeper(cli, tmp_path):
    """Then `eggsweeper.games` alone could mean the database or the schema; the game names both."""
    shell = Shell(cli, tmp_path / "eggsweeper.db")
    try:
        shell.sql("CALL eggsweeper(seed := 42);")
        shell.wait("Open a cell to start.")
        shell.send(" ")
        shell.wait("beginner 9x9, 10 eggs")
        assert shell.board()[0] == OPENED
        shell.send("q")
        shell.wait(re.compile(r"│ playing\s+│"))
        shell.sql("PRAGMA eggsweeper_flag(1, 5);")
        shell.wait("playing, 9 eggs left")
    finally:
        shell.close()


def test_a_database_named_like_a_schema_of_the_first(shell):
    """A bare `USE eggsweeper` would pick the schema eggsweeper of the first database, which holds a game too."""
    shell.sql("PRAGMA eggsweeper_new(seed = 42);")
    shell.sql("PRAGMA eggsweeper_reveal(5, 5);")
    shell.wait("playing, 10 eggs left")
    shell.sql("ATTACH ':memory:' AS eggsweeper;")
    shell.sql("USE eggsweeper.main;")

    shell.sql("CALL eggsweeper();")
    shell.wait("Open a cell to start.")
    shell.send(" ")
    shell.wait("beginner 9x9, 10 eggs")
    shell.send("q")
    shell.wait(re.compile(r"│ playing\s+│"))

    shell.sql("SELECT 'attached: ' || string_agg(game || ' ' || status, ', ') AS a FROM eggsweeper.eggsweeper.games;")
    shell.wait("attached: 1 playing")
    shell.sql(
        "SELECT 'first: ' || string_agg(game || ' ' || status, ', ') || ', '"
        " || (SELECT count(*) FROM game.eggsweeper.cells WHERE state = 'revealed') || ' open' AS answer"
        " FROM game.eggsweeper.games;"
    )
    shell.wait("first: 1 playing, 49 open")


def test_a_terminal_that_is_too_small(cli, tmp_path):
    shell = Shell(cli, tmp_path / "game.db", columns=50, rows=16)
    try:
        shell.sql("CALL eggsweeper('expert');")
        shell.wait("The terminal is too small.")
        shell.wait("Board: 62 x 21. Terminal: 50 x 16.")
        shell.wait("Resize, or press 1, 2, 3 or q.")
        shell.send("1")
        shell.wait("╭" + "─" * 18 + "╮")
        shell.send("q")
        shell.wait(re.compile(r"│ beginner\s+│"))
    finally:
        shell.close()


def test_keys_typed_ahead_of_a_new_board(cli, tmp_path):
    """The space after "3" meets the screen of a terminal too small for an expert board, where it does nothing."""
    shell = Shell(cli, tmp_path / "game.db", columns=50, rows=16)
    try:
        shell.sql("CALL eggsweeper();")
        shell.wait("Open a cell to start.")
        shell.send("3 ")
        shell.wait("The terminal is too small.")
        # A ready game leaves no row when it is replaced, a started one stays as abandoned.
        shell.send("1")
        shell.wait("Open a cell to start.")
        shell.send("q")
        shell.wait(shell.prompt)
        shell.sql(
            "SELECT 'games: ' || string_agg(difficulty || ' ' || status, ', ' ORDER BY game) AS a"
            " FROM eggsweeper.games;"
        )
        shell.wait(re.compile(r"games: beginner ready\s+│"))
    finally:
        shell.close()


def test_the_terminal_is_given_back(shell):
    shell.sql("CALL eggsweeper();")
    shell.wait("Open a cell to start.")
    shell.send("q")
    shell.wait(shell.prompt)
    # Typing is echoed again and a line is a statement again.
    shell.send("SELECT 6 * 7 AS answer;")
    shell.wait("SELECT 6 * 7 AS answer;")
    shell.send("\r")
    shell.wait(re.compile(r"│\s+42 │"))
    # Every mode the game turned on, it turned off after: the second screen, the hidden cursor, mouse reports.
    for on, off in [(b"?1049h", b"?1049l"), (b"?25l", b"?25h"), (b"?1000h", b"?1000l"), (b"?1006h", b"?1006l")]:
        assert -1 < shell.raw.rfind(b"\x1b[" + on) < shell.raw.rfind(b"\x1b[" + off), on


def test_binding_does_not_start_the_game(shell):
    shell.sql("EXPLAIN CALL eggsweeper();")
    text = shell.settle()
    assert "EGGSWEEPER" in text and "╭──" not in text
    shell.sql("SELECT count(*) AS tables FROM duckdb_tables() WHERE schema_name = 'eggsweeper';")
    shell.wait(re.compile(r"│\s+0 │"))


def test_without_a_terminal_the_game_refuses(cli, tmp_path):
    database = tmp_path / "game.db"
    environment = {key: value for key, value in os.environ.items() if key != "AI_AGENT"}
    refused = subprocess.run(
        [str(cli), str(database), "-c", "CALL eggsweeper();"],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        env=environment,
        # A new session has no controlling terminal, also when the tests themselves run in one.
        start_new_session=True,
        timeout=60,
    )
    assert refused.returncode != 0
    assert "eggsweeper() needs a terminal to play in. Without one, play with SQL: PRAGMA eggsweeper_new." in (
        refused.stderr
    )
    # It refused before touching the database.
    tables = subprocess.run(
        [str(cli), str(database), "-csv", "-c", "SELECT count(*) FROM duckdb_tables() WHERE schema_name = 'eggsweeper';"],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        env=environment,
        timeout=60,
    )
    assert tables.stdout.split() == ["count_star()", "0"]
