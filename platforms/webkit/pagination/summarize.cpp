#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Samples = std::vector<double>;

struct Cohort
{
    Samples open, crossing, backward, turn, cpu;
    double peakPss = 0;
};

std::map<std::string, std::string> fields(const std::string &line)
{
    std::map<std::string, std::string> result;
    for (size_t start = 0; start < line.size();) {
        const auto end = line.find(' ', start);
        const auto token = line.substr(start, end - start);
        const auto equals = token.find('=');
        if (equals != std::string::npos)
            result.emplace(token.substr(0, equals), token.substr(equals + 1));
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return result;
}

double percentile(Samples values, double fraction)
{
    if (values.empty())
        throw std::runtime_error("Empty cohort");
    std::sort(values.begin(), values.end());
    return values[static_cast<size_t>(std::ceil(values.size() * fraction)) - 1];
}

double median(Samples values)
{
    if (values.empty())
        throw std::runtime_error("Empty cohort");
    std::sort(values.begin(), values.end());
    return (values[(values.size() - 1) / 2] + values[values.size() / 2]) / 2;
}

void cell(const Samples &values)
{
    std::cout << '\t' << values.size() << '\t' << median(values) << '\t' << percentile(values, .95);
}
} // namespace

int main(int argc, char **argv)
{
    try {
        if (argc != 2)
            throw std::runtime_error("Pass the performance result directory");
        std::map<std::string, Cohort> cohorts;
        std::map<std::string, unsigned> sessions;
        // Frames are emitted in probe order: eight spine visits, three frames per visit.
        // First traversal visits 0..3; revisit visits 4..7 start at the final column.
        std::map<std::string, std::map<std::string, std::vector<std::string>>> geometry;
        for (const auto &entry : std::filesystem::directory_iterator(argv[1])) {
            if (entry.path().extension() != ".log")
                continue;
            const auto name = entry.path().stem().string();
            const auto pad = name.rfind("-pad");
            const auto trial = name.rfind('-', pad - 1);
            if (pad == std::string::npos || trial == std::string::npos)
                throw std::runtime_error("Unexpected log name: " + name);
            const auto key = name.substr(0, trial);
            const auto variant = key.rfind('-');
            const auto fixtureTrial = key.substr(0, variant) + name.substr(trial, pad - trial);
            auto &cohort = cohorts[key];
            ++sessions[key];
            std::vector<std::string> records;
            std::ifstream input(entry.path());
            unsigned frames = 0, summaries = 0;
            for (std::string line; std::getline(input, line);) {
                const auto data = fields(line);
                if (line.starts_with("cold-frame ")) {
                    const auto elapsed = std::stod(data.at("roundtrip_ms"));
                    if (frames == 0)
                        cohort.open.push_back(elapsed);
                    else if (frames % 3)
                        cohort.turn.push_back(elapsed);
                    else if (frames < 12)
                        cohort.crossing.push_back(elapsed);
                    else if (frames > 12)
                        cohort.backward.push_back(elapsed);
                    records.push_back(data.at("column") + ":" + data.at("columns") + ":"
                                      + data.at("fingerprint") + ":" + data.at("metadata"));
                    ++frames;
                } else if (line.starts_with("cold-summary ")) {
                    cohort.cpu.push_back(std::stod(data.at("child_cpu_ms")));
                    ++summaries;
                } else if (line.starts_with("sample "))
                    cohort.peakPss = std::max(cohort.peakPss, std::stod(data.at("pss_kib")) / 1024);
            }
            if (frames != 24 || summaries != 1)
                throw std::runtime_error("Incomplete session: " + name);
            geometry[fixtureTrial].emplace(key.substr(variant + 1), records);
        }
        if (cohorts.empty())
            throw std::runtime_error("No sessions");
        for (const auto &[session, variants] : geometry) {
            const auto &control = variants.at("control");
            for (const auto &[variant, records] : variants) {
                unsigned matched = 0;
                for (size_t i = 0; i < control.size(); ++i)
                    matched += control[i] == records[i];
                std::cerr << session << '\t' << variant << "\tmatching_frames=" << matched << "/"
                          << control.size() << '\n';
                if ((variant == "columns" || session.find("-flow-") != std::string::npos)
                    && matched != control.size())
                    throw std::runtime_error("Required frame/source parity mismatch: " + session);
            }
        }
        std::cout << "cohort\topen_n\topen_median_ms\topen_p95_ms"
                     "\tcross_n\tcross_median_ms\tcross_p95_ms"
                     "\tback_n\tback_median_ms\tback_p95_ms"
                     "\tturn_n\tturn_median_ms\tturn_p95_ms"
                     "\tcpu_n\tcpu_median_ms\tcpu_p95_ms\tpeak_pss_mib\n";
        for (const auto &[name, count] : sessions) {
            const auto fixture = name.substr(0, name.rfind('-'));
            if (count != 3 || sessions[fixture + "-control"] != 3
                || sessions[fixture + "-pages"] != 3 || sessions[fixture + "-columns"] != 3)
                throw std::runtime_error("Missing matched sessions: " + name);
        }
        for (const auto &[name, cohort] : cohorts) {
            std::cout << name;
            cell(cohort.open);
            cell(cohort.crossing);
            cell(cohort.backward);
            cell(cohort.turn);
            cell(cohort.cpu);
            std::cout << '\t' << cohort.peakPss << '\n';
        }
        std::cerr
                << "All sessions complete; native column fingerprints and page/source metadata match the control. See the per-variant match counts above.\n";
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
