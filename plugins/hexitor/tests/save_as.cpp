#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/stat.h>
#ifdef __APPLE__
#include <memory>
#include <sys/acl.h>
#include <type_traits>
#include <vector>
#endif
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

// Exercise the real Save As path without requiring root or a second account.
static int denied_changes;
static int deny_owner(const char*, uid_t, gid_t)
{
	++denied_changes;
	errno = EPERM;
	return -1;
}

enum class SharedAction { CancelPartial, ReplaceBeforeWrite, EditPartial, LimitWrite, EditTail };
static DWORD CALLBACK shared_progress(LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER,
		DWORD, DWORD, HANDLE, HANDLE, LPVOID context)
{
	if (!denied_changes) return PROGRESS_CONTINUE;
	const auto action = *static_cast<SharedAction*>(context);
	if (action == SharedAction::LimitWrite) {
		struct rlimit limit{};
		require(!getrlimit(RLIMIT_FSIZE, &limit), "read shared write limit");
		limit.rlim_cur = 70000;
		require(!setrlimit(RLIMIT_FSIZE, &limit), "set shared write limit");
	} else if (action == SharedAction::EditTail) {
		std::fstream concurrent("target", std::ios::in | std::ios::out | std::ios::binary);
		if (concurrent.get() == 'a') {
			concurrent.seekp(70000);
			concurrent.put('Z');
			concurrent.close();
			require(concurrent.good(), "write concurrent tail");
		}
	} else if (action == SharedAction::ReplaceBeforeWrite) {
		fs::rename("target", "confirmed-target");
		put("target", "other writer");
	} else if (fs::file_size("target") > 8) {
		if (action == SharedAction::EditPartial) put("target", "concurrent edit");
		return PROGRESS_CANCEL;
	}
	return PROGRESS_CONTINUE;
}

static void check_shared()
{
	fs::create_directory("shared");
	fs::current_path("shared");
	const std::string source(132000, 'a');
	put("source", source);
	put("target", "previous");
	require(!chmod("target", 0664), "set shared mode");
	file f;
	require(!f.open(L"source"), "open shared test source");
	struct stat before{}, after{};
	require(!stat("target", &before), "stat shared target");
	StageIO io;
	io.set_owner = deny_owner;
	auto approval = ApprovedDestination::Version(before);
	approval.snapshot.st_uid = before.st_uid ? 0 : 1;
	Progress cancel{Action::CancelVerify};
	require(f.save_as(L"target", {}, progress, &cancel, &approval, &io) == ERROR_CANCELLED,
			"shared cancellation");
	require(!denied_changes && contents("target") == "previous", "changed shared target on cancel");
	for (auto action : {SharedAction::CancelPartial, SharedAction::ReplaceBeforeWrite, SharedAction::EditPartial,
			SharedAction::LimitWrite}) {
		denied_changes = 0;
		require(file::file_exist(L"target", approval), "approve shared target");
		approval.snapshot.st_uid = before.st_uid ? 0 : 1;
		struct rlimit limit{};
		require(!getrlimit(RLIMIT_FSIZE, &limit), "read shared file limit");
		const auto handler = std::signal(SIGXFSZ, SIG_IGN);
		require(handler != SIG_ERR, "ignore shared file size signal");
		const DWORD result = f.save_as(L"target", {}, shared_progress, &action, &approval, &io);
		require(!setrlimit(RLIMIT_FSIZE, &limit), "restore shared file limit");
		std::signal(SIGXFSZ, handler);
		require(denied_changes == 1 && !wcscmp(f.name(), L"source") && contents("source") == source,
				"shared failure changed the active editor");
		if (action == SharedAction::ReplaceBeforeWrite) {
			require(result == ESTALE && contents("target") == "other writer"
					&& contents("confirmed-target") == "previous", "lost concurrent replacement");
			fs::rename("confirmed-target", "target");
		} else if (action == SharedAction::CancelPartial) {
			require(result == ERROR_CANCELLED && contents("target") == "previous", "partial save not restored");
		} else if (action == SharedAction::LimitWrite) {
			require(result == EFBIG && contents("target") == "previous", "short shared write not restored");
		} else {
			require(result == ERROR_CANCELLED && contents("target") == "concurrent edit", "lost later edit");
			fs::path recovery;
			for (const auto& entry : fs::directory_iterator("."))
				if (entry.is_directory()) recovery = entry.path() / "previous";
			require(!recovery.empty() && contents(recovery.c_str()) == "previous", "missing recovery copy");
			fs::remove(recovery);
			fs::remove(recovery.parent_path());
			put("target", "previous");
		}
	}
	// A writer ignoring the advisory lock changes the next block between writes.
	const std::string old(source.size(), 'b');
	put("target", old);
	denied_changes = 0;
	require(file::file_exist(L"target", approval), "approve long target");
	approval.snapshot.st_uid = before.st_uid ? 0 : 1;
	SharedAction edit = SharedAction::EditTail;
	require(f.save_as(L"target", {}, shared_progress, &edit, &approval, &io) == ESTALE,
			"accepted changed tail");
	require(contents("target").at(70000) == 'Z', "overwrote concurrent tail");
	fs::path recovery;
	for (const auto& entry : fs::directory_iterator("."))
		if (entry.is_directory()) recovery = entry.path() / "previous";
	require(!recovery.empty() && contents(recovery.c_str()) == old, "did not retain pre-save image");
	fs::remove(recovery);
	fs::remove(recovery.parent_path());
	put("target", "previous");
	denied_changes = 0;
	fs::create_hard_link("target", "other-name");
	require(file::file_exist(L"target", approval), "approve hard link");
	approval.snapshot.st_uid = before.st_uid ? 0 : 1;
	require(f.save_as(L"target", {}, nullptr, nullptr, &approval, &io) == EPERM
			&& contents("other-name") == "previous", "modified an additional hard link");
	fs::remove("other-name");
	denied_changes = 0;
	require(file::file_exist(L"target", approval), "renew shared approval");
	approval.snapshot.st_uid = before.st_uid ? 0 : 1;
	require(!f.save_as(L"target", {{1, 'X'}}, nullptr, nullptr, &approval, &io),
			"writable shared target rejected after owner change failed");
	require(denied_changes == 1 && !stat("target", &after) && before.st_ino == after.st_ino
			&& before.st_dev == after.st_dev && before.st_uid == after.st_uid
			&& before.st_gid == after.st_gid && before.st_mode == after.st_mode, "changed shared metadata");
	std::string expected(source);
	expected[1] = 'X';
	require(contents("target") == expected && contents("source") == source, "bad shared save");
	require(f.size() == source.size() && f.writable() && !wcscmp(f.name(), L"target"), "wrong shared handle");
	expected[2] = 'Y';
	require(!f.save({{2, 'Y'}}) && contents("target") == expected, "editor kept the staged handle");
	for (const auto& entry : fs::directory_iterator("."))
		require(!entry.is_directory(), "shared staging directory leaked");
	fs::current_path("..");
}

static void check_empty_shared()
{
	fs::create_directory("shrink");
	fs::current_path("shrink");
	put("empty", "");
	put("target", "original");
	file f;
	require(!f.open(L"empty"), "open empty shared source");
	ApprovedDestination approval;
	require(file::file_exist(L"target", approval), "approve shrink target");
	approval.snapshot.st_uid = geteuid() ? 0 : 1;
	StageIO io;
	io.set_owner = deny_owner;
	io.truncate_file = [](int fd, off_t size) {
		require(!size && !ftruncate(fd, size), "truncate shared destination");
		return link("target", "late-link");
	};
	require(f.save_as(L"target", {}, nullptr, nullptr, &approval, &io) == ESTALE,
			"accepted new hard link after truncate");
	require(contents("target").empty() && fs::equivalent("target", "late-link")
			&& !wcscmp(f.name(), L"empty"), "unsafe restore after changed link count");
	fs::path recovery;
	for (const auto& entry : fs::directory_iterator("."))
		if (entry.is_directory()) recovery = entry.path() / "previous";
	require(!recovery.empty() && contents(recovery.c_str()) == "original", "lost backup after truncate");
	fs::current_path("..");
}

static void check_locked_directory()
{
	if (!geteuid()) return;
	fs::create_directory("locked");
	put("locked/shared", "old longer content");
	put("input", "short");
	struct stat before{}, after{};
	require(!stat("locked/shared", &before), "stat restricted destination");
	file f;
	require(!f.open(L"input"), "open restricted save source");
	ApprovedDestination approval;
	require(file::file_exist(L"locked/shared", approval), "approve restricted destination");
	require(!chmod("locked", 0555), "protect destination directory");
	StageIO io; // Do not request elevation.
	const auto result = f.save_as(L"locked/shared", {{0, 'S'}}, nullptr, nullptr, &approval, &io);
	require(!chmod("locked", 0755), "restore directory permissions");
	require(result == ERROR_SUCCESS && contents("locked/shared") == "Short", "restricted save failed");
	require(!stat("locked/shared", &after) && before.st_ino == after.st_ino && f.size() == 5,
			"replaced restricted destination");
}

#ifdef __APPLE__
static std::vector<unsigned char> read_acl(int fd)
{
	std::unique_ptr<std::remove_pointer_t<acl_t>, decltype(&acl_free)> acl(acl_get_fd(fd), acl_free);
	require(acl != nullptr, "read ACL");
	const ssize_t size = acl_size(acl.get());
	require(size > 0, "get ACL size");
	// The external representation includes entry order, identities, flags and permissions.
	std::vector<unsigned char> data(size);
	require(acl_copy_ext(data.data(), acl.get(), size) == size, "serialize ACL");
	return data;
}

static void check_access_acl()
{
	put("restricted", "old");
	put("staged", "new");
	acl_t acl = acl_from_text("!#acl 1\ngroup::everyone::deny:execute\n");
	require(acl && !acl_set_file("restricted", ACL_TYPE_EXTENDED, acl), "set test ACL");
	acl_free(acl);
	const int source = open("restricted", O_RDONLY);
	const int target = open("staged", O_RDWR);
	require(source >= 0 && target >= 0, "open ACL fixtures");
	const auto expected = read_acl(source);

	// A refused ACL write must reach the sudo client, even though the file is open.
	require(!fchflags(target, UF_IMMUTABLE), "protect staged file");
	const int result = CopyAccessACL(source, target);
	const int error = errno;
	require(!fchflags(target, 0), "unprotect staged file");
	require(result == -1 && (error == EPERM || error == EACCES), "ignored denied ACL write");
	require(!CopyAccessACL(source, target), "copy ACL");
	require(read_acl(target) == expected, "copied ACL differs from source");
	close(target);
	close(source);
}
#endif

static void check_destination()
{
#ifdef __APPLE__
	check_access_acl();
#endif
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
	check_shared();
	check_empty_shared();
	check_locked_directory();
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
