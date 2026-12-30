#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include "file.h"

namespace fs = std::filesystem;
extern "C" {
	bool g_far2l_use_vs16 = true; // normally supplied by far2l
}

static void require(bool ok, const char* message)
{
	if (!ok) throw std::runtime_error(message);
}

static void put(const char* path, const std::string& data)
{
	std::ofstream out(path, std::ios::binary);
	out << data;
	out.close();
	require(out.good(), "write fixture");
}

static std::string contents(const char* path)
{
	std::ifstream in(path, std::ios::binary);
	require(in.good(), "missing file");
	return {std::istreambuf_iterator<char>(in), {}};
}

enum class Action { Copy, Cancel, CancelLater, CancelVerify, Truncate, Replace, EditTarget, EditSource };
struct Progress {
	Action action;
	unsigned calls = 0;
};

static DWORD CALLBACK progress(LARGE_INTEGER total, LARGE_INTEGER copied, LARGE_INTEGER, LARGE_INTEGER,
		DWORD, DWORD, HANDLE, HANDLE, LPVOID context)
{
	auto& state = *static_cast<Progress*>(context);
	// Bound the old loop even when a read succeeds with zero bytes.
	if (++state.calls > 10) return PROGRESS_CANCEL;
	if (state.action == Action::CancelVerify && total.QuadPart && copied.QuadPart == total.QuadPart)
		return PROGRESS_CANCEL;
	if (state.action == Action::Cancel || (state.action == Action::CancelLater && copied.QuadPart))
		return PROGRESS_CANCEL;
	if (state.calls == 1 && state.action == Action::Truncate)
		require(truncate("source", 0) == 0, "truncate source");
	if (state.calls == 1 && state.action == Action::Replace) {
		fs::rename("target", "previous");
		put("target", "concurrent");
	}
	if (state.calls == 2 && state.action == Action::EditTarget)
		put("target", "concurrent edit");
	if (state.calls == 2 && state.action == Action::EditSource)
		put("source", std::string(132000, 'b'));
	return PROGRESS_CONTINUE;
}

static void check_source()
{
	put("source", "abcdef");
	fs::create_hard_link("source", "alias");
	fs::create_symlink("source", "link");
	file f;
	require(f.open(L"source") == 0, "open source");
	for (const auto* path : {L"source", L"./source", L"alias", L"link"}) {
		Progress state{Action::Copy};
		require(f.save_as(path, {{1, 'X'}}, progress, &state) != 0, "accepted source alias");
		require(contents("source") == "abcdef" && contents("alias") == "abcdef", "changed source");
		require(fs::equivalent("source", "alias") && fs::is_symlink("link"), "changed link");
		require(!state.calls, "started copying an alias");
	}
	put("target", "previous");
	Progress state{Action::Truncate};
	require(f.save_as(L"target", {}, progress, &state) != 0, "ignored premature EOF");
	require(state.calls == 1 && contents("target") == "previous", "loop or replacement on EOF");

	f.close();
	put("source", std::string(132000, 'a'));
	require(f.open(L"source") == 0, "reopen source");
	Progress rewrite{Action::EditSource};
	require(f.save_as(L"target", {}, progress, &rewrite) == ESTALE, "published mixed source versions");
	require(rewrite.calls >= 2 && contents("target") == "previous" && !wcscmp(f.name(), L"source"),
			"source change lost target or changed editor");

}

static void check_destination()
{
	const std::string source(132000, 'a');
	put("source", source);
	put("target", "previous");
	fs::create_hard_link("target", "old-link");
	file f;
	require(f.open(L"source") == 0, "open source");
	for (auto action : {Action::Cancel, Action::CancelLater}) {
		Progress state{action};
		require(f.save_as(L"target", {{1, 'X'}}, progress, &state) == ERROR_CANCELLED, "cancel ignored");
		require(state.calls == (action == Action::Cancel ? 1u : 2u), "wrong cancellation point");
		require(contents("target") == "previous" && fs::equivalent("target", "old-link"), "lost target");
		require(contents("source") == source && !wcscmp(f.name(), L"source"), "changed editor");
	}
	Progress verify{Action::CancelVerify};
	require(f.save_as(L"target", {{1, 'X'}}, progress, &verify) == ERROR_CANCELLED,
			"verification could not be cancelled");
	require(contents("target") == "previous" && fs::equivalent("target", "old-link")
			&& !wcscmp(f.name(), L"source"), "verification cancellation changed target or editor");

	Progress cancel{Action::Cancel};
	require(f.save_as(L"new", {}, progress, &cancel) != 0 && !fs::exists("new"), "partial new file");

	// Force the second block to hit a real file size limit after a short write.
	struct rlimit limit{};
	require(getrlimit(RLIMIT_FSIZE, &limit) == 0, "read file size limit");
	const auto previous_handler = std::signal(SIGXFSZ, SIG_IGN);
	require(previous_handler != SIG_ERR, "ignore SIGXFSZ");
	const struct rlimit small{70000, limit.rlim_max};
	require(setrlimit(RLIMIT_FSIZE, &small) == 0, "limit output");
	const DWORD error = f.save_as(L"target", {{1, 'X'}}, nullptr, nullptr);
	require(setrlimit(RLIMIT_FSIZE, &limit) == 0, "restore limit");
	std::signal(SIGXFSZ, previous_handler);
	require(error == EFBIG && contents("target") == "previous", "partial replacement after write failure");
	require(contents("source") == source && !wcscmp(f.name(), L"source"), "lost source after write failure");

	ApprovedDestination approved;
	require(!file::file_exist(L"new", approved), "unexpected existing name");
	put("new", "arrived");
	require(f.save_as(L"new", {}, nullptr, nullptr, &approved) != 0 && contents("new") == "arrived",
			"unconfirmed new target replaced");
	fs::remove("new");
	require(file::file_exist(L"target", approved), "missing existing target");
	fs::rename("target", "confirmed");
	put("target", "changed during prompt");
	require(f.save_as(L"target", {}, nullptr, nullptr, &approved) != 0
			&& contents("target") == "changed during prompt", "lost concurrent target");
	Progress edit{Action::EditTarget};
	require(file::file_exist(L"target", approved), "capture replacement");
	require(f.save_as(L"target", {}, progress, &edit, &approved) != 0
			&& contents("target") == "concurrent edit", "lost in-place edit");
	fs::remove("target");
	fs::rename("confirmed", "target");
	Progress race{Action::Replace};
	require(f.save_as(L"target", {}, progress, &race) != 0, "replaced a different file");
	require(contents("target") == "concurrent" && contents("previous") == "previous", "lost replacement");
	fs::remove("target");
	fs::rename("previous", "target");
	require(!chmod("target", 0600), "set mode");
	Progress copy{Action::Copy};
	require(file::file_exist(L"target", approved), "renew approval");
	require(f.save_as(L"target", {{0, 'x'}, {65535, 'y'}, {65536, 'z'}, {131999, '!'}}, progress, &copy, &approved) == 0,
			"save edited copy");
	std::string expected(source);
	expected[0] = 'x';
	expected[65535] = 'y';
	expected[65536] = 'z';
	expected[131999] = '!';
	require(contents("target") == expected && contents("source") == source, "bad output");
	require(contents("old-link") == "previous", "modified other hard links");
	struct stat st{};
	require(!stat("target", &st) && (st.st_mode & 0777) == 0600, "changed access mode");
	require(!wcscmp(f.name(), L"target") && f.size() == source.size(), "editor did not switch");
	require(f.save({{1, 'b'}}) == 0 && contents("target")[1] == 'b', "wrong active handle");
	copy.calls = 0;
	require(f.save_as(L"new", {}, progress, &copy) == 0 && contents("new") == contents("target"),
			"save to new file");

	put("first", "previous");
	put("second", "other");
	fs::create_symlink("first", "link");
	require(file::file_exist(L"link", approved), "capture symlink target");
	fs::remove("link");
	fs::create_symlink("second", "link");
	require(f.save_as(L"link", {}, nullptr, nullptr, &approved) != 0, "accepted retargeted link");
	require(contents("first") == "previous" && contents("second") == "other", "changed unapproved target");
	require(file::file_exist(L"link", approved), "confirm new link");
	require(f.save_as(L"link", {}, nullptr, nullptr, &approved) == 0, "save through symlink");
	require(fs::is_symlink("link") && contents("second") == contents("new"), "replaced symlink");

	put("empty", "");
	file empty;
	require(!empty.open(L"empty") && !empty.save_as(L"new", {}, nullptr, nullptr)
			&& contents("new").empty(), "save empty file");
}

int main(int argc, char** argv)
{
	const auto cwd = fs::current_path();
	auto dir = (fs::temp_directory_path() / "far2l-hexitor-XXXXXX").string();
	if (argc != 2 || !mkdtemp(dir.data())) return 1;
	int result = 0;
	try {
		fs::current_path(dir);
		if (std::string(argv[1]) == "source") check_source();
		else if (std::string(argv[1]) == "destination") check_destination();
		else throw std::runtime_error("unknown test");
		for (const auto& entry : fs::directory_iterator("."))
			require(entry.path().filename().string().find(".far2l-stage-") != 0, "staging directory leaked");
	} catch (const std::exception& e) {
		fprintf(stderr, "%s: %s\n", argv[1], e.what());
		result = 1;
	}
	fs::current_path(cwd);
	fs::remove_all(dir);
	return result;
}
