#include "util.hpp"

#include <stdexcept>

using namespace std::chrono;

namespace util {

    std::vector<std::string> split(const std::string& s, char sep) {
        std::vector<std::string> out;
        size_t start = 0;
        while (true) {
            size_t p = s.find(sep, start);
            out.push_back(s.substr(start,
                p == std::string::npos ? std::string::npos : p - start));
            if (p == std::string::npos)
                break;
            start = p + 1;
        }
        return out;
    }

    std::string trim(const std::string& s) {
        size_t b = s.find_first_not_of(" \t\r\n");
        if (b == std::string::npos)
            return "";
        return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
    }

    long long to_int(const std::string& s, const char* name) {
        try {
            size_t pos = 0;
            long long v = std::stoll(s, &pos);
            if (pos == s.size())
                return v;
        }
        catch (...) {
        }
        throw std::runtime_error(std::string("") + name + ": '" + s + "'");
    }

    double to_num(const std::string& s, const char* name) {
        try {
            size_t pos = 0;
            double v = std::stod(s, &pos);
            if (pos == s.size())
                return v;
        }
        catch (...) {
        }
        throw std::runtime_error(std::string("") + name + ": '" + s + "'");
    }

    std::optional<double> opt_num(const std::string& s, const char* name) {
        if (s.empty())
            return std::nullopt;
        return to_num(s, name);
    }

    Day day_from_seconds(long long secs) { return Day{ days{ secs / 86400 } }; }

    std::optional<Day> opt_day(const std::string& s, const char* name) {
        if (s.empty())
            return std::nullopt;
        return day_from_seconds(to_int(s, name));
    }

    std::vector<std::string> items(const std::string& s) {
        return s.empty() ? std::vector<std::string>{} : split(s, ',');
    }

    std::vector<Day> day_list(const std::string& s, const char* name) {
        std::vector<Day> out;
        for (auto& t : items(s))
            out.push_back(day_from_seconds(to_int(t, name)));
        return out;
    }

}