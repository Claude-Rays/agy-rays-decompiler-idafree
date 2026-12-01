// Agy-Rays Decompiler - the code view
// A read-only custom viewer per function ("Agy-Rays Decompiler: <function>")
// with the C code colored by a simple highlighter. Double click on another
// function opens its view (decompiling it if needed; Shift+double click:
// disassembly), on any other name jumps to it, on any other place of a line to
// the address of its annotation.
#pragma once

#include "common.hpp"
#include "cache.hpp"

struct jobj_t;     // parsejson.hpp

namespace agyrays
{

// open (or update) the view of 'func_ea' with a status message, e.g. while the
// query runs
void view_show_status(ea_t func_ea, const std::vector<std::string> &status);

// open (or update) the view of 'func_ea' with a result
void view_show_result(ea_t func_ea, const cache_entry_t &e, cache_state_t state);

// the function shown by 'w', BADADDR if 'w' is not an Agy-Rays Decompiler view
ea_t view_function(TWidget *w);

// the code shown by 'w' without the header ("" if none)
std::string view_code(TWidget *w);

// close every view (the callbacks live in this DLL)
void view_close_all();

// show the cached result of every open view again (after a display setting
// changed); views with a status message are left alone
void view_refresh_all();

// desktop persistence (ui_get_widget_config / ui_create_desktop_widget): the
// function of a view goes into its saved config, and a saved view is created
// again (from the cache, not displayed: IDA places it); nullptr if 'title' is
// not ours
void view_get_config(const TWidget *w, jobj_t *cfg);
TWidget *view_create_for_desktop(const char *title, const jobj_t *cfg);

// The code as the view shows it: the /*0x...*/ annotations taken out (or
// kept) and the indentation rebuilt from the braces; *eas receives the
// address of each line (its first annotation, BADADDR if none)
void shape_code(const std::string &code, bool keep_annotations,
                std::vector<std::string> *out, std::vector<ea_t> *eas);

// what a double click on another (decompilable) function does; nullptr
// jumps to the disassembly as for any other name
void view_set_open_function(void (*cb)(ea_t func_ea));

} // namespace agyrays
