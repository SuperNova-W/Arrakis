#include "evaluate.hpp"

#include <cmath>
#include <map>

#include "common.hpp"

namespace round2 {

Evaluation evaluate(const Dataset& data, const std::vector<YearResult>& years, const Keep& keep) {
  struct Cell {
    std::vector<double> y, p, score, target;
  };
  std::map<int, std::size_t> month_index;
  std::map<std::pair<int, std::size_t>, Cell> cells;
  std::vector<factor::Obs> base, model;
  Evaluation out;
  for (const auto& year : years) {
    for (const Forecast& f : year.forecasts) {
      const Row& row = data.rows[f.row];
      if (!keep(row)) continue;
      const std::chrono::year_month_day ymd{row.date};
      const int key = int(ymd.year()) * 12 + static_cast<int>(unsigned(ymd.month()));
      const std::size_t month = month_index.try_emplace(key, month_index.size()).first->second;
      base.push_back({month, row.up ? 1.0 : 0.0, f.base});
      model.push_back({month, row.up ? 1.0 : 0.0, f.model});
      Cell& cell = cells[{year.year, row.asset}];
      cell.y.push_back(row.up ? 1.0 : 0.0);
      cell.p.push_back(f.model);
      cell.score.push_back(f.score);
      cell.target.push_back(row.target);
      out.base_hits += (f.base > 0.5) == row.up;
      out.model_hits += (f.model > 0.5) == row.up;
    }
  }
  factor::require(!base.empty(), "nothing to evaluate");
  out.rows = base.size();
  out.months = month_index.size();
  const auto n = static_cast<double>(out.rows);
  out.base_hits /= n;
  out.model_hits /= n;
  const auto base_series = factor::summarize(base, out.months, true);
  const auto model_series = factor::summarize(model, out.months, true);
  const std::vector<double> ones(out.months, 1.0);
  out.base_loss = factor::pooled_loss(base_series, ones);
  out.model_loss = factor::pooled_loss(model_series, ones);
  out.gain = factor::paired_bootstrap(base_series, model_series, 5000, 20261227).loss_improvement;

  double auc = 0, xy = 0, xx = 0, yy = 0;
  for (const auto& [key, cell] : cells) {
    const auto size = static_cast<double>(cell.y.size());
    auc += factor::auc(cell.y, cell.p) * size / n;
    double mx = 0, my = 0;
    for (std::size_t i = 0; i < cell.y.size(); ++i) {
      mx += cell.score[i] / size;
      my += cell.target[i] / size;
    }
    for (std::size_t i = 0; i < cell.y.size(); ++i) {
      xy += (cell.score[i] - mx) * (cell.target[i] - my);
      xx += (cell.score[i] - mx) * (cell.score[i] - mx);
      yy += (cell.target[i] - my) * (cell.target[i] - my);
    }
  }
  out.within_auc = auc;
  out.score_correlation = xx > 1e-12 && yy > 0 ? xy / std::sqrt(xx * yy) : 0;
  return out;
}

}  // namespace round2
