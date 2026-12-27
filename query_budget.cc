/// @file
/// @brief Per-statement generation complexity budget.

#include "query_budget.hh"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iomanip>
#include <sstream>

namespace query_budget {

namespace {

config cfg;
int relations = 0;
int from_items = 0;
int select_items = 0;

std::uint64_t accepted = 0;
std::uint64_t over_limit = 0;
std::uint64_t retries = 0;
std::uint64_t max_bytes = 0;
long double sum_bytes = 0.0L;

std::string number_json(std::uint64_t value)
{
  return std::to_string(value);
}

} // namespace

void set_config(const config &c)
{
  cfg = c;
  if (cfg.max_sql_bytes <= 0)
    cfg.enabled = false;
  if (cfg.max_relations < 1)
    cfg.max_relations = 1;
  if (cfg.max_from_items < 1)
    cfg.max_from_items = 1;
  if (cfg.max_select_items < 1)
    cfg.max_select_items = 1;
  if (cfg.max_srf_rows < 1)
    cfg.max_srf_rows = 1;
}

const config &get_config()
{
  return cfg;
}

void begin_statement()
{
  relations = 0;
  from_items = 0;
  select_items = 0;
}

void reset_run_stats()
{
  accepted = 0;
  over_limit = 0;
  retries = 0;
  max_bytes = 0;
  sum_bytes = 0.0L;
}

bool enabled()
{
  return cfg.enabled;
}

int max_relations()
{
  return cfg.max_relations;
}

int max_from_items()
{
  return cfg.max_from_items;
}

int max_select_items()
{
  return cfg.max_select_items;
}

int max_srf_rows()
{
  return cfg.max_srf_rows;
}

int max_sql_bytes()
{
  return cfg.max_sql_bytes;
}

int relations_used()
{
  return relations;
}

int from_items_used()
{
  return from_items;
}

bool can_add_relation(int reserve)
{
  if (!cfg.enabled)
    return true;
  return relations + reserve <= cfg.max_relations;
}

void note_relation()
{
  ++relations;
}

bool consume_from_item()
{
  if (!cfg.enabled)
    return true;
  if (from_items >= cfg.max_from_items)
    return false;
  ++from_items;
  return true;
}

bool consume_select_item()
{
  if (!cfg.enabled)
    return true;
  if (select_items >= cfg.max_select_items)
    return false;
  ++select_items;
  return true;
}

void note_accepted_size(std::size_t bytes)
{
  ++accepted;
  if (bytes > max_bytes)
    max_bytes = bytes;
  sum_bytes += static_cast<long double>(bytes);
}

void note_over_limit()
{
  ++over_limit;
}

void note_retry()
{
  ++retries;
}

std::uint64_t accepted_statements()
{
  return accepted;
}

std::uint64_t over_limit_rejections()
{
  return over_limit;
}

std::uint64_t budget_retries()
{
  return retries;
}

std::uint64_t max_observed_bytes()
{
  return max_bytes;
}

double average_bytes()
{
  return accepted ? static_cast<double>(sum_bytes / accepted) : 0.0;
}

bool parse_limit(const std::string &text, int minimum, int maximum,
                 int &out, std::string &error)
{
  if (text.empty()) {
    error = "empty integer value";
    return false;
  }
  char *end = nullptr;
  long value = std::strtol(text.c_str(), &end, 10);
  if (!end || *end != '\0') {
    error = "not an integer: '" + text + "'";
    return false;
  }
  if (value < minimum || value > maximum) {
    std::ostringstream msg;
    msg << "value " << value << " out of range [" << minimum << ", "
        << maximum << "]";
    error = msg.str();
    return false;
  }
  out = static_cast<int>(value);
  return true;
}

std::string stats_json()
{
  std::ostringstream out;
  out << std::fixed << std::setprecision(3);
  out << "\"enabled\": " << (cfg.enabled ? "true" : "false")
      << ", \"max_sql_bytes\": " << cfg.max_sql_bytes
      << ", \"max_relations\": " << cfg.max_relations
      << ", \"max_from_items\": " << cfg.max_from_items
      << ", \"max_select_items\": " << cfg.max_select_items
      << ", \"max_srf_rows\": " << cfg.max_srf_rows
      << ", \"accepted_statements\": " << number_json(accepted)
      << ", \"over_limit_rejections\": " << number_json(over_limit)
      << ", \"generation_retries\": " << number_json(retries)
      << ", \"max_observed_bytes\": " << number_json(max_bytes)
      << ", \"average_bytes\": " << average_bytes();
  return out.str();
}

} // namespace query_budget