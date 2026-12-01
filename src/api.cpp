// Agy-Rays Decompiler - C API for other plugins (Diaphora-ng)
// Found at run time with GetProcAddress: no link time dependency. Request and
// response are UTF-8 JSON, so no C++ structure crosses the DLL boundary; new
// optional fields keep the version.
#include "pair.hpp"

#include <stdlib.h>
#include <string.h>

#define AGYRAYS_API_VERSION 1

extern "C" __declspec(dllexport) int agyrays_api_version(void)
{
  return AGYRAYS_API_VERSION;
}

// Main thread only. Shows the wait box (with Cancel) while the model works.
// The result is always a JSON object; release it with agyrays_free().
extern "C" __declspec(dllexport) char *agyrays_diff_functions(const char *request_json)
{
  std::string out = agyrays::diff_functions(request_json != nullptr ? request_json : "");
  char *p = (char *)malloc(out.size() + 1);
  if ( p != nullptr )
    memcpy(p, out.c_str(), out.size() + 1);
  return p;
}

extern "C" __declspec(dllexport) void agyrays_free(char *p)
{
  free(p);
}
