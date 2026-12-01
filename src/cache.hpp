// Agy-Rays Decompiler - results cached in the database
// A netnode ("$ agyrays") with one blob per function, keyed by the start
// address of the function, holding a JSON object. The hash of the function
// bytes decides if a result is still valid; the hash of the callee names only
// marks it stale.
#pragma once

#include "common.hpp"
#include "backend.hpp"

namespace agyrays
{

struct cache_entry_t
{
  std::string bytes_hash;
  std::string names_hash;
  std::string model;                    // as asked
  std::string model_id;                 // the model that answered ("" if unknown)
  std::string effort;                   // "" = the CLI default
  std::string date;
  int64 input_tokens = 0;               // all rounds
  int64 output_tokens = 0;
  int64 thinking_tokens = 0;
  std::string summary;
  std::string prototype;
  std::string code;
  std::vector<uncertain_t> uncertain;
  std::vector<std::string> warnings;    // validation
  std::vector<std::string> missing;     // need_more left unanswered
  int rounds = 0;                       // need_more rounds served
};

enum cache_state_t
{
  CS_NONE,          // nothing cached (or the bytes changed: dropped)
  CS_VALID,
  CS_STALE,         // the callee names changed
};

// "gemini-4-neon, effort medium" ("model -> answering model" when they differ)
std::string model_used_str(const cache_entry_t &e);

// the cached result of the function starting at 'func_ea'
cache_state_t cache_load(ea_t func_ea, cache_entry_t *out);
void cache_save(ea_t func_ea, const cache_entry_t &e);
void cache_delete(ea_t func_ea);

// hashes of the current state of the function
std::string func_bytes_hash(ea_t func_ea);
std::string func_names_hash(ea_t func_ea);

} // namespace agyrays
