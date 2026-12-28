// SPDX-License-Identifier: BSL-1.0
//
// The settings file (docs/SPEC.md 11).
#include "settings.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <sstream>

#include "check.h"

using namespace vspk;

namespace {

std::string directory;

void write_file(const std::string &path, const std::string &content) {
    std::ofstream(path) << content;
}
std::string read_file(const std::string &path) {
    std::stringstream text;
    text << std::ifstream(path).rdbuf();
    return text.str();
}
bool exists(const std::string &path) { return access(path.c_str(), F_OK) == 0; }

std::string plist(const std::string &content) {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?><plist version=\"1.0\"><dict>" + content +
           "</dict></plist>";
}

const Settings kOther = {"uid", "Name \xC3\xA9", VSPK_MODE_APPS, {"com.example.a", "b"}, 0.5, 64, 0,
                         VSPK_RENDERING_DOWNMIX, "Mine", 0.125, 22.5, 60, 175};

void test_round_trip() {
    const std::string path = directory + "/new/settings.plist";
    std::string problem;
    SettingsFile file(path);
    CHECK(file.load(&problem) == Settings() && problem.empty() && !exists(path));
    CHECK(file.save(kOther));
    CHECK(SettingsFile(path).load(&problem) == kOther && problem.empty());
    // As anybody can read it.
    const std::string text = read_file(path);
    for (const char *word : {"Version", "OutputName", "<string>apps</string>", "<string>downmix</string>"})
        CHECK(text.find(word) != std::string::npos);
    CHECK(file.save(Settings()));
    CHECK(SettingsFile(path).load(&problem) == Settings() && problem.empty());
    CHECK(read_file(path).find("Output") == std::string::npos);
    unlink(path.c_str());
    rmdir((directory + "/new").c_str());
}

void test_values() {
    const std::string path = directory + "/settings.plist";
    std::string problem;
    // One bad value costs only itself.
    write_file(path, plist("<key>Version</key><integer>1</integer>"
                           "<key>Output</key><string>uid</string>"
                           "<key>Mode</key><string>sometimes</string>"
                           "<key>Apps</key><array><string>a</string><integer>1</integer></array>"
                           "<key>Hold</key><real>-1</real>"
                           "<key>Buffer</key><integer>13</integer>"
                           "<key>Margin</key><string>many</string>"
                           "<key>Rendering</key><integer>1</integer>"
                           "<key>HRTF</key><string>../secret</string>"
                           "<key>Room</key><real>7</real>"
                           "<key>FrontAngle</key><real>4.5</real>"
                           "<key>SideAngle</key><string>100</string>"
                           "<key>RearAngle</key><real>200</real>"
                           "<key>Later</key><dict><key>x</key><true/></dict>"));
    Settings expected;
    expected.output = "uid";
    SettingsFile file(path);
    Settings s = file.load(&problem);
    CHECK(s == expected && problem.empty());
    s.hold = 3;
    CHECK(file.save(s));
    CHECK(SettingsFile(path).load(&problem) == s);
    CHECK(read_file(path).find("Later") != std::string::npos);
    write_file(path, plist("<key>Hold</key><integer>4</integer>"));  // also a whole number
    CHECK(SettingsFile(path).load(&problem).hold == 4 && problem.empty());
    // One from before there were angles, and one with a part of them.
    write_file(path, plist("<key>Version</key><integer>1</integer><key>Room</key><real>0.25</real>"));
    s = SettingsFile(path).load(&problem);
    CHECK(s.room == 0.25 && s.front_angle == 30 && s.side_angle == 100 && s.rear_angle == 145);
    CHECK(problem.empty() && !exists(path + ".damaged"));
    write_file(path, plist("<key>FrontAngle</key><integer>22</integer><key>RearAngle</key><real>119</real>"));
    s = SettingsFile(path).load(&problem);
    CHECK(s.front_angle == 22 && s.side_angle == 100 && s.rear_angle == 145 && problem.empty());
    unlink(path.c_str());
}

void test_damage() {
    const std::string path = directory + "/settings.plist", aside = path + ".damaged";
    for (const std::string &content :
         {std::string("nonsense"), std::string("<plist><array/></plist>"),
          plist("<key>Version</key><integer>2</integer>")}) {
        write_file(path, content);
        std::string problem;
        SettingsFile file(path);
        CHECK(file.load(&problem) == Settings());
        CHECK(problem.find("settings.plist.damaged") != std::string::npos);
        CHECK(!exists(path) && read_file(aside) == content);
        CHECK(file.save(kOther) && exists(path));
        CHECK(SettingsFile(path).load(&problem) == kOther);
    }
    unlink(aside.c_str());
    unlink(path.c_str());
}

void test_no_place() {
    CHECK(chmod(directory.c_str(), 0500) == 0);
    SettingsFile file(directory + "/settings.plist");
    std::string problem;
    CHECK(file.load(&problem) == Settings());
    CHECK(!file.save(kOther));
    CHECK(chmod(directory.c_str(), 0700) == 0);
}

}  // namespace

int main() {
    char name[] = "/tmp/vspk-settings-test.XXXXXX";
    CHECK(mkdtemp(name));
    directory = name;
    test_round_trip();
    test_values();
    test_damage();
    test_no_place();
    CHECK(rmdir(name) == 0);
    return 0;
}
