#ifndef SQLSMITH_OFFLINE_SELECT_HH
#define SQLSMITH_OFFLINE_SELECT_HH

#include <iosfwd>

namespace offline_select {
bool requested(int argc, char *argv[]);
int run(int argc, char *argv[], std::ostream &output, std::ostream &error);
}

#endif
