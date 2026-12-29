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
    assert(!ReserveAndRename("source","occupied") && errno == EEXIST);
    assert(readText("occupied") == "previous");
    assert(ReserveAndRename("source","fresh") && readText("fresh") == "staged");
    assert(!ReserveAndRename("missing","failed") && !fs::exists("failed"));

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
}
""")
