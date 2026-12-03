// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "core/launcher.h"

#include "base/process.h"

#include <gtest/gtest.h>

#include <climits>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <string>

#include <sys/socket.h>
#include <unistd.h>

using namespace dot;

static std::string target(const std::string& link)
{
    char buffer[PATH_MAX];
    const ssize_t length = ::readlink(link.c_str(), buffer, sizeof(buffer));
    return length > 0 ? std::string(buffer, size_t(length)) : std::string();
}

// Whether the program's descriptors include the socket this process holds at fd.
static bool childHolds(pid_t pid, int fd)
{
    const std::string socket = target("/proc/self/fd/" + std::to_string(fd));
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/" + std::to_string(pid) + "/fd", error)) {
        if (target(entry.path().string()) == socket)
            return true;
    }
    return false;
}

static bool spawnedChildHolds(int fd)
{
    // posix_spawn returns once the program is executed, so its descriptors are final.
    const pid_t pid = base::Process::startDetached("sleep", {"30"});
    EXPECT_GT(pid, 0);
    if (pid <= 0)
        return false;
    const bool holds = childHolds(pid, fd);
    ::kill(pid, SIGKILL);
    return holds;
}

TEST(LauncherTest, HandedDescriptorStaysOutOfChildren)
{
    int pair[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);

    // As the session hands it over: inheritable.
    EXPECT_TRUE(spawnedChildHolds(pair[0]));

    ASSERT_TRUE(fm::launcher::keepFromChildren(pair[0]));
    EXPECT_FALSE(spawnedChildHolds(pair[0]));
    EXPECT_FALSE(fm::launcher::keepFromChildren(-1));

    ::close(pair[0]);
    ::close(pair[1]);
}

// A link to an installed application's entry, as the store puts in /Applications, runs
// like that entry; a copy of it elsewhere does not.
TEST(LauncherTrust, ALinkToAnInstalledEntryIsTrusted)
{
    std::string installed;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/usr/share/applications", ec)) {
        if (entry.path().extension() == ".desktop") {
            installed = entry.path();
            break;
        }
    }
    if (installed.empty())
        GTEST_SKIP() << "no installed application entry";
    const auto folder = std::filesystem::temp_directory_path() / ("launcher-trust-" + std::to_string(::getpid()));
    std::filesystem::create_directories(folder);
    const auto link = folder / "linked.desktop";
    const auto copy = folder / "copied.desktop";
    std::filesystem::create_symlink(installed, link);
    std::filesystem::copy_file(installed, copy);
    EXPECT_TRUE(fm::launcher::isTrusted(installed));
    EXPECT_TRUE(fm::launcher::isTrusted(link));
    EXPECT_FALSE(fm::launcher::isTrusted(copy));
    std::filesystem::remove_all(folder);
}

// A link in the Applications folder to an installed entry is the application of its package,
// as dot-update tells it; anything else is a file like any other.
TEST(LauncherApplications, ALinkInTheApplicationsFolderIsItsPackage)
{
    const auto folder = std::filesystem::temp_directory_path() / ("launcher-apps-" + std::to_string(::getpid()));
    const auto applications = folder / "Applications";
    std::filesystem::create_directories(applications);
    const auto fake = folder / "dot-update";
    {
        std::ofstream script(fake);
        script << "#!/bin/sh\n"
                  "[ \"$1\" = owner ] || exit 2\n"
                  "case $2 in\n"
                  "  */org.example.Paint.desktop) printf 'installed\\tpaint\\t1.0-1\\tstore\\n' ;;\n"
                  "  */org.dot.Files.desktop) printf 'installed\\tdot-filemanager\\t1.0-1\\tsystem\\n' ;;\n"
                  "esac\n";
    }
    std::filesystem::permissions(fake, std::filesystem::perms::owner_all);
    ::setenv("DOT_UPDATE", fake.c_str(), 1);

    const auto paint = applications / "org.example.Paint.desktop";
    const auto files = applications / "org.dot.Files.desktop";
    const auto unknown = applications / "org.example.Unknown.desktop";
    const auto elsewhere = applications / "elsewhere.desktop";
    const auto own = applications / "own.desktop";
    std::filesystem::create_symlink("/usr/share/applications/org.example.Paint.desktop", paint);
    std::filesystem::create_symlink("/usr/share/applications/org.dot.Files.desktop", files);
    std::filesystem::create_symlink("/usr/share/applications/org.example.Unknown.desktop", unknown);
    std::filesystem::create_symlink("/opt/elsewhere.desktop", elsewhere);
    std::ofstream(own) << "[Desktop Entry]\n";

    const std::string folderPath = applications.string();
    const auto application = fm::launcher::applicationOfLink(paint.string(), folderPath);
    ASSERT_TRUE(application.has_value());
    EXPECT_EQ(application->package, "paint");
    EXPECT_TRUE(application->fromStore);
    EXPECT_FALSE(application->name.empty());

    const auto system = fm::launcher::applicationOfLink(files.string(), folderPath);
    ASSERT_TRUE(system.has_value());
    EXPECT_FALSE(system->fromStore);

    EXPECT_FALSE(fm::launcher::applicationOfLink(unknown.string(), folderPath).has_value());
    EXPECT_FALSE(fm::launcher::applicationOfLink(elsewhere.string(), folderPath).has_value());
    EXPECT_FALSE(fm::launcher::applicationOfLink(own.string(), folderPath).has_value());
    // The same link anywhere else, the desktop for one, is only a link.
    EXPECT_FALSE(fm::launcher::applicationOfLink(paint.string(), folder.string()).has_value());

    EXPECT_EQ(fm::launcher::dotUpdateCommand({"store-remove", "paint"}, true),
              (std::vector<std::string>{fake.string(), "store-remove", "paint"}));
    ::unsetenv("DOT_UPDATE");
    EXPECT_EQ(fm::launcher::dotUpdateCommand({"store-remove", "paint"}, true),
              (std::vector<std::string>{"pkexec", "/usr/bin/dot-update", "store-remove", "paint"}));
    std::filesystem::remove_all(folder);
}
