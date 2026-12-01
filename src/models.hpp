// Agy-Rays Decompiler - built-in catalog of the Antigravity models
// The models offered in Settings and in the "Other model" menus, with the
// effort levels each one accepts. Update MODEL_CATALOG in models.cpp when new
// models reach the Antigravity CLI ("agy models" lists them).
#pragma once

#include <string>
#include <vector>

namespace agyrays
{

struct model_info_t
{
  const char *id;             // what goes to "agy --model"
  const char *name;           // display name
  // the levels "agy --effort" accepts for this model, lightest first
  std::vector<const char *> efforts;
  // "agy --effort" when the setting is auto, never below medium (reverse
  // engineering needs precision)
  const char *effort;
};

// the effort levels of "agy --effort", lightest first
extern const char *const EFFORT_LEVELS[5];

// The effort to pass for 'model': 'setting' unless it is "auto" (or empty),
// then the catalog default. A forced level a catalog model does not accept
// becomes the closest one it does. "" = do not pass --effort (a model id
// that already ends with its effort, or an unknown model on auto).
std::string effective_effort(const std::string &model, const std::string &setting);

const std::vector<model_info_t> &model_catalog();

// nullptr if 'id' is not in the catalog
const model_info_t *find_model_info(const std::string &id);

// the display name of the model ("Gemini 4 Neon"); the id if unknown
std::string model_display_name(const std::string &id);

// short menu label: "Gemini 4 Neon (gemini-4-neon)"; the id if unknown
std::string model_menu_label(const std::string &id);

// longer description for tooltips and the settings list:
// "Gemini 4 Neon, effort low/medium/high/xhigh, auto effort medium"
std::string model_description(const std::string &id);

// settings combobox item: "gemini-4-neon        Gemini 4 Neon, effort ..."
std::string model_combo_item(const std::string &id);

// the model id at the start of a combobox item (its first word)
std::string model_from_combo_item(const std::string &item);

} // namespace agyrays
