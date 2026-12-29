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

const Settings kOther = {"uid", "Name \xC3\xA9", VSPK_MODE_APPS, {"com.example.a", "b"}, 0.5, {VSPK_BUFFER_FRAMES, 64}, 0,
                         VSPK_RENDERING_DOWNMIX, "Mine", {0.125, 22.5, 60, 175},
                         {{"", {1, 5, 120, 120}}, {"Eine \xC3\x84", {0, 60, 60, 175}}}};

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
    CHECK(text.find("<key>KU100</key>") != std::string::npos);
    CHECK(file.save(Settings()));
    CHECK(SettingsFile(path).load(&problem) == Settings() && problem.empty());
    CHECK(read_file(path).find("Output") == std::string::npos);
    CHECK(read_file(path).find("HRTFSettings") == std::string::npos);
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
    CHECK(s.values == (HrtfValues{0.25, 30, 100, 145}));
    CHECK(problem.empty() && !exists(path + ".damaged"));
    write_file(path, plist("<key>FrontAngle</key><integer>22</integer><key>RearAngle</key><real>119</real>"));
    s = SettingsFile(path).load(&problem);
    CHECK(s.values == (HrtfValues{0.5, 22, 100, 145}) && problem.empty());
    unlink(path.c_str());
}

void test_buffer() {
    const std::string path = directory + "/settings.plist";
    std::string problem;
    const auto loaded = [&](const std::string &value) {
        write_file(path, plist("<key>Version</key><integer>1</integer>" + value));
        return SettingsFile(path).load(&problem).buffer;
    };
    const Buffer standard = {VSPK_BUFFER_STANDARD, 0};
    // From before there were steps: 0 was the default, "as the output has it", and a number stays.
    CHECK(loaded("") == standard && loaded("<key>Buffer</key><integer>0</integer>") == standard);
    CHECK(loaded("<key>Buffer</key><integer>512</integer>") == (Buffer{VSPK_BUFFER_FRAMES, 512}));
    for (const char *bad : {"<integer>13</integer>", "<integer>16385</integer>", "<string>fast</string>",
                            "<string>512</string>", "<true/>"})
        CHECK(loaded(std::string("<key>Buffer</key>") + bad) == standard);
    CHECK(problem.empty());
    for (const vspk_buffer step : {VSPK_BUFFER_LOW_LATENCY, VSPK_BUFFER_STANDARD, VSPK_BUFFER_STABLE}) {
        SettingsFile file(path);
        Settings s;
        s.buffer = {step, 0};
        CHECK(file.save(s) && SettingsFile(path).load(&problem) == s && problem.empty());
        CHECK(read_file(path).find("<string>" + buffer_step_name(step) + "</string>") != std::string::npos);
    }
    unlink(path.c_str());
}

void test_hrtf_values() {
    const std::string path = directory + "/settings.plist";
    std::string problem;
    // From before each HRTF had its own: they belong to the chosen one.
    const std::string old = "<key>Version</key><integer>1</integer><key>HRTF</key><string>Mine</string>"
                            "<key>Room</key><real>0.25</real><key>FrontAngle</key><real>22</real>";
    write_file(path, plist(old));
    SettingsFile file(path);
    Settings s = file.load(&problem);
    CHECK(s.hrtf == "Mine" && s.values == (HrtfValues{0.25, 22, 100, 145}) && s.others.empty());
    CHECK(s.values_of("") == HrtfValues());
    s.choose_hrtf("");
    CHECK(s.values == HrtfValues() && s.values_of("Mine").front_angle == 22);
    s.values.room = 1;
    CHECK(file.save(s) && SettingsFile(path).load(&problem) == s);
    s.choose_hrtf("Mine");
    CHECK(s.values.front_angle == 22 && s.values_of("").room == 1 && s.others.size() == 1);
    CHECK(file.save(s) && SettingsFile(path).load(&problem) == s && problem.empty());

    // Foreign data: a bad value costs only itself, and what is no HRTF is left alone.
    write_file(path, plist(old + "<key>HRTFSettings</key><dict>"
                           "<key>Mine</key><dict><key>Room</key><real>1</real><key>More</key><true/></dict>"
                           "<key>KU100</key><dict><key>Room</key><real>7</real><key>SideAngle</key><real>90</real>"
                           "<key>RearAngle</key><string>150</string><key>Later</key><integer>3</integer></dict>"
                           "<key>Other</key><dict><key>FrontAngle</key><real>4</real></dict>"
                           "<key>Text</key><string>x</string>"
                           "<key></key><dict><key>Room</key><real>0</real></dict>"
                           "<key>../secret</key><dict><key>Room</key><real>0</real></dict></dict>"));
    SettingsFile foreign(path);
    s = foreign.load(&problem);
    CHECK(problem.empty() && s.values == (HrtfValues{0.25, 22, 100, 145}));
    CHECK(s.others == (std::map<std::string, HrtfValues>{{"", {0.5, 30, 90, 145}}, {"Other", {}}}));
    s.others.erase("Other");
    CHECK(foreign.save(s) && SettingsFile(path).load(&problem) == s);
    std::string text = read_file(path);
    for (const char *kept : {"More", "Later", "../secret"}) CHECK(text.find(kept) != std::string::npos);
    for (const char *gone : {"Other", "Text"}) CHECK(text.find(gone) == std::string::npos);
    // The keys that are not known stay with their HRTF through a change and back.
    s.choose_hrtf("");
    CHECK(foreign.save(s) && SettingsFile(path).load(&problem) == s);
    s.choose_hrtf("Mine");
    CHECK(foreign.save(s) && SettingsFile(path).load(&problem) == s);
    text = read_file(path);
    for (const char *kept : {"More", "Later"}) CHECK(text.find(kept) != std::string::npos);

    // No dictionary at all; and the shipped one by its name.
    write_file(path, plist("<key>HRTFSettings</key><array/><key>HRTF</key><string>KU100</string>"
                           "<key>Room</key><real>0.75</real>"));
    SettingsFile list(path);
    s = list.load(&problem);
    CHECK(problem.empty() && s.hrtf.empty() && s.values.room == 0.75 && s.others.empty());
    s.choose_hrtf("Mine");
    CHECK(list.save(s) && SettingsFile(path).load(&problem) == s && s.values_of("").room == 0.75);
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
    test_buffer();
    test_hrtf_values();
    test_damage();
    test_no_place();
    CHECK(rmdir(name) == 0);
    return 0;
}
