#pragma once

#include <cstdlib>
#include <iostream>

#define REQUIRE(expr)                                                            \
  do {                                                                           \
    if (!(expr)) {                                                               \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " #expr << "\n"; \
      std::exit(1);                                                              \
    }                                                                            \
  } while (false)
