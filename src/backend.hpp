// Agy-Rays Decompiler - query backend
// Runs the Antigravity CLI ("agy", headless stream-json mode) as a child
// process with the decompiler system prompt (in an agent file of its own) and
// schema, and extracts the validated answer.
#pragma once

#include "common.hpp"
#include "json.hpp"
#include "process.hpp"

#include <atomic>
#include <thread>

namespace agyrays
{

//------------------------------------------------------------------------------
// one query to the model running in a background thread
//------------------------------------------------------------------------------
struct job_t
{
  // input
  std::string model;
  std::string effort;         // "" = not passed (the CLI default)
  std::string agy_path;
  bool keep_conversation = false;
  int timeout = 0;
  std::string prompt;
  // "" = the decompiler ones; the diff of two versions has its own (pair.cpp)
  std::string system_prompt;
  std::string schema;

  // output, written by the worker thread before 'done' is set
  bool ok = false;            // the process ran
  int exit_code = 0;
  std::string response;       // stdout (NDJSON events)
  std::string errout;         // stderr
  std::string error;
  std::string conversation_id;  // of the Antigravity conversation ("" if none was seen)
  std::string cleanup_error;    // deleting that conversation failed (verbose log only)
  std::atomic<bool> done{ false };

  process_run_t proc;
  std::thread thread;
};

// worker thread body: run the query, then set 'done'
void run_job(job_t *job);

// thread-safe: abort the query in flight
void cancel_job(job_t *job);

// what one query used, as reported by the CLI (the queries count against the
// Antigravity plan quota: there is no cost)
struct usage_t
{
  std::string model_id;       // the model that answered ("" if not reported)
  int64 input_tokens = 0;     // including the cache reads
  int64 output_tokens = 0;    // including the thinking
  int64 thinking_tokens = 0;

  void add(const usage_t &u);
};

// "12345 input / 678 output tokens (456 thinking)"
std::string usage_str(int64 input_tokens, int64 output_tokens, int64 thinking_tokens);

// Main thread, once 'done' is set and job.ok is true: the model's answer as a
// JSON object. On failure fills *err with a readable message. *usage, if
// given, is filled whenever the CLI output could be parsed.
bool extract_result(const job_t &job, json_t *out, std::string *err, usage_t *usage = nullptr);

//------------------------------------------------------------------------------
// the decoded answer
//------------------------------------------------------------------------------
struct uncertain_t
{
  std::string address;
  std::string reason;
};

struct need_more_t
{
  std::string what;           // function, data or struct
  std::string target;         // an address or a name
  std::string reason;
};

struct decomp_result_t
{
  std::string summary;          // header comment, plain text
  std::string prototype;
  std::string code;
  std::vector<uncertain_t> uncertain;
  std::vector<need_more_t> need_more;
};

bool decode_result(const json_t &j, decomp_result_t *out, std::string *err);

} // namespace agyrays
