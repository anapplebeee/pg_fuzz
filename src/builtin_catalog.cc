/// @file
/// @brief Built-in catalog inventory helpers and JSON serialization.

#include "builtin_catalog.hh"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <ostream>
#include <sstream>

namespace builtin_catalog {

namespace {

std::string lower_copy(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return s;
}

std::string json_escape(const std::string &text)
{
  std::ostringstream out;
  out << '"';
  for (unsigned char c : text) {
    switch (c) {
    case '"': out << "\\\""; break;
    case '\\': out << "\\\\"; break;
    case '\b': out << "\\b"; break;
    case '\f': out << "\\f"; break;
    case '\n': out << "\\n"; break;
    case '\r': out << "\\r"; break;
    case '\t': out << "\\t"; break;
    default:
      if (c < 0x20) {
        out << "\\u" << std::hex << std::setw(4) << std::setfill('0')
            << static_cast<int>(c) << std::dec;
      } else {
        out << static_cast<char>(c);
      }
    }
  }
  out << '"';
  return out.str();
}

} // namespace

void catalog::add(const target &t)
{
  target copy = t;
  if (copy.id.empty())
    copy.id = make_target_id(copy.target_kind, copy.schema, copy.package,
                             copy.name, copy.signature, copy.overload_index,
                             {});
  if (by_id.count(copy.id)) {
    std::string base = copy.id;
    int suffix = 2;
    while (by_id.count(base + "#" + std::to_string(suffix)))
      ++suffix;
    copy.id = base + "#" + std::to_string(suffix);
  }
  by_id[copy.id] = targets.size();
  targets.push_back(std::move(copy));
}

const target *catalog::find(const std::string &id) const
{
  auto it = by_id.find(id);
  if (it == by_id.end())
    return nullptr;
  return &targets[it->second];
}

const char *kind_name(kind k)
{
  switch (k) {
  case kind::scalar: return "function";
  case kind::aggregate: return "aggregate";
  case kind::window_function: return "window_function";
  case kind::set_returning: return "set_returning";
  case kind::package_function: return "package_function";
  case kind::package_procedure: return "package_procedure";
  case kind::standalone_procedure: return "standalone_procedure";
  }
  return "unknown";
}

const char *risk_name(risk r)
{
  switch (r) {
  case risk::pure: return "pure";
  case risk::session_state: return "session_state";
  case risk::transaction: return "transaction";
  case risk::resource: return "resource";
  case risk::unsupported: return "unsupported";
  case risk::needs_review: return "needs_review";
  }
  return "unknown";
}

kind kind_from_name(const std::string &name)
{
  std::string n = lower_copy(name);
  if (n == "aggregate") return kind::aggregate;
  if (n == "window_function") return kind::window_function;
  if (n == "set_returning") return kind::set_returning;
  if (n == "package_function") return kind::package_function;
  if (n == "package_procedure") return kind::package_procedure;
  if (n == "standalone_procedure") return kind::standalone_procedure;
  return kind::scalar;
}

risk risk_from_name(const std::string &name)
{
  std::string n = lower_copy(name);
  if (n == "session_state") return risk::session_state;
  if (n == "transaction") return risk::transaction;
  if (n == "resource") return risk::resource;
  if (n == "unsupported") return risk::unsupported;
  if (n == "needs_review") return risk::needs_review;
  return risk::pure;
}

std::string make_signature(const std::string &name,
                           const std::vector<std::string> &arg_types)
{
  std::string sig = name + "(";
  for (size_t i = 0; i < arg_types.size(); ++i) {
    if (i)
      sig += ",";
    sig += arg_types[i];
  }
  sig += ")";
  return sig;
}

std::string make_target_id(kind k, const std::string &schema,
                           const std::string &package,
                           const std::string &name,
                           const std::string &signature,
                           int /*overload_index*/,
                           const std::vector<std::string> & /*arg_types*/)
{
  const char *prefix = "fn";
  switch (k) {
  case kind::scalar: prefix = "fn"; break;
  case kind::aggregate: prefix = "agg"; break;
  case kind::window_function: prefix = "win"; break;
  case kind::set_returning: prefix = "set"; break;
  case kind::package_function: prefix = "pkgfn"; break;
  case kind::package_procedure: prefix = "pkgproc"; break;
  case kind::standalone_procedure: prefix = "proc"; break;
  }
  std::string sig = signature;
  if (sig.empty())
    sig = name + "()";
  std::string qual;
  if (!schema.empty())
    qual += schema + ".";
  if (!package.empty())
    qual += package + ".";
  return std::string(prefix) + ":" + qual + sig;
}

risk classify_package_member(const std::string &package_lower,
                             const std::string &member_lower)
{
  if (package_lower == "dbms_transaction")
    return risk::transaction;
  if (package_lower == "dbms_output" ||
      package_lower == "dbms_session" ||
      package_lower == "dbms_lock")
    return risk::session_state;
  if (package_lower == "dbms_random") {
    if (member_lower == "initialize" || member_lower == "seed" ||
        member_lower == "terminate")
      return risk::session_state;
    return risk::pure;
  }
  if (package_lower == "dbms_scheduler") {
    if (member_lower == "evaluate_calendar_string")
      return risk::pure;
    return risk::resource;
  }
  if (package_lower == "utl_file")
    return risk::resource;
  if (package_lower == "dbms_utility" ||
      package_lower == "utl_encode" ||
      package_lower == "utl_match" ||
      package_lower == "utl_raw" ||
      package_lower == "utl_url")
    return risk::pure;
  return risk::needs_review;
}

bool package_type_supported(const std::string &canonical_type_name)
{
  std::string t = lower_copy(canonical_type_name);
  while (t.size() >= 2 && t.compare(t.size() - 2, 2, "[]") == 0)
    t = t.substr(0, t.size() - 2);
  static const char *allowed[] = {
    "int2", "int4", "int8", "float4", "float8", "numeric",
    "varchar", "text", "bool", "date", "time", "timestamp",
    "timestamptz", "timetz", "interval", "raw", "bytea", "blob",
    "utl_file.file_type"
  };
  for (const char *a : allowed)
    if (t == a)
      return true;
  return false;
}

void write_inventory_json(std::ostream &out, const catalog &cat,
                          const std::string &dialect,
                          const std::string &server_version,
                          const std::string &compatible_mode)
{
  out << "{\n";
  out << "  \"format\": \"sqlsmith-builtin-inventory-v1\",\n";
  out << "  \"dialect\": " << json_escape(dialect) << ",\n";
  out << "  \"server_version\": " << json_escape(server_version) << ",\n";
  out << "  \"compatible_mode\": " << json_escape(compatible_mode) << ",\n";
  out << "  \"has_sys_package_table\": "
      << (cat.has_sys_package_table ? "true" : "false") << ",\n";
  out << "  \"sys_packages_loaded\": "
      << (cat.sys_packages_loaded ? "true" : "false") << ",\n";
  out << "  \"targets\": [\n";
  for (size_t i = 0; i < cat.targets.size(); ++i) {
    const target &t = cat.targets[i];
    out << "    {\"id\": " << json_escape(t.id)
        << ", \"kind\": " << json_escape(kind_name(t.target_kind))
        << ", \"schema\": " << json_escape(t.schema)
        << ", \"package\": " << json_escape(t.package)
        << ", \"name\": " << json_escape(t.name)
        << ", \"signature\": " << json_escape(t.signature)
        << ", \"restype\": " << json_escape(t.restype)
        << ", \"risk\": " << json_escape(risk_name(t.risk_class))
        << ", \"targetable\": " << (t.targetable ? "true" : "false")
        << ", \"deterministic\": " << (t.deterministic ? "true" : "false")
        << ", \"filter_reason\": " << json_escape(t.filter_reason)
        << ", \"overload_index\": " << t.overload_index
        << ", \"family\": " << json_escape(t.family)
        << ", \"params\": [";
    for (size_t j = 0; j < t.params.size(); ++j) {
      const param &p = t.params[j];
      if (j)
        out << ", ";
      out << "{\"name\": " << json_escape(p.name)
          << ", \"type\": " << json_escape(p.type_name)
          << ", \"direction\": " << json_escape(p.direction)
          << ", \"has_default\": " << (p.has_default ? "true" : "false")
          << "}";
    }
    out << "]}" << (i + 1 == cat.targets.size() ? "\n" : ",\n");
  }
  out << "  ]\n}\n";
}

} // namespace builtin_catalog