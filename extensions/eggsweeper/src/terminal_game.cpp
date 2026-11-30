#include "terminal_game.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/main/client_context.hpp"

#if defined(_WIN32) || defined(__EMSCRIPTEN__)

namespace duckdb {
namespace eggsweeper {

namespace {

vector<vector<Value>> Play(ClientContext &, optional_ptr<const Config>) {
	throw InvalidInputException("eggsweeper() needs a POSIX terminal. Play with SQL instead: PRAGMA eggsweeper_new.");
}

} // namespace

} // namespace eggsweeper
} // namespace duckdb

#else

#include "duckdb/catalog/catalog_search_path.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/main/client_data.hpp"
#include "duckdb/main/connection.hpp"
#include "duckdb/main/database_manager.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

namespace duckdb {
namespace eggsweeper {

namespace {

constexpr int HIDDEN_BG[] = {247, 249};
constexpr int OPEN_BG[] = {254, 255};
//! Entry n - 1 colors the number n.
constexpr int NUMBER_FG[] = {21, 28, 160, 18, 88, 30, 16, 240};
constexpr int CURSOR_BG = 220;
constexpr int BROKEN_BG = 196;
constexpr int FRAME_FG = 244;
constexpr int LED_FG = 196;
constexpr int LED_BG = 16;
constexpr int FACE_FG = 16;
constexpr int FACE_BG = 220;
constexpr int HELP_FG = 245;
constexpr int WON_FG = 34;
constexpr int LOST_FG = 196;

const char *const RESET = "\x1b[0m";

string Style(int foreground, int background) {
	return "\x1b[0;1;38;5;" + to_string(foreground) + ";48;5;" + to_string(background) + "m";
}

string Foreground(int color) {
	return "\x1b[0;38;5;" + to_string(color) + "m";
}

string Background(int color) {
	return "\x1b[0;48;5;" + to_string(color) + "m";
}

string Repeat(const char *text, int count) {
	string result;
	for (int i = 0; i < count; i++) {
		result += text;
	}
	return result;
}

string Seconds(double seconds) {
	return StringUtil::Format("%.1f s", seconds);
}

//! Puts the terminal back as it was when destroyed, also when an exception unwinds past it.
class Terminal {
public:
	Terminal() {
		fd = open("/dev/tty", O_RDWR | O_CLOEXEC);
		if (fd < 0 || tcgetattr(fd, &saved) != 0) {
			if (fd >= 0) {
				close(fd);
			}
			throw InvalidInputException(
			    "eggsweeper() needs a terminal to play in. Without one, play with SQL: PRAGMA eggsweeper_new.");
		}
		if (fd >= FD_SETSIZE) {
			// Read waits with select, which cannot watch a descriptor this high.
			close(fd);
			throw InvalidInputException("eggsweeper() cannot play in a process that has this many files open.");
		}
		termios raw = saved;
		raw.c_iflag &= ~static_cast<tcflag_t>(BRKINT | ICRNL | INLCR | IGNCR | ISTRIP | IXON);
		// Without ISIG, Ctrl-C arrives as a key, so the shell's interrupt handler never sees the game.
		raw.c_lflag &= ~static_cast<tcflag_t>(ECHO | ICANON | IEXTEN | ISIG);
		raw.c_cc[VMIN] = 0;
		raw.c_cc[VTIME] = 0;
		tcsetattr(fd, TCSAFLUSH, &raw);
		Write("\x1b[?1049h\x1b[?25l\x1b[?1000h\x1b[?1006h");
	}
	~Terminal() {
		Write("\x1b[?1006l\x1b[?1000l\x1b[0m\x1b[?25h\x1b[?1049l");
		// TCSAFLUSH drops unread input, so a half-read mouse report cannot land on the shell's prompt.
		tcsetattr(fd, TCSAFLUSH, &saved);
		close(fd);
	}
	Terminal(const Terminal &) = delete;
	Terminal &operator=(const Terminal &) = delete;

	void Write(const string &text) {
		size_t written = 0;
		while (written < text.size()) {
			const ssize_t count = write(fd, text.data() + written, text.size() - written);
			if (count > 0) {
				written += static_cast<size_t>(count);
			} else if (count == 0 || (errno != EINTR && errno != EAGAIN)) {
				return;
			}
		}
	}

	//! Returns false once the terminal is closed.
	bool Read(string &input, int timeout_ms) {
		// select and not poll: on macOS poll does not work on a terminal device, it reports it ready at once.
		fd_set waiting;
		FD_ZERO(&waiting);
		FD_SET(fd, &waiting);
		timeval timeout {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
		const int ready = select(fd + 1, &waiting, nullptr, nullptr, &timeout);
		if (ready == 0 || (ready < 0 && errno == EINTR)) {
			return true;
		}
		if (ready < 0) {
			return false;
		}
		char buffer[256];
		const ssize_t count = read(fd, buffer, sizeof(buffer));
		if (count > 0) {
			input.append(buffer, static_cast<size_t>(count));
			return true;
		}
		return count < 0 && (errno == EINTR || errno == EAGAIN);
	}

	void Size(int &columns, int &rows) {
		winsize size {};
		const bool known = ioctl(fd, TIOCGWINSZ, &size) == 0 && size.ws_col > 0 && size.ws_row > 0;
		columns = known ? size.ws_col : 80;
		rows = known ? size.ws_row : 24;
	}

private:
	int fd;
	termios saved;
};

enum class Key { UP, DOWN, LEFT, RIGHT, OPEN, FLAG, NEW, PRESET, QUIT, CLICK_OPEN, CLICK_FLAG, CLICK_CHORD };

struct Event {
	Key key;
	int preset = 0;
	//! Screen position of a click, from 1.
	int column = 0;
	int row = 0;
};

bool KeyFromChar(unsigned char c, Event &event) {
	switch (std::tolower(c)) {
	case 'q':
	case 3:
		event.key = Key::QUIT;
		return true;
	case 'h':
	case 'a':
		event.key = Key::LEFT;
		return true;
	case 'l':
	case 'd':
		event.key = Key::RIGHT;
		return true;
	case 'k':
	case 'w':
		event.key = Key::UP;
		return true;
	case 'j':
	case 's':
		event.key = Key::DOWN;
		return true;
	case ' ':
	case '\r':
	case '\n':
		event.key = Key::OPEN;
		return true;
	case 'f':
		event.key = Key::FLAG;
		return true;
	case 'n':
		event.key = Key::NEW;
		return true;
	case '1':
	case '2':
	case '3':
		event.key = Key::PRESET;
		event.preset = c - '1';
		return true;
	default:
		return false;
	}
}

bool ClickFromButton(int button, Event &event) {
	// Bit 5 marks pointer motion and bit 6 the wheel; neither is a click. Button 3 is a release.
	if (button & (32 | 64)) {
		return false;
	}
	event.key = (button & 3) == 0 ? Key::CLICK_OPEN : (button & 3) == 1 ? Key::CLICK_CHORD : Key::CLICK_FLAG;
	return (button & 3) != 3;
}

bool EventFromSequence(const string &parameters, char final, Event &event) {
	if (parameters.empty() || parameters[0] != '<') {
		switch (final) {
		case 'A':
			event.key = Key::UP;
			return true;
		case 'B':
			event.key = Key::DOWN;
			return true;
		case 'C':
			event.key = Key::RIGHT;
			return true;
		case 'D':
			event.key = Key::LEFT;
			return true;
		default:
			return false;
		}
	}
	int button = 0;
	if (final != 'M' || std::sscanf(parameters.c_str(), "<%d;%d;%d", &button, &event.column, &event.row) != 3) {
		return false;
	}
	return ClickFromButton(button, event);
}

//! A click as a terminal without SGR mouse mode reports it: button, column and row as one byte each, offset by 32.
bool ClickFromLegacyReport(const string &report, Event &event) {
	event.column = static_cast<unsigned char>(report[1]) - 32;
	event.row = static_cast<unsigned char>(report[2]) - 32;
	return ClickFromButton(static_cast<unsigned char>(report[0]) - 32, event);
}

//! Takes the next key or click off the front of `input`. Returns false when `input` holds none; an escape
//! sequence that has not arrived in full stays in `input`.
bool NextEvent(string &input, Event &event) {
	while (!input.empty()) {
		if (input[0] != '\x1b') {
			const auto c = static_cast<unsigned char>(input[0]);
			input.erase(0, 1);
			if (KeyFromChar(c, event)) {
				return true;
			}
			continue;
		}
		if (input.size() < 2) {
			return false;
		}
		if (input[1] != '[' && input[1] != 'O') {
			input.erase(0, 1);
			continue;
		}
		size_t end = 2;
		while (end < input.size() && (input[end] < 0x40 || input[end] > 0x7e)) {
			end++;
		}
		if (end == input.size()) {
			return false;
		}
		const string parameters = input.substr(2, end - 2);
		const char final = input[end];
		// Without SGR mouse mode a click is "ESC [ M" and three raw bytes, which must not be read as keys.
		const bool legacy_click = input[1] == '[' && final == 'M' && parameters.empty();
		if (legacy_click && input.size() < end + 4) {
			return false;
		}
		const string report = legacy_click ? input.substr(end + 1, 3) : string();
		input.erase(0, end + 1 + report.size());
		if (legacy_click ? ClickFromLegacyReport(report, event) : EventFromSequence(parameters, final, event)) {
			return true;
		}
	}
	return false;
}

struct Tile {
	//! As the view `tiles` names it: hidden, flag, wrong flag, egg, broken, duckling or open.
	string kind;
	int adjacent = 0;
	string glyph;
};

struct Snapshot {
	int game = 0;
	int width = 0;
	int height = 0;
	int eggs = 0;
	string title;
	string status;
	int eggs_left = 0;
	int64_t started_at_micros = 0;
	double seconds = 0;
	vector<Tile> tiles;

	bool IsOver() const {
		return status != "ready" && status != "playing";
	}
	const Tile &At(int x, int y) const {
		return tiles[static_cast<idx_t>(y * width + x)];
	}
	bool InBounds(int x, int y) const {
		return x >= 0 && x < width && y >= 0 && y < height;
	}
	double Elapsed() const {
		if (status != "playing") {
			return seconds;
		}
		const auto now =
		    std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch())
		        .count();
		return std::max(0.0, static_cast<double>(now - started_at_micros) / 1e6);
	}
};

//! The game as it lives in the database, reached through a connection of the terminal game's own: the connection
//! that called eggsweeper() is busy running that call.
class Store {
public:
	explicit Store(ClientContext &context) : connection(*context.db), schema(GameSchema(context)) {
		// A bare "USE x" picks a schema called x in the current database before a database called x.
		string caller = SQLIdentifier::ToString(DatabaseManager::GetDefaultDatabase(context));
		for (const auto &name : ClientData::Get(context).catalog_search_path->GetDefault().GetSchemaPath()) {
			caller += "." + SQLIdentifier::ToString(name);
		}
		Run("USE " + caller);
		Run(SetupSql(schema));
	}

	vector<vector<Value>> Run(const string &sql) {
		auto result = connection.Query(sql);
		vector<vector<Value>> rows;
		while (!result->HasError()) {
			auto chunk = result->Fetch();
			if (!chunk || chunk->size() == 0) {
				break;
			}
			for (idx_t row = 0; row < chunk->size(); row++) {
				vector<Value> values;
				for (idx_t column = 0; column < chunk->ColumnCount(); column++) {
					values.push_back(chunk->GetValue(column, row));
				}
				rows.push_back(std::move(values));
			}
		}
		if (result->HasError()) {
			result->ThrowError();
		}
		return rows;
	}

	//! Runs `sql` with $schema standing for the game's schema.
	vector<vector<Value>> Select(const string &sql) {
		return Run(StringUtil::Replace(sql, "$schema", schema));
	}

	//! Returns false when there is no game in the tables.
	bool Load(Snapshot &snapshot) {
		const auto game = Select("SELECT game, width, height, eggs, status, eggs_left, "
		                         "coalesce(epoch_us(started_at), 0), coalesce(seconds, 0), title "
		                         "FROM $schema.game");
		if (game.empty()) {
			return false;
		}
		const auto &row = game[0];
		snapshot.game = row[0].GetValue<int32_t>();
		snapshot.width = row[1].GetValue<int32_t>();
		snapshot.height = row[2].GetValue<int32_t>();
		snapshot.eggs = row[3].GetValue<int32_t>();
		snapshot.status = row[4].GetValue<string>();
		snapshot.eggs_left = row[5].GetValue<int32_t>();
		snapshot.started_at_micros = row[6].GetValue<int64_t>();
		snapshot.seconds = row[7].GetValue<double>();
		snapshot.title = row[8].GetValue<string>();
		snapshot.tiles.clear();
		for (const auto &tile : Select("SELECT tile, coalesce(adjacent, 0), glyph FROM $schema.tiles ORDER BY y, x")) {
			snapshot.tiles.push_back(
			    {tile[0].GetValue<string>(), tile[1].GetValue<int32_t>(), tile[2].GetValue<string>()});
		}
		if (snapshot.tiles.size() != static_cast<idx_t>(snapshot.width * snapshot.height)) {
			throw InvalidInputException("eggsweeper.cells does not hold the %dx%d board of game %d", snapshot.width,
			                            snapshot.height, snapshot.game);
		}
		return true;
	}

private:
	Connection connection;
	string schema;
};

//! Where the last frame put the board, so that a click can be traced back to a cell.
struct Layout {
	bool fits = false;
	int left = 0;
	int top = 0;
};

struct Line {
	string text;
	int width;
};

Line Plain(string text, int color, int columns) {
	if (static_cast<int>(text.size()) > columns) {
		text.resize(static_cast<size_t>(columns));
	}
	const int width = static_cast<int>(text.size());
	return {Foreground(color) + text, width};
}

class Session {
public:
	Session(Store &store_p, optional_ptr<const Config> board) : store(store_p) {
		if (board) {
			NewGame(*board);
		} else if (!store.Load(snapshot)) {
			NewGame(Config());
		} else if (snapshot.IsOver()) {
			NewGame(SameBoard());
		} else {
			PlaceCursor();
		}
		first_game = snapshot.game;
	}

	void Handle(const Event &event, const Layout &layout);
	string Render(int columns, int rows, Layout &layout) const;
	vector<vector<Value>> GamesPlayed() {
		return store.Select("SELECT * FROM $schema.games WHERE game >= " + to_string(first_game) + " ORDER BY game");
	}

private:
	static constexpr int FACE_WIDTH = 4;

	int FaceStart() const {
		return (2 * snapshot.width - FACE_WIDTH) / 2;
	}
	Config SameBoard() const {
		Config config;
		config.width = snapshot.width;
		config.height = snapshot.height;
		config.eggs = snapshot.eggs;
		return config;
	}
	void PlaceCursor() {
		cursor_x = snapshot.width / 2;
		cursor_y = snapshot.height / 2;
	}
	void NewGame(const Config &config);
	void Move(const char *move, int x, int y);
	void Open(int x, int y) {
		Move(snapshot.At(x, y).kind == "open" ? "chord" : "reveal", x, y);
	}
	void Click(const Event &event, const Layout &layout);
	string Header() const;
	string Cell(int x, int y) const;
	string StatusText(int &color) const;

	Store &store;
	Snapshot snapshot;
	int first_game = 0;
	int cursor_x = 0;
	int cursor_y = 0;
	//! The fastest earlier win on a board like this one, set when the current game is won; negative when there is
	//! none.
	double best_before = -1;
};

void Session::NewGame(const Config &config) {
	string pragma = StringUtil::Format("PRAGMA eggsweeper_new(width = %d, height = %d, eggs = %d", config.width,
	                                   config.height, config.eggs);
	if (config.has_seed) {
		pragma += ", seed = " + to_string(config.seed);
	}
	store.Run(pragma + ")");
	if (!store.Load(snapshot)) {
		throw InternalException("eggsweeper() made a new game but finds no game in the tables it reads");
	}
	PlaceCursor();
}

void Session::Move(const char *move, int x, int y) {
	if (snapshot.IsOver()) {
		return;
	}
	store.Run(StringUtil::Format("PRAGMA eggsweeper_%s(%d, %d)", move, x + 1, y + 1));
	store.Load(snapshot);
	if (snapshot.status == "won") {
		const auto best = store.Select(
		    StringUtil::Format("SELECT min(seconds) FROM $schema.games "
			                   "WHERE status = 'won' AND width = %d AND height = %d AND eggs = %d AND game <> %d",
			                   snapshot.width, snapshot.height, snapshot.eggs, snapshot.game));
		best_before = best[0][0].IsNull() ? -1 : best[0][0].GetValue<double>();
	}
}

void Session::Click(const Event &event, const Layout &layout) {
	const int inner = event.column - 1 - layout.left - 1;
	const int line = event.row - 1 - layout.top;
	if (line == 1 && event.key == Key::CLICK_OPEN && inner >= FaceStart() && inner < FaceStart() + FACE_WIDTH) {
		NewGame(SameBoard());
		return;
	}
	const int x = inner >= 0 ? inner / 2 : -1;
	const int y = line - 3;
	if (!snapshot.InBounds(x, y)) {
		return;
	}
	cursor_x = x;
	cursor_y = y;
	if (event.key == Key::CLICK_OPEN) {
		Open(x, y);
	} else if (event.key == Key::CLICK_FLAG) {
		Move("flag", x, y);
	} else {
		Move("chord", x, y);
	}
}

void Session::Handle(const Event &event, const Layout &layout) {
	if (event.key == Key::NEW) {
		NewGame(SameBoard());
		return;
	}
	if (event.key == Key::PRESET) {
		Config preset;
		ApplyPreset(PRESETS[event.preset].name, preset);
		NewGame(preset);
		return;
	}
	if (!layout.fits) {
		return;
	}
	switch (event.key) {
	case Key::UP:
		cursor_y = std::max(0, cursor_y - 1);
		break;
	case Key::DOWN:
		cursor_y = std::min(snapshot.height - 1, cursor_y + 1);
		break;
	case Key::LEFT:
		cursor_x = std::max(0, cursor_x - 1);
		break;
	case Key::RIGHT:
		cursor_x = std::min(snapshot.width - 1, cursor_x + 1);
		break;
	case Key::OPEN:
		Open(cursor_x, cursor_y);
		break;
	case Key::FLAG:
		Move("flag", cursor_x, cursor_y);
		break;
	default:
		Click(event, layout);
		break;
	}
}

string Session::Header() const {
	const int inner = 2 * snapshot.width;
	const string eggs = StringUtil::Format("%03d", std::max(-99, std::min(999, snapshot.eggs_left)));
	const string timer = StringUtil::Format("%03d", std::min(999, static_cast<int>(snapshot.Elapsed())));
	const char *face = snapshot.status == "won" ? " 🐥 " : snapshot.status == "lost" ? " 🍳 " : " 🦆 ";

	string header = " " + Style(LED_FG, LED_BG) + eggs + RESET;
	header += string(static_cast<size_t>(FaceStart() - 4), ' ');
	header += Style(FACE_FG, FACE_BG) + face + RESET;
	header += string(static_cast<size_t>(inner - 4 - FaceStart() - FACE_WIDTH), ' ');
	header += Style(LED_FG, LED_BG) + timer + RESET + " ";
	return header;
}

string Session::Cell(int x, int y) const {
	const Tile &tile = snapshot.At(x, y);
	const int shade = (x + y) % 2;
	int background = HIDDEN_BG[shade];
	if (tile.kind == "open" || tile.kind == "egg") {
		background = OPEN_BG[shade];
	} else if (tile.kind == "broken") {
		background = BROKEN_BG;
	}
	if (!snapshot.IsOver() && x == cursor_x && y == cursor_y) {
		background = CURSOR_BG;
	}
	if (tile.kind == "hidden" || (tile.kind == "open" && tile.adjacent == 0)) {
		return Background(background) + "  ";
	}
	if (tile.kind == "open") {
		return Style(NUMBER_FG[std::min(8, tile.adjacent) - 1], background) + tile.glyph;
	}
	return Background(background) + tile.glyph;
}

string Session::StatusText(int &color) const {
	color = HELP_FG;
	if (snapshot.status == "ready") {
		return "Open a cell to start.";
	}
	if (snapshot.status == "won") {
		color = WON_FG;
		string text = "Every egg hatched in " + Seconds(snapshot.seconds) + ".";
		if (best_before >= 0) {
			text += snapshot.seconds < best_before ? " New best, it was " : " Your best is ";
			text += Seconds(best_before) + ".";
		}
		return text;
	}
	if (snapshot.status == "lost") {
		color = LOST_FG;
		return "You broke an egg after " + Seconds(snapshot.seconds) + ".";
	}
	return snapshot.title;
}

string Session::Render(int columns, int rows, Layout &layout) const {
	const int inner = 2 * snapshot.width;
	const int box_width = inner + 2;
	const int box_height = snapshot.height + 4;
	layout.fits = columns >= box_width && rows >= box_height + 1;

	vector<Line> lines;
	if (layout.fits) {
		const string frame = Foreground(FRAME_FG);
		const string bar = Repeat("─", inner);
		lines.push_back({frame + "╭" + bar + "╮", box_width});
		lines.push_back({frame + "│" + RESET + Header() + frame + "│", box_width});
		lines.push_back({frame + "├" + bar + "┤", box_width});
		for (int y = 0; y < snapshot.height; y++) {
			string row = frame + "│";
			for (int x = 0; x < snapshot.width; x++) {
				row += Cell(x, y);
			}
			lines.push_back({row + frame + "│", box_width});
		}
		lines.push_back({frame + "╰" + bar + "╯", box_width});
		int color;
		const string status = StatusText(color);
		lines.push_back(Plain(status, color, columns));
		const string help[] = {"arrows move   space open   f flag   n new game   q quit",
		                       "1 beginner   2 intermediate   3 expert   mouse: left open, right flag"};
		if (rows >= box_height + 4) {
			lines.push_back({"", 0});
			for (const auto &text : help) {
				if (static_cast<int>(text.size()) <= columns) {
					lines.push_back(Plain(text, HELP_FG, columns));
				}
			}
		}
	} else {
		lines.push_back(Plain("The terminal is too small.", LOST_FG, columns));
		lines.push_back(
		    Plain(StringUtil::Format("Board: %d x %d. Terminal: %d x %d.", box_width, box_height + 1, columns, rows),
			      HELP_FG, columns));
		lines.push_back(Plain("Resize, or press 1, 2, 3 or q.", HELP_FG, columns));
	}

	layout.left = (columns - box_width) / 2;
	layout.top = std::max(0, (rows - static_cast<int>(lines.size())) / 2);
	// Synchronized output (mode 2026) lets a terminal that knows it show the frame in one step.
	string frame = "\x1b[?2026h\x1b[H";
	for (int row = 0; row < rows; row++) {
		const int index = row - layout.top;
		int used = 0;
		if (index >= 0 && index < static_cast<int>(lines.size())) {
			const Line &line = lines[static_cast<idx_t>(index)];
			const int margin = std::max(0, (columns - line.width) / 2);
			frame.append(static_cast<size_t>(margin), ' ');
			frame += line.text;
			used = margin + line.width;
		}
		frame += RESET;
		// Erasing to the end of a line that is full would take its last character with it.
		if (used < columns) {
			frame += "\x1b[K";
		}
		if (row + 1 < rows) {
			frame += "\r\n";
		}
	}
	return frame + "\x1b[?2026l";
}

vector<vector<Value>> Play(ClientContext &context, optional_ptr<const Config> board) {
	Terminal terminal;
	Store store(context);
	Session session(store, board);
	string shown;
	string input;
	while (true) {
		int columns;
		int rows;
		terminal.Size(columns, rows);
		Layout layout;
		const string frame = session.Render(columns, rows, layout);
		if (frame != shown) {
			terminal.Write(frame);
			shown = frame;
		}
		// One event per frame, so that a key typed ahead of a new board acts on that board.
		Event event;
		if (NextEvent(input, event)) {
			if (event.key == Key::QUIT) {
				return session.GamesPlayed();
			}
			session.Handle(event, layout);
		} else if (!terminal.Read(input, 100)) {
			return session.GamesPlayed();
		}
	}
}

} // namespace

} // namespace eggsweeper
} // namespace duckdb

#endif

namespace duckdb {
namespace eggsweeper {

vector<vector<Value>> PlayInTerminal(ClientContext &context, optional_ptr<const Config> board) {
	if (!context.transaction.IsAutoCommit()) {
		// The game's own connection would not see what this transaction changed, and the two would conflict.
		throw InvalidInputException(
		    "eggsweeper() plays in transactions of its own. COMMIT or ROLLBACK first, then call it again.");
	}
	return Play(context, board);
}

} // namespace eggsweeper
} // namespace duckdb
