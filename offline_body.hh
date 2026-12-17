#ifndef SQLSMITH_OFFLINE_BODY_HH
#define SQLSMITH_OFFLINE_BODY_HH
#include <cstdint>
#include <array>
#include <string>
#include <vector>
namespace offline_body {
struct body_case {
  std::string family, shape, text;
  unsigned variant;
  int model_local, expected_local;
};
using local_inputs = std::array<unsigned,4>;
local_inputs prepare_inputs();
unsigned family_count(bool breadth = false);
unsigned variant_count(bool breadth = false);
std::vector<body_case> build(bool all, std::uint32_t seed);
std::vector<body_case> build(bool all, std::uint32_t seed, const local_inputs &prepared, bool breadth = false);
}
#endif
