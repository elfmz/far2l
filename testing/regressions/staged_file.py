"""Exercise publication and rollback on a private filesystem tree."""
from native_test import check

check("Staged output, concurrent replacement and cleanup", r"""
#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>
#include "utils/src/StagedFile.cpp"

static std::string readText(const std::string &name)
{
    std::ifstream input(name);
    return {std::istreambuf_iterator<char>(input), {}};
}

static std::filesystem::path staging;
static bool exchanged, failRestore;
static int relocateAfterExchange(int dir, const char *from, const char *to, bool exchange)
{
    if (!exchange && exchanged && failRestore) {
        errno = EIO;
        return -1;
    }
    int rc = StageRename(dir, from, to, exchange);
    if (rc == 0 && exchange) {
        exchanged = true;
        std::filesystem::rename(staging, "moved-stage");
    }
    return rc;
}

static int checks;
static int swapAfterCheck(const char *path, struct stat *info)
{
    int result = lstat(path, info);
    if (!result && std::string(path) == "target" && ++checks == 3)
        assert(rename("other", path) == 0);
    return result;
}

int main()
{
    namespace fs = std::filesystem;
    std::ofstream("source") << "staged";
    std::ofstream("occupied") << "previous";
    assert(!CopyExclusive("source","occupied", {}) && errno == EEXIST);
    assert(readText("occupied") == "previous");
    assert(CopyExclusive("source","fresh", {}) && readText("fresh") == "staged");
    assert(!CopyExclusive("missing","failed", {}) && !fs::exists("failed"));

    // A replacement arriving after exclusive creation must survive.
    StageIO competing;
    competing.open_file = [](const char *name, int flags, unsigned mode) {
        const int fd = open(name, flags, mode);
        if (fd >= 0 && (flags & O_EXCL)) {
            std::ofstream("concurrent") << "later";
            assert(rename("concurrent", name) == 0);
        }
        return fd;
    };
    assert(!CopyExclusive("source", "late", competing));
    assert(readText("late") == "later");

    assert(fs::create_directory("parent"));
    {
        StagedFile stage("parent/new", {});
        assert(stage);
        std::ofstream(stage.Path()) << "pending";
        fs::rename("parent", "moved");
    }
    assert(fs::is_empty("moved"));

    std::ofstream("target") << "prior";
    std::ofstream("other") << "other writer";
    struct stat target{};
    assert(lstat("target", &target) == 0);
    StageIO unsupported;
    unsupported.rename_with_flags = [](int,const char*,const char*,bool) { errno=ENOTSUP; return -1; };
    unsupported.link_entry = [](const char*,const char*) { errno=ENOTSUP; return -1; };
    {
        StagedFile stage("target", ApprovedDestination::Version(target), {}, unsupported);
        assert(stage);
        std::ofstream(stage.Path()) << "staged";
        assert(!stage.Publish() && readText("target") == "prior");
    }
    {
        StagedFile stage("only-create", {}, {}, unsupported);
        std::ofstream(stage.Path()) << "first";
        assert(stage.Publish() && readText("only-create") == "first");
    }
    assert(fs::create_directory("tree"));
    assert(fs::create_directory("different"));
    {
        StagedFile stage("tree/target", {});
        std::ofstream(stage.Path()) << "data";
        const auto dir = fs::path(stage.Path()).parent_path();
        fs::rename(dir, "relocated");
        fs::create_directory_symlink("../different", dir);
        std::ofstream("different/item") << "unrelated";
        assert(!stage.Publish() && readText("different/item") == "unrelated");
    }
    assert(!fs::exists("tree/target") && fs::is_empty("relocated"));
    StageIO deny;
    deny.copy_acl = [](int,int) { errno = EACCES; return -1; };
    {
        StagedFile stage("target", ApprovedDestination::Version(target), {}, deny);
        assert(stage);
        std::ofstream(stage.Path()) << "new content";
        assert(!stage.Publish() && errno == EACCES);
    }
    assert(readText("target") == "prior");

    StageIO io;
    io.stat_entry = swapAfterCheck;
    {
        StagedFile stage("target", ApprovedDestination::Version(target), {}, io);
        assert(stage);
        std::ofstream(stage.Path()) << "staged";
        assert(!stage.Publish());
    }
    assert(checks >= 3 && readText("target") == "other writer");
    for (const auto &entry : fs::directory_iterator("."))
        assert(entry.path().filename().string().find(".far2l-stage-") != 0);

    // A rename of the staging directory must not break exchange or rollback.
    std::ofstream("probe-a") << "a";
    std::ofstream("probe-b") << "b";
    if (StageRename(AT_FDCWD, "probe-a", "probe-b", true) != 0) {
        assert(errno == ENOSYS || errno == ENOTSUP || errno == EINVAL);
        fprintf(stderr, "SKIP: exchange not supported on this filesystem\n");
        return 0;
    }
    assert(readText("probe-a") == "b" && readText("probe-b") == "a");
    enum { NORMAL, CONFLICT, RESTORE_ERROR };
    for (auto scenario : {NORMAL, CONFLICT, RESTORE_ERROR}) {
        const bool conflict = scenario != NORMAL;
        failRestore = scenario == RESTORE_ERROR;
        std::ofstream("target") << "approved";
        std::ofstream("other") << "concurrent";
        assert(lstat("target", &target) == 0);
        checks = 0;
        exchanged = false;
        StageIO move;
        move.rename_with_flags = relocateAfterExchange;
        if (conflict)
            move.stat_entry = swapAfterCheck;
        {
            StagedFile stage("target", ApprovedDestination::Version(target), {}, move);
            assert(stage);
            staging = fs::path(stage.Path()).parent_path();
            std::ofstream(stage.Path()) << "updated";
            const bool ok = stage.Publish();
            assert(exchanged && ok == !conflict);
        }
        if (failRestore) {
            assert(readText("moved-stage/item") == "concurrent");
            assert(readText("moved-stage/candidate") == "updated");
        } else {
            assert(readText("target") == (conflict ? "concurrent" : "updated"));
            assert(fs::is_empty("moved-stage"));
            fs::remove("moved-stage");
        }
    }
    for (const auto &entry : fs::directory_iterator("."))
        assert(entry.path().filename().string().find(".far2l-stage-") != 0);
}
""")
