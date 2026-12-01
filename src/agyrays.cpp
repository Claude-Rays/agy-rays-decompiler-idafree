// Agy-Rays Decompiler - plugin entry point
// Decompile the current function with a model of the Antigravity CLI from its
// disassembly: the context is collected in the main thread (collector.cpp),
// the query runs in a background thread (backend.cpp) while the wait box loop
// collects the answer, serves the need_more rounds, validates, caches and
// shows the result.
#include "common.hpp"
#include "backend.hpp"
#include "cache.hpp"
#include "collector.hpp"
#include "logo.hpp"
#include "models.hpp"
#include "validate.hpp"
#include "view.hpp"

#include <funcs.hpp>
#include <nalt.hpp>
#include <name.hpp>
#include <undo.hpp>

#include <memory>
#include <set>

namespace agyrays
{

static const int MAX_ROUNDS = 2;            // need_more rounds per decompilation
static const int WAIT_MS = 50;              // wait box loop step

struct agyrays_t;

//------------------------------------------------------------------------------
// actions
//------------------------------------------------------------------------------
enum action_kind_t
{
  AK_DECOMPILE,         // default model, cached result if any
  AK_DECOMPILE_MODEL,   // another model, ignores the cache
  AK_REGENERATE,        // default model, ignores the cache
  AK_COPY,
  AK_APPLY_COMMENT,
  AK_CANCEL,
  AK_SHOW_CONTEXT,
  AK_SETTINGS,
};

struct action_ah_t : public action_handler_t
{
  agyrays_t &plg;
  action_kind_t kind;
  std::string model;
  action_ah_t(agyrays_t &p, action_kind_t k, const std::string &m = std::string())
    : plg(p), kind(k), model(m) {}
  int idaapi activate(action_activation_ctx_t *ctx) override;
  action_state_t idaapi update(action_update_ctx_t *) override { return AST_ENABLE_ALWAYS; }
};

struct registered_action_t
{
  std::string name;
  std::string popup_path;
  bool in_code;                 // disassembly / pseudocode views
  bool in_view;                 // Agy-Rays Decompiler views
  std::unique_ptr<action_handler_t> handler;
};

//------------------------------------------------------------------------------
// one decompilation in progress (possibly over several rounds)
//------------------------------------------------------------------------------
struct request_t
{
  ea_t func_ea = BADADDR;
  std::string func_name;
  std::string model;
  std::string effort;                   // "" = the CLI default
  int round = 0;
  std::string base_prompt;
  std::string requested;                // context served by need_more rounds
  std::set<std::string> seen;           // requests already served
  std::vector<std::string> ignored;     // requests that could not be served
  std::unique_ptr<job_t> job;
  uint64 started_ms = 0;

  // "gemini-4-neon, effort medium"
  std::string model_text() const
  {
    return effort.empty() ? model : model + ", effort " + effort;
  }
  bool cancelled = false;               // by the user: no more rounds
  usage_t usage;                        // all rounds; model_id of the last one
};

//------------------------------------------------------------------------------
// the plugin (one instance per database)
//------------------------------------------------------------------------------
struct agyrays_t : public plugmod_t, public event_listener_t
{
  std::vector<registered_action_t> actions;
  std::vector<std::unique_ptr<request_t>> requests;
  const request_t *waitbox = nullptr;   // request that owns the wait box
  qtimer_t rebuild_timer = nullptr;     // pending rebuild of the actions
  qtimer_t open_timer = nullptr;        // pending double click on a function
  ea_t open_ea = BADADDR;

  agyrays_t();
  ~agyrays_t() override;

  bool idaapi run(size_t arg) override;
  ssize_t idaapi on_event(ssize_t code, va_list va) override;

  void add_action(const std::string &name, const std::string &label, const std::string &tooltip,
                  const std::string &popup, const char *hotkey, bool in_code, bool in_view,
                  action_kind_t kind, const std::string &model = std::string());
  void register_actions();
  void unregister_actions();
  void schedule_rebuild_actions();
  static int idaapi rebuild_cb(void *ud);
  static void open_function(ea_t func_ea);
  static int idaapi open_cb(void *ud);

  ea_t target_function(TWidget *widget) const;
  request_t *find_request(ea_t func_ea) const;
  void decompile(ea_t func_ea, const std::string &model, bool use_cache);
  void start_round(request_t &req);
  void cancel(ea_t func_ea);
  void copy_code(TWidget *widget) const;
  void apply_comment(ea_t func_ea) const;
  void show_context(ea_t func_ea) const;
  bool edit_settings();

  void show_progress(const request_t &req);
  void hide_progress(const request_t *req);
  void wait_requests();
  void poll_requests();
  void finish_round(request_t &req);
  void finalize(request_t &req, const decomp_result_t &res, const std::vector<std::string> &missing);
};

//------------------------------------------------------------------------------
int idaapi action_ah_t::activate(action_activation_ctx_t *ctx)
{
  TWidget *widget = ctx != nullptr ? ctx->widget : nullptr;
  switch ( kind )
  {
    case AK_DECOMPILE:
      plg.decompile(plg.target_function(widget), settings().default_model, true);
      break;
    case AK_DECOMPILE_MODEL:
      plg.decompile(plg.target_function(widget), model, false);
      break;
    case AK_REGENERATE:
      plg.decompile(plg.target_function(widget), settings().default_model, false);
      break;
    case AK_APPLY_COMMENT:
      plg.apply_comment(plg.target_function(widget));
      break;
    case AK_COPY:
      plg.copy_code(widget);
      break;
    case AK_CANCEL:
      plg.cancel(plg.target_function(widget));
      break;
    case AK_SHOW_CONTEXT:
      plg.show_context(plg.target_function(widget));
      break;
    case AK_SETTINGS:
      plg.edit_settings();
      break;
  }
  return 1;
}

//------------------------------------------------------------------------------
// the instance of the open database (one at a time in IDA)
static agyrays_t *g_plugin = nullptr;

agyrays_t::agyrays_t()
{
  g_plugin = this;
  register_actions();
  hook_event_listener(HT_UI, this);
  view_set_open_function(open_function);
}

agyrays_t::~agyrays_t()
{
  unhook_event_listener(HT_UI, this);
  view_set_open_function(nullptr);
  g_plugin = nullptr;
  if ( open_timer != nullptr )
  {
    unregister_timer(open_timer);
    open_timer = nullptr;
  }
  if ( rebuild_timer != nullptr )
  {
    unregister_timer(rebuild_timer);
    rebuild_timer = nullptr;
  }
  hide_progress(waitbox);
  // abort the queries in flight and wait for their threads: once the CLI
  // processes are killed the threads finish immediately
  for ( auto &r : requests )
    cancel_job(r->job.get());
  for ( auto &r : requests )
    if ( r->job->thread.joinable() )
      r->job->thread.join();
  requests.clear();
  view_close_all();
  unregister_actions();
  log_info("unloaded");
}

//------------------------------------------------------------------------------
void agyrays_t::add_action(
        const std::string &name,
        const std::string &label,
        const std::string &tooltip,
        const std::string &popup,
        const char *hotkey,
        bool in_code,
        bool in_view,
        action_kind_t kind,
        const std::string &model)
{
  registered_action_t a;
  a.name = name;
  a.popup_path = popup;
  a.in_code = in_code;
  a.in_view = in_view;
  a.handler.reset(new action_ah_t(*this, kind, model));
  action_desc_t desc = ACTION_DESC_LITERAL_PLUGMOD(
        name.c_str(), label.c_str(), a.handler.get(), this, hotkey, tooltip.c_str(), -1);
  if ( !register_action(desc) )
  {
    log_error("could not register the action %s", name.c_str());
    return;
  }
  actions.push_back(std::move(a));
}

void agyrays_t::register_actions()
{
  const settings_t &s = settings();
  add_action("agyrays:decompile", "Decompile",
             "Decompile the current function with " + s.default_model + ", or show its cached result",
             "Agy-Rays Decompiler/", s.hotkey.c_str(), true, true, AK_DECOMPILE);
  add_action("agyrays:regenerate", "Regenerate",
             "Decompile this function again with " + s.default_model + ", ignoring (and replacing) its cached result",
             "Agy-Rays Decompiler/", nullptr, false, true, AK_REGENERATE);
  // the other models: decompile again with another model
  std::vector<std::string> menu = s.menu_models();
  for ( size_t i = 0; i < menu.size(); i++ )
  {
    const std::string &m = menu[i];
    if ( m == s.default_model )
      continue;
    std::string label = model_menu_label(m);
    std::string desc = m + " (" + model_description(m) + ")";
    add_action(strfmt("agyrays:model:%u", unsigned(i)), label,
               "Decompile the current function with " + desc + ", ignoring the cached result",
               "Agy-Rays Decompiler/Other model/", nullptr, true, false, AK_DECOMPILE_MODEL, m);
    add_action(strfmt("agyrays:regen_model:%u", unsigned(i)), label,
               "Decompile this function again with " + desc + ", ignoring its cached result",
               "Agy-Rays Decompiler/Regenerate with other model/", nullptr, false, true, AK_DECOMPILE_MODEL, m);
  }
  add_action("agyrays:apply_comment", "Apply summary as function comment",
             "Write the summary of the result as the function comment in the database",
             "Agy-Rays Decompiler/", nullptr, false, true, AK_APPLY_COMMENT);
  add_action("agyrays:copy", "Copy code", "Copy the C code to the clipboard",
             "Agy-Rays Decompiler/", nullptr, false, true, AK_COPY);
  add_action("agyrays:cancel", "Cancel",
             "Cancel the decompilation in progress for this function",
             "Agy-Rays Decompiler/", nullptr, true, true, AK_CANCEL);
  add_action("agyrays:show_context", "Show collected context",
             "Print the context that would be sent for the current function to the Output window (nothing is sent)",
             "Agy-Rays Decompiler/", nullptr, true, false, AK_SHOW_CONTEXT);
  add_action("agyrays:settings", "Settings...",
             "Antigravity CLI path, models, timeout, limits, shortcut and verbose logging",
             "Agy-Rays Decompiler/", nullptr, true, true, AK_SETTINGS);
}

void agyrays_t::unregister_actions()
{
  for ( auto &a : actions )
    unregister_action(a.name.c_str());
  actions.clear();
}

// Settings runs inside the activation of one of our actions: unregistering
// it there destroys the handler IDA is still using (a crash). The menus are
// rebuilt from the event loop once the action is over.
void agyrays_t::schedule_rebuild_actions()
{
  if ( rebuild_timer == nullptr )
    rebuild_timer = register_timer(0, rebuild_cb, this);
}

int idaapi agyrays_t::rebuild_cb(void *ud)
{
  agyrays_t *self = static_cast<agyrays_t *>(ud);
  self->rebuild_timer = nullptr;
  self->unregister_actions();
  self->register_actions();
  return -1;    // one shot
}

// Double click on a function in an Agy-Rays Decompiler view: its view, from the
// cache or with a new query (the wait box can cancel it). Run from the event
// loop, out of the viewer callback.
void agyrays_t::open_function(ea_t func_ea)
{
  agyrays_t *self = g_plugin;
  if ( self == nullptr )
    return;
  self->open_ea = func_ea;
  if ( self->open_timer == nullptr )
    self->open_timer = register_timer(0, open_cb, self);
}

int idaapi agyrays_t::open_cb(void *ud)
{
  agyrays_t *self = static_cast<agyrays_t *>(ud);
  self->open_timer = nullptr;
  ea_t ea = self->open_ea;
  self->open_ea = BADADDR;
  if ( ea != BADADDR )
    self->decompile(ea, settings().default_model, true);
  return -1;    // one shot
}

//------------------------------------------------------------------------------
// add the actions to the right-click menu of the code views and of our views
ssize_t idaapi agyrays_t::on_event(ssize_t code, va_list va)
{
  // the views are saved with the desktop and restored when the database opens
  if ( code == ui_get_widget_config )
  {
    const TWidget *widget = va_arg(va, const TWidget *);
    jobj_t *cfg = va_arg(va, jobj_t *);
    view_get_config(widget, cfg);
    return 0;
  }
  if ( code == ui_create_desktop_widget )
  {
    const char *title = va_arg(va, const char *);
    const jobj_t *cfg = va_arg(va, const jobj_t *);
    return ssize_t(view_create_for_desktop(title, cfg));
  }
  if ( code == ui_finish_populating_widget_popup )
  {
    TWidget *widget = va_arg(va, TWidget *);
    TPopupMenu *popup = va_arg(va, TPopupMenu *);
    int wt = get_widget_type(widget);
    bool is_view = view_function(widget) != BADADDR;
    bool is_code = wt == BWN_DISASM || wt == BWN_PSEUDOCODE;
    if ( is_view || is_code )
    {
      for ( const auto &a : actions )
        if ( is_view ? a.in_view : a.in_code )
          attach_action_to_popup(widget, popup, a.name.c_str(), a.popup_path.c_str());
    }
  }
  return 0;
}

//------------------------------------------------------------------------------
// Edit > Plugins > Agy-Rays Decompiler
bool idaapi agyrays_t::run(size_t)
{
  static const char form[] =
    "STARTITEM 0\n"
    "BUTTON YES* ~O~K\n"
    "BUTTON CANCEL Cancel\n"
    "Agy-Rays Decompiler\n\n"
    "Agy-Rays Decompiler for IDA Free/Pro " AGYRAYS_VERSION " by ClaudeMonkey (Claude-Rays/agy-rays-decompiler-idafree)\n"
    "Decompile the current function with the Antigravity CLI: Agy-Rays Decompiler/Decompile in the\n"
    "right-click menu of the disassembly view, or its shortcut.\n\n"
    "<~D~ecompile the current function:R>\n"
    "<~S~ettings...:R>>\n";
  ushort choice = 0;
  if ( ask_form(form, &choice) <= 0 )
    return true;
  if ( choice == 0 )
    decompile(target_function(nullptr), settings().default_model, true);
  else
    edit_settings();
  return true;
}

//------------------------------------------------------------------------------
bool agyrays_t::edit_settings()
{
  settings_t &s = settings();
  static const char form[] =
    "BUTTON YES* ~O~K\n"
    "BUTTON CANCEL Cancel\n"
    "Agy-Rays Decompiler Settings\n\n"
    "<#agy.exe, as a name looked up in PATH (and in LOCALAPPDATA\\agy\\bin) or a full path#Antigravity CLI ~p~ath :q:1023:60::>\n"
    "<#Model used by Decompile (gemini-4-neon by default; 'agy models' lists the models your account can "
    "use). The queries count against the quota of your Antigravity plan#"
    "~D~efault model:b:1:80::>\n"
    "<#Model ids not in the list above, comma separated (new models the CLI accepts, or an id with its "
    "effort such as gemini-4-neon-high). "
    "The menus Agy-Rays Decompiler/Other model offer the list plus these#E~x~tra models  :q:1023:60::>\n"
    "<#Thinking effort passed to agy (--effort). auto uses the default of each model in the list above, "
    "medium on Neon, Carbon and Opus, high on Hydrogen and Sonnet; a level a model lacks becomes the closest "
    "one it has#~E~ffort :b:0:30::>\n"
    "<#Seconds to wait for one answer, 0 waits forever#~T~imeout (s) :D::10::>\n"
    "<#Functions with more instructions are not sent#Max ~i~nstructions :D::10::>\n"
    "<#Size budget of the collected context, in characters (about 4 per token)#Context ~b~udget (chars):D::10::>\n"
    "<#Shortcut of Agy-Rays Decompiler/Decompile, e.g. Ctrl+Alt+F5#S~h~ortcut :q:63:30::>\n"
    "<##Options##~V~erbose logging (full input and output, section sizes, usage, rounds):C>\n"
    "<Show the /*0x...*/ ~a~ddress annotations in the code:C>\n"
    "<#When off, the Antigravity conversation of each query is deleted when it ends (agy conversations clean)#"
    "~K~eep the Antigravity conversations of the queries:C>>\n";
  qstring agy_path(s.agy_path.c_str());
  qstrvec_t model_choices;
  for ( const auto &m : s.menu_models() )
    model_choices.push_back(model_combo_item(m).c_str());
  qstring default_model(model_combo_item(s.default_model).c_str());
  qstring models(s.models_str().c_str());
  qstrvec_t effort_choices;
  effort_choices.push_back("auto (per model)");
  for ( const char *e : EFFORT_LEVELS )
    effort_choices.push_back(e);
  // a read-only combobox takes the index of the item (int), not its text
  int effort = 0;
  for ( int i = 0; i < int(qnumber(EFFORT_LEVELS)); i++ )
    if ( s.effort == EFFORT_LEVELS[i] )
      effort = i + 1;
  sval_t timeout = s.timeout;
  sval_t max_insns = s.max_insns;
  sval_t budget = s.budget;
  qstring hotkey(s.hotkey.c_str());
  ushort opts = (s.verbose ? 1 : 0) | (s.show_annotations ? 2 : 0) | (s.keep_conversations ? 4 : 0);
  if ( ask_form(form, &agy_path, &model_choices, &default_model, &models,
                &effort_choices, &effort, &timeout, &max_insns, &budget, &hotkey, &opts) <= 0 )
  {
    return false;
  }

  std::string old_menu = s.default_model + "|" + s.models_str() + "|" + s.hotkey;
  s.agy_path = trim(agy_path.c_str());
  if ( s.agy_path.empty() )
    s.agy_path = "agy";
  s.set_models(models.c_str());
  s.set_default_model(model_from_combo_item(default_model.c_str()));
  s.effort = effort >= 1 && effort <= int(qnumber(EFFORT_LEVELS)) ? EFFORT_LEVELS[effort - 1] : "auto";
  s.timeout = timeout < 0 ? 0 : int(timeout);
  s.max_insns = max_insns < 10 ? 10 : int(max_insns);
  s.budget = budget < 4000 ? 4000 : int(budget);
  s.hotkey = trim(hotkey.c_str());
  s.verbose = (opts & 1) != 0;
  bool old_annotations = s.show_annotations;
  s.show_annotations = (opts & 2) != 0;
  s.keep_conversations = (opts & 4) != 0;
  s.save();
  if ( s.show_annotations != old_annotations )
    view_refresh_all();
  if ( s.default_model + "|" + s.models_str() + "|" + s.hotkey != old_menu )
    schedule_rebuild_actions();
  log_info("settings saved: agy=%s default model=%s extra models=%s effort=%s timeout=%d max insns=%d budget=%d "
           "shortcut=%s keep conversations=%s",
           s.agy_path.c_str(), s.default_model.c_str(), s.models_str().c_str(), s.effort.c_str(), s.timeout,
           s.max_insns, s.budget, s.hotkey.c_str(), s.keep_conversations ? "yes" : "no");
  return true;
}

//------------------------------------------------------------------------------
ea_t agyrays_t::target_function(TWidget *widget) const
{
  ea_t ea = widget != nullptr ? view_function(widget) : BADADDR;
  if ( ea == BADADDR )
  {
    func_t *pfn = get_func(get_screen_ea());
    ea = pfn != nullptr ? pfn->start_ea : BADADDR;
  }
  return ea;
}

request_t *agyrays_t::find_request(ea_t func_ea) const
{
  for ( const auto &r : requests )
    if ( r->func_ea == func_ea )
      return r.get();
  return nullptr;
}

//------------------------------------------------------------------------------
void agyrays_t::decompile(ea_t func_ea, const std::string &model, bool use_cache)
{
  if ( func_ea == BADADDR )
  {
    log_error("the cursor is not in a function");
    return;
  }
  qstring qname;
  get_func_name(&qname, func_ea);
  std::string name = qname.c_str();
  if ( find_request(func_ea) != nullptr )
  {
    log_info("%s is already being decompiled (Agy-Rays Decompiler/Cancel to stop it)", name.c_str());
    return;
  }

  if ( use_cache )
  {
    cache_entry_t e;
    cache_state_t st = cache_load(func_ea, &e);
    if ( st != CS_NONE )
    {
      log_info("%s: cached result (%s, %s)%s", name.c_str(),
               model_used_str(e).c_str(), e.date.c_str(),
               st == CS_STALE ? ", stale: the callee names changed" : "");
      view_show_result(func_ea, e, st);
      return;
    }
  }

  show_wait_box("HIDECANCEL\nAgy-Rays Decompiler: collecting the context of %s...", name.c_str());
  collected_t col;
  bool ok = collect_function_context(func_ea, &col);
  hide_wait_box();
  if ( !ok )
  {
    warning("Agy-Rays Decompiler: %s.", col.error.c_str());
    return;
  }
  log_debug_text("input:", col.text);

  std::unique_ptr<request_t> req(new request_t);
  req->func_ea = func_ea;
  req->func_name = name;
  req->model = model;
  req->effort = effective_effort(model, settings().effort);
  req->base_prompt = col.text;
  req->started_ms = get_nsec_stamp() / 1000000;
  request_t &r = *req;
  requests.push_back(std::move(req));
  log_info("decompiling %s (%u instructions, %u chars of context) with %s...",
           name.c_str(), unsigned(col.ninsns), unsigned(col.text.size()), r.model_text().c_str());
  start_round(r);
  wait_requests();
}

// The documented wait box pattern: stay here until the request is over,
// calling user_cancelled() (it also keeps the UI painted) between short
// sleeps. Waiting from the event loop with a timer instead hung IDA when the
// decompilation was started from a double click.
void agyrays_t::wait_requests()
{
  while ( !requests.empty() )
  {
    poll_requests();
    if ( !requests.empty() )
      qsleep(WAIT_MS);
  }
}

void agyrays_t::start_round(request_t &req)
{
  const settings_t &s = settings();
  req.job.reset(new job_t);
  job_t *job = req.job.get();
  job->model = req.model;
  job->effort = req.effort;
  job->agy_path = s.agy_path;
  job->keep_conversation = s.keep_conversations;
  job->timeout = s.timeout;
  job->prompt = req.base_prompt;
  if ( !req.requested.empty() )
    job->prompt += "== Requested context ==\n" + req.requested;
  if ( !req.ignored.empty() )
  {
    job->prompt += "== Requests that could not be served ==\n";
    for ( const auto &i : req.ignored )
      job->prompt += "  " + i + "\n";
  }
  if ( req.round > 0 )
  {
    job->prompt += strfmt("\nThis is round %d of %d: ", req.round, MAX_ROUNDS);
    job->prompt += req.round >= MAX_ROUNDS
      ? "no more context can be requested, give your final answer with need_more empty.\n"
      : "ask for more context only if it is really needed.\n";
    log_debug_text(strfmt("requested context (round %d):", req.round).c_str(), req.requested);
  }

  std::vector<std::string> status;
  status.push_back(strfmt("Agy-Rays Decompiler: decompiling %s with %s...",
                          req.func_name.c_str(), req.model_text().c_str()));
  if ( req.round > 0 )
    status.push_back(strfmt("Asking for more context (round %d/%d).", req.round, MAX_ROUNDS));
  status.push_back("It can take a while (it depends on the size of the function, the connection and "
                   "the model's own processing). Cancel in the wait box stops it.");
  view_show_status(req.func_ea, status);
  show_progress(req);

  job->thread = std::thread(run_job, job);
}

// The wait box, with its Cancel button, tells the user that the model is working.
// wait_requests() checks the button (user_cancelled) while the query runs.
void agyrays_t::show_progress(const request_t &req)
{
  std::string text = strfmt("%s is generating the decompilation of %s (%s)...\n",
                            model_display_name(req.model).c_str(),
                            req.func_name.c_str(), req.model_text().c_str());
  if ( req.round > 0 )
    text += strfmt("The model asked for more context (round %d/%d).\n", req.round, MAX_ROUNDS);
  text += "This can take a while (it depends on the size of the function, the connection\n"
          "and the model's own processing).";
  if ( waitbox == &req )
  {
    replace_wait_box("%s", text.c_str());
  }
  else if ( waitbox == nullptr )
  {
    show_wait_box("NODELAY\n%s", text.c_str());
    waitbox = &req;
  }
}

void agyrays_t::hide_progress(const request_t *req)
{
  if ( req == nullptr || waitbox != req )
    return;
  hide_wait_box();
  waitbox = nullptr;
}

void agyrays_t::cancel(ea_t func_ea)
{
  request_t *r = find_request(func_ea);
  if ( r == nullptr )
  {
    log_info("nothing to cancel");
    return;
  }
  r->cancelled = true;
  cancel_job(r->job.get());
  log_info("cancelling the decompilation of %s", r->func_name.c_str());
}

//------------------------------------------------------------------------------
void agyrays_t::copy_code(TWidget *widget) const
{
  std::string code = view_code(widget);
  if ( code.empty() )
  {
    log_info("there is no code to copy yet");
    return;
  }
  if ( set_clipboard_text(code) )
    log_info("code copied to the clipboard");
  else
    log_error("could not copy the code to the clipboard");
}

// the summary of the result, as the regular function comment
void agyrays_t::apply_comment(ea_t func_ea) const
{
  func_t *pfn = func_ea != BADADDR ? get_func(func_ea) : nullptr;
  if ( pfn == nullptr )
  {
    log_error("the view is not on a function");
    return;
  }
  cache_entry_t e;
  if ( cache_load(func_ea, &e) == CS_NONE || trim(e.summary).empty() )
  {
    log_info("there is no summary to apply (Agy-Rays Decompiler/Regenerate makes one)");
    return;
  }
  std::string summary = trim(e.summary);
  qstring old;
  if ( get_func_cmt(&old, pfn, false) > 0 && trim(old.c_str()) != summary
    && ask_yn(ASKBTN_NO,
              "HIDECANCEL\n"
              "The function already has a comment:\n\n%s\n\nReplace it with the summary of Agy-Rays Decompiler?",
              one_line(old.c_str(), 400).c_str()) != ASKBTN_YES )
  {
    return;
  }
  bytevec_t rec;
  rec.pack_ds("Agy-Rays Decompiler comment");
  rec.pack_ds("Agy-Rays Decompiler: apply summary as function comment");
  create_undo_point(rec.begin(), rec.size());
  if ( set_func_cmt(pfn, summary.c_str(), false) )
    log_info("summary applied as the comment of %s", hex_str(func_ea).c_str());
  else
    log_error("could not set the comment of %s", hex_str(func_ea).c_str());
}

// Show collected context: what the collector extracts, without sending it
void agyrays_t::show_context(ea_t func_ea) const
{
  if ( func_ea == BADADDR )
  {
    log_error("the cursor is not in a function");
    return;
  }
  collected_t col;
  if ( !collect_function_context(func_ea, &col) )
  {
    log_error("%s", col.error.c_str());
    return;
  }
  msg("Agy-Rays Decompiler: collected context of %s (%u chars, about %u tokens):\n",
      hex_str(func_ea).c_str(), unsigned(col.text.size()), unsigned(col.text.size() / 4));
  for ( const auto &line : split_lines(col.text) )
    msg("%s\n", line.c_str());
  for ( const auto &sz : col.sizes )
    msg("Agy-Rays Decompiler: section %-36s %6u chars\n", sz.first.c_str(), unsigned(sz.second));
}

//------------------------------------------------------------------------------
// the answers are collected in the main thread by wait_requests()
//------------------------------------------------------------------------------
void agyrays_t::poll_requests()
{
  // the Cancel button of the wait box
  if ( user_cancelled() && waitbox != nullptr )
  {
    request_t *r = find_request(waitbox->func_ea);
    if ( r != nullptr && !r->cancelled )
    {
      r->cancelled = true;
      cancel_job(r->job.get());
      log_info("cancelling the decompilation of %s", r->func_name.c_str());
    }
  }
  for ( size_t i = 0; i < requests.size(); )
  {
    request_t &r = *requests[i];
    if ( !r.job->done )
    {
      i++;
      continue;
    }
    if ( r.job->thread.joinable() )
      r.job->thread.join();
    // a cancelled request does not start another round
    if ( !r.cancelled )
      finish_round(r);
    else
      view_show_status(r.func_ea, { strfmt("Agy-Rays Decompiler: the decompilation of %s was cancelled.", r.func_name.c_str()),
                                    "Agy-Rays Decompiler/Regenerate tries again." });
    // a new round restarts the job; otherwise the request is over
    if ( r.job->done )
    {
      hide_progress(&r);
      requests.erase(requests.begin() + i);
    }
    else
    {
      i++;
    }
  }
}

void agyrays_t::finish_round(request_t &req)
{
  job_t &job = *req.job;
  std::string err;
  json_t inner;
  decomp_result_t res;
  usage_t u;
  if ( !job.ok )
    err = job.error;
  else if ( extract_result(job, &inner, &err, &u) && !decode_result(inner, &res, &err) )
    err = "error unpacking the answer (" + err + ")";
  req.usage.add(u);
  if ( !err.empty() )
  {
    log_error("decompiling %s with '%s' failed: %s", req.func_name.c_str(), req.model.c_str(), err.c_str());
    std::vector<std::string> status;
    status.push_back(strfmt("Agy-Rays Decompiler: decompiling %s with %s failed:", req.func_name.c_str(), req.model_text().c_str()));
    for ( const auto &l : split_lines(err) )
      status.push_back(l);
    status.push_back("Agy-Rays Decompiler/Regenerate tries again.");
    view_show_status(req.func_ea, status);
    return;
  }
  if ( get_func(req.func_ea) == nullptr )
  {
    log_error("%s is no longer a function: the answer is dropped", hex_str(req.func_ea).c_str());
    return;
  }
  log_debug("%s round %d: %u uncertain, %u context request(s)", req.func_name.c_str(), req.round,
             unsigned(res.uncertain.size()), unsigned(res.need_more.size()));
  for ( const auto &n : res.need_more )
    log_debug("  need_more %s %s: %s", n.what.c_str(), n.target.c_str(), n.reason.c_str());

  std::vector<std::string> missing;
  if ( !res.need_more.empty() )
  {
    if ( req.round < MAX_ROUNDS )
    {
      size_t before = req.ignored.size();
      std::string extra = collect_requested(res.need_more, &req.seen,
                                            size_t(settings().budget) / 2, &req.ignored);
      if ( !extra.empty() )
      {
        req.round++;
        req.requested += extra;
        log_info("%s: the model asked for more context (round %d/%d)",
                 req.func_name.c_str(), req.round, MAX_ROUNDS);
        start_round(req);
        return;
      }
      missing.assign(req.ignored.begin() + before, req.ignored.end());
    }
    else
    {
      for ( const auto &n : res.need_more )
        missing.push_back(n.what + " " + n.target + ": " + n.reason + " (no rounds left)");
    }
  }
  finalize(req, res, missing);
}

void agyrays_t::finalize(request_t &req, const decomp_result_t &res, const std::vector<std::string> &missing)
{
  cache_entry_t e;
  e.bytes_hash = func_bytes_hash(req.func_ea);
  e.names_hash = func_names_hash(req.func_ea);
  e.model = req.model;
  e.effort = req.effort;
  e.model_id = req.usage.model_id;
  e.date = now_str();
  e.input_tokens = req.usage.input_tokens;
  e.output_tokens = req.usage.output_tokens;
  e.thinking_tokens = req.usage.thinking_tokens;
  e.summary = res.summary;
  e.prototype = res.prototype;
  e.code = res.code;
  e.uncertain = res.uncertain;
  e.warnings = validate_result(req.func_ea, res);
  e.missing = missing;
  e.rounds = req.round;
  cache_save(req.func_ea, e);
  uint64 ms = get_nsec_stamp() / 1000000 - req.started_ms;
  log_info("%s decompiled by %s in %.1f s (%d extra round(s), %u warning(s), %u uncertain, %s)",
           req.func_name.c_str(), model_used_str(e).c_str(), double(ms) / 1000.0, req.round,
           unsigned(e.warnings.size()), unsigned(e.uncertain.size()),
           usage_str(e.input_tokens, e.output_tokens, e.thinking_tokens).c_str());
  for ( const auto &w : e.warnings )
    log_info("  warning: %s", w.c_str());
  view_show_result(req.func_ea, e, CS_VALID);
}

//------------------------------------------------------------------------------
static plugmod_t *idaapi init()
{
  if ( !is_idaq() )
    return nullptr;   // the plugin is all about UI
  settings().load();
  for ( const char *line : LOGO_LINES )
    msg("%s\n", line);
  msg("Agy-Rays Decompiler for IDA Free/Pro %s by ClaudeMonkey (Claude-Rays/agy-rays-decompiler-idafree)\n",
      AGYRAYS_VERSION);
  const settings_t &s = settings();
  log_info("version %s loaded, default model: %s, models: %s, agy: %s, shortcut: %s",
           AGYRAYS_VERSION, s.default_model.c_str(), s.models_str().c_str(),
           s.agy_path.c_str(), s.hotkey.c_str());
  log_info("disclaimer: treat the output of this plugin as a hypothesis, not as the truth, "
           "especially on hostile binaries");
  return new agyrays_t;
}

} // namespace agyrays

//------------------------------------------------------------------------------
plugin_t PLUGIN =
{
  IDP_INTERFACE_VERSION,
  PLUGIN_MULTI,
  agyrays::init,
  nullptr,
  nullptr,
  "Agy-Rays Decompiler for IDA Free/Pro " AGYRAYS_VERSION " - decompile a function with the Antigravity CLI from its disassembly",
  "Right-click in the disassembly view and pick Agy-Rays Decompiler/Decompile (Ctrl+Alt+F5 by default). "
  "Edit > Plugins > Agy-Rays Decompiler opens the settings.",
  "Agy-Rays Decompiler",
  "",
};
