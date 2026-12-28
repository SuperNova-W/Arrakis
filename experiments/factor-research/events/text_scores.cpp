#include "text_scores.hpp"

#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace factor_events {

std::vector<TextScore> read_text_scores(const std::filesystem::path& csv) {
    std::ifstream in(csv);
    if (!in) throw std::runtime_error("missing " + csv.string() + "; run score_text.sh first");
    std::string line;
    std::getline(in, line);
    if (line != "release_date,document_type,tone,changed_word_share,sentences,file") {
        throw std::runtime_error("unexpected header in " + csv.string());
    }
    std::vector<TextScore> out;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::vector<std::string> fields;
        std::stringstream row(line);
        std::string field;
        while (std::getline(row, field, ',')) fields.push_back(field);
        if (fields.size() != 6) throw std::runtime_error("bad row in " + csv.string() + ": " + line);
        TextScore score;
        score.release = parse_iso(fields[0]);
        score.type = fields[1];
        score.tone = std::stod(fields[2]);
        if (!fields[3].empty()) score.changed_share = std::stod(fields[3]);
        score.sentences = std::stoul(fields[4]);
        score.file = fields[5];
        out.push_back(score);
    }
    return out;
}

void write_text_scores(const std::filesystem::path& csv, const std::vector<TextScore>& rows) {
    const auto temporary = std::filesystem::path(csv.string() + ".tmp");
    {
        std::ofstream out(temporary);
        out << "release_date,document_type,tone,changed_word_share,sentences,file\n";
        out << std::setprecision(12);
        for (const auto& row : rows) {
            out << iso(row.release) << ',' << row.type << ',' << row.tone << ',';
            if (row.changed_share) out << *row.changed_share;
            out << ',' << row.sentences << ',' << row.file << '\n';
        }
        if (!out) throw std::runtime_error("write failed: " + temporary.string());
    }
    std::filesystem::rename(temporary, csv);
}

}  // namespace factor_events
