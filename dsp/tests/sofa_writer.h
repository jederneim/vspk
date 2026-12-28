// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

// Writes small SOFA files for the tests: just enough of HDF5 (one group, contiguous arrays of
// doubles, attributes as text) for libmysofa to read them. The dimension lists are text too, where
// real files have references.
struct SofaFile {
    using Attributes = std::vector<std::pair<std::string, std::string>>;
    struct Array {
        std::string name;
        std::vector<double> values;
        Attributes attributes;
    };

    unsigned M = 0, R = 2, E = 1, N = 0;
    Attributes attributes;
    std::vector<Array> arrays;

    Array &array(const std::string &name) {
        for (Array &a : arrays)
            if (a.name == name) return a;
        arrays.push_back({name, {}, {}});
        return arrays.back();
    }

    std::string bytes() const {
        std::string file("\x89HDF\r\n\x1a\n", 8);
        put(file, 2, 1);  // version
        put(file, 8, 1);  // size of offsets and of lengths
        put(file, 8, 1);
        put(file, 0, 1);
        put(file, 0, 8);
        put(file, ~0ull, 8);
        const std::size_t end_field = file.size();
        put(file, 0, 8);
        const std::size_t root_field = file.size();
        put(file, 0, 8);
        put(file, 0, 4);

        std::vector<std::pair<std::string, std::uint64_t>> links;
        const auto dimension = [&](const char *name, unsigned size) {
            char text[80];
            std::snprintf(text, sizeof text,
                          "This is a netCDF dimension but not a netCDF variable.%10u", size);
            links.emplace_back(name, file.size());
            object(file, attribute("CLASS", "DIMENSION_SCALE") + attribute("NAME", text));
        };
        dimension("I", 1);
        dimension("C", 3);
        dimension("R", R);
        dimension("E", E);
        dimension("N", N);
        dimension("M", M);
        for (const Array &a : arrays) {
            const std::uint64_t data = file.size();
            file.append(reinterpret_cast<const char *>(a.values.data()), a.values.size() * 8);
            links.emplace_back(a.name, file.size());
            std::string messages, body;
            put(body, 2, 1);  // dataspace: version, dimensions, flags, type
            put(body, 1, 1);
            put(body, 0, 1);
            put(body, 1, 1);
            put(body, a.values.size(), 8);
            message(messages, 1, body);
            body.clear();
            put(body, 0x11, 1);  // datatype: 64-bit float
            put(body, 0x3f20, 3);
            put(body, 8, 4);
            put(body, 0, 2);
            put(body, 64, 2);
            put(body, 52, 1);
            put(body, 11, 1);
            put(body, 0, 1);
            put(body, 52, 1);
            put(body, 1023, 4);
            message(messages, 3, body);
            body.clear();
            put(body, 3, 1);  // layout: version, contiguous
            put(body, 1, 1);
            put(body, data, 8);
            put(body, a.values.size() * 8, 8);
            message(messages, 8, body);
            for (const auto &[name, value] : a.attributes) messages += attribute(name, value);
            object(file, messages);
        }

        const std::uint64_t block = file.size();
        file += "FHDB";
        put(file, 0, 1);
        put(file, 0, 8);
        put(file, 0, 4);
        for (const auto &[name, address] : links) {
            put(file, 1, 1);
            put(file, 0, 1);
            put(file, 0, 2);
            put(file, 0, 6);
            put(file, name.size(), 1);
            file += name;
            put(file, address, 8);
        }
        put(file, 0, 4);

        const std::uint64_t heap = file.size();
        file += "FRHP";
        put(file, 0, 1);
        put(file, 7, 2);
        put(file, 0, 2);
        put(file, 0, 1);
        put(file, 131072, 4);
        for (int i = 0; i < 12; i++) put(file, 0, 8);
        put(file, 4, 2);      // table width
        put(file, 65536, 8);  // block sizes
        put(file, 65536, 8);
        put(file, 32, 2);
        put(file, 1, 2);
        put(file, block, 8);
        put(file, 0, 2);
        put(file, 0, 4);

        const std::uint64_t root = file.size();
        std::string messages, body;
        for (const auto &[name, value] : attributes) messages += attribute(name, value);
        put(body, 0, 2);
        put(body, heap, 8);
        put(body, ~0ull, 8);
        message(messages, 2, body);
        object(file, messages);

        set(file, end_field, file.size());
        set(file, root_field, root);
        return file;
    }

private:
    static void put(std::string &out, std::uint64_t value, int size) {
        for (int i = 0; i < size; i++) out += static_cast<char>(value >> (8 * i) & 0xff);
    }
    static void set(std::string &file, std::size_t at, std::uint64_t value) {
        std::memcpy(file.data() + at, &value, sizeof value);
    }
    static void message(std::string &out, int type, const std::string &body) {
        put(out, static_cast<std::uint64_t>(type), 1);
        put(out, body.size(), 2);
        put(out, 0, 1);
        out += body;
    }
    static std::string attribute(const std::string &name, const std::string &value) {
        std::string body, out;
        put(body, 3, 1);
        put(body, 0, 1);
        put(body, name.size() + 1, 2);
        put(body, 8, 2);
        put(body, 4, 2);
        put(body, 0, 1);
        body += name + '\0';
        put(body, 0x13, 1);  // text
        put(body, 0, 3);
        put(body, value.size() + 1, 4);
        put(body, 2, 1);  // a single value
        put(body, 0, 3);
        body += value + '\0';
        message(out, 12, body);
        return out;
    }
    static void object(std::string &file, const std::string &messages) {
        file += "OHDR";
        put(file, 2, 1);
        put(file, 2, 1);  // the size has 4 bytes
        put(file, messages.size(), 4);
        file += messages;
        put(file, 0, 4);
    }
};

// Free-field responses for four directions.
inline SofaFile example_sofa() {
    SofaFile f;
    f.M = 4;
    f.N = 20;
    f.attributes = {{"Conventions", "SOFA"},
                    {"SOFAConventions", "SimpleFreeFieldHRIR"},
                    {"DataType", "FIR"},
                    {"RoomType", "free field"}};
    f.array("ListenerPosition") = {"ListenerPosition", {0, 0, 0}, {{"DIMENSION_LIST", "I,C"}}};
    f.array("ListenerView") = {
        "ListenerView", {1, 0, 0}, {{"DIMENSION_LIST", "I,C"}, {"Type", "cartesian"}}};
    f.array("ReceiverPosition") = {"ReceiverPosition",
                                   {0, 0.09, 0, 0, -0.09, 0},
                                   {{"DIMENSION_LIST", "R,C,I"}, {"Type", "cartesian"}}};
    f.array("EmitterPosition") = {"EmitterPosition", {0, 0, 0}, {{"DIMENSION_LIST", "E,C,I"}}};
    f.array("SourcePosition") = {"SourcePosition",
                                 {0, 0, 1.2, 30, 0, 1.2, -30, 0, 1.2, 180, 45, 1.2},
                                 {{"DIMENSION_LIST", "M,C"}, {"Type", "spherical"}}};
    f.array("Data.SamplingRate") = {"Data.SamplingRate", {48000}, {{"DIMENSION_LIST", "I"}}};
    f.array("Data.Delay") = {"Data.Delay", {0, 0}, {{"DIMENSION_LIST", "I,R"}}};
    std::vector<double> samples;
    for (unsigned i = 0; i < f.M * f.R * f.N; i++) samples.push_back(i / 1000.0);
    f.array("Data.IR") = {"Data.IR", samples, {{"DIMENSION_LIST", "M,R,N"}}};
    return f;
}
