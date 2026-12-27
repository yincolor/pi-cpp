#pragma once

#include <cstdlib>

// Cross-platform environment helpers for C++ tests (setenv/unsetenv do not
// exist in MSVC's CRT; _putenv_s with an empty value removes a variable).
inline void testSetEnv(const char* name, const char* value, int = 1) {
#ifdef _WIN32
  _putenv_s(name, value ? value : "");
#else
  if (value) setenv(name, value, 1);
  else unsetenv(name);
#endif
}

inline void testUnsetEnv(const char* name) {
#ifdef _WIN32
  _putenv_s(name, "");
#else
  unsetenv(name);
#endif
}
