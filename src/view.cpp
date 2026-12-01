// Agy-Rays Decompiler - the code view
#include "view.hpp"
#include "models.hpp"
#include "validate.hpp"

#include <bytes.hpp>
#include <funcs.hpp>
#include <lines.hpp>
#include <name.hpp>
#include <parsejson.hpp>
#include <segment.hpp>
#include <xref.hpp>

#include <map>
#include <set>

namespace agyrays
{

struct view_t
{
  ea_t func_ea = BADADDR;
  strvec_t lines;
  // address of each line (the first /*0x...*/ annotation the model wrote on
  // it, BADADDR if none): the annotations are usually not shown
  std::vector<ea_t> line_eas;
  std::string code;               // plain code as shown, for Copy code
  TWidget *widget = nullptr;
  // what the function refers to, by every name the code may use for it
  // (mangled, demangled, without templates, last component; no spaces);
  // BADADDR marks a name shared by several addresses
  std::map<std::string, ea_t> names;
};

// open views by widget
static std::map<TWidget *, view_t *> g_views;

// called on a double click on another function
static void (*g_open_function)(ea_t) = nullptr;

//------------------------------------------------------------------------------
// highlighter
//------------------------------------------------------------------------------
static std::string col(color_t c, const std::string &s)
{
  if ( s.empty() )
    return s;
  std::string out;
  out += COLOR_ON;
  out += char(c);
  out += s;
  out += COLOR_OFF;
  out += char(c);
  return out;
}

static bool is_ident_char(char c)
{
  return isalnum((unsigned char)c) || c == '_' || c == '$';
}

static const std::set<std::string> &keywords()
{
  static const std::set<std::string> kw =
  {
    "auto", "break", "case", "char", "const", "continue", "default", "do", "double",
    "else", "enum", "extern", "float", "for", "goto", "if", "inline", "int", "long",
    "register", "return", "short", "signed", "sizeof", "static", "struct", "switch",
    "typedef", "union", "unsigned", "void", "volatile", "while", "bool", "true", "false",
    "NULL", "nullptr", "_BYTE", "_WORD", "_DWORD", "_QWORD", "_BOOL1", "_BOOL4",
    "__int8", "__int16", "__int32", "__int64", "__int128",
    "__fastcall", "__cdecl", "__stdcall", "__thiscall", "__usercall", "__noreturn",
    "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t",
    "uint64_t", "size_t", "ssize_t", "intptr_t", "uintptr_t", "ptrdiff_t",
  };
  return kw;
}

struct highlighter_t
{
  bool in_comment = false;                 // inside a multi line /* */
  std::map<std::string, color_t> names;    // database name lookups

  color_t name_color(const std::string &tok)
  {
    auto p = names.find(tok);
    if ( p != names.end() )
      return p->second;
    color_t c = COLOR_DEFAULT;
    ea_t ea = get_name_ea(BADADDR, tok.c_str());
    if ( ea != BADADDR && is_mapped(ea) )
    {
      segment_t *seg = getseg(ea);
      if ( seg != nullptr && (seg->type == SEG_XTRN || seg->type == SEG_IMP) )
        c = COLOR_IMPNAME;
      else
        c = is_code(get_flags(ea)) ? COLOR_CNAME : COLOR_DNAME;
    }
    names[tok] = c;
    return c;
  }

  std::string line(const std::string &s)
  {
    std::string out;
    size_t i = 0;
    size_t n = s.size();
    while ( i < n )
    {
      if ( in_comment )
      {
        size_t e = s.find("*/", i);
        size_t end = e == std::string::npos ? n : e + 2;
        out += col(COLOR_REGCMT, s.substr(i, end - i));
        in_comment = e == std::string::npos;
        i = end;
        continue;
      }
      char c = s[i];
      if ( c == '/' && i + 1 < n && s[i + 1] == '/' )
      {
        out += col(COLOR_REGCMT, s.substr(i));
        break;
      }
      if ( c == '/' && i + 1 < n && s[i + 1] == '*' )
      {
        size_t e = s.find("*/", i + 2);
        size_t end = e == std::string::npos ? n : e + 2;
        std::string body = s.substr(i, end - i);
        // the address annotations are dimmed
        bool annotation = body.compare(0, 4, "/*0x") == 0 && e != std::string::npos;
        out += col(annotation ? COLOR_AUTOCMT : COLOR_REGCMT, body);
        in_comment = e == std::string::npos;
        i = end;
        continue;
      }
      if ( c == '"' || c == '\'' )
      {
        size_t j = i + 1;
        while ( j < n && s[j] != c )
          j += s[j] == '\\' ? 2 : 1;
        j = qmin(j + 1, n);
        out += col(c == '"' ? COLOR_DSTR : COLOR_DCHAR, s.substr(i, j - i));
        i = j;
        continue;
      }
      if ( isdigit((unsigned char)c) )
      {
        size_t j = i;
        while ( j < n && (isalnum((unsigned char)s[j]) || s[j] == '.') )
          j++;
        out += col(COLOR_DNUM, s.substr(i, j - i));
        i = j;
        continue;
      }
      if ( is_ident_char(c) )
      {
        size_t j = i;
        while ( j < n && is_ident_char(s[j]) )
          j++;
        std::string tok = s.substr(i, j - i);
        if ( keywords().count(tok) != 0 )
          out += col(COLOR_KEYWORD, tok);
        else
          out += col(name_color(tok), tok);
        i = j;
        continue;
      }
      out += c;
      i++;
    }
    return out;
  }
};

// tabs expanded, color escape characters removed
static std::string clean_line(const std::string &s)
{
  std::string out;
  for ( char c : s )
  {
    if ( c == '\t' )
      out.append(4 - out.size() % 4, ' ');
    else if ( requires_color_esc(c) || c == '\r' )
      continue;
    else
      out += c;
  }
  return out;
}

//------------------------------------------------------------------------------
// code shaping: the /*0x...*/ annotations are taken out of the lines (their
// address is kept per line) and the code is indented again, because the model
// often writes the annotation in place of the indentation
//------------------------------------------------------------------------------
static const int INDENT = 4;

// 'line' without its annotations; *ea receives the first one (or BADADDR)
static std::string strip_annotations(const std::string &line, ea_t *ea)
{
  *ea = BADADDR;
  std::string out;
  size_t i = 0;
  while ( i < line.size() )
  {
    if ( line.compare(i, 4, "/*0x") == 0 )
    {
      size_t e = i + 4;
      while ( e < line.size() && isxdigit((unsigned char)line[e]) )
        e++;
      if ( e > i + 4 && e - (i + 4) <= 16 && line.compare(e, 2, "*/") == 0 )
      {
        if ( *ea == BADADDR )
          *ea = ea_t(strtoull(line.substr(i + 4, e - i - 4).c_str(), nullptr, 16));
        i = e + 2;
        if ( i < line.size() && line[i] == ' ' )
          i++;
        continue;
      }
    }
    out += line[i++];
  }
  // annotations at the end of a line leave trailing blanks
  while ( !out.empty() && (out.back() == ' ' || out.back() == '\t') )
    out.pop_back();
  return out;
}

static bool starts_with_word(const std::string &t, const char *w)
{
  size_t n = strlen(w);
  return t.compare(0, n, w) == 0 && (t.size() == n || !is_ident_char(t[n]));
}

// brace / parenthesis balance of a line, outside strings, chars and comments
struct line_scan_t
{
  int braces = 0;
  int parens = 0;
  char last = 0;                  // last significant character
  bool opens_comment = false;     // ends inside a /* comment
  bool leading_close = false;     // the first significant character is '}'
};

static line_scan_t scan_line(const std::string &t)
{
  line_scan_t r;
  bool first = true;
  for ( size_t i = 0; i < t.size(); i++ )
  {
    char c = t[i];
    if ( c == '/' && i + 1 < t.size() && t[i + 1] == '/' )
      break;
    if ( c == '/' && i + 1 < t.size() && t[i + 1] == '*' )
    {
      size_t e = t.find("*/", i + 2);
      if ( e == std::string::npos )
      {
        r.opens_comment = true;
        break;
      }
      i = e + 1;
      continue;
    }
    if ( c == '"' || c == '\'' )
    {
      size_t j = i + 1;
      while ( j < t.size() && t[j] != c )
        j += t[j] == '\\' ? 2 : 1;
      i = j;
      r.last = c;
      first = false;
      continue;
    }
    if ( c == ' ' || c == '\t' )
      continue;
    if ( first && c == '}' )
      r.leading_close = true;
    first = false;
    if ( c == '{' )
      r.braces++;
    else if ( c == '}' )
      r.braces--;
    else if ( c == '(' )
      r.parens++;
    else if ( c == ')' )
      r.parens--;
    r.last = c;
  }
  return r;
}

// Shape the code for the view: annotations out (or kept), indentation rebuilt
// from the braces, single-statement bodies of if/else/for/while, case labels
// and the continuation lines of an open parenthesis.
void shape_code(const std::string &code, bool keep_annotations,
                std::vector<std::string> *out, std::vector<ea_t> *eas)
{
  int depth = 0;
  int parens = 0;
  int pending = 0;                // single-statement bodies waiting
  bool in_comment = false;
  std::vector<int> case_depths;   // brace depths of the active case labels
  for ( const auto &raw : split_lines(code) )
  {
    ea_t ea = BADADDR;
    std::string stripped = strip_annotations(raw, &ea);
    eas->push_back(ea);
    if ( keep_annotations )
    {
      out->push_back(raw);
      continue;
    }
    std::string t = trim(stripped);
    if ( in_comment )
    {
      // a block comment keeps its own layout
      out->push_back(stripped);
      in_comment = stripped.find("*/") == std::string::npos;
      continue;
    }
    if ( t.empty() )
    {
      out->push_back(std::string());
      continue;
    }
    line_scan_t s = scan_line(t);
    bool is_case = starts_with_word(t, "case") || starts_with_word(t, "default");
    int base = s.leading_close ? qmax(depth - 1, 0) : depth;
    while ( !case_depths.empty() && case_depths.back() > base )
      case_depths.pop_back();
    int lvl = base;
    for ( int d : case_depths )
      if ( is_case ? d < base : d <= base )
        lvl++;
    if ( t[0] == '#' )
      lvl = 0;
    else if ( parens > 0 )
      lvl += pending + 1;           // continuation of an open parenthesis
    else if ( t[0] == '{' )
      lvl += qmax(pending - 1, 0);  // the brace of the last header
    else if ( !s.leading_close )
      lvl += pending;
    out->push_back(std::string(size_t(lvl * INDENT), ' ') + t);

    if ( is_case && (case_depths.empty() || case_depths.back() != depth) )
      case_depths.push_back(depth);
    depth = qmax(depth + s.braces, 0);
    parens = qmax(parens + s.parens, 0);
    in_comment = s.opens_comment;
    bool comment_only = t.compare(0, 2, "//") == 0 || (t.compare(0, 2, "/*") == 0 && s.last == 0);
    if ( comment_only || parens > 0 )
      continue;
    bool header = starts_with_word(t, "if") || starts_with_word(t, "else") || starts_with_word(t, "for")
               || starts_with_word(t, "while") || starts_with_word(t, "do")
               || (s.leading_close && t.find("else") != std::string::npos);
    if ( s.last == '{' || s.last == ';' || s.last == '}' || s.last == ':' )
      pending = 0;
    else if ( header )
      pending++;
  }
}

//------------------------------------------------------------------------------
// navigation
//------------------------------------------------------------------------------
static void jump_to_disasm(ea_t ea)
{
  // jumpto() acts on the last active disassembly view
  TWidget *w = find_widget("IDA View-A");
  if ( w != nullptr )
    activate_widget(w, true);
  jumpto(ea);
}

static ea_t annotation_in(const std::string &line, size_t from = 0)
{
  std::vector<ea_t> notes = code_annotations(line.substr(qmin(from, line.size())));
  return notes.empty() ? BADADDR : notes[0];
}

static std::string no_spaces(const std::string &s)
{
  std::string out;
  for ( char c : s )
    if ( c != ' ' && c != '\t' )
      out += c;
  return out;
}

static void add_name(view_t *v, const std::string &name, ea_t ea)
{
  std::string key = no_spaces(name);
  if ( key.empty() )
    return;
  auto p = v->names.find(key);
  if ( p == v->names.end() )
    v->names[key] = ea;
  else if ( p->second != ea )
    p->second = BADADDR;
}

// the functions and data the function refers to, by all their names
static void collect_names(view_t *v)
{
  v->names.clear();
  func_t *pfn = get_func(v->func_ea);
  if ( pfn == nullptr )
    return;
  std::set<ea_t> targets;
  func_item_iterator_t fii;
  for ( bool ok = fii.set(pfn); ok; ok = fii.next_code() )
  {
    xrefblk_t xb;
    for ( bool x = xb.first_from(fii.current(), XREF_NOFLOW); x; x = xb.next_from() )
      if ( !func_contains(pfn, xb.to) )
        targets.insert(xb.to);
  }
  for ( ea_t t : targets )
  {
    for ( const auto &n : callee_name_variants(t) )
      add_name(v, n, t);
    for ( const auto &n : demangled_names(t) )
      add_name(v, strip_templates(n), t);
  }
}

static bool is_operator_char(char c)
{
  return strchr("+-*/%=<>!&|^~[]", c) != nullptr && c != '\0';
}

// the qualified name under column 'x': "Ns::Cls<T>::f", "std::operator+",
// "Cls::~Cls"; "" if none
static std::string qualified_token(const std::string &line, size_t x)
{
  auto ident = [](char c) { return is_ident_char(c) || c == '~'; };
  if ( x >= line.size() || !ident(line[x]) )
    return std::string();
  size_t b = x;
  for ( ;; )
  {
    if ( b > 0 && ident(line[b - 1]) )
      b--;
    else if ( b >= 2 && line[b - 1] == ':' && line[b - 2] == ':' )
      b -= 2;
    else if ( b > 0 && line[b - 1] == '>' )
    {
      int depth = 0;
      size_t i = b;
      while ( i > 0 )
      {
        char c = line[--i];
        if ( c == '>' )
          depth++;
        else if ( c == '<' && --depth == 0 )
          break;
      }
      if ( depth != 0 )
        break;
      b = i;
    }
    else
    {
      break;
    }
  }
  size_t e = x;
  for ( ;; )
  {
    if ( e < line.size() && ident(line[e]) )
      e++;
    else if ( e + 1 < line.size() && line[e] == ':' && line[e + 1] == ':' )
      e += 2;
    else if ( e < line.size() && line[e] == '<' )
    {
      int depth = 0;
      size_t i = e;
      for ( ; i < line.size(); i++ )
      {
        if ( line[i] == '<' )
          depth++;
        else if ( line[i] == '>' && --depth == 0 )
          break;
        else if ( line[i] == ';' || line[i] == '(' || line[i] == ')' )
          break;
      }
      if ( i >= line.size() || line[i] != '>' )
        break;
      e = i + 1;
    }
    else
    {
      break;
    }
  }
  std::string tok = line.substr(b, e - b);
  // operator+, operator==...
  if ( tok.size() >= 8 && tok.compare(tok.size() - 8, 8, "operator") == 0 )
    while ( e < line.size() && is_operator_char(line[e]) )
      tok += line[e++];
  return tok;
}

// the address of the name or number under column 'x' (*is_name tells which
// one), or of the annotation under it
static ea_t target_at(const view_t &v, const std::string &line, int x, bool *is_name)
{
  *is_name = false;
  if ( x < 0 || size_t(x) >= line.size() )
    return BADADDR;
  // inside an annotation
  for ( size_t p = line.find("/*0x"); p != std::string::npos; p = line.find("/*0x", p + 1) )
  {
    size_t e = line.find("*/", p + 4);
    if ( e != std::string::npos && size_t(x) >= p && size_t(x) < e + 2 )
      return annotation_in(line, p);
  }
  // a name the function refers to, possibly qualified
  std::string q = no_spaces(qualified_token(line, size_t(x)));
  for ( const std::string &key : { q, strip_templates(q) } )
  {
    auto p = v.names.find(key);
    if ( !key.empty() && p != v.names.end() && p->second != BADADDR )
    {
      *is_name = true;
      return p->second;
    }
  }
  // any other name or a number under the cursor
  size_t b = size_t(x);
  if ( !is_ident_char(line[b]) )
    return BADADDR;
  while ( b > 0 && is_ident_char(line[b - 1]) )
    b--;
  size_t e = size_t(x);
  while ( e < line.size() && is_ident_char(line[e]) )
    e++;
  std::string tok = line.substr(b, e - b);
  if ( keywords().count(tok) != 0 )
    return BADADDR;
  if ( isdigit((unsigned char)tok[0]) && tok.compare(0, 2, "0x") != 0 )
    return BADADDR;
  ea_t ea = parse_address(tok);
  *is_name = ea != BADADDR && !isdigit((unsigned char)tok[0]);
  return ea;
}

// a function worth decompiling: not a library function, a thunk or an import
static bool decompilable(ea_t ea)
{
  func_t *f = get_func(ea);
  return f != nullptr && f->start_ea == ea && (f->flags & (FUNC_LIB | FUNC_THUNK)) == 0;
}

static bool idaapi view_dblclick(TWidget *cv, int shift, void *ud)
{
  view_t *v = static_cast<view_t *>(ud);
  int x = 0;
  int y = 0;
  place_t *pl = get_custom_viewer_place(cv, false, &x, &y);
  if ( pl == nullptr )
    return false;
  int n = int(static_cast<simpleline_place_t *>(pl)->n);
  if ( n < 0 || size_t(n) >= v->lines.size() )
    return false;
  std::string line = tag_removed(v->lines[n].line);
  bool is_name = false;
  ea_t target = target_at(*v, line, x, &is_name);
  // another function: its Agy-Rays Decompiler view, like Hex-Rays does (Shift+double
  // click goes to the disassembly instead)
  if ( is_name && target != v->func_ea && (shift & VES_SHIFT) == 0
    && g_open_function != nullptr && decompilable(target) )
  {
    g_open_function(target);
    return true;
  }
  // the address of the line, or of the closest line above
  for ( int i = n; target == BADADDR && i >= 0; i-- )
    target = size_t(i) < v->line_eas.size() ? v->line_eas[i] : BADADDR;
  if ( target == BADADDR )
    return false;
  jump_to_disasm(target);
  return true;
}

static void idaapi view_close(TWidget *w, void *ud)
{
  g_views.erase(w);
  delete static_cast<view_t *>(ud);
}

static const custom_viewer_handlers_t view_handlers(
        nullptr,          // keyboard
        nullptr,          // popup
        nullptr,          // mouse_moved
        nullptr,          // click
        view_dblclick,
        nullptr,          // curpos
        view_close);

//------------------------------------------------------------------------------
static const char TITLE_PREFIX[] = "Agy-Rays Decompiler: ";

static view_t *find_view(ea_t func_ea)
{
  for ( auto &kv : g_views )
    if ( kv.second->func_ea == func_ea )
      return kv.second;
  return nullptr;
}

// "Agy-Rays Decompiler: main"
static std::string view_title(ea_t func_ea)
{
  qstring name;
  get_func_name(&name, func_ea);
  return std::string(TITLE_PREFIX) + (name.empty() ? hex_str(func_ea).c_str() : name.c_str());
}

// Show 'lines' (already colored) in the view of 'func_ea', creating it if
// needed. 'display' false leaves a new widget undisplayed: IDA places it
// itself when it restores a desktop.
static TWidget *show_lines(ea_t func_ea, const std::vector<std::string> &lines,
                           const std::string &code, const std::vector<ea_t> &eas = std::vector<ea_t>(),
                           bool display = true)
{
  view_t *v = find_view(func_ea);
  bool created = v == nullptr;
  if ( created )
  {
    v = new view_t;
    v->func_ea = func_ea;
  }
  v->lines.clear();
  for ( const auto &l : lines )
    v->lines.push_back(simpleline_t(l.c_str()));
  if ( v->lines.empty() )
    v->lines.push_back(simpleline_t(""));
  v->line_eas = eas;
  v->line_eas.resize(v->lines.size(), BADADDR);
  v->code = code;
  collect_names(v);

  simpleline_place_t s1(0);
  simpleline_place_t s2(int(v->lines.size() - 1));
  if ( created )
  {
    std::string title = view_title(func_ea);
    // a view left from an earlier session of the plugin
    TWidget *old = find_widget(title.c_str());
    if ( old != nullptr )
      close_widget(old, 0);
    v->widget = create_custom_viewer(title.c_str(), &s1, &s2, &s1, nullptr,
                                     &v->lines, &view_handlers, v);
    if ( v->widget == nullptr )
    {
      delete v;
      log_error("cannot create the view '%s'", title.c_str());
      return nullptr;
    }
    g_views[v->widget] = v;
    if ( display )
      display_widget(v->widget, WOPN_DP_TAB | WOPN_RESTORE);
  }
  else
  {
    set_custom_viewer_range(v->widget, &s1, &s2);
    jumpto(v->widget, &s1, 0, 0);
    refresh_custom_viewer(v->widget);
    if ( display )
      activate_widget(v->widget, true);
  }
  return v->widget;
}

static std::vector<std::string> status_lines(const std::vector<std::string> &status)
{
  std::vector<std::string> lines;
  for ( const auto &s : status )
    lines.push_back(col(COLOR_AUTOCMT, "// " + clean_line(s)));
  return lines;
}

void view_show_status(ea_t func_ea, const std::vector<std::string> &status)
{
  show_lines(func_ea, status_lines(status), std::string());
}

// the summary as a block comment ("/*\n * ...\n */\n"), "" if empty
static std::string summary_comment(const std::string &summary)
{
  if ( trim(summary).empty() )
    return std::string();
  std::string code = "/*\n";
  for ( const auto &l : split_lines(summary) )
  {
    std::string t = l;
    // a "*/" inside would end the block early
    for ( size_t p = t.find("*/"); p != std::string::npos; p = t.find("*/", p) )
      t.replace(p, 2, "* /");
    code += t.empty() ? " *\n" : " * " + t + "\n";
  }
  return code + " */\n";
}

static void result_lines(const cache_entry_t &e, cache_state_t state,
                         std::vector<std::string> *out, std::vector<ea_t> *out_eas, std::string *out_code)
{
  std::vector<std::string> &lines = *out;
  auto note = [&](color_t c, const std::string &text)
  {
    for ( const auto &l : split_lines(text) )
      lines.push_back(col(c, "// " + clean_line(l)));
  };
  note(COLOR_AUTOCMT, strfmt("Agy-Rays Decompiler: C reconstructed by %s (%s, %s) from the disassembly. "
                             "Plausible, not proven: check it against the listing.",
                             model_display_name(e.model).c_str(), model_used_str(e).c_str(), e.date.c_str()));
  if ( e.input_tokens > 0 || e.output_tokens > 0 )
    note(COLOR_AUTOCMT, strfmt("Usage: %s, counted against your Antigravity plan quota.",
                               usage_str(e.input_tokens, e.output_tokens, e.thinking_tokens).c_str()));
  if ( e.rounds > 0 )
    note(COLOR_AUTOCMT, strfmt("Context asked by the model: %d extra round(s).", e.rounds));
  if ( state == CS_STALE )
    note(COLOR_ERROR, "STALE: the names of the called functions changed since this was generated "
                      "(Agy-Rays Decompiler/Regenerate).");
  for ( const auto &w : e.warnings )
    note(COLOR_ERROR, "WARNING: " + w);
  for ( const auto &u : e.uncertain )
    note(COLOR_MACRO, "UNCERTAIN " + u.address + ": " + u.reason);
  for ( const auto &m : e.missing )
    note(COLOR_ERROR, "CONTEXT NOT GIVEN: " + m);
  lines.push_back(std::string());

  // the header comment written by the model, before the code
  std::string code = summary_comment(e.summary) + e.code;

  // the header notes have no address
  out_eas->assign(lines.size(), BADADDR);
  std::vector<std::string> shaped;
  shape_code(code, settings().show_annotations, &shaped, out_eas);
  highlighter_t hl;
  std::string shown;
  for ( const auto &l : shaped )
  {
    lines.push_back(hl.line(clean_line(l)));
    shown += l + "\n";
  }
  *out_code = shown;
}

void view_show_result(ea_t func_ea, const cache_entry_t &e, cache_state_t state)
{
  std::vector<std::string> lines;
  std::vector<ea_t> eas;
  std::string code;
  result_lines(e, state, &lines, &eas, &code);
  show_lines(func_ea, lines, code, eas, true);
}

//------------------------------------------------------------------------------
// desktop: IDA saves the open views with the database and asks for them again
// when it reopens it
//------------------------------------------------------------------------------
static const char CFG_FUNC[] = "agyrays_func";

void view_get_config(const TWidget *w, jobj_t *cfg)
{
  auto p = g_views.find(const_cast<TWidget *>(w));
  if ( p != g_views.end() && cfg != nullptr )
    cfg->put(CFG_FUNC, int64(p->second->func_ea));
}

TWidget *view_create_for_desktop(const char *title, const jobj_t *cfg)
{
  if ( title == nullptr || cfg == nullptr || strncmp(title, TITLE_PREFIX, sizeof(TITLE_PREFIX) - 1) != 0 )
    return nullptr;
  int64 v = 0;
  if ( !cfg->get(&v, CFG_FUNC) )
    return nullptr;
  ea_t func_ea = ea_t(v);
  func_t *pfn = get_func(func_ea);
  if ( pfn == nullptr || pfn->start_ea != func_ea )
    return nullptr;
  std::vector<std::string> lines;
  std::vector<ea_t> eas;
  std::string code;
  cache_entry_t e;
  cache_state_t st = cache_load(func_ea, &e);
  if ( st != CS_NONE )
    result_lines(e, st, &lines, &eas, &code);
  else
    lines = status_lines({ "Agy-Rays Decompiler: no cached result for this function (never finished, or its bytes changed).",
                           "Agy-Rays Decompiler/Regenerate decompiles it." });
  return show_lines(func_ea, lines, code, eas, false);
}

ea_t view_function(TWidget *w)
{
  auto p = g_views.find(w);
  return p == g_views.end() ? BADADDR : p->second->func_ea;
}

std::string view_code(TWidget *w)
{
  auto p = g_views.find(w);
  return p == g_views.end() ? std::string() : p->second->code;
}

void view_close_all()
{
  std::vector<TWidget *> ws;
  for ( auto &kv : g_views )
    ws.push_back(kv.first);
  for ( TWidget *w : ws )
    close_widget(w, 0);
  // the close callback deletes the views; drop what is left anyway
  for ( auto &kv : g_views )
    delete kv.second;
  g_views.clear();
}

void view_refresh_all()
{
  std::vector<ea_t> funcs;
  for ( const auto &kv : g_views )
    if ( !kv.second->code.empty() )
      funcs.push_back(kv.second->func_ea);
  for ( ea_t ea : funcs )
  {
    cache_entry_t e;
    cache_state_t st = cache_load(ea, &e);
    if ( st == CS_NONE )
      continue;
    std::vector<std::string> lines;
    std::vector<ea_t> eas;
    std::string code;
    result_lines(e, st, &lines, &eas, &code);
    show_lines(ea, lines, code, eas, false);
  }
}

void view_set_open_function(void (*cb)(ea_t func_ea))
{
  g_open_function = cb;
}

} // namespace agyrays
