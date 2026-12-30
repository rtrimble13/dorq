#pragma once

#include <array>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include "config/model.hpp"

namespace dorq {

// DE-32: the class prior on volatility, fitted to the series' own (no label plays a
// part): [price.model]'s table by price level, with its factor for thin names, and each
// [price.classes] class's own, pooled toward that table.

// One series as the fit sees it.
struct SeriesVolatility {
  std::string price_class;  // its name (price_class_name)
  std::size_t level = 0;    // of [price.model] class_volatility
  bool thin = false;
  double leverage = 1.0;    // its size
  double volatility = 0.0;  // the series' own, a day
  bool test = false;        // held out
};

// The least returns a series needs for its own volatility to count.
inline constexpr std::size_t kMinVolatilityReturns = 60;
// The least series a class needs for a volatility of its own.
inline constexpr std::size_t kMinClassSeries = 3;
// The least held-out series that can speak against a fit.
inline constexpr std::size_t kMinHeldOutSeries = 10;

struct ClassVolatility {
  std::size_t series = 0;  // that the fit learned from
  double volatility = 0.0;
};

struct VolatilityFit {
  std::size_t series = 0;  // training
  std::size_t test_series = 0;
  std::array<double, 4> levels{};  // [price.model] class_volatility
  double thin = 0.0;               // ... and thin_volatility
  std::map<std::string, ClassVolatility> classes;
  // The held-out series' root mean square error in log volatility: from the table as
  // configured, as fitted, and from the classes.
  double error_before = 0.0;
  double error_table = 0.0;
  double error_classes = 0.0;
  // What stands: what does no worse on the held-out series than the one before it, or
  // either where too few are held out.
  bool table_kept = false;
  bool classes_kept = false;
};

[[nodiscard]] VolatilityFit fit_volatility(const std::vector<SeriesVolatility>& series,
                                           const PriceModel& configured);

}  // namespace dorq
