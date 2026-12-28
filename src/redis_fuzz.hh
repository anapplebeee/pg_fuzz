/// @file
/// @brief Redis backend entry point and random fuzzing runner.

#ifndef REDIS_FUZZ_HH
#define REDIS_FUZZ_HH

#include <map>
#include <string>

namespace redis {

/// True when CLI options select the Redis backend (explicit --generator=redis,
/// a redis:// target, or a Redis-only option).
bool is_redis_invocation(const std::map<std::string, std::string> &options);

/// Run the Redis backend and return process exit code.
int run_redis_fuzz(const std::map<std::string, std::string> &options);

} // namespace redis

#endif