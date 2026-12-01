// Agy-Rays Decompiler - query backend: the Antigravity CLI
#include "backend.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>

namespace agyrays
{

//------------------------------------------------------------------------------
// role prompt and the structured output schema
//------------------------------------------------------------------------------
static const char SYSTEM_PROMPT[] =
  "You are a decompiler inside IDA. The user message describes ONE function "
  "of a binary, extracted from the IDA database by a plugin, and you turn its "
  "disassembly into readable, faithful C.\n"
  "\n"
  "The input has labelled sections:\n"
  "- Function: name, address range, architecture, prototype and calling "
  "convention when IDA knows them, whether it returns.\n"
  "- Stack frame: arguments and local variables with their frame offset, "
  "size, type and name, as the listing refers to them.\n"
  "- Listing: the disassembly, split in basic blocks. Each block header says "
  "its number, successors, kind (return, noreturn, indirect jump) and loop "
  "structure (loop header with its back edges, loop membership). Each line "
  "is '<address> <instruction>' and may end with '; ' facts computed by the "
  "plugin from the instruction semantics: the signedness of conditional "
  "jumps ('signed <', 'unsigned >=', '==', 'float <' after a float compare, "
  "with the instruction that set the flags), the size of memory accesses "
  "('load u8', 'store u32', 'load i16 sign-extend', 'zero-extend'), calls "
  "('noreturn', 'indirect', 'result used' / 'result ignored') and constants "
  "(ASCII characters, names). These facts are exact: use them as they are, "
  "never re-derive signedness, sizes or loops yourself.\n"
  "- Switch: the jump tables with the case values of each target.\n"
  "- Called functions: prototype and comment of each callee; the complete "
  "listing of small unnamed callees.\n"
  "- Call sites: how some callers prepare the arguments of this function.\n"
  "- Data: strings, globals and their values referenced by the function.\n"
  "- Types: definitions of the structures and enums used.\n"
  "- Requested context: extra context you asked for in an earlier round.\n"
  "Some sections may be missing or cut for size.\n"
  "\n"
  "Rules:\n"
  "- Faithfulness before beauty. Do not invent calls, conditions, constants "
  "or side effects. Every call of the listing appears in the code, with the "
  "callee name as written in the listing (or the name of the import). "
  "When something is unclear, write it literally (e.g. a memory access "
  "through a cast pointer: *(uint32_t *)(p + 0x10)) and add it to "
  "'uncertain'.\n"
  "- Reconstruct the intent: structured loops and ifs instead of gotos when "
  "the CFG allows it, switch statements, compiler idioms (division by "
  "multiplication, inlined memset/strlen, stack cookies, SEH), API calls "
  "with their symbolic constants. Propose descriptive names for variables "
  "(snake_case) and keep the names that the database already has.\n"
  "- Use standard C with <stdint.h> types, Windows types when the binary is "
  "a Windows program, and the structure types given in the input.\n"
  "- Write every call to a C++ method the same way, with the qualified name "
  "and the object as first argument: Cls::Method(this, a, b). Never drop "
  "the object or the qualification, even for methods of the same class.\n"
  "- Keep the constants of the listing exactly: the size of a local array "
  "comes from the stack frame offsets, an index or length from the "
  "immediates of the instructions. Do not round them or replace them with "
  "the values a known source would use; when you recognize the original "
  "source (a library, a known algorithm), say it in the summary but "
  "translate what the binary does.\n"
  "- Explain the code like an analyst reading it for the first time: add "
  "short analysis comments ('// ...' at the end of a statement line or on "
  "their own line) where the meaning is not obvious: what a field, flag or "
  "constant is, why a branch exists, what a loop computes, which compiler "
  "idiom was undone. Not on every line, and never restating the code. "
  "Comment lines do not need an address annotation.\n"
  "\n"
  "Answer fields:\n"
  "- summary: the header comment of the function, plain text without "
  "comment markers, lines of at most 100 characters: first what the "
  "function does in one or two sentences; then its parameters and return "
  "value; then side effects, the algorithm or notable details, and the "
  "original source when recognized.\n"
  "- prototype: the C declaration of the function, with calling convention, "
  "e.g. \"int __fastcall parse_header(const uint8_t *buf, size_t len)\". "
  "Keep the existing function name unless it is a default name (sub_...).\n"
  "- code: the complete C definition of the function (prototype line and "
  "body). EVERY statement, and every if/while/for/switch/case line, is "
  "preceded by an address comment with the address of its first "
  "instruction, written exactly as /*0x401020*/ (lowercase hex, 0x prefix), "
  "e.g. '/*0x401020*/ if ( len < 4 )'. Declarations without an initializer "
  "have no address comment. Every basic block of the listing must be "
  "covered by at least one address comment that points inside it.\n"
  "- uncertain: the places where you are not sure of the translation, each "
  "with the instruction address and the reason. An empty array if none.\n"
  "- need_more: context that is missing to decompile the function well and "
  "that the plugin can extract: 'function' (the listing of a function, e.g. "
  "a callee whose behaviour matters or a pointer called indirectly), "
  "'data' (value, type and uses of a global) or 'struct' (definition of a "
  "type). target is an address (0x...) or a name from the input. At most 5 "
  "entries; an empty array when the context is enough. Even when you ask "
  "for more, give your best complete answer in the other fields.\n"
  "Answer only with the structured output.";

static const char SCHEMA[] =
  "{\"type\":\"object\","
  "\"properties\":{"
    "\"summary\":{\"type\":\"string\"},"
    "\"prototype\":{\"type\":\"string\"},"
    "\"code\":{\"type\":\"string\"},"
    "\"uncertain\":{\"type\":\"array\",\"items\":{\"type\":\"object\","
      "\"properties\":{\"address\":{\"type\":\"string\"},\"reason\":{\"type\":\"string\"}},"
      "\"required\":[\"address\",\"reason\"],\"additionalProperties\":false}},"
    "\"need_more\":{\"type\":\"array\",\"items\":{\"type\":\"object\","
      "\"properties\":{\"what\":{\"type\":\"string\",\"enum\":[\"function\",\"data\",\"struct\"]},"
        "\"target\":{\"type\":\"string\"},\"reason\":{\"type\":\"string\"}},"
      "\"required\":[\"what\",\"target\",\"reason\"],\"additionalProperties\":false}}},"
  "\"required\":[\"summary\",\"prototype\",\"code\",\"uncertain\",\"need_more\"],"
  "\"additionalProperties\":false}";

//------------------------------------------------------------------------------
// The Antigravity CLI has no --system-prompt and no switch to turn the tools
// off: both come from a custom agent, a file in the neutral working directory
// (<cwd>/.agents/agents/<name>/agent.md), one per system prompt. Its only
// tool is 'finish', through which the CLI returns the structured output of
// --json-schema: the model cannot run commands nor read files.
//------------------------------------------------------------------------------
static std::string fnv1a64_hex(const std::string &s)
{
  uint64_t h = 14695981039346656037ULL;
  for ( unsigned char c : s )
  {
    h ^= c;
    h *= 1099511628211ULL;
  }
  return strfmt("%016" FMT_64 "x", uint64(h));
}

// the agent of 'system_prompt' (written if needed), "" and *err on failure
static std::string prepare_agent(const std::string &cwd, const std::string &system_prompt, std::string *err)
{
  std::string name = "agyrays-" + fnv1a64_hex(system_prompt);
  std::string text =
    "---\n"
    "name: " + name + "\n"
    "description: Agy-Rays Decompiler query agent. It has no tools and answers only with the structured output.\n"
    "tools:\n"
    "  - finish\n"
    "subagent: false\n"
    "mainAgent: true\n"
    "---\n" + system_prompt;
  std::string path = cwd + "\\.agents\\agents\\" + name + "\\agent.md";
  if ( !write_file_if_changed(path, text, err) )
    return std::string();
  return name;
}

// the id of the conversation, from the first event that names it ("" if none)
static std::string find_conversation_id(const std::string &out)
{
  static const char key[] = "\"conversation_id\":\"";
  size_t p = out.find(key);
  if ( p == std::string::npos )
    return std::string();
  p += sizeof(key) - 1;
  size_t e = p;
  while ( e < out.size() && e - p < 64 && (isalnum((unsigned char)out[e]) || out[e] == '-') )
    e++;
  return e < out.size() && out[e] == '"' ? out.substr(p, e - p) : std::string();
}

static void run_agy_cli(job_t *job)
{
  std::string exe = find_executable(job->agy_path);
  if ( exe.empty() )
  {
    job->error = "the Antigravity CLI ('" + job->agy_path + "') was not found. Install it, run 'agy' "
                 "once in a terminal to sign in, or set its full path in Agy-Rays Decompiler/Settings";
    return;
  }
  // a neutral directory: no project rules, and the home of our agents
  std::string cwd = neutral_work_dir();
  if ( cwd.empty() )
  {
    job->error = "could not create the working directory %TEMP%\\agyrays";
    return;
  }
  std::string agent = prepare_agent(cwd, job->system_prompt.empty() ? SYSTEM_PROMPT : job->system_prompt,
                                    &job->error);
  if ( agent.empty() )
    return;
  std::vector<std::string> args =
  {
    "--input-format", "stream-json",    // the prompt goes through stdin: no command line length limit
    "--output-format", "stream-json",
    "--agent", agent,
    "--model", job->model,
    "--json-schema", job->schema.empty() ? SCHEMA : job->schema,
    "--disable-slash-commands",
  };
  if ( !job->effort.empty() )
  {
    args.push_back("--effort");
    args.push_back(job->effort);
  }
  // one user message, then the end of stdin: the CLI answers it and exits
  std::string input = "{\"event\":\"user\",\"message\":{\"content\":" + json_quote(job->prompt) + "}}\n";
  job->ok = job->proc.run(exe, args, cwd, input, job->timeout,
                          &job->response, &job->errout, &job->exit_code, &job->error);
  if ( !job->ok )
    job->error = "running " + exe + ": " + job->error;

  // Each query leaves a conversation in Antigravity: delete it (also after a
  // failure or a cancel), unless the settings keep them
  job->conversation_id = find_conversation_id(job->response);
  if ( !job->conversation_id.empty() && !job->keep_conversation )
  {
    process_run_t cleaner;
    std::string out, errout, err;
    int code = -1;
    if ( !cleaner.run(exe, { "conversations", "clean", "--yes", job->conversation_id }, cwd, std::string(),
                      30, &out, &errout, &code, &err) )
      job->cleanup_error = err;
    else if ( code != 0 )
      job->cleanup_error = strfmt("exit code %d: ", code) + trim(errout.empty() ? out : errout);
  }
}

//------------------------------------------------------------------------------
void run_job(job_t *job)
{
  run_agy_cli(job);
  job->done = true;
}

void cancel_job(job_t *job)
{
  job->proc.cancel();
}

//------------------------------------------------------------------------------
// the answer as text may come wrapped in a ```json fence
static std::string strip_fence(const std::string &text)
{
  std::string t = trim(text);
  if ( t.compare(0, 3, "```") != 0 )
    return t;
  size_t nl = t.find('\n');
  size_t end = t.rfind("```");
  if ( nl == std::string::npos || end == std::string::npos || end <= nl )
    return t;
  return trim(t.substr(nl + 1, end - nl - 1));
}

static std::string error_hint(const std::string &text)
{
  std::string low = text;
  for ( auto &c : low )
    c = char(tolower((unsigned char)c));
  auto has = [&](const char *s) { return low.find(s) != std::string::npos; };
  if ( has("authenticat") || has("sign in") || has("signin") || has("log in") || has("login")
    || has("credentials") )
  {
    return "\nRun 'agy' once in a terminal and sign in with your Google account.";
  }
  if ( has("quota") || has("rate limit") || has("resource exhausted") || has("resource_exhausted")
    || has("429") || has("limit reached") )
  {
    return "\nThe model quota of your Antigravity plan was reached: wait for it to reset (agy /usage) "
           "or pick another model.";
  }
  if ( has("not recognized as a known model") || has("invalid model") )
    return "\nRun 'agy models' to list the model ids your account can use.";
  return std::string();
}

// the numeric value of a member, 0 if missing
static double num_of(const json_t *j, const char *key)
{
  const json_t *v = j != nullptr ? j->get(key) : nullptr;
  return v != nullptr && v->type == json_t::JNUM ? v->num : 0;
}

void usage_t::add(const usage_t &u)
{
  if ( !u.model_id.empty() )
    model_id = u.model_id;
  input_tokens += u.input_tokens;
  output_tokens += u.output_tokens;
  thinking_tokens += u.thinking_tokens;
}

std::string usage_str(int64 input_tokens, int64 output_tokens, int64 thinking_tokens)
{
  std::string s = strfmt("%" FMT_64 "d input / %" FMT_64 "d output tokens", input_tokens, output_tokens);
  if ( thinking_tokens > 0 )
    s += strfmt(" (%" FMT_64 "d thinking)", thinking_tokens);
  return s;
}

bool extract_result(const job_t &job, json_t *out, std::string *err, usage_t *usage)
{
  std::string stdout_text = trim(job.response);
  std::string stderr_text = trim(job.errout);
  if ( settings().verbose )
  {
    if ( !stderr_text.empty() )
      log_debug_text("agy stderr:", stderr_text);
    if ( !job.cleanup_error.empty() )
      log_debug("agy: the conversation %s could not be deleted: %s", job.conversation_id.c_str(),
                job.cleanup_error.c_str());
  }

  // the NDJSON events: the model of 'init', the last 'result'
  std::string model;
  json_t result;
  bool have_result = false;
  for ( const auto &line : split_lines(stdout_text) )
  {
    std::string l = trim(line);
    json_t ev;
    if ( l.empty() || l[0] != '{' || !json_parse(l, &ev) || !ev.is_obj() )
      continue;
    std::string kind = ev.str("event");
    const json_t *init = kind == "init" ? ev.get("init") : nullptr;
    if ( init != nullptr && !init->str("model").empty() )
      model = init->str("model");
    const json_t *r = kind == "result" ? ev.get("result") : nullptr;
    if ( r != nullptr && r->is_obj() )
    {
      result = *r;
      have_result = true;
    }
  }
  if ( !have_result )
  {
    std::string details = !stderr_text.empty() ? stderr_text : stdout_text;
    if ( details.empty() )
      details = "(no output)";
    *err = strfmt("the Antigravity CLI exited with code %d without an answer:\n%s%s",
                  job.exit_code, details.substr(0, 2000).c_str(), error_hint(details).c_str());
    return false;
  }

  if ( usage != nullptr )
  {
    const json_t *u = result.get("usage");
    usage->model_id = model.empty() ? job.model : model;
    usage->input_tokens = int64(num_of(u, "input_tokens"));
    usage->output_tokens = int64(num_of(u, "output_tokens"));
    usage->thinking_tokens = int64(num_of(u, "thinking_tokens"));
  }

  if ( settings().verbose )
  {
    const json_t *tok = result.get("usage");
    log_debug("agy: %s, model %s, %s turn(s), %s s, tokens in %s (cache read %s) / out %s (thinking %s), "
              "conversation %s%s",
              result.str("status").c_str(), model.empty() ? job.model.c_str() : model.c_str(),
              result.str("num_turns").c_str(), result.str("duration_seconds").c_str(),
              tok != nullptr ? tok->str("input_tokens").c_str() : "?",
              tok != nullptr ? tok->str("cache_read_tokens").c_str() : "?",
              tok != nullptr ? tok->str("output_tokens").c_str() : "?",
              tok != nullptr ? tok->str("thinking_tokens").c_str() : "?",
              result.str("conversation_id").c_str(),
              job.keep_conversation ? " (kept)" : job.cleanup_error.empty() ? " (deleted)" : "");
    log_debug_text("agy result:", result.dump());
  }

  std::string status = result.str("status");
  if ( status != "SUCCESS" || job.exit_code != 0 )
  {
    std::string msg = result.str("error");
    if ( msg.empty() )
      msg = !stderr_text.empty() ? stderr_text : "the run ended with status " + status;
    *err = strfmt("the Antigravity CLI reported an error (status %s, exit code %d): %s%s",
                  status.empty() ? "?" : status.c_str(), job.exit_code,
                  msg.substr(0, 2000).c_str(), error_hint(msg).c_str());
    return false;
  }

  // with --json-schema the validated object comes in structured_output
  const json_t *so = result.get("structured_output");
  if ( so != nullptr && so->is_obj() )
  {
    *out = *so;
    log_debug_text("model answer:", out->dump());
    return true;
  }
  // fall back to the text answer
  std::string t = strip_fence(result.str("response"));
  log_debug_text("model answer:", t);
  std::string e;
  if ( t.empty() || !json_parse(t, out, &e) || !out->is_obj() )
  {
    *err = "the answer has no structured output" + (e.empty() ? std::string() : " (" + e + ")")
         + (t.empty() ? std::string() : ":\n" + t.substr(0, 2000));
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool decode_result(const json_t &j, decomp_result_t *out, std::string *err)
{
  if ( !j.is_obj() )
  {
    *err = "the answer is not an object";
    return false;
  }
  out->summary = trim(j.str("summary"));
  out->prototype = trim(j.str("prototype"));
  out->code = j.str("code");
  // normalize the line ends
  std::string code;
  for ( char c : out->code )
    if ( c != '\r' )
      code += c;
  out->code = code;
  if ( trim(out->code).empty() )
  {
    *err = "the answer has no code";
    return false;
  }
  out->uncertain.clear();
  const json_t *u = j.get("uncertain");
  if ( u != nullptr && u->is_arr() )
    for ( const auto &x : u->arr )
      if ( x.is_obj() )
        out->uncertain.push_back({ trim(x.str("address")), trim(x.str("reason")) });
  out->need_more.clear();
  const json_t *n = j.get("need_more");
  if ( n != nullptr && n->is_arr() )
    for ( const auto &x : n->arr )
      if ( x.is_obj() && !trim(x.str("target")).empty() )
        out->need_more.push_back({ trim(x.str("what")), trim(x.str("target")), trim(x.str("reason")) });
  return true;
}

} // namespace agyrays
