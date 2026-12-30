#include "calibrate/classes.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace dorq {

namespace {

// How far, on the log scale, a level of the table may sit from its configured value (a
// normal's sd), and the spread of series about their class it is weighed against until
// the fit has measured it.
constexpr double kTableSpread = 0.5;
constexpr double kFirstSpread = 0.4;
constexpr double kLeastSpread = 0.1;

struct Table {
  std::array<double, 4> level{};  // logs
  double thin = 0.0;

  [[nodiscard]] double at(const SeriesVolatility& s) const {
    return level.at(s.level) + (s.thin ? thin : 0.0) + std::log(s.leverage);
  }
};

Table table_of(const PriceModel& model) {
  Table t;
  std::transform(model.class_volatility.begin(), model.class_volatility.end(), t.level.begin(),
                 [](double v) { return std::log(v); });
  t.thin = std::log(model.thin_volatility);
  return t;
}

// The mean of n residuals of sum `sum`, shrunk to zero by the prior's precision against
// theirs.
double shrunk(double sum, std::size_t n, double spread, double prior_spread) {
  const double precision = static_cast<double>(n) / (spread * spread);
  return precision / (precision + 1.0 / (prior_spread * prior_spread)) *
         (n > 0 ? sum / static_cast<double>(n) : 0.0);
}

// Ridge regression of the log volatilities on the table's five terms, about `configured`,
// one term at a time.
Table fit_table(const std::vector<const SeriesVolatility*>& train, const Table& configured) {
  constexpr int kRounds = 30;
  Table t = configured;
  double spread = kFirstSpread;
  for (int round = 0; round < kRounds; ++round) {
    for (std::size_t k = 0; k <= t.level.size(); ++k) {
      const bool thin = k == t.level.size();
      double& term = thin ? t.thin : t.level.at(k);
      const double centre = thin ? configured.thin : configured.level.at(k);
      double sum = 0.0;
      std::size_t n = 0;
      for (const SeriesVolatility* s : train) {
        if (thin ? s->thin : s->level == k) {
          sum += std::log(s->volatility) - (t.at(*s) - term) - centre;
          ++n;
        }
      }
      term = centre + shrunk(sum, n, spread, kTableSpread);
    }
    double squares = 0.0;
    for (const SeriesVolatility* s : train) {
      squares += std::pow(std::log(s->volatility) - t.at(*s), 2.0);
    }
    spread = std::max(kLeastSpread, std::sqrt(squares / static_cast<double>(train.size())));
  }
  return t;
}

struct Residuals {
  std::size_t n = 0;
  double sum = 0.0;
  double squares = 0.0;
};

// Each class's mean distance from the table, shrunk to zero: an empirical Bayes
// estimate, with the classes' own spread by the method of moments (DerSimonian and
// Laird's).
std::map<std::string, double> class_effects(const std::map<std::string, Residuals>& classes) {
  double within = 0.0;
  std::size_t series = 0;
  for (const auto& [name, r] : classes) {
    within += r.squares - r.sum * r.sum / static_cast<double>(r.n);
    series += r.n;
  }
  const double variance =
      std::max(kLeastSpread * kLeastSpread,
               series > classes.size() ? within / static_cast<double>(series - classes.size())
                                       : kFirstSpread * kFirstSpread);
  // The table is the classes' centre, so their squares about zero, less what the
  // sampling of each mean explains, measure how far classes lie from it.
  double between = 0.0;
  double weights = 0.0;
  for (const auto& [name, r] : classes) {
    const auto n = static_cast<double>(r.n);
    const double mean = r.sum / n;
    between += n * (mean * mean - variance / n);
    weights += n;
  }
  between = weights > 0.0 ? std::max(0.0, between / weights) : 0.0;
  std::map<std::string, double> out;
  for (const auto& [name, r] : classes) {
    if (r.n >= kMinClassSeries && between > 0.0) {
      out[name] = shrunk(r.sum, r.n, std::sqrt(variance), std::sqrt(between));
    }
  }
  return out;
}

}  // namespace

VolatilityFit fit_volatility(const std::vector<SeriesVolatility>& series,
                             const PriceModel& configured) {
  VolatilityFit fit;
  fit.levels = configured.class_volatility;
  fit.thin = configured.thin_volatility;
  std::vector<const SeriesVolatility*> train;
  std::vector<const SeriesVolatility*> test;
  for (const SeriesVolatility& s : series) {
    (s.test ? test : train).push_back(&s);
  }
  fit.series = train.size();
  fit.test_series = test.size();
  if (train.empty()) {
    return fit;
  }
  const Table before = table_of(configured);
  Table table = fit_table(train, before);
  const auto error = [&test](const auto& predict) {
    double squares = 0.0;
    for (const SeriesVolatility* s : test) {
      squares += std::pow(std::log(s->volatility) - predict(*s), 2.0);
    }
    return test.empty() ? 0.0 : std::sqrt(squares / static_cast<double>(test.size()));
  };
  const bool checked = test.size() >= kMinHeldOutSeries;
  fit.error_before = error([&](const SeriesVolatility& s) { return before.at(s); });
  fit.error_table = error([&](const SeriesVolatility& s) { return table.at(s); });
  fit.table_kept = !checked || fit.error_table <= fit.error_before;
  if (fit.table_kept) {
    std::transform(table.level.begin(), table.level.end(), fit.levels.begin(),
                   [](double v) { return std::exp(v); });
    fit.thin = std::exp(table.thin);
  } else {
    table = before;
  }

  std::map<std::string, Residuals> residuals;
  std::map<std::string, double> centre;  // the table's own value, over the class's series
  for (const SeriesVolatility* s : train) {
    const double x = std::log(s->volatility) - table.at(*s);
    Residuals& r = residuals[s->price_class];
    ++r.n;
    r.sum += x;
    r.squares += x * x;
    centre[s->price_class] += table.at(*s);
  }
  std::map<std::string, double> effects = class_effects(residuals);
  for (auto& [name, effect] : effects) {
    const std::size_t n = residuals.at(name).n;
    effect += centre.at(name) / static_cast<double>(n);
    fit.classes[name] = {.series = n, .volatility = std::exp(effect)};
  }
  fit.error_classes = error([&](const SeriesVolatility& s) {
    const auto it = effects.find(s.price_class);
    return it != effects.end() ? it->second : table.at(s);
  });
  fit.classes_kept = !fit.classes.empty() &&
                     (!checked || fit.error_classes <= (fit.table_kept ? fit.error_table
                                                                       : fit.error_before));
  return fit;
}

}  // namespace dorq
