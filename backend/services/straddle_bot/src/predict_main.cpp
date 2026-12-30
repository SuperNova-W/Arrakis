#include "arrakis/straddle/model.hpp"

#include <cmath>
#include <exception>
#include <fstream>
#include <iomanip>
#include <iostream>

// straddle-predict MODEL_DIR INPUTS.csv FORECASTS.csv
int main(int argc, char** argv) {
    using namespace arrakis::straddle;
    if (argc != 4) {
        std::cerr << "usage: straddle-predict MODEL_DIR INPUTS.csv FORECASTS.csv\n";
        return 2;
    }
    try {
        const Model model(argv[1]);
        std::ofstream out(argv[3], std::ios::trunc);
        out << "symbol,report_date,as_of,entry_date,exit_date,expiry,predicted_ratio,model_id\n" << std::setprecision(12);
        std::size_t count = 0;
        for (const auto& row : read_inputs(argv[2], model.required_inputs())) {
            const auto p = model.predict(row.inputs);
            if (!std::isfinite(p.predicted_ratio)) throw std::runtime_error("no finite prediction for " + row.forecast.symbol);
            const auto& f = row.forecast;
            out << f.symbol << ',' << f.report_date << ',' << f.as_of << ',' << f.entry_date << ',' << f.exit_date << ',' << f.expiry << ','
                << p.predicted_ratio << ',' << model.id() << '\n';
            ++count;
        }
        if (!out.flush()) throw std::runtime_error("cannot write forecasts");
        std::cout << "forecasts=" << count << " model=" << model.id() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "straddle-predict: " << error.what() << '\n';
        return 1;
    }
}
