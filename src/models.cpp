// Agy-Rays Decompiler - built-in catalog of the Antigravity models
#include "models.hpp"

#include <cstring>

namespace agyrays
{

// The models of the Antigravity CLI ("agy models", 2026-11-30), without the
// Orchestrator (a planner/executor pair with a fixed budget, meant for agentic
// work) and the models that leave Antigravity on 2026-11-30 (Gemini 4 Argon,
// Gemini 3.8 Flash, GPT-OSS 120B: Extra models still takes them). The first
// one is the default. The queries count against the Antigravity plan quota:
// there are no prices.
// Effort: reverse engineering needs precision, so never below medium: medium
// on the large models, high on Hydrogen and Sonnet.
static const std::vector<model_info_t> MODEL_CATALOG =
{
  { "gemini-4-neon",     "Gemini 4 Neon",     { "low", "medium", "high", "xhigh" }, "medium" },
  { "gemini-4-carbon",   "Gemini 4 Carbon",   { "low", "medium", "high" },          "medium" },
  { "gemini-4-hydrogen", "Gemini 4 Hydrogen", { "low", "medium", "high", "xhigh" }, "high" },
  { "claude-opus-5-5",   "Claude Opus 5.5",   { "low", "medium", "high" },          "medium" },
  { "claude-sonnet-5-5", "Claude Sonnet 5.5", { "low", "medium", "high" },          "high" },
};

const char *const EFFORT_LEVELS[5] = { "low", "medium", "high", "xhigh", "max" };

static int effort_rank(const std::string &e)
{
  for ( int i = 0; i < 5; i++ )
    if ( e == EFFORT_LEVELS[i] )
      return i;
  return -1;
}

// "gemini-4-neon-high": the id already says the effort
static bool id_has_effort(const std::string &id)
{
  size_t dash = id.rfind('-');
  return dash != std::string::npos && effort_rank(id.substr(dash + 1)) >= 0;
}

std::string effective_effort(const std::string &model, const std::string &setting)
{
  bool forced = !setting.empty() && setting != "auto";
  const model_info_t *m = find_model_info(model);
  if ( m == nullptr )
    return forced && !id_has_effort(model) ? setting : std::string();
  if ( !forced )
    return m->effort != nullptr ? m->effort : "";
  // the strongest accepted level not above the forced one, else the lightest accepted
  int want = effort_rank(setting);
  const char *best = nullptr;
  for ( const char *e : m->efforts )
    if ( effort_rank(e) <= want )
      best = e;
  if ( best == nullptr && !m->efforts.empty() )
    best = m->efforts.front();
  return best != nullptr ? best : setting;
}

const std::vector<model_info_t> &model_catalog()
{
  return MODEL_CATALOG;
}

const model_info_t *find_model_info(const std::string &id)
{
  for ( const auto &m : MODEL_CATALOG )
    if ( id == m.id )
      return &m;
  return nullptr;
}

std::string model_display_name(const std::string &id)
{
  const model_info_t *m = find_model_info(id);
  return m != nullptr ? m->name : id;
}

std::string model_menu_label(const std::string &id)
{
  const model_info_t *m = find_model_info(id);
  if ( m == nullptr )
    return id;
  return std::string(m->name) + " (" + m->id + ")";
}

std::string model_description(const std::string &id)
{
  const model_info_t *m = find_model_info(id);
  if ( m == nullptr )
    return id;
  std::string levels;
  for ( const char *e : m->efforts )
    levels += (levels.empty() ? "" : "/") + std::string(e);
  std::string s = std::string(m->name) + ", effort " + levels;
  if ( m->effort != nullptr )
    s += std::string(", auto effort ") + m->effort;
  return s;
}

std::string model_combo_item(const std::string &id)
{
  if ( find_model_info(id) == nullptr )
    return id;
  std::string item = id;
  while ( item.size() < 20 )
    item += ' ';
  return item + " " + model_description(id);
}

std::string model_from_combo_item(const std::string &item)
{
  size_t b = item.find_first_not_of(" \t");
  if ( b == std::string::npos )
    return std::string();
  size_t e = item.find_first_of(" \t", b);
  return item.substr(b, e == std::string::npos ? std::string::npos : e - b);
}

} // namespace agyrays
