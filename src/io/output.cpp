#include "output.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <string>

using namespace std::chrono;

namespace {

    std::string json_str(const std::string& s) {
        std::string out = "\"";
        for (char c : s) {
            switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:   out += c;
            }
        }
        return out + "\"";
    }

    std::string iso_date(Day d) {
        year_month_day ymd{ d };
        char buf[16];
        std::snprintf(buf, sizeof buf, "%04d-%02u-%02u",
            int(ymd.year()), unsigned(ymd.month()), unsigned(ymd.day()));
        return buf;
    }

} // namespace

/*
void write_ok(const std::filesystem::path& file,
    long long id,
    const std::vector<Flow>& flows) {
    std::ofstream out(file);
    out << std::fixed << std::setprecision(6);
    out << "{\n  \"deal_id\": " << id
        << ",\n  \"status\": \"ok\",\n  \"flows\": [\n";
    for (size_t i = 0; i < flows.size(); ++i) {
        const Flow& f = flows[i];
        out << "    {\"date\": " << json_str(iso_date(f.date))
            << ", \"type\": " << json_str(f.type) << ", \"amount\": " << f.amount
            << ", \"balance_after\": " << f.balance_after
            << ", \"days\": " << f.days << "}"
            << (i + 1 < flows.size() ? "," : "") << "\n";
    }
    out << "  ]\n}\n";
}
*/
void write_ok(const std::filesystem::path& file,long long id,const std::vector<Flow>& flows) {
    std::cout << std::fixed << std::setprecision(6);
    std::cout << "{\n  \"deal_id\": " << id
        << ",\n  \"status\": \"ok\",\n  \"flows\": [\n";

    for (size_t i = 0; i < flows.size(); ++i) {
        const Flow& f = flows[i];
        std::cout << "    {\"date\": " << json_str(iso_date(f.date))
            << ", \"type\": " << json_str(f.type) << ", \"amount\": " << f.amount
            << ", \"balance_after\": " << f.balance_after
            << ", \"days\": " << f.days << "}"
            << (i + 1 < flows.size() ? "," : "") << "\n";
    }

    std::cout << "  ]\n}\n";
}

