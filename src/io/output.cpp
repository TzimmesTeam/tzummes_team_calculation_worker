#include "output.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

using namespace std::chrono;

namespace {

    std::mutex g_stdout_mutex;

    std::string json_str(const std::string& s) {
        std::string out = "\"";
        for (char c : s) {
            switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[7];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    out += buf;
                }
                else {
                    out += c;
                }
            }
        }
        return out + "\"";
    }

    std::string iso_date(Day d) {
        year_month_day ymd{ d };
        char buf[16];
        std::snprintf(buf, sizeof buf, "%04d-%02u-%02u", int(ymd.year()),
            unsigned(ymd.month()), unsigned(ymd.day()));
        return buf;
    }

    void emit(const std::string& payload) {
        std::lock_guard<std::mutex> lock(g_stdout_mutex);
        std::cout.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        std::cout.flush();
    }

} // namespace

void write_ok(const std::filesystem::path& file, long long id,
    const std::vector<Flow>& flows) {
    (void)file;

    std::ostringstream out;
    out << std::fixed << std::setprecision(6);
    out << "{\n  \"deal_id\": " << id
        << ",\n  \"status\": \"ok\",\n  \"flows\": [\n";

    for (size_t i = 0; i < flows.size(); ++i) {
        const Flow& f = flows[i];
        out << "    {\"date\": " << json_str(iso_date(f.date))
            << ", \"type\": " << json_str(f.type)
            << ", \"amount\": " << f.amount
            << ", \"balance_after\": " << f.balance_after
            << ", \"days\": " << f.days << "}"
            << (i + 1 < flows.size() ? "," : "") << "\n";
    }

    out << "  ]\n}\n";
    emit(out.str());
}

void write_err(const std::filesystem::path& file, long long id,
    const std::string& error) {
    (void)file;

    std::ostringstream out;
    out << "{\"deal_id\": " << id
        << ", \"status\": \"error\", \"flows\": [], \"error\": "
        << json_str(error) << "}\n";
    emit(out.str());
}