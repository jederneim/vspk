// SPDX-License-Identifier: BSL-1.0
//
// The saved configuration (docs/SPEC.md 6): round trips, what is refused, and files that somebody
// else damaged or prepared.

#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "check.h"
#include "state.h"

#define COUNT(array) (sizeof(array) / sizeof *(array))
#define TEMPORARY_FILE VSPK_STATE_FILE ".new"

static unsigned cases;
static unsigned failures;  // of load cases, which do not depend on each other
static char directory[PATH_MAX];

// ------------------------------------------------------------------------------------------------
// Files

// Up to four paths can be in use at a time.
static const char *path_of(const char *name) {
    static char paths[4][PATH_MAX];
    static unsigned next;
    char *path = paths[next++ % COUNT(paths)];
    CHECK(snprintf(path, PATH_MAX, "%s/%s", directory, name) < PATH_MAX);
    return path;
}

static void write_file(const char *name, const void *data, size_t size) {
    const int fd = open(path_of(name), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    CHECK(write(fd, data, size) == (ssize_t)size);
    CHECK(close(fd) == 0);
}

static size_t read_file(const char *name, char *data, size_t capacity) {
    const int fd = open(path_of(name), O_RDONLY);
    CHECK(fd >= 0);
    const ssize_t size = read(fd, data, capacity);
    CHECK(size >= 0 && (size_t)size < capacity);
    CHECK(close(fd) == 0);
    return (size_t)size;
}

static void remove_all(void) {
    DIR *dir = opendir(directory);
    CHECK(dir != NULL);
    for (struct dirent *entry; (entry = readdir(dir)) != NULL;) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        CHECK(remove(path_of(entry->d_name)) == 0);
    }
    CHECK(closedir(dir) == 0);
}

static unsigned count_entries(void) {
    unsigned count = 0;
    DIR *dir = opendir(directory);
    CHECK(dir != NULL);
    for (struct dirent *entry; (entry = readdir(dir)) != NULL;)
        if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) count++;
    CHECK(closedir(dir) == 0);
    return count;
}

static bool is_regular(const char *name) {
    struct stat st;
    return lstat(path_of(name), &st) == 0 && S_ISREG(st.st_mode);
}

// ------------------------------------------------------------------------------------------------
// Configurations

static vspk_config make_config(const uint32_t *rates, uint32_t count, uint32_t output_rate) {
    vspk_config c;
    memset(&c, 0, sizeof c);
    c.configured = 1;
    c.rate_count = count;
    for (uint32_t i = 0; i < count && i < VSPK_MAX_RATES; i++) c.rates[i] = rates[i];
    c.output_rate = output_rate;
    return c;
}

static vspk_config one_rate(uint32_t rate) { return make_config(&rate, 1, rate); }

// Compares what counts; rates beyond the number of rates do not.
static bool same(const vspk_config *a, const vspk_config *b) {
    if (a->configured != b->configured || a->rate_count != b->rate_count ||
        a->output_rate != b->output_rate || a->latency_frames != b->latency_frames ||
        a->rate_count > VSPK_MAX_RATES)
        return false;
    for (uint32_t i = 0; i < a->rate_count; i++)
        if (a->rates[i] != b->rates[i]) return false;
    return true;
}

// Loads and checks that *out has changed only if the result says so.
static vspk_state_result load_from(const char *from, vspk_config *out) {
    vspk_config before;
    memset(&before, 0xA5, sizeof before);
    *out = before;
    const vspk_state_result result = vspk_state_load(from, out);
    if (result != VSPK_STATE_LOADED) CHECK(memcmp(out, &before, sizeof before) == 0);
    return result;
}

static vspk_state_result load(vspk_config *out) { return load_from(directory, out); }

static void expect_loaded(const char *name, const vspk_config *expected) {
    vspk_config c;
    const vspk_state_result result = load(&c);
    cases++;
    if (result == VSPK_STATE_LOADED && same(&c, expected)) return;
    if (result != VSPK_STATE_LOADED) {
        fprintf(stderr, "%s: result %d, expected to be loaded\n", name, (int)result);
        failures++;
        return;
    }
    fprintf(stderr, "%s: configured %u, %u rates, output rate %u, latency %u\n", name,
            c.configured, c.rate_count, c.output_rate, c.latency_frames);
    failures++;
}

static void expect_result(const char *name, vspk_state_result expected) {
    vspk_config c;
    const vspk_state_result result = load(&c);
    cases++;
    if (result == expected) return;
    fprintf(stderr, "%s: result %d, expected %d\n", name, (int)result, (int)expected);
    failures++;
}

// ------------------------------------------------------------------------------------------------
// Saving

static void expect_round_trip(const char *name, const vspk_config *in,
                              const vspk_config *expected) {
    vspk_config kept;
    memset(&kept, 0xA5, sizeof kept);
    CHECK(vspk_state_from_config(in, &kept));
    CHECK(same(&kept, expected));
    CHECK(vspk_state_save(directory, in));
    expect_loaded(name, expected);
    CHECK(count_entries() == 1 && is_regular(VSPK_STATE_FILE));
}

static void test_round_trip(void) {
    vspk_config none;
    memset(&none, 0, sizeof none);
    expect_round_trip("not configured", &none, &none);

    vspk_config c = one_rate(48000);
    expect_round_trip("one rate", &c, &c);
    expect_round_trip("not configured again", &none, &none);
    c = one_rate(VSPK_MIN_RATE);
    expect_round_trip("lowest rate", &c, &c);
    c = one_rate(VSPK_MAX_RATE);
    expect_round_trip("highest rate", &c, &c);
    const uint32_t limits[] = {VSPK_MAX_RATE, VSPK_MIN_RATE};
    c = make_config(limits, 2, VSPK_MIN_RATE);
    expect_round_trip("both limits, in this order", &c, &c);

    uint32_t rates[VSPK_MAX_RATES];
    for (uint32_t i = 0; i < VSPK_MAX_RATES; i++) rates[i] = VSPK_MIN_RATE + i * 25066u;
    c = make_config(rates, VSPK_MAX_RATES, rates[VSPK_MAX_RATES - 1]);
    expect_round_trip("16 rates", &c, &c);
}

static void test_latency(void) {
    const vspk_config expected = one_rate(48000);
    const uint32_t latencies[] = {1, 512, VSPK_RING_FRAMES, VSPK_RING_FRAMES + 1, UINT32_MAX};
    for (size_t i = 0; i < COUNT(latencies); i++) {
        vspk_config c = expected;
        c.latency_frames = latencies[i];
        expect_round_trip("latency", &c, &expected);
    }
}

static void test_dropped_rates(void) {
    const uint32_t kept[] = {44100, 96000};
    const vspk_config expected = make_config(kept, 2, 96000);
    const uint32_t rates[] = {0,     VSPK_MIN_RATE - 1, 44100, 44100, VSPK_MAX_RATE + 1,
                              96000, UINT32_MAX,        96000, 44100};
    const vspk_config c = make_config(rates, COUNT(rates), 96000);
    expect_round_trip("invalid and repeated rates", &c, &expected);
}

static void test_refused(void) {
    const uint32_t two[] = {44100, 48000};
    vspk_config bad[8];
    size_t count = 0;
    bad[count++] = make_config(two, 2, 96000);  // output rate not offered
    bad[count++] = make_config(two, 2, 0);
    bad[count++] = make_config(two, 0, 48000);  // no rates
    bad[count++] = one_rate(VSPK_MIN_RATE - 1);  // only invalid ones
    bad[count++] = one_rate(VSPK_MAX_RATE + 1);
    bad[count] = one_rate(48000);
    bad[count++].configured = 2;
    bad[count] = one_rate(48000);
    bad[count++].rate_count = VSPK_MAX_RATES + 1;
    bad[count] = one_rate(48000);
    bad[count++].rate_count = UINT32_MAX;
    CHECK(count == COUNT(bad));

    const vspk_config good = make_config(two, 2, 44100);
    char before[8192], after[8192];
    for (size_t i = 0; i < count; i++) {
        vspk_config out, untouched;
        memset(&untouched, 0xA5, sizeof untouched);
        out = untouched;
        CHECK(!vspk_state_from_config(&bad[i], &out));
        CHECK(memcmp(&out, &untouched, sizeof out) == 0);

        remove_all();
        errno = 0;
        CHECK(!vspk_state_save(directory, &bad[i]));
        CHECK(errno == EINVAL);
        CHECK(count_entries() == 0);

        CHECK(vspk_state_save(directory, &good));
        const size_t size = read_file(VSPK_STATE_FILE, before, sizeof before);
        errno = 0;
        CHECK(!vspk_state_save(directory, &bad[i]));
        CHECK(errno == EINVAL);
        CHECK(read_file(VSPK_STATE_FILE, after, sizeof after) == size);
        CHECK(memcmp(before, after, size) == 0);
        CHECK(count_entries() == 1);
        expect_loaded("the old one after a refused save", &good);
    }
}

// The documented keys and types: other tools may read the file.
static void test_format(void) {
    const uint32_t rates[] = {44100, 192000};
    const vspk_config c = make_config(rates, 2, 44100);
    char data[8192];
    remove_all();
    CHECK(vspk_state_save(directory, &c));
    const size_t size = read_file(VSPK_STATE_FILE, data, sizeof data);
    CFDataRef bytes = CFDataCreate(NULL, (const UInt8 *)data, (CFIndex)size);
    CFPropertyListRef list = CFPropertyListCreateWithData(NULL, bytes, 0, NULL, NULL);
    CHECK(list != NULL && CFGetTypeID(list) == CFDictionaryGetTypeID());
    CFDictionaryRef dictionary = (CFDictionaryRef)list;
    CHECK(CFDictionaryGetCount(dictionary) == 4);

    CFTypeRef version = CFDictionaryGetValue(dictionary, CFSTR("Version"));
    CFTypeRef configured = CFDictionaryGetValue(dictionary, CFSTR("Configured"));
    CFTypeRef output_rate = CFDictionaryGetValue(dictionary, CFSTR("OutputRate"));
    CFTypeRef list_of_rates = CFDictionaryGetValue(dictionary, CFSTR("Rates"));
    int64_t value = 0;
    CHECK(version != NULL && CFGetTypeID(version) == CFNumberGetTypeID());
    CHECK(CFNumberGetValue((CFNumberRef)version, kCFNumberSInt64Type, &value) && value == 1);
    CHECK(configured != NULL && CFGetTypeID(configured) == CFBooleanGetTypeID());
    CHECK(CFBooleanGetValue((CFBooleanRef)configured));
    CHECK(output_rate != NULL && CFGetTypeID(output_rate) == CFNumberGetTypeID());
    CHECK(!CFNumberIsFloatType((CFNumberRef)output_rate));
    CHECK(CFNumberGetValue((CFNumberRef)output_rate, kCFNumberSInt64Type, &value));
    CHECK(value == 44100);
    CHECK(list_of_rates != NULL && CFGetTypeID(list_of_rates) == CFArrayGetTypeID());
    CHECK(CFArrayGetCount((CFArrayRef)list_of_rates) == 2);
    for (CFIndex i = 0; i < 2; i++) {
        CFTypeRef rate = CFArrayGetValueAtIndex((CFArrayRef)list_of_rates, i);
        CHECK(CFGetTypeID(rate) == CFNumberGetTypeID() && !CFNumberIsFloatType((CFNumberRef)rate));
        CHECK(CFNumberGetValue((CFNumberRef)rate, kCFNumberSInt64Type, &value));
        CHECK(value == (int64_t)rates[i]);
    }
    CFRelease(list);
    CFRelease(bytes);
    cases++;
}

static void test_save_obstacles(void) {
    static const char precious[] = "do not touch";
    const vspk_config old = one_rate(44100), c = one_rate(48000);
    char data[64];

    remove_all();
    write_file(TEMPORARY_FILE, precious, sizeof precious);
    expect_result("only a stale temporary file", VSPK_STATE_MISSING);
    CHECK(vspk_state_save(directory, &c));
    expect_loaded("over a stale temporary file", &c);
    CHECK(count_entries() == 1);

    // A longer stale file must not leave its end behind the new content.
    static char junk[65536];
    memset(junk, 'x', sizeof junk);
    write_file(TEMPORARY_FILE, junk, sizeof junk);
    CHECK(vspk_state_save(directory, &old));
    expect_loaded("over a long stale temporary file", &old);
    CHECK(count_entries() == 1);

    write_file("victim", precious, sizeof precious);
    CHECK(symlink(path_of("victim"), path_of(TEMPORARY_FILE)) == 0);
    CHECK(vspk_state_save(directory, &c));
    CHECK(is_regular(VSPK_STATE_FILE));
    expect_loaded("over a link at the temporary file", &c);
    CHECK(read_file("victim", data, sizeof data) == sizeof precious);
    CHECK(memcmp(data, precious, sizeof precious) == 0);
    CHECK(count_entries() == 2);

    remove_all();
    CHECK(symlink(path_of("created"), path_of(TEMPORARY_FILE)) == 0);
    CHECK(vspk_state_save(directory, &c));
    CHECK(is_regular(VSPK_STATE_FILE));
    expect_loaded("over a dangling link at the temporary file", &c);
    CHECK(count_entries() == 1);

    // Must not wait for a reader.
    remove_all();
    CHECK(mkfifo(path_of(TEMPORARY_FILE), 0600) == 0);
    CHECK(vspk_state_save(directory, &c));
    CHECK(is_regular(VSPK_STATE_FILE));
    expect_loaded("over a FIFO at the temporary file", &c);
    CHECK(count_entries() == 1);

    // The rename replaces a link instead of following it.
    remove_all();
    write_file("victim", precious, sizeof precious);
    CHECK(symlink(path_of("victim"), path_of(VSPK_STATE_FILE)) == 0);
    CHECK(vspk_state_save(directory, &c));
    CHECK(is_regular(VSPK_STATE_FILE));
    expect_loaded("over a link at the file", &c);
    CHECK(read_file("victim", data, sizeof data) == sizeof precious);
    CHECK(memcmp(data, precious, sizeof precious) == 0);

    remove_all();
    CHECK(mkdir(path_of(VSPK_STATE_FILE), 0755) == 0);
    errno = 0;
    CHECK(!vspk_state_save(directory, &c));
    CHECK(errno != 0);
    cases++;

    remove_all();
    CHECK(vspk_state_save(directory, &old));
    if (geteuid() != 0) {
        CHECK(chmod(directory, 0555) == 0);
        errno = 0;
        const bool saved = vspk_state_save(directory, &c);
        const int error = errno;
        CHECK(chmod(directory, 0755) == 0);
        CHECK(!saved && error == EACCES);
        CHECK(count_entries() == 1);
        expect_loaded("the old one after a save in an unwritable directory", &old);
    } else {
        printf("state_test: running as root, unwritable directory not tested\n");
    }

    vspk_config out;
    errno = 0;
    CHECK(!vspk_state_save(path_of("nowhere"), &c));
    CHECK(errno == ENOENT);
    CHECK(load_from(path_of("nowhere"), &out) == VSPK_STATE_MISSING);
    cases += 2;
}

// ------------------------------------------------------------------------------------------------
// Loading what others wrote

#define HEAD                                                                                 \
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"                                           \
    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "                                \
    "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\">\n"
#define V "<key>Version</key><integer>1</integer>"
#define C "<key>Configured</key><true/>"
#define O "<key>OutputRate</key><integer>48000</integer>"
#define R "<key>Rates</key><array><integer>44100</integer><integer>48000</integer></array>"
#define RATES(items) "<key>Rates</key><array>" items "</array>"
#define I(n) "<integer>" #n "</integer>"

static void write_plist(const char *body) {
    char text[8192];
    const int size = snprintf(text, sizeof text, HEAD "%s\n</plist>\n", body);
    CHECK(size > 0 && (size_t)size < sizeof text);
    remove_all();
    write_file(VSPK_STATE_FILE, text, (size_t)size);
}

static void test_foreign_good(void) {
    static const uint32_t rates[] = {44100, 48000};
    const vspk_config both = make_config(rates, 2, 48000), one = one_rate(48000);
    vspk_config none;
    memset(&none, 0, sizeof none);
    const struct {
        const char *name, *body;
        const vspk_config *expected;
    } good[] = {
        {"XML", "<dict>" V C O R "</dict>", &both},
        {"other order", "<dict>" R O C V "</dict>", &both},
        {"not configured", "<dict>" V "<key>Configured</key><false/></dict>", &none},
        // The rates matter only if Configured is true.
        {"not configured, with rates", "<dict>" V "<key>Configured</key><false/>" O R "</dict>",
         &none},
        {"not configured, nonsense as rates",
         "<dict>" V "<key>Configured</key><false/><key>OutputRate</key><string>x</string>"
         "<key>Rates</key><true/></dict>",
         &none},
        // Invalid and repeated rates are left out.
        {"repeated rate", "<dict>" V C O RATES(I(48000) I(48000)) "</dict>", &one},
        {"rates out of range",
         "<dict>" V C O RATES(I(0) I(7999) I(48000) I(384001) I(4294967295)) "</dict>", &one},
        {"negative rate", "<dict>" V C O RATES(I(-48000) I(48000) I(-1)) "</dict>", &one},
        // 2^32 + 44100, 2^63 - 1
        {"rates beyond 32 bits",
         "<dict>" V C O RATES(I(4295011396) I(48000) I(9223372036854775807)) "</dict>", &one},
    };
    for (size_t i = 0; i < COUNT(good); i++) {
        write_plist(good[i].body);
        expect_loaded(good[i].name, good[i].expected);
    }
}

static void test_foreign_bad(void) {
    static const struct {
        const char *name, *body;
    } bad[] = {
        {"no value", ""},
        {"array as root", "<array>" I(1) "</array>"},
        {"string as root", "<string>state</string>"},
        {"empty dictionary", "<dict/>"},
        {"no Version", "<dict>" C O R "</dict>"},
        {"no Configured", "<dict>" V O R "</dict>"},
        {"no OutputRate", "<dict>" V C R "</dict>"},
        {"no Rates", "<dict>" V C O "</dict>"},
        {"Version 0", "<dict><key>Version</key>" I(0) C O R "</dict>"},
        {"Version 2", "<dict><key>Version</key>" I(2) C O R "</dict>"},
        {"Version -1", "<dict><key>Version</key>" I(-1) C O R "</dict>"},
        {"Version 2^32 + 1", "<dict><key>Version</key>" I(4294967297) C O R "</dict>"},
        {"Version 1.5", "<dict><key>Version</key><real>1.5</real>" C O R "</dict>"},
        {"Version as string", "<dict><key>Version</key><string>1</string>" C O R "</dict>"},
        {"Version as boolean", "<dict><key>Version</key><true/>" C O R "</dict>"},
        {"Configured as integer", "<dict>" V "<key>Configured</key>" I(1) O R "</dict>"},
        {"Configured as string",
         "<dict>" V "<key>Configured</key><string>true</string>" O R "</dict>"},
        {"OutputRate as string",
         "<dict>" V C "<key>OutputRate</key><string>48000</string>" R "</dict>"},
        {"OutputRate as boolean", "<dict>" V C "<key>OutputRate</key><true/>" R "</dict>"},
        {"OutputRate as array",
         "<dict>" V C "<key>OutputRate</key><array>" I(48000) "</array>" R "</dict>"},
        {"OutputRate as float",
         "<dict>" V C "<key>OutputRate</key><real>48000.5</real>" R "</dict>"},
        {"OutputRate NaN", "<dict>" V C "<key>OutputRate</key><real>nan</real>" R "</dict>"},
        {"OutputRate negative", "<dict>" V C "<key>OutputRate</key>" I(-48000) R "</dict>"},
        {"OutputRate negative and offered",
         "<dict>" V C "<key>OutputRate</key>" I(-48000) RATES(I(-48000)) "</dict>"},
        // 2^32 + 48000 must not become 48000.
        {"OutputRate beyond 32 bits",
         "<dict>" V C "<key>OutputRate</key>" I(4295015296) R "</dict>"},
        {"both beyond 32 bits",
         "<dict>" V C "<key>OutputRate</key>" I(4295015296) RATES(I(4295015296)) "</dict>"},
        {"the offered rate beyond 32 bits", "<dict>" V C O RATES(I(4295015296)) "</dict>"},
        {"the offered rate beyond 64 bits",
         "<dict>" V C O RATES(I(18446744073709599616)) "</dict>"},
        {"output rate not offered", "<dict>" V C O RATES(I(44100) I(96000)) "</dict>"},
        {"output rate out of range",
         "<dict>" V C "<key>OutputRate</key>" I(7999) RATES(I(7999)) "</dict>"},
        {"no rates", "<dict>" V C O "<key>Rates</key><array/></dict>"},
        {"Rates as integer", "<dict>" V C O "<key>Rates</key>" I(48000) "</dict>"},
        {"Rates as string", "<dict>" V C O "<key>Rates</key><string>48000</string></dict>"},
        {"Rates as dictionary",
         "<dict>" V C O "<key>Rates</key><dict><key>0</key>" I(48000) "</dict></dict>"},
        {"only a string in Rates", "<dict>" V C O RATES("<string>48000</string>") "</dict>"},
        {"only a boolean in Rates", "<dict>" V C O RATES("<true/>") "</dict>"},
        {"only an array in Rates",
         "<dict>" V C O RATES("<array>" I(48000) "</array>") "</dict>"},
        {"only a fraction in Rates", "<dict>" V C O RATES("<real>48000.5</real>") "</dict>"},
        {"17 rates",
         "<dict>" V C O RATES(I(48000) I(8001) I(8002) I(8003) I(8004) I(8005) I(8006) I(8007)
                              I(8008) I(8009) I(8010) I(8011) I(8012) I(8013) I(8014) I(8015)
                              I(8016)) "</dict>"},
    };
    for (size_t i = 0; i < COUNT(bad); i++) {
        write_plist(bad[i].body);
        expect_result(bad[i].name, VSPK_STATE_UNUSABLE);
    }

    // The specification leaves open whether an entry of another type counts as an invalid rate or
    // spoils the file. Either way it must not become a rate.
    static const char *const mixed[] = {"<string>96000</string>", "<true/>", "<real>96000.5</real>",
                                        "<array/>", "<dict/>"};
    const vspk_config one = one_rate(48000);
    for (size_t i = 0; i < COUNT(mixed); i++) {
        char body[1024];
        vspk_config c;
        snprintf(body, sizeof body, "<dict>" V C O RATES(I(48000) "%s") "</dict>", mixed[i]);
        write_plist(body);
        const vspk_state_result result = load(&c);
        CHECK(result == VSPK_STATE_UNUSABLE || (result == VSPK_STATE_LOADED && same(&c, &one)));
        cases++;
    }
}

static void test_binary_and_truncated(void) {
    static const char xml[] = HEAD "<dict>" V C O R "</dict>\n</plist>\n";
    static const uint32_t rates[] = {44100, 48000};
    const vspk_config expected = make_config(rates, 2, 48000);
    vspk_config c;

    remove_all();
    const size_t closing = (size_t)(strstr(xml, "</dict>") - xml);
    for (size_t size = 0; size < sizeof xml - 1; size++) {
        write_file(VSPK_STATE_FILE, xml, size);
        const vspk_state_result result = load(&c);
        // The parser may forgive a missing end after the complete dictionary.
        CHECK(result == VSPK_STATE_UNUSABLE ||
              (size > closing && result == VSPK_STATE_LOADED && same(&c, &expected)));
    }
    cases++;

    CFDataRef text = CFDataCreate(NULL, (const UInt8 *)xml, sizeof xml - 1);
    CFPropertyListRef list = CFPropertyListCreateWithData(NULL, text, 0, NULL, NULL);
    CHECK(list != NULL);
    CFDataRef binary =
        CFPropertyListCreateData(NULL, list, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    CHECK(binary != NULL);
    const UInt8 *bytes = CFDataGetBytePtr(binary);
    const size_t length = (size_t)CFDataGetLength(binary);
    CHECK(length > 8 && memcmp(bytes, "bplist00", 8) == 0);
    write_file(VSPK_STATE_FILE, bytes, length);
    expect_loaded("binary", &expected);
    for (size_t size = 0; size < length; size++) {
        write_file(VSPK_STATE_FILE, bytes, size);
        CHECK(load(&c) == VSPK_STATE_UNUSABLE);
    }
    cases++;

    // One damaged byte at a time: any result, but no crash and no invalid configuration.
    UInt8 damaged[1024];
    CHECK(length <= sizeof damaged);
    for (size_t i = 0; i < length; i++) {
        memcpy(damaged, bytes, length);
        damaged[i] ^= 0xFF;
        write_file(VSPK_STATE_FILE, damaged, length);
        if (load(&c) != VSPK_STATE_LOADED) continue;
        vspk_config checked;
        CHECK(vspk_config_sanitize(&c, &checked) && same(&c, &checked));
    }
    cases++;
    CFRelease(binary);
    CFRelease(list);
    CFRelease(text);
}

static void test_hostile_files(void) {
    static const char garbage[] = "\x01\xFF\x80 this is not a property list {]\0<<<";
    static const char xml[] = HEAD "<dict>" V C O R "</dict>\n</plist>\n";

    remove_all();
    expect_result("missing file", VSPK_STATE_MISSING);

    write_file(VSPK_STATE_FILE, "", 0);
    expect_result("empty", VSPK_STATE_UNUSABLE);
    write_file(VSPK_STATE_FILE, garbage, sizeof garbage);
    expect_result("garbage", VSPK_STATE_UNUSABLE);

    // 1 GB, without using the space.
    write_file(VSPK_STATE_FILE, "", 0);
    CHECK(truncate(path_of(VSPK_STATE_FILE), (off_t)1 << 30) == 0);
    expect_result("huge", VSPK_STATE_UNUSABLE);

    // The specification does not mention links here. The broker itself never creates one.
    remove_all();
    write_file("target", xml, sizeof xml - 1);
    CHECK(symlink(path_of("target"), path_of(VSPK_STATE_FILE)) == 0);
    expect_result("link", VSPK_STATE_UNUSABLE);

    remove_all();
    CHECK(mkfifo(path_of(VSPK_STATE_FILE), 0600) == 0);
    expect_result("FIFO", VSPK_STATE_UNUSABLE);

    remove_all();
    CHECK(mkdir(path_of(VSPK_STATE_FILE), 0755) == 0);
    expect_result("directory", VSPK_STATE_UNUSABLE);

    if (geteuid() != 0) {
        remove_all();
        write_file(VSPK_STATE_FILE, xml, sizeof xml - 1);
        CHECK(chmod(path_of(VSPK_STATE_FILE), 0) == 0);
        expect_result("unreadable", VSPK_STATE_UNUSABLE);
    }
}

int main(void) {
    const char *base = getenv("TMPDIR");
    CHECK(snprintf(directory, sizeof directory, "%s/vspk-state.XXXXXX", base ? base : "/tmp") <
          (int)sizeof directory);
    CHECK(mkdtemp(directory) != NULL);
    alarm(25);  // whatever hangs ends the test

    test_round_trip();
    test_latency();
    test_dropped_rates();
    test_refused();
    test_format();
    test_save_obstacles();
    test_foreign_good();
    test_foreign_bad();
    test_binary_and_truncated();
    test_hostile_files();

    remove_all();
    CHECK(rmdir(directory) == 0);
    printf("state_test: %u cases, %u failed\n", cases, failures);
    return failures ? 1 : 0;
}
