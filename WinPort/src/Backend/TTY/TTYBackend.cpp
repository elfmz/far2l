#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <exception>
#include <chrono>
#include <sys/ioctl.h>

#ifdef __linux__
# include <termios.h>
#endif

#include <os_call.hpp>
#include <ScopeHelpers.h>
#include <sudo.h>
#include "utils.h"
#include "CheckedCast.hpp"
#include "WinPortHandle.h"
#include "Backend.h"
#include "TTYBackend.h"
#include "TTYRevive.h"
#include "TTYFar2lClipboardBackend.h"
#include "FarTTY.h"
#include "../FSClipboardBackend.h"
#include "../NotifySh.h"
#include "base64.h"
#include "TTYPrinterSupport.h"


#define PROBE_IMAGE_ID "tty-backend-image-probe"

static uint16_t g_far2l_term_width = 80, g_far2l_term_height = 25;
static volatile long s_terminal_size_change_id = 0;
static TTYBackend * g_vtb = nullptr;

static std::atomic<bool> s_parent_dead{false};

static void OnParentDead(int)
{
	s_parent_dead.store(true, std::memory_order_relaxed);
}

long _iterm2_cmd_ts = 0;
bool _iterm2_cmd_state = 0;

static bool IsEnhancedKey(WORD code)
{
	return (code==VK_LEFT || code==VK_RIGHT || code==VK_UP || code==VK_DOWN
		|| code==VK_HOME || code==VK_END || code==VK_NEXT || code==VK_PRIOR
		|| code==VK_INSERT || code==VK_DELETE );
}

static WORD WChar2WinVKeyCode(WCHAR wc)
{
	if ((wc >= L'0' && wc <= L'9') || (wc >= L'A' && wc <= L'Z')) {
		return (WORD)wc;
	}
	if (wc >= L'a' && wc <= L'z') {
		return (WORD)wc - (L'a' - L'A');
	}
	switch (wc) {
		case L' ': return VK_SPACE;
		case L'.': return VK_OEM_PERIOD;
		case L',': return VK_OEM_COMMA;
		case L'_': case L'-': return VK_OEM_MINUS;
		case L'+': return VK_OEM_PLUS;
		case L';': case L':': return VK_OEM_1;
		case L'/': case L'?': return VK_OEM_2;
		case L'~': case L'`': return VK_OEM_3;
		case L'[': case L'{': return VK_OEM_4;
		case L'\\': case L'|': return VK_OEM_5;
		case L']': case '}': return VK_OEM_6;
		case L'\'': case '\"': return VK_OEM_7;
		case L'!': return '1';
		case L'@': return '2';
		case L'#': return '3';
		case L'$': return '4';
		case L'%': return '5';
		case L'^': return '6';
		case L'&': return '7';
		case L'*': return '8';
		case L'(': return '9';
		case L')': return '0';
	}
	fprintf(stderr, "%s: not translated %u '%lc'\n", __FUNCTION__, (unsigned int)wc, wc);
	return VK_UNASSIGNED;
}


TTYBackend::TTYBackend(const char *full_exe_path, int std_in, int std_out, bool ext_clipboard, TTYRestrict restrict, unsigned int esc_expiration, int notify_pipe, int *result)
	:
	_full_exe_path(full_exe_path),
	_stdin(std_in),
	_stdout(std_out),
	_ext_clipboard(ext_clipboard),
	_restrict(restrict),
	_esc_expiration(esc_expiration),
	_is_forktty_child(notify_pipe != -1),
	_notify_pipe(notify_pipe),
	_result(result),
	_largest_window_size_ready(false)

{
	if (pipe_cloexec(_kickass) == -1) {
		_kickass[0] = _kickass[1] = -1;
	} else {
		MakeFDNonBlocking(_kickass[1]);
	}

	struct winsize w{};
	GetWinSize(w);
	g_winport_con_out->SetSize(w.ws_col, w.ws_row);
	g_winport_con_out->GetSize(_cur_width, _cur_height);
	g_vtb = this;
}

TTYBackend::~TTYBackend()
{
	if (g_vtb == this) {
		g_vtb = nullptr;
	}

	OnConsoleExit();

	_exiting = true;

	if (_reader_trd) {
		if (os_call_ssize(write, _kickass[1], (const void*)&_kickass, (size_t)1) == -1) {
			perror("~TTYBackend: write kickass");
		}
		pthread_join(_reader_trd, nullptr);
		_reader_trd = 0;
	}

	CheckedCloseFDPair(_kickass);
	DetachNotifyPipe();
}

static unsigned short GetWinSizeEnv(const char *env, unsigned short def)
{
	const char *psz = getenv(env);
	if (psz && *psz) { // use it if it contains sane integer value
		int v = atoi(psz);
		if (v > 10 && v < 4096) {
			return (unsigned short)v;
		}
	}
	return def;
}

void TTYBackend::GetWinSize(struct winsize &w)
{
	int r = ioctl(_stdout, TIOCGWINSZ, &w);
	if (UNLIKELY(r != 0)) {
		r = ioctl(_stdin, TIOCGWINSZ, &w);
		if (UNLIKELY(r != 0)) {
			perror("TIOCGWINSZ");
		}
	}
	if (UNLIKELY(r != 0) || (w.ws_row == 0 && w.ws_col == 0)) {
		// when running over serial console 0:0 is returned always and far2l unusable
		// try to use $LINES and $COLUMNS if they contain sane values,
		// otherwise fallback to hardcoded 80:25
		w.ws_row = GetWinSizeEnv("LINES", g_far2l_term_height);
		w.ws_col = GetWinSizeEnv("COLUMNS", g_far2l_term_width);
		fprintf(stderr, "%s: fallback size %u:%u\n",
			__FUNCTION__, (unsigned int)w.ws_row, (unsigned int)w.ws_col);
	}
}

void TTYBackend::DetachNotifyPipe()
{
	if (_notify_pipe != -1) {
		MakeFDNonBlocking(_notify_pipe);

		if (_result && write(_notify_pipe, _result,
				sizeof(*_result)) != sizeof(*_result)) {
			perror("DetachNotifyPipe - write");
		}

		CheckedCloseFD(_notify_pipe);
	}
}

bool TTYBackend::Startup()
{
	assert(!_reader_trd);

	_cur_width =_cur_height = 64;
	g_winport_con_out->GetSize(_cur_width, _cur_height);
	g_winport_con_out->SetBackend(this);

	SetupAttachedTTY(); // do very initial setup synchronously before app startup

	if (pthread_create(&_reader_trd, nullptr, sReaderThread, this) != 0) {
		return false;
	}

	_printer_backend_setter.Set<ttyPrinterSupportBackend>();

	return true;
}

void TTYBackend::BackendInfoChanged()
{
	std::lock_guard<std::mutex> lock(_backend_info);
	_backend_info.flavor.clear();
}

void TTYBackend::SetupAttachedTTY()
{
	// firstly set default detectable values
	_tty_raw_mode.emplace(_stdin, _stdout);
	_tty_caps.Setup(_stdin, _stdout, _restrict);

	// now setup clipboard backend and some other things
	{
		std::unique_lock<std::mutex> lock(_async_mutex);
		_pix_per_cell.X = _pix_per_cell.Y = 0;
		_images_kitty_status = IKS_UNKNOWN;
		for (const auto &it : _images) {
			_images_to_display.insert(it.first);
		}
	}
	_far2l_cursor_height = -1; // force cursor height update on next output dispatch
	_fkeys_support = (_tty_caps.kind == TTYCaps::FAR2L) ? FKS_UNKNOWN : FKS_NOT_SUPPORTED;

	if (_tty_caps.kind == TTYCaps::FAR2L) {
		if (_prev_tty_caps.kind != TTYCaps::FAR2L && !_ext_clipboard) {
			IFar2lInteractor *interactor = this;
			_clipboard_backend_setter.Set<TTYFar2lClipboardBackend>(interactor);
		}

	} else {
		if (!_restrict.x11) {
			// disable xi on Wayland as it not work there anyway and also causes delays
			_ttyx = StartTTYX(_full_exe_path, !_restrict.xi && !_tty_caps.wayland);
		}
		if (_ttyx) {
			if (!_ext_clipboard) {
				_clipboard_backend_setter.Set<TTYXClipboard>(_ttyx);
			}

		} else {
			ChooseSimpleClipboardBackend();
		}
	}

	{
		std::unique_lock<std::mutex> lock(_async_mutex);
		_deadio = false;
		_ae.term_resized = true;
	}

	g_far2l_use_vs16 = !_restrict.emoji &&
		(_tty_caps.kind == TTYCaps::FAR2L || _tty_caps.emoji_vs16);

	_initial_cursor_shape = -1;
	if (_tty_caps.kind == TTYCaps::GENERIC) {
		TTYWriteAndDrain(_stdout, "\x1bP$q q\x1b\\"); // Request current cursor shape
	}

	_prev_tty_caps = _tty_caps;
}

void TTYBackend::ReaderThread()
{
	while (!_exiting) {
		BackendInfoChanged();

		pthread_t writer_trd = 0;
		if (pthread_create(&writer_trd, nullptr, sWriterThread, this) != 0) {
			break;
		}

		try {
			ReaderLoop();

		} catch (const std::exception &e) {
			fprintf(stderr, "ReaderLoop: %s <%d>\n", e.what(), errno);
		}
		OnUsingExtension(0);

		OnInputBroken();

		{
			std::unique_lock<std::mutex> lock(_async_mutex);
			_deadio = true;
			_async_cond.notify_all();
			_images_kitty_status_cond.notify_all();
		}

		pthread_join(writer_trd, nullptr);

		if (_stp_stdin.Valid() && _stp_stdout.Valid()) {
			_tty_caps.Finup(_stp_stdin, _stp_stdout);
		} else {
			_tty_caps.Finup(_stdin, _stdout);
		}
		_tty_raw_mode.reset();
		fprintf(stderr, "%s: raw mode discarded\n", __FUNCTION__);
		_ttyx.reset();
		if (_stp_stdin.Valid() && _stp_stdout.Valid()) {
			_stp_cont = false;
			raise(SIGSTOP);
		} else {
			DetachNotifyPipe();
		}
		while (!_exiting) {
			if (_stp_stdin.Valid() && _stp_stdout.Valid()) {
				if (_stp_cont) {
					_stdin =  _stp_stdin.Detach();
					_stdout = _stp_stdout.Detach();
					fprintf(stderr, "%s: got SIGCONT\n", __FUNCTION__);
					SetupAttachedTTY();
					break;
				}
				usleep(10000);
				if (_is_forktty_child && s_parent_dead.load(std::memory_order_relaxed)) {
					fprintf(stderr, "TTYBackend::ReaderThread: parent gone during suspend, exiting\n");
					_exiting = true;
					WINPORT(GenerateConsoleCtrlEvent)(CTRL_CLOSE_EVENT, 0);
					break;
				}
			} else {
				// If the parent session manager (ForkTTYChild wrapper) is gone,
				// no one will ever connect for revival — exit gracefully.
				if (_is_forktty_child && s_parent_dead.load(std::memory_order_relaxed)) {
					fprintf(stderr, "TTYBackend::ReaderThread: parent gone, exiting\n");
					_exiting = true;
					WINPORT(GenerateConsoleCtrlEvent)(CTRL_CLOSE_EVENT, 0);
					break;
				}
				const std::string &info = StrWide2MB(g_winport_con_out->GetTitle());
				int np = TTYReviveMe(_stdin, _stdout, _kickass[0], info);
				if (np != -1) {
					_notify_pipe = np;
					SetupAttachedTTY();
					break;
				}
			}
		}
	}
}

void TTYBackend::ReaderLoop()
{
	std::unique_ptr<TTYInput> tty_in(new TTYInput(this));

	fd_set fds, fde;
	bool idle_expired = false;
	while (!_exiting && !_deadio) {
		int maxfd = (_kickass[0] > _stdin) ? _kickass[0] : _stdin;

		FD_ZERO(&fds);
		FD_ZERO(&fde);
		FD_SET(_kickass[0], &fds);
		FD_SET(_stdin, &fds);
		FD_SET(_stdin, &fde);

		int rs;

		if (!idle_expired && _esc_expiration > 0 && _tty_caps.kind != TTYCaps::FAR2L) {
			struct timeval tv;
			tv.tv_sec = _esc_expiration / 1000;
			tv.tv_usec = suseconds_t((_esc_expiration - tv.tv_sec * 1000) * 1000);

			rs = os_call_int(select, maxfd + 1, &fds, (fd_set*)nullptr, &fde, &tv);
		} else {
			rs = os_call_int(select, maxfd + 1, &fds, (fd_set*)nullptr, &fde, (timeval*)nullptr);
		}

		if (rs == -1) {
			throw std::runtime_error("select failed");
		}

		if (rs != 0) {
			idle_expired = false;

		} else if (!idle_expired) {
			idle_expired = true;
			tty_in->OnIdleExpired();
		}

		if (_flush_input_queue) {
			_flush_input_queue = false;
			tty_in.reset();
			tty_in.reset(new TTYInput(this));
			OnInputBroken();
		}

		if (FD_ISSET(_stdin, &fds)) {
			char buf[0x1000];
			ssize_t rd = os_call_ssize(read, _stdin, (void*)buf, sizeof(buf));
			if (rd <= 0) {
				throw std::runtime_error("stdin read failed");
			}
			//fprintf(stderr, "ReaderThread: CHAR 0x%x\n", (unsigned char)c);
			tty_in->OnInput(buf, (size_t)rd);

			// iTerm2 cmd+v workaround
			if (_iterm2_cmd_state || _iterm2_cmd_ts) {
				std::unique_lock<std::mutex> lock(_async_mutex);
				_ae.output = true;
				_async_cond.notify_all();
			}
		}

		if (FD_ISSET(_stdin, &fde)) {
			throw std::runtime_error("stdin exception");
		}

		if (FD_ISSET(_kickass[0], &fds)) {
			char cmd = 0;
			if (read(_kickass[0], &cmd, 1) <= 0) {
				throw std::runtime_error("kickass read failed");
			}

			long terminal_size_change_id =
				__sync_val_compare_and_swap(&s_terminal_size_change_id, 0, 0);
			if (_terminal_size_change_id != terminal_size_change_id) {
				_terminal_size_change_id = terminal_size_change_id;
				std::unique_lock<std::mutex> lock(_async_mutex);
				_ae.term_resized = true;
				_async_cond.notify_all();
			}
		}
	}
}

void TTYBackend::WriterThread()
{
	bool gone_background = false;
	try {
		_focused = (_tty_caps.kind != TTYCaps::FAR2L); // this trick allows notification to work in best effort under old far2l that didnt support focus change notifications
		TTYOutput tty_out(_stdout, _tty_caps, _restrict);
		DispatchPalette(tty_out);
//		DispatchTermResized(tty_out);
		while (!_exiting && !_deadio) {
			AsyncEvent ae{};
			do {
				std::unique_lock<std::mutex> lock(_async_mutex);
				if (_ae.HasAny()) {
					std::swap(ae, _ae);
					break;
				}
				if (_ae_idle_wait_confirm != _ae_idle_wait_request) {
					_ae_idle_wait_confirm = _ae_idle_wait_request;
					_ae_idle_wait_cond.notify_all();
				}
				_async_cond.wait(lock);
			} while (!_exiting && !_deadio);

			if (ae.palette) {
				DispatchPalette(tty_out);
			}

			if (ae.term_resized) {
				DispatchTermResized(tty_out);
				ae.output = true;
			}

			if (ae.output)
				DispatchOutput(tty_out);

			if (ae.title_changed) {
				tty_out.ChangeTitle(StrWide2MB(g_winport_con_out->GetTitle()));
			}

			if (ae.far2l_interact)
				DispatchFar2lInteract(tty_out);

			if (ae.osc52clip_set) {
				DispatchOSC52ClipSet(tty_out);
			}
			if (ae.images_probe) {
				DispatchImagesProbe(tty_out);
			}
			if (ae.images_probe_del) {
				DispatchImagesProbeDelete(tty_out);
			}
			if (ae.images_changed) {
				DispatchImages(tty_out);
			}

			// iTerm2 cmd+v workaround
			if (_iterm2_cmd_state || _iterm2_cmd_ts) {
				tty_out.CheckiTerm2Hack();
			}

			tty_out.Flush();
			if (!_exiting && !_deadio) {
				tcdrain(_stdout);
			}

			if (ae.go_background) {
				gone_background = true;
				break;
			}
		}

		const auto cursor_shape = _initial_cursor_shape.load();
		if (cursor_shape >= 0) {
			tty_out.ChangeCursorShape(cursor_shape);
		}

	} catch (const std::exception &e) {
		fprintf(stderr, "WriterThread: %s <%d>\n", e.what(), errno);
	}

	{
		std::unique_lock<std::mutex> lock(_async_mutex);
		_deadio = true;
		_ae_idle_wait_cond.notify_all();
	}

	if (gone_background) {
		OnSigHup();
	}
}

void TTYBackend::DispatchImagesProbe(TTYOutput &tty_out)
{
	tty_out.RequestCellSize();
	TTYConsoleImage probe_img;
	probe_img.width = probe_img.height = 1;
	probe_img.pixel_data.resize(probe_img.width * probe_img.height * (probe_img.fmt / 8));
	unsigned int kitty_id = tty_out.SendKittyImage(PROBE_IMAGE_ID, probe_img, 'q');
	tty_out.RequestStatus();
	fprintf(stderr, "%s: kitty_id=%u\n", __FUNCTION__, kitty_id);
}

void TTYBackend::DispatchImagesProbeDelete(TTYOutput &tty_out)
{
	unsigned int kitty_id = tty_out.DeleteKittyImage(PROBE_IMAGE_ID);
	fprintf(stderr, "%s: kitty_id=%u\n", __FUNCTION__, kitty_id);
}

void TTYBackend::DispatchImages(TTYOutput &tty_out)
{
	std::lock_guard<std::mutex> lock(_async_mutex);
	for (const auto &id : _images_to_display) {
		auto it = _images.find(id);
		if (it != _images.end()) {
			unsigned int kitty_id = tty_out.SendKittyImage(id, it->second);
			fprintf(stderr, "%s: added kitty_id=%u for '%s'\n", __FUNCTION__, kitty_id, id.c_str());
		}
	}
	_images_to_display.clear();

	for (const auto &id : _images_to_delete) {
		unsigned int kitty_id = tty_out.DeleteKittyImage(id);
		fprintf(stderr, "%s: delete kitty_id=%u for '%s'\n", __FUNCTION__, kitty_id, id.c_str());
	}
	_images_to_delete.clear();
}
/////////////////////////////////////////////////////////////////////////

void TTYBackend::DispatchPalette(TTYOutput &tty_out)
{
	TTYBasePalette palette;
	{
		std::lock_guard<std::mutex> lock(_palette_mtx);
		palette = _palette;
		if (_override_default_palette) {
			for (size_t i = 0; i < BASE_PALETTE_SIZE; ++i) {
				if (palette.background[i] == (DWORD)-1) {
					palette.background[i] = g_winport_palette.background[i].AsRGB();
				}
				if (palette.foreground[i] == (DWORD)-1) {
					palette.foreground[i] = g_winport_palette.foreground[i].AsRGB();
				}
			}
		}
	}
	tty_out.ChangePalette(palette);
}

void TTYBackend::DispatchTermResized(TTYOutput &tty_out)
{
	struct winsize w{};
	GetWinSize(w);

	if (_cur_width != w.ws_col || _cur_height != w.ws_row) {
		g_winport_con_out->SetSize(w.ws_col, w.ws_row);
		g_winport_con_out->GetSize(_cur_width, _cur_height);
		INPUT_RECORD ir = {};
		ir.EventType = WINDOW_BUFFER_SIZE_EVENT;
		ir.Event.WindowBufferSizeEvent.dwSize.X = _cur_width;
		ir.Event.WindowBufferSizeEvent.dwSize.Y = _cur_height;
		g_winport_con_in->Enqueue(&ir, 1);
	}
	std::vector<CHAR_INFO> tmp;
	tty_out.MoveCursorStrict(1, 1);
	_prev_height = _prev_width = 0;
	_prev_output.swap(tmp);// ensure memory released
}

//#define LOG_OUTPUT_COUNT
void TTYBackend::DispatchOutput(TTYOutput &tty_out)
{
	_cur_output.resize(size_t(_cur_width) * _cur_height);

	COORD data_size = {CheckedCast<SHORT>(_cur_width), CheckedCast<SHORT>(_cur_height) };
	COORD data_pos = {0, 0};
	SMALL_RECT screen_rect = {0, 0, CheckedCast<SHORT>(_cur_width - 1), CheckedCast<SHORT>(_cur_height - 1)};
	g_winport_con_out->Read(&_cur_output[0], data_size, data_pos, screen_rect);
#ifdef LOG_OUTPUT_COUNT
	unsigned long printed_count = 0, printed_skipable = 0;
#endif
	if (_cur_output.empty()) {
		;

	} else if (_cur_width != _prev_width || _cur_height != _prev_height) {
		for (unsigned int y = 0; y < _cur_height; ++y) {
			const CHAR_INFO *cur_line = &_cur_output[size_t(y) * _cur_width];
			tty_out.MoveCursorLazy(y + 1, 1);
			tty_out.WriteLine(cur_line, _cur_width);
		}

	} else for (unsigned int y = 0; y < _cur_height; ++y) {
		const CHAR_INFO *cur_line = &_cur_output[size_t(y) * _cur_width];
		const CHAR_INFO *prev_line = &_prev_output[size_t(y) * _prev_width];

		const auto ApproxWeight = [&](unsigned int x_)
		{
			if (CI_USING_COMPOSITE_CHAR(cur_line[x_])) {
				return 4;
			}
			return ((cur_line[x_].Char.UnicodeChar > 0x7f) ? 2 : 1);
		};

		const auto Modified = [&](unsigned int x_)
		{
			return (cur_line[x_].Char.UnicodeChar != prev_line[x_].Char.UnicodeChar
				|| cur_line[x_].Attributes != prev_line[x_].Attributes);
		};

		for (unsigned int x = 0, skipped_start = 0, skipped_weight = 0; x < _cur_width; ++x) {
			if (!Modified(x)) {
				skipped_weight+= ApproxWeight(x);
				continue;
			}

			// Current char doesn't match to what was on this position before
			// so have to print it at right position.
			// Note that cursor moving directive has its own output 'weight',
			// so if skipped chars sequence is not bigger than cursor move then
			// its better to print skipped chars instead of moving cursor.

			bool print_skipped = false;
			if (x != skipped_start && tty_out.WeightOfHorizontalMoveCursor(y + 1, skipped_start + 1) == 0) { // is cursor at expected pos?
				const int move_cursor_weight = tty_out.WeightOfHorizontalMoveCursor(y + 1, x + 1);
				print_skipped = (move_cursor_weight >= 0 && skipped_weight <= (unsigned int)move_cursor_weight);
			}
			if (print_skipped) {
				tty_out.WriteLine(&cur_line[skipped_start], x + 1 - skipped_start);
#ifdef LOG_OUTPUT_COUNT
				printed_skipable+= x - skipped_start;
#endif
			} else {
				tty_out.MoveCursorLazy(y + 1, x + 1);
				tty_out.WriteLine(&cur_line[x], 1);
			}
#ifdef LOG_OUTPUT_COUNT
			printed_count++;
#endif
			skipped_start = x + 1;
			skipped_weight = 0;
		}
	}
#ifdef LOG_OUTPUT_COUNT
	fprintf(stderr, "!!! OUTPUT_COUNT: (normal=%lu + skipable=%lu) = %lu of %lu\n",
		printed_count, printed_skipable,
		printed_count + printed_skipable,
		(unsigned long)_cur_output.size());
#endif
	_prev_width = _cur_width;
	_prev_height = _cur_height;
	_prev_output.swap(_cur_output);

	UCHAR cursor_height = 1;
	bool cursor_visible = false;
	COORD cursor_pos = g_winport_con_out->GetCursor(cursor_height, cursor_visible);
	tty_out.MoveCursorLazy(cursor_pos.Y + 1, cursor_pos.X + 1);
	tty_out.ChangeCursor(cursor_visible);

	if (_far2l_cursor_height != (int)(unsigned int)cursor_height) {
		_far2l_cursor_height = (int)(unsigned int)cursor_height;
		tty_out.ChangeCursorHeight(cursor_height);
	}
}


void TTYBackend::DispatchFar2lInteract(TTYOutput &tty_out)
{
	Far2lInteractV queued;
	{
		std::unique_lock<std::mutex> lock(_async_mutex);
		queued.swap(_far2l_interacts_queued);
	}

	std::unique_lock<std::mutex> lock_sent(_far2l_interacts_sent);

	for (auto & i : queued) {
		uint8_t id = 0;
		if (i->waited) {
			if (_far2l_interacts_sent.size() >= 0xff) {
				fprintf(stderr,
					"TTYBackend::DispatchFar2lInteract: too many sent interacts - %ld\n",
					(unsigned long)_far2l_interacts_sent.size());
				i->stk_ser.Clear();
				i->evnt.Signal();
				return;
			}
			for (;;) {
				id = ++_far2l_interacts_sent._id_counter;
				if (id && _far2l_interacts_sent.find(id) == _far2l_interacts_sent.end()) break;
			}
		}
		i->stk_ser.PushNum(id);
		i->id = id;

		if (i->waited)
			_far2l_interacts_sent.emplace(id, i);

		tty_out.SendFar2lInteract(i->stk_ser);
	}
}

void TTYBackend::DispatchOSC52ClipSet(TTYOutput &tty_out)
{
	std::string osc52clip;
	{
		std::unique_lock<std::mutex> lock(_async_mutex);
		osc52clip.swap(_osc52clip);
	}
	tty_out.SendOSC52ClipSet(osc52clip);
}

/////////////////////////////////////////////////////////////////////////

void TTYBackend::KickAss(bool flush_input_queue)
{
	if (flush_input_queue)
		_flush_input_queue = true;

	unsigned char c = 0;
	if (os_call_ssize(write, _kickass[1], (const void*)&c, (size_t)1) != 1)
		perror("write(_kickass[1]");
}

void TTYBackend::OnConsoleOutputUpdated(const SMALL_RECT *areas, size_t count)
{
	std::unique_lock<std::mutex> lock(_async_mutex);
	_ae.output = true;
	_async_cond.notify_all();
}

void TTYBackend::OnConsoleOutputResized()
{
	OnConsoleOutputUpdated(nullptr, 0);
}

void TTYBackend::OnConsoleOutputTitleChanged()
{
	std::unique_lock<std::mutex> lock(_async_mutex);
	_ae.title_changed = true;
	_async_cond.notify_all();
}

void TTYBackend::OnConsoleOutputWindowMoved(bool absolute, COORD pos)
{
}

COORD TTYBackend::OnConsoleGetLargestWindowSize()
{
	COORD out = {CheckedCast<SHORT>(_cur_width ? _cur_width : 0x10), CheckedCast<SHORT>(_cur_height ? _cur_height : 0x10)};

	if (_tty_caps.kind == TTYCaps::FAR2L) {
		if (_largest_window_size_ready)
			return _largest_window_size;

		try {
			StackSerializer stk_ser;
			stk_ser.PushNum(FARTTY_INTERACT_GET_WINDOW_MAXSIZE);
			if (Far2lInteract(stk_ser, true)) {
				stk_ser.PopNum(out.Y);
				stk_ser.PopNum(out.X);
				_largest_window_size = out;
				_largest_window_size_ready = true;
			}
		} catch(std::exception &) {; }
	}

	return out;
}

bool TTYBackend::OnConsoleSetFKeyTitles(const char **titles)
{
	if (_fkeys_support == FKS_NOT_SUPPORTED) {
		return false;
	}

	try {
		bool detect_support = (_fkeys_support == FKS_UNKNOWN);
		StackSerializer stk_ser;
		for (int i = CONSOLE_FKEYS_COUNT - 1; i >= 0; --i) {
			unsigned char state = (titles != NULL && titles[i] != NULL) ? 1 : 0;
			if (state != 0) {
				stk_ser.PushStr(titles[i]);
			}
			stk_ser.PushNum(state);
		}
		stk_ser.PushNum(FARTTY_INTERACT_SET_FKEY_TITLES);

		if (Far2lInteract(stk_ser, detect_support)) {
			if (detect_support) {
				bool supported = false;
				stk_ser.PopNum(supported);
				fprintf(stderr, "%s: %ssupported\n",
					__FUNCTION__, supported ? "" : "not ");
				_fkeys_support = supported
					? FKS_SUPPORTED : FKS_NOT_SUPPORTED;
			}
		}

	} catch(std::exception &e) {

		fprintf(stderr, "%s: exception - %s\n", __FUNCTION__, e.what());
		_fkeys_support = FKS_NOT_SUPPORTED;
	}

	return (_fkeys_support == FKS_SUPPORTED);
}

BYTE TTYBackend::OnConsoleGetColorPalette()
{
	if (_tty_caps.norgb) {
		return 4;
	}

	if (_tty_caps.kind == TTYCaps::FAR2L) try {
		StackSerializer stk_ser;
		stk_ser.PushNum(FARTTY_INTERACT_GET_COLOR_PALETTE);
		Far2lInteract(stk_ser, true);
		uint8_t bits, reserved;
		stk_ser.PopNum(bits);
		stk_ser.PopNum(reserved);
		return bits;

	} catch (std::exception &) {
		return 4;
	}

	static BYTE s_out = []() {
		const char *env = getenv("COLORTERM");
		if (env) {
			return (strcmp(env, "truecolor") == 0 || strcmp(env, "24bit") == 0) ? 24 : 8;
		}
		env = getenv("TERM");
		if (env && strstr(env, "256") != nullptr) {
			return 8;
		}
		return 4;
	} ();

	return s_out;
}

void TTYBackend::OnConsoleAdhocQuickEdit()
{
	try {
		StackSerializer stk_ser;
		stk_ser.PushNum(FARTTY_INTERACT_CONSOLE_ADHOC_QEDIT);
		Far2lInteract(stk_ser, false);
	} catch (std::exception &) {}
}

DWORD64 TTYBackend::OnConsoleSetTweaks(DWORD64 tweaks)
{
	if (tweaks != TWEAKS_ONLY_QUERY_SUPPORTED) {
		const auto prev_osc52clip_set = _osc52clip_set;
		_osc52clip_set = (tweaks & CONSOLE_OSC52CLIP_SET) != 0;

		if (_osc52clip_set != prev_osc52clip_set && _tty_caps.kind != TTYCaps::FAR2L && !_ttyx) {
			ChooseSimpleClipboardBackend();
		}

		bool override_default_palette = (tweaks & CONSOLE_TTY_PALETTE_OVERRIDE) != 0;
		{
			std::lock_guard<std::mutex> lock(_palette_mtx);
			std::swap(override_default_palette, _override_default_palette);
		}

		if (override_default_palette != ((tweaks & CONSOLE_TTY_PALETTE_OVERRIDE) != 0)) {
			std::unique_lock<std::mutex> lock(_async_mutex);
			_ae.palette = true;
			WaitForOutputIdleOrDead(lock);
		}
	}


	DWORD64 out = TWEAK_STATUS_SUPPORT_TTY_PALETTE;

	if (_tty_caps.kind != TTYCaps::FAR2L && !_ttyx) {
		out|= TWEAK_STATUS_SUPPORT_OSC52CLIP_SET;
	}

	return out;
}

void TTYBackend::OnConsoleOverrideColor(DWORD Index, DWORD *ColorFG, DWORD *ColorBK)
{
	if (Index == (DWORD)-1) {
		const DWORD64 orig_attrs = g_winport_con_out->GetAttributes();
		DWORD64 new_attrs = orig_attrs;
		if ((*ColorFG & 0xff000000) == 0) {
			SET_RGB_FORE(new_attrs, *ColorFG);
		}
		if ((*ColorBK & 0xff000000) == 0) {
			SET_RGB_BACK(new_attrs, *ColorBK);
		}
		if (new_attrs != orig_attrs) {
			g_winport_con_out->SetAttributes(new_attrs);
		}

		*ColorFG = ConsoleForeground2RGB(g_winport_palette, orig_attrs & ~(DWORD64)COMMON_LVB_REVERSE_VIDEO).AsRGB();
		*ColorBK = ConsoleBackground2RGB(g_winport_palette, orig_attrs & ~(DWORD64)COMMON_LVB_REVERSE_VIDEO).AsRGB();
		return;
	}

	if (Index >= BASE_PALETTE_SIZE) {
		fprintf(stderr, "%s: too big index=%u\n", __FUNCTION__, Index);
		return;
	}

	const DWORD fg = (*ColorFG == (DWORD)-1) ? g_winport_palette.foreground[Index].AsRGB() : *ColorFG;
	const DWORD bk = (*ColorBK == (DWORD)-1) ? g_winport_palette.background[Index].AsRGB() : *ColorBK;
	bool palette_changed = false;
	{
		std::unique_lock<std::mutex> lock(_palette_mtx);
		*ColorFG = _palette.foreground[Index];
		*ColorBK = _palette.background[Index];
		if (fg != (DWORD)-2 && _palette.foreground[Index] != fg) {
			_palette.foreground[Index] = fg;
			palette_changed = true;
		}
		if (bk != (DWORD)-2 && _palette.background[Index] != bk) {
			_palette.background[Index] = bk;
			palette_changed = true;
		}
	}

	if (palette_changed) {
		std::unique_lock<std::mutex> lock(_async_mutex);
		_ae.palette = true;
		WaitForOutputIdleOrDead(lock);
	}
}

void TTYBackend::OnConsoleGetBasePalette(void *pbuff)
{
	memcpy(pbuff, &g_winport_palette, BASE_PALETTE_SIZE * sizeof(DWORD) * 2);

	return;
}

bool TTYBackend::OnConsoleSetBasePalette(void *pbuff)
{
	if (!pbuff) return false;

	{
		std::unique_lock<std::mutex> lock(_palette_mtx);
		memcpy(&_palette, pbuff, BASE_PALETTE_SIZE * sizeof(DWORD) * 2);
	}

	std::unique_lock<std::mutex> lock(_async_mutex);
	_ae.palette = true;
	WaitForOutputIdleOrDead(lock);
	return true;
}

void TTYBackend::OnConsoleChangeFont()
{
}

void TTYBackend::OnConsoleSaveWindowState()
{
}

void TTYBackend::OnConsoleSetCursorBlinkTime(DWORD interval)
{

}

void TTYBackend::WaitForOutputIdleOrDead(std::unique_lock<std::mutex> &lock)
{
	if (!_deadio) {
		do {
			++_ae_idle_wait_request;
		} while (_ae_idle_wait_request == _ae_idle_wait_confirm);
		do {
			_async_cond.notify_all();
			_ae_idle_wait_cond.wait(lock);
		} while (!_deadio && _ae_idle_wait_request != _ae_idle_wait_confirm);
	}
}

void TTYBackend::OnConsoleOutputFlushDrawing()
{
	std::unique_lock<std::mutex> lock(_async_mutex);
	WaitForOutputIdleOrDead(lock);
}

void TTYBackend::OnConsoleSetMaximized(bool maximized)
{
	try {
		StackSerializer stk_ser;
		stk_ser.PushNum(maximized ? FARTTY_INTERACT_WINDOW_MAXIMIZE : FARTTY_INTERACT_WINDOW_RESTORE);
		Far2lInteract(stk_ser, false);
	} catch (std::exception &) {}
}

void TTYBackend::ChooseSimpleClipboardBackend()
{
	if (_ext_clipboard) {
		return;
	}

	if (_osc52clip_set) {
		IOSC52Interactor *interactor = this;
		_clipboard_backend_setter.Set<OSC52ClipboardBackend>(interactor);
	} else {
		_clipboard_backend_setter.Set<FSClipboardBackend>();
	}
}

void TTYBackend::OSC52SetClipboard(const std::string &text)
{
	fprintf(stderr, "TTYBackend::OSC52SetClipboard\n");
	std::unique_lock<std::mutex> lock(_async_mutex);
	_osc52clip = text;
	_ae.osc52clip_set = true;
	_async_cond.notify_all();
}

bool TTYBackend::Far2lInteract(StackSerializer &stk_ser, bool wait)
{
	if (_tty_caps.kind != TTYCaps::FAR2L || _exiting || _deadio)
		return false;

	std::shared_ptr<Far2lInteractData> pfi = std::make_shared<Far2lInteractData>();
	pfi->stk_ser.Swap(stk_ser);
	pfi->waited = wait;

	{
		std::unique_lock<std::mutex> lock(_async_mutex);
		_far2l_interacts_queued.emplace_back(pfi);
		_ae.far2l_interact = 1;
		_async_cond.notify_all();
	}

	if (!wait)
		return true;

	static constexpr unsigned int FAR2L_INTERACT_TIMEOUT_MSEC = 10000;
	static constexpr unsigned int FAR2L_INTERACT_POLL_MSEC = 500;
	const auto deadline = std::chrono::steady_clock::now()
		+ std::chrono::milliseconds(FAR2L_INTERACT_TIMEOUT_MSEC);
	bool completed = false;
	while (!completed) {
		completed = pfi->evnt.TimedWait(FAR2L_INTERACT_POLL_MSEC);
		if (completed || _exiting || _deadio)
			break;
		if (std::chrono::steady_clock::now() >= deadline) {
			fprintf(stderr, "TTYBackend::Far2lInteract: timeout\n");
			if (pfi->id) {
				std::lock_guard<std::mutex> lock_sent(_far2l_interacts_sent);
				_far2l_interacts_sent.erase(pfi->id);
			}
			pfi->stk_ser.Swap(stk_ser);
			return false;
		}
	}

	std::unique_lock<std::mutex> lock_sent(_far2l_interacts_sent);
	if (_exiting || _deadio)
		return false;

	pfi->stk_ser.Swap(stk_ser);

	return true;
}

void TTYBackend::OnConsoleExit()
{
	{
		std::unique_lock<std::mutex> lock(_async_mutex);
		_exiting = true;
		_async_cond.notify_all();
		_images_kitty_status_cond.notify_all();
	}
	KickAss();
}

bool TTYBackend::OnConsoleIsActive()
{
	return _focused;
}

void TTYBackend_OnTerminalDamaged(bool flush_input_queue)
{
	__sync_add_and_fetch ( &s_terminal_size_change_id, 1);
	if (g_vtb) {
		g_vtb->KickAss(flush_input_queue);
	}
}

static void OnFar2lKey(bool down, StackSerializer &stk_ser)
{
	try {
		INPUT_RECORD ir {};
		ir.EventType = KEY_EVENT;
		ir.Event.KeyEvent.bKeyDown = down ? TRUE : FALSE;

		ir.Event.KeyEvent.uChar.UnicodeChar = (wchar_t)stk_ser.PopU32();
		stk_ser.PopNum(ir.Event.KeyEvent.dwControlKeyState);
		stk_ser.PopNum(ir.Event.KeyEvent.wVirtualScanCode);
		stk_ser.PopNum(ir.Event.KeyEvent.wVirtualKeyCode);
		stk_ser.PopNum(ir.Event.KeyEvent.wRepeatCount);
		g_winport_con_in->Enqueue(&ir, 1);

	} catch (std::exception &) {
		fprintf(stderr, "OnFar2lKey: broken args!\n");
	}
}

static void OnFar2lTerminalSize(StackSerializer &stk_ser)
{
	stk_ser.PopNum(g_far2l_term_height);
	stk_ser.PopNum(g_far2l_term_width);
	TTYBackend_OnTerminalDamaged(false);
}

static void OnFar2lKeyCompact(bool down, StackSerializer &stk_ser)
{
	try {
		INPUT_RECORD ir {};
		ir.EventType = KEY_EVENT;
		ir.Event.KeyEvent.bKeyDown = down ? TRUE : FALSE;
		ir.Event.KeyEvent.wRepeatCount = 1;
		ir.Event.KeyEvent.uChar.UnicodeChar = (wchar_t)(uint32_t)stk_ser.PopU16();
		ir.Event.KeyEvent.dwControlKeyState = stk_ser.PopU16();
		ir.Event.KeyEvent.wVirtualKeyCode = stk_ser.PopU8();
		ir.Event.KeyEvent.wVirtualScanCode = WINPORT(MapVirtualKey)(ir.Event.KeyEvent.wVirtualKeyCode, MAPVK_VK_TO_VSC);
		g_winport_con_in->Enqueue(&ir, 1);

	} catch (std::exception &e) {
		fprintf(stderr, "OnFar2lKeyCompact: %s\n", e.what());
	}
}

static void OnFar2lMouse(bool compact, StackSerializer &stk_ser)
{
	try {
		INPUT_RECORD ir {};
		ir.EventType = MOUSE_EVENT;

		if (compact) {
			ir.Event.MouseEvent.dwEventFlags = stk_ser.PopU8();
			ir.Event.MouseEvent.dwControlKeyState = stk_ser.PopU8();
			ir.Event.MouseEvent.dwButtonState = stk_ser.PopU16();

			ir.Event.MouseEvent.dwButtonState = (ir.Event.MouseEvent.dwButtonState & 0xff)
				| ( (ir.Event.MouseEvent.dwButtonState & 0xff00) << 8);

		} else {
			stk_ser.PopNum(ir.Event.MouseEvent.dwEventFlags);
			stk_ser.PopNum(ir.Event.MouseEvent.dwControlKeyState);
			stk_ser.PopNum(ir.Event.MouseEvent.dwButtonState);
		}

		stk_ser.PopNum(ir.Event.MouseEvent.dwMousePosition.Y);
		stk_ser.PopNum(ir.Event.MouseEvent.dwMousePosition.X);

		g_winport_con_in->Enqueue(&ir, 1);

	} catch (std::exception &) {
		fprintf(stderr, "OnFar2lMouse: broken args!\n");
	}
}

void TTYBackend::OnUsingExtension(char extension)
{
	if (_using_extension != extension) {
		_using_extension = extension;
		BackendInfoChanged();
	}
}

void TTYBackend::OnInspectKeyEvent(KEY_EVENT_RECORD &event)
{
	// In kernel console use kernel control keys info even if using TTY|X for clipboard
	if (_ttyx && !_using_extension && _tty_caps.kind != TTYCaps::KERNEL) {
		_ttyx->InspectKeyEvent(event);

	} else {
		event.dwControlKeyState|= TTYKernelQueryControlKeys(_stdin);
	}

	if (!event.wVirtualKeyCode) {
		event.wVirtualKeyCode = WChar2WinVKeyCode(event.uChar.UnicodeChar);
	}
	if (!event.uChar.UnicodeChar && IsEnhancedKey(event.wVirtualKeyCode)) {
		event.dwControlKeyState|= ENHANCED_KEY;
	}
}

void TTYBackend::OnFocusChange(bool focused)
{
	fprintf(stderr, "OnFocusChange: %u\n", (unsigned)!!focused);
	_focused = focused;
	INPUT_RECORD ir = {};
	ir.EventType = FOCUS_EVENT;
	ir.Event.FocusEvent.bSetFocus = focused ? TRUE : FALSE;
	g_winport_con_in->Enqueue(&ir, 1);
}

void TTYBackend::OnFar2lEvent(StackSerializer &stk_ser)
{
	if (_tty_caps.kind != TTYCaps::FAR2L) {
		fprintf(stderr, "Far2lEvent unexpected!\n");
		return;
	}

	char code = stk_ser.PopChar();

	switch (code) {
		case FARTTY_INPUT_MOUSE: case FARTTY_INPUT_MOUSE_COMPACT:
			OnFar2lMouse(code == FARTTY_INPUT_MOUSE_COMPACT, stk_ser);
			break;

		case FARTTY_INPUT_KEYDOWN: case FARTTY_INPUT_KEYUP:
			OnFar2lKey(code == FARTTY_INPUT_KEYDOWN, stk_ser);
			break;

		case FARTTY_INPUT_KEYDOWN_COMPACT: case FARTTY_INPUT_KEYUP_COMPACT:
			OnFar2lKeyCompact(code == FARTTY_INPUT_KEYDOWN_COMPACT, stk_ser);
			break;

		case FARTTY_INPUT_TERMINAL_SIZE:
			OnFar2lTerminalSize(stk_ser);
			break;

		default:
			fprintf(stderr, "Far2lEvent unknown code=0x%x!\n", (unsigned int)(unsigned char)code);
	}
}

void TTYBackend::OnFar2lReply(StackSerializer &stk_ser)
{
	if (_tty_caps.kind != TTYCaps::FAR2L) {
		fprintf(stderr, "OnFar2lReply: unexpected!\n");
		return;
	}

	uint8_t id;
	stk_ser.PopNum(id);

	std::unique_lock<std::mutex> lock_sent(_far2l_interacts_sent);

	auto i = _far2l_interacts_sent.find(id);
	if (i != _far2l_interacts_sent.end()) {
		auto pfi = i->second;
		_far2l_interacts_sent.erase(i);
		pfi->stk_ser.Swap(stk_ser);
		pfi->evnt.Signal();
	}
}

void TTYBackend::OnKittyGraphicsResponse(const std::string &s)
{
	fprintf(stderr, "OnKittyGraphicsResponse: '%s'\n", s.c_str());
	std::lock_guard<std::mutex> lock(_async_mutex);
	if (_images_kitty_status == IKS_PROBING) {
		_ae.images_probe_del = true;
		_async_cond.notify_all();
	}
	_images_kitty_status = IKS_SUPPORTED;
	_images_kitty_status_cond.notify_all();
}


void TTYBackend::OnStatusResponse(char c)
{
	fprintf(stderr, "OnStatusResponse: '%c'\n", c);
	std::lock_guard<std::mutex> lock(_async_mutex);
	if (_images_kitty_status == IKS_PROBING) {
		_images_kitty_status = IKS_UNSUPPORTED;
	}
	_images_kitty_status_cond.notify_all();
}

void TTYBackend::OnCursorShape(int shape)
{
	fprintf(stderr, "OnCursorShape: %d\n", shape);
	_initial_cursor_shape = shape;
}

void TTYBackend::OnInputBroken()
{
	std::unique_lock<std::mutex> lock_sent(_far2l_interacts_sent);
	for (auto &i : _far2l_interacts_sent) {
		i.second->stk_ser.Clear();
		i.second->evnt.Signal();
	}
	_far2l_interacts_sent.clear();
}

void TTYBackend::OnGetCellSize(unsigned int w, unsigned int h)
{
	fprintf(stderr, "TTYBackend: Received cell size: %u x %u pixels\n", w, h);
	std::lock_guard<std::mutex> lock(_async_mutex);
	_pix_per_cell.X = w;
	_pix_per_cell.Y = h;
}

void TTYBackend::OnConsoleDisplayNotification(const wchar_t *title, const wchar_t *text)
{
	if (_tty_caps.kind == TTYCaps::FAR2L) {
		try {
			StackSerializer stk_ser;
			stk_ser.PushStr(Wide2MB(text));
			stk_ser.PushStr(Wide2MB(title));
			stk_ser.PushNum(FARTTY_INTERACT_DESKTOP_NOTIFICATION);
			Far2lInteract(stk_ser, false);
		} catch (std::exception &) {}

	} else if (_tty_caps.x11 || _tty_caps.wayland) {
		const std::string &str_title = Wide2MB(title);
		const std::string &str_text = Wide2MB(text);
		Far2l_NotifySh(_full_exe_path, str_title.c_str(), str_text.c_str());

	} else {
		fprintf(stderr, "OnConsoleDisplayNotification('%ls', '%ls') - unsupported\n", title, text);
	}
}

bool TTYBackend::OnConsoleBackgroundMode(bool TryEnterBackgroundMode)
{
	if (_notify_pipe == -1) {
		return false;
	}

	if (TryEnterBackgroundMode) {
		std::unique_lock<std::mutex> lock(_async_mutex);
		_ae.go_background = true;
		_async_cond.notify_all();
	}

	return true;
}

const char *TTYBackend::OnConsoleBackendInfo(int entity)
{
	if (entity != -1)
		return nullptr;

	std::lock_guard<std::mutex> lock(_backend_info);
	if (_backend_info.flavor.empty()) {
		_backend_info.flavor.reserve(16); // avoid reallocation ever then
		_backend_info.flavor = "TTY";

		if (_tty_caps.kind == TTYCaps::FAR2L || _ttyx || _using_extension) {
			_backend_info.flavor+= '|';
		}

		if (_tty_caps.kind == TTYCaps::FAR2L) {
			_backend_info.flavor+= 'F';
		} else if (_ttyx || _using_extension) {
			if (_ttyx) {
				_backend_info.flavor+= 'X';
			}
			if (_using_extension) {
				_backend_info.flavor+= _using_extension;
			} else if (_ttyx && _ttyx->HasXi()) {
				_backend_info.flavor+= 'i';
			}
		}
	}

	return _backend_info.flavor.c_str();
}


static void OnSigWinch(int)
{
	TTYBackend_OnTerminalDamaged(false);
}

void TTYBackend::DetachTTY()
{
	FDScope dev_null(open("/dev/null", O_RDWR));
	if (dev_null.Valid()) {
		if (_stdin != -1) {
			dup2(dev_null, _stdin);
		}
		if (_stdout != -1) {
			dup2(dev_null, _stdout);
		}
		fprintf(stderr, "%s\n", __FUNCTION__);
	} else {
		fprintf(stderr, "%s: error %d opening devnull\n", __FUNCTION__, errno);
	}
}

static void OnSigTerm(int)
{
	if (g_vtb) {
		g_vtb->OnSigTerm();
	}
}

void TTYBackend::OnSigTerm()
{
	FDScope saved_stdin(dup(_stdin));
	FDScope saved_stdout(dup(_stdout));
	DetachTTY();
	_tty_caps.Finup(saved_stdin, saved_stdout);
	_tty_raw_mode.reset();
	if (write(STDERR_FILENO, "\nSIGTERM!\n", 10) < 0) {
		perror("SIGTERM - write");
	}
	_exit(-SIGTERM);
	exit(-SIGTERM);
}

static void OnSigTstp(int signo)
{
	if (g_vtb) {
		g_vtb->OnSigTstp();
	}
}

void TTYBackend::OnSigTstp()
{
	// drop sudo privileges once pending sudo operation completes
	// leaving them is similar to leaving root console unattended
	sudo_client_drop();
	if (!_stp_stdin.Valid()) {
		_stp_stdin = dup(_stdin);
	}
	if (!_stp_stdout.Valid()) {
		_stp_stdout = dup(_stdout);
	}
	DetachTTY(); // finup will happen in reader thread
	KickAss(true);
}

static void OnSigCont(int signo)
{
	if (g_vtb) {
		g_vtb->OnSigCont();
	}
}

void TTYBackend::OnSigCont()
{
	_stp_cont = true;
}

static void OnSigHup(int signo)
{
	if (g_vtb) {
		g_vtb->OnSigHup();
	}
}


void TTYBackend::OnSigHup()
{
	// drop sudo privileges once pending sudo operation completes
	// leaving them is similar to leaving root console unattended
	sudo_client_drop();

	FDScope saved_stdin(dup(_stdin));
	FDScope saved_stdout(dup(_stdout));
	DetachTTY();
	_tty_caps.Finup(saved_stdin, saved_stdout);
	KickAss(true);
}


void TTYBackend::OnGetConsoleImageCaps(WinportGraphicsInfo *wgi)
{
	memset(wgi, 0, sizeof(*wgi));
	if (_tty_caps.kind == TTYCaps::FAR2L) {
		try {
			StackSerializer stk_ser;
			stk_ser.PushNum(FARTTY_INTERACT_IMAGE_CAPS);
			stk_ser.PushNum(FARTTY_INTERACT_IMAGE);
			if (Far2lInteract(stk_ser, true)) {
				stk_ser.PopNum(wgi->PixPerCell.Y);
				stk_ser.PopNum(wgi->PixPerCell.X);
				stk_ser.PopNum(wgi->Caps);
			}
		} catch(std::exception &) {
			memset(wgi, 0, sizeof(*wgi));
		}

	} else if (CheckKittyImagesSupport()) {
		wgi->PixPerCell = _pix_per_cell;
		wgi->Caps = WP_IMGCAP_RGBA;
	}
}

bool TTYBackend::CheckKittyImagesSupport()
{
	if ( _restrict.kitty) {
		fprintf(stderr, "%s: restrict\n", __FUNCTION__);
		return false;
	}
	const auto reply_timeout_msec = 1000;
	for (clock_t wait_begin = GetProcessUptimeMSec();;) {
		std::unique_lock<std::mutex> lock(_async_mutex);
		if (_images_kitty_status == IKS_SUPPORTED) {
			if (_pix_per_cell.X <= 0 || _pix_per_cell.Y <= 0) {
				fprintf(stderr, "%s: bad cell size\n", __FUNCTION__);
				return false;
			}
			fprintf(stderr, "%s: supported\n", __FUNCTION__);
			return true;
		}
		if (_images_kitty_status == IKS_UNSUPPORTED || _deadio || _exiting) {
			fprintf(stderr, "%s: unsupported\n", __FUNCTION__);
			_images_kitty_status = IKS_UNSUPPORTED;
			return false;
		}
		if (_images_kitty_status == IKS_UNKNOWN) {
			fprintf(stderr, "%s: probing\n", __FUNCTION__);
			_images_kitty_status = IKS_PROBING;
			_ae.images_probe = true;
			_async_cond.notify_all();
		} else if (GetProcessUptimeMSec() - wait_begin >= reply_timeout_msec) {
			fprintf(stderr, "%s: kitty reply wait timed out\n", __FUNCTION__);
			_images_kitty_status = IKS_UNSUPPORTED;
			return false;
		}
		_images_kitty_status_cond.wait_for(lock, std::chrono::milliseconds(reply_timeout_msec));
	}
}

bool TTYBackend::OnSetConsoleImage(const char *id, DWORD64 flags, const SMALL_RECT *area, DWORD width, DWORD height, const void *buffer)
{
	size_t buffer_size;
	const auto fmt = (flags & WP_IMG_MASK_FMT);
	switch (fmt) {
		case WP_IMG_PNG: case WP_IMG_JPG: buffer_size = size_t(width); break;
		case WP_IMG_RGB: buffer_size = size_t(width) * height * 3; break;
		case WP_IMG_RGBA: buffer_size = size_t(width) * height * 4; break;
		default:
			fprintf(stderr, "%s: bad flags 0x%llx\n", __FUNCTION__, (unsigned long long)flags);
			return false;
	}

	if (_tty_caps.kind == TTYCaps::FAR2L) {
		uint8_t ok = 0;
		SMALL_RECT def_area = {-1, -1, -1, -1};
		if (!area) {
			area = &def_area;
		}
		try {
			StackSerializer stk_ser;
			if (buffer_size) {
				stk_ser.Push(buffer, buffer_size);
			}
			stk_ser.PushNum(height);
			stk_ser.PushNum(width);
			stk_ser.PushNum(area->Bottom);
			stk_ser.PushNum(area->Right);
			stk_ser.PushNum(area->Top);
			stk_ser.PushNum(area->Left);
			stk_ser.PushNum(flags);
			stk_ser.PushStr(id);
			stk_ser.PushNum(FARTTY_INTERACT_IMAGE_SET);
			stk_ser.PushNum(FARTTY_INTERACT_IMAGE);
			if (Far2lInteract(stk_ser, true)) {
				stk_ser.PopNum(ok);
			}
		} catch(std::exception &) {
		}
		return ok != 0;
	}

	if (CheckKittyImagesSupport()) {
		try {
			auto cur_pos = g_winport_con_out->GetCursor();
			std::string str_id(id);
			std::lock_guard<std::mutex> lock(_async_mutex);
			auto &img = _images[str_id];

			img.pixel_data.assign(static_cast<const uint8_t*>(buffer), static_cast<const uint8_t*>(buffer) + buffer_size);

			switch (fmt) {
				case WP_IMG_RGBA: img.fmt = 32; break;
				case WP_IMG_RGB: img.fmt = 24; break;
				case WP_IMG_PNG: img.fmt = 100; break;
				default:
					return false;
			}
			img.width = width;
			img.height = height;
			img.pixel_offset = (flags & WP_IMG_PIXEL_OFFSET) != 0;
			MakeImageArea(img.area, area, cur_pos);
			_images_to_display.insert(str_id);
		} catch (...) {
			return false;
		}
	} else {
		return false;
	}

	std::lock_guard<std::mutex> lock(_async_mutex);
	_ae.images_changed = true;
	_async_cond.notify_all(); // Wake up the writer thread
	return true;
}

bool TTYBackend::OnTransformConsoleImage(const char *id, const SMALL_RECT *area, uint16_t tf)
{
	if (_tty_caps.kind == TTYCaps::FAR2L) {
		uint8_t ok = 0;
		try {
			SMALL_RECT def_area = {-1, -1, -1, -1};
			if (!area) {
				area = &def_area;
			}
			StackSerializer stk_ser;
			stk_ser.PushNum(tf);
			stk_ser.PushNum(area->Bottom);
			stk_ser.PushNum(area->Right);
			stk_ser.PushNum(area->Top);
			stk_ser.PushNum(area->Left);
			stk_ser.PushStr(id);
			stk_ser.PushNum(FARTTY_INTERACT_IMAGE_TRANSFORM);
			stk_ser.PushNum(FARTTY_INTERACT_IMAGE);
			if (Far2lInteract(stk_ser, true)) {
				stk_ser.PopNum(ok);
			}
		} catch(std::exception &) {
		}
		return ok != 0;
	}
	return false;
}

bool TTYBackend::OnDeleteConsoleImage(const char *id)
{
	if (_tty_caps.kind == TTYCaps::FAR2L) {
		uint8_t ok = 0;
		try {
			StackSerializer stk_ser;
			stk_ser.PushStr(id);
			stk_ser.PushNum(FARTTY_INTERACT_IMAGE_DEL);
			stk_ser.PushNum(FARTTY_INTERACT_IMAGE);
			if (Far2lInteract(stk_ser, true)) {
				stk_ser.PopNum(ok);
			}
		} catch(std::exception &) {
		}
		return ok != 0;
	}

	if (!CheckKittyImagesSupport()) {
		return false;
	}

	std::string str_id(id);
	std::lock_guard<std::mutex> lock(_async_mutex);
	if (!_images.erase(str_id)) {
		return false;
	}
	_images_to_delete.insert(str_id);
	_ae.images_changed = true;
	_async_cond.notify_all(); // Wake up the writer thread
	return true;
}

bool WinPortMainTTY(const char *full_exe_path, int std_in, int std_out,
	bool ext_clipboard, TTYRestrict restrict,
	unsigned int esc_expiration, int notify_pipe, int argc, char **argv,
	int(*AppMain)(int argc, char **argv), int *result)
{
	TTYBackend vtb(full_exe_path, std_in, std_out, ext_clipboard, restrict, esc_expiration, notify_pipe, result);

	if (!vtb.Startup()) {
		return false;
	}

	auto orig_term = signal(SIGTERM, OnSigTerm);
	auto orig_winch = signal(SIGWINCH, OnSigWinch);
	auto orig_tstp = signal(SIGTSTP, OnSigTstp);
	auto orig_cont = signal(SIGCONT, OnSigCont);
	auto orig_hup = signal(SIGHUP, (notify_pipe != -1) ? OnSigHup : SIG_DFL); // notify_pipe == -1 means --mortal specified
	auto orig_usr1 = signal(SIGUSR1, (notify_pipe != -1) ? OnParentDead : SIG_DFL);

	*result = 0; // set OK status for case if app will go background
	*result = AppMain(argc, argv);

	signal(SIGHUP, orig_hup);
	signal(SIGCONT, orig_cont);
	signal(SIGTSTP, orig_tstp);
	signal(SIGWINCH, orig_winch);
	signal(SIGTERM, orig_term);
	signal(SIGUSR1, orig_usr1);

	return true;
}
