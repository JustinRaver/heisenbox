// strnlen and strdup are POSIX, which glibc hides under -std=c23.
#define _DEFAULT_SOURCE

#include "demangle.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LONGEST_MANGLED 4096
#define DEEPEST_TYPE 32
#define DEEPEST_RUST_PATH 200

typedef struct {
  const char *start, *at, *end;
  char out[2 * LONGEST_MANGLED];
  size_t length;
  int depth;
  bool quiet;           // reads without writing
  bool rust;            // the C++ scheme, used by an older compiler of Rust
} demangler_t;

static char peek(const demangler_t *d) { return d->at < d->end ? *d->at : 0; }

static bool eat(demangler_t *d, char c) {
  if (peek(d) != c) return false;
  d->at++;
  return true;
}

static bool digit(char c) { return c >= '0' && c <= '9'; }

static bool one_of(char c, const char *set) { return c && strchr(set, c); }

static bool emit(demangler_t *d, const char *piece, size_t length) {
  if (d->quiet) return true;
  if (length >= sizeof d->out - d->length) return false;
  memcpy(d->out + d->length, piece, length);
  d->length += length;
  d->out[d->length] = 0;
  return true;
}

static bool emit_text(demangler_t *d, const char *text) { return emit(d, text, strlen(text)); }

// ---- C++ ----

static bool source_name(demangler_t *d, const char **name, size_t *length) {
  size_t n = 0;
  if (!digit(peek(d))) return false;
  while (digit(peek(d))) {
    n = n * 10 + (size_t)(*d->at++ - '0');
    if (n > (size_t)(d->end - d->at)) return false;
  }
  if (!n) return false;
  *name = d->at;
  *length = n;
  d->at += n;
  return true;
}

// A name as written in the source: compilers give names of their own to what has none.
static bool emit_name(demangler_t *d, const char *name, size_t length) {
  if (length > 10 && !memcmp(name, "_GLOBAL__N", 10)) return emit_text(d, "(anonymous namespace)");
  if (length > 2 && !memcmp(name, "$_", 2)) return emit_text(d, "{lambda}");
  return emit(d, name, length);
}

static bool skip_source_name(demangler_t *d) {
  const char *name;
  size_t length;
  return source_name(d, &name, &length);
}

static bool skip_abi_tags(demangler_t *d) {
  while (eat(d, 'B'))
    if (!skip_source_name(d)) return false;
  return true;
}

static bool skip_type(demangler_t *d);
static bool nested_name(demangler_t *d, bool write);
static bool local_name(demangler_t *d, bool write);
static bool nameless(demangler_t *d, bool write);

static bool skip_template_argument(demangler_t *d) {
  if (peek(d) == 'X') return false;  // expressions are not understood
  if (eat(d, 'L')) {
    if (peek(d) == '_' || !skip_type(d)) return false;
    while (peek(d) && peek(d) != 'E') d->at++;
    return eat(d, 'E');
  }
  if (eat(d, 'J')) {
    if (++d->depth > DEEPEST_TYPE) return false;
    while (!eat(d, 'E'))
      if (!skip_template_argument(d)) return false;
    d->depth--;
    return true;
  }
  return skip_type(d);
}

static bool skip_template_arguments(demangler_t *d) {
  if (!eat(d, 'I') || ++d->depth > DEEPEST_TYPE) return false;
  while (!eat(d, 'E'))
    if (!skip_template_argument(d)) return false;
  d->depth--;
  return true;
}

static bool skip_optional_arguments(demangler_t *d) { return peek(d) != 'I' || skip_template_arguments(d); }

// S_, S<number>_, or one of the abbreviations for names of the standard library.
static bool skip_substitution(demangler_t *d) {
  if (!eat(d, 'S')) return false;
  if (eat(d, 't')) return !digit(peek(d)) || (skip_source_name(d) && skip_abi_tags(d));
  if (one_of(peek(d), "absiod")) {
    d->at++;
    return true;
  }
  while (digit(peek(d)) || (peek(d) >= 'A' && peek(d) <= 'Z')) d->at++;
  return eat(d, '_');
}

static bool skip_template_parameter(demangler_t *d) {
  if (!eat(d, 'T')) return false;
  while (digit(peek(d))) d->at++;
  return eat(d, '_');
}

static bool skip_function_type(demangler_t *d) {
  eat(d, 'Y');
  while (!eat(d, 'E')) {
    if ((peek(d) == 'R' || peek(d) == 'O') && d->end - d->at > 1 && d->at[1] == 'E') d->at++;
    else if (!skip_type(d)) return false;
  }
  return true;
}

static bool skip_extended_type(demangler_t *d) {
  if (eat(d, 'p') || eat(d, 'o')) return skip_type(d);  // pack expansion, noexcept function
  if (!one_of(peek(d), "adefhisucn")) return false;
  d->at++;
  return true;
}

static bool skip_type_here(demangler_t *d) {
  char c = peek(d);
  if (digit(c)) return skip_source_name(d) && skip_abi_tags(d) && skip_optional_arguments(d);
  if (c == 'S') return skip_substitution(d) && skip_optional_arguments(d);
  if (c == 'T') return skip_template_parameter(d) && skip_optional_arguments(d);
  if (c == 'N') return nested_name(d, false);
  if (c == 'Z') return local_name(d, false) && skip_optional_arguments(d);
  if (c == 'U') return nameless(d, false);
  if (!c) return false;
  d->at++;
  if (one_of(c, "vwbcahstijlmxynofdegz")) return true;
  if (one_of(c, "rVKPROCG")) return skip_type(d);
  if (c == 'D') return skip_extended_type(d);
  if (c == 'F') return skip_function_type(d);
  if (c == 'M') return skip_type(d) && skip_type(d);
  if (c == 'u') return skip_source_name(d) && skip_optional_arguments(d);
  if (c != 'A') return false;
  while (digit(peek(d))) d->at++;
  return eat(d, '_') && skip_type(d);
}

static bool skip_type(demangler_t *d) {
  if (++d->depth > DEEPEST_TYPE) return false;
  bool understood = skip_type_here(d);
  d->depth--;
  return understood;
}

static bool rust_hash(const char *name, size_t length) {
  if (length != 17 || name[0] != 'h') return false;
  for (size_t i = 1; i < length; i++)
    if (!one_of(name[i], "0123456789abcdef")) return false;
  return true;
}

static const struct {
  char code[3];
  const char *means;
} operators[] = {
    {"nw", " new"}, {"na", " new[]"}, {"dl", " delete"}, {"da", " delete[]"}, {"aw", " co_await"},
    {"ps", "+"}, {"ng", "-"}, {"ad", "&"}, {"de", "*"}, {"co", "~"}, {"pl", "+"}, {"mi", "-"}, {"ml", "*"}, {"dv", "/"},
    {"rm", "%"}, {"an", "&"}, {"or", "|"}, {"eo", "^"}, {"aS", "="}, {"pL", "+="}, {"mI", "-="}, {"mL", "*="},
    {"dV", "/="}, {"rM", "%="}, {"aN", "&="}, {"oR", "|="}, {"eO", "^="}, {"ls", "<<"}, {"rs", ">>"}, {"lS", "<<="},
    {"rS", ">>="}, {"eq", "=="}, {"ne", "!="}, {"lt", "<"}, {"gt", ">"}, {"le", "<="}, {"ge", ">="}, {"ss", "<=>"},
    {"nt", "!"}, {"aa", "&&"}, {"oo", "||"}, {"pp", "++"}, {"mm", "--"}, {"cm", ","}, {"pm", "->*"}, {"pt", "->"},
    {"cl", "()"}, {"ix", "[]"}};

static bool operator_name(demangler_t *d, bool write) {
  if (d->end - d->at < 2) return false;
  const char *code = d->at;
  d->at += 2;
  if (!memcmp(code, "cv", 2)) return skip_type(d) && (!write || emit_text(d, "operator (...)"));
  for (size_t i = 0; i < sizeof operators / sizeof *operators; i++)
    if (!memcmp(code, operators[i].code, 2)) return !write || (emit_text(d, "operator") && emit_text(d, operators[i].means));
  return false;
}

static bool skip_count(demangler_t *d) {
  while (digit(peek(d))) d->at++;
  return eat(d, '_');
}

// A lambda, Ul <parameters> E [<number>] _, or another type without a name, Ut [<number>] _.
static bool nameless(demangler_t *d, bool write) {
  if (!eat(d, 'U')) return false;
  if (eat(d, 't')) return skip_count(d) && (!write || emit_text(d, "{unnamed}"));
  if (!eat(d, 'l')) return false;
  while (!eat(d, 'E'))
    if (!skip_type(d)) return false;
  return skip_count(d) && (!write || emit_text(d, "{lambda}"));
}

// The standard library has abbreviations for names that are used a lot.
static const char *abbreviated(char c) {
  switch (c) {
    case 'a': return "allocator";
    case 'b': return "basic_string";
    case 's': return "string";
    case 'i': return "istream";
    case 'o': return "ostream";
    case 'd': return "iostream";
    default: return NULL;
  }
}

static bool ends_with(const demangler_t *d, const char *end) {
  size_t length = strlen(end);
  return d->length >= length && !memcmp(d->out + d->length - length, end, length);
}

// N [qualifiers] component... E. Nested names inside template arguments are only skipped.
static bool nested_name(demangler_t *d, bool write) {
  if (!eat(d, 'N')) return false;
  while (one_of(peek(d), "rVK")) d->at++;
  if (!eat(d, 'R')) eat(d, 'O');
  const char *last = NULL;
  size_t last_length = 0, components = 0;
  bool finished = false;  // after a constructor or destructor
  while (!eat(d, 'E')) {
    char c = peek(d);
    if (c == 'I') {
      if (!components || !skip_template_arguments(d) || (write && !emit(d, "<...>", 5))) return false;
      continue;
    }
    if (c == 'B') {
      if (!skip_abi_tags(d)) return false;
      continue;
    }
    if (finished) return false;
    eat(d, 'L');
    c = peek(d);
    // What calls a lambda is the lambda, for people.
    if (write && c == 'c' && d->end - d->at > 1 && d->at[1] == 'l' && ends_with(d, "{lambda}")) {
      d->at += 2;
      components++;
      continue;
    }
    if (write && components && !emit(d, "::", 2)) return false;
    if (c == 'U') {
      if (!nameless(d, write)) return false;
    } else if (c >= 'a' && c <= 'z') {
      if (!operator_name(d, write)) return false;
    } else if (digit(c)) {
      if (!source_name(d, &last, &last_length)) return false;
      if (write && components && peek(d) == 'E' && rust_hash(last, last_length)) {
        d->rust = true;
        d->out[d->length -= 2] = 0;
      } else if (write && !emit_name(d, last, last_length)) {
        return false;
      }
    } else if (c == 'C' || c == 'D') {
      d->at++;
      if (!last || !one_of(peek(d), c == 'C' ? "1234" : "0124")) return false;
      d->at++;
      if (write && ((c == 'D' && !emit(d, "~", 1)) || !emit(d, last, last_length))) return false;
      finished = true;
    } else if (!components && c == 'S' && d->end - d->at > 1 && d->at[1] == 't') {
      d->at += 2;
      if (write && !emit(d, "std", 3)) return false;
    } else if (!components && c == 'S' && d->end - d->at > 1 && abbreviated(d->at[1])) {
      last = abbreviated(d->at[1]);
      last_length = strlen(last);
      d->at += 2;
      if (write && (!emit_text(d, "std::") || !emit_text(d, last))) return false;
    } else if (!components && !write && (c == 'S' || c == 'T')) {
      if (!(c == 'S' ? skip_substitution(d) : skip_template_parameter(d))) return false;
    } else {
      return false;
    }
    components++;
  }
  return components > 0;
}

// The legacy scheme of Rust writes the characters that C++ names cannot have as $..$ and "::" as "..".
static bool unescape_rust(char *name) {
  static const struct {
    const char *code;
    char means;
  } escapes[] = {{"$SP$", '@'}, {"$BP$", '*'}, {"$RF$", '&'}, {"$LT$", '<'},   {"$GT$", '>'},
                 {"$LP$", '('}, {"$RP$", ')'}, {"$C$", ','},  {"$u20$", ' '},  {"$u22$", '"'},
                 {"$u27$", '\''}, {"$u2b$", '+'}, {"$u3b$", ';'}, {"$u3d$", '='}, {"$u5b$", '['},
                 {"$u5d$", ']'}, {"$u7b$", '{'}, {"$u7d$", '}'}, {"$u7e$", '~'}};
  char *to = name;
  for (const char *from = name; *from;) {
    bool starts_component = from == name || (from - name >= 2 && from[-1] == ':' && from[-2] == ':');
    if (starts_component && from[0] == '_' && from[1] == '$') from++;
    if (from[0] == '.' && from[1] == '.') {
      *to++ = ':', *to++ = ':', from += 2;
    } else if (*from == '$') {
      size_t i = 0, count = sizeof escapes / sizeof *escapes;
      while (i < count && strncmp(from, escapes[i].code, strlen(escapes[i].code))) i++;
      if (i == count) return false;
      *to++ = escapes[i].means;
      from += strlen(escapes[i].code);
    } else {
      *to++ = *from++;
    }
  }
  *to = 0;
  return true;
}

static bool unqualified_name(demangler_t *d) {
  if (d->end - d->at > 1 && d->at[0] == 'S' && d->at[1] == 't') {
    d->at += 2;
    if (!emit(d, "std::", 5)) return false;
  }
  eat(d, 'L');
  const char *name;
  size_t length;
  if (peek(d) == 'U') return nameless(d, true);
  if (peek(d) >= 'a' && peek(d) <= 'z') {
    if (!operator_name(d, true)) return false;
  } else if (!source_name(d, &name, &length) || !emit_name(d, name, length)) {
    return false;
  }
  if (!skip_abi_tags(d)) return false;
  return peek(d) != 'I' || (skip_template_arguments(d) && emit(d, "<...>", 5));
}

static bool cpp_name(demangler_t *d) {
  char c = peek(d);
  return c == 'N' ? nested_name(d, true) : c == 'Z' ? local_name(d, true) : unqualified_name(d);
}

// Z <function with its parameters> E <name>: something that is defined inside of a function.
static bool local_name(demangler_t *d, bool write) {
  bool before = d->quiet;
  if (!eat(d, 'Z') || ++d->depth > DEEPEST_TYPE) return false;
  d->quiet |= !write;
  if (!cpp_name(d)) return false;
  while (!eat(d, 'E'))
    if (!skip_type(d)) return false;
  if (peek(d) == 's' || peek(d) == 'd' || !emit_text(d, "::") || !cpp_name(d)) return false;
  if (eat(d, '_')) {  // which one of several with this name
    bool long_form = eat(d, '_');
    while (digit(peek(d))) d->at++;
    if (long_form && !eat(d, '_')) return false;
  }
  d->quiet = before;
  d->depth--;
  return true;
}

// ---- Rust, https://doc.rust-lang.org/rustc/symbol-mangling/v0.html ----

static bool rust_path(demangler_t *d);
static bool rust_type(demangler_t *d);
static bool rust_const(demangler_t *d);

static bool deeper(demangler_t *d, bool (*part)(demangler_t *)) {
  if (++d->depth > DEEPEST_RUST_PATH) return false;
  bool understood = part(d);
  d->depth--;
  return understood;
}

static bool quietly(demangler_t *d, bool (*part)(demangler_t *)) {
  bool before = d->quiet;
  d->quiet = true;
  bool understood = part(d);
  d->quiet = before;
  return understood;
}

// The value of a number that is too large is wrong, but only the hash of a crate can be that large.
static bool base_62(demangler_t *d, uint64_t *value) {
  uint64_t n = 0;
  if (eat(d, '_')) return *value = 0, true;
  while (!eat(d, '_')) {
    char c = peek(d);
    if (digit(c)) n = n * 62 + (uint64_t)(c - '0');
    else if (c >= 'a' && c <= 'z') n = n * 62 + 10 + (uint64_t)(c - 'a');
    else if (c >= 'A' && c <= 'Z') n = n * 62 + 36 + (uint64_t)(c - 'A');
    else return false;
    d->at++;
  }
  return *value = n + 1, true;
}

// A number that is only needed to tell equal names apart, if it is there.
static bool skip_number(demangler_t *d, char mark) {
  uint64_t value;
  return !eat(d, mark) || base_62(d, &value);
}

static bool rust_identifier(demangler_t *d, const char **name, size_t *length) {
  if (!skip_number(d, 's')) return false;
  if (eat(d, 'u') && !d->quiet) return false;  // Punycode is not understood
  size_t n = 0;
  if (!digit(peek(d))) return false;
  if (!eat(d, '0')) {
    while (digit(peek(d))) {
      n = n * 10 + (size_t)(*d->at++ - '0');
      if (n > (size_t)(d->end - d->at)) return false;
    }
  }
  eat(d, '_');
  if (n > (size_t)(d->end - d->at)) return false;
  *name = d->at;
  *length = n;
  d->at += n;
  return true;
}

// B<place>: what stands at an earlier place of the name comes once more.
static bool rust_repeat(demangler_t *d, bool (*part)(demangler_t *)) {
  uint64_t place, here = (uint64_t)(d->at - d->start) - 1;
  if (!base_62(d, &place) || place >= here) return false;
  if (d->quiet) return true;
  const char *after = d->at;
  d->at = d->start + place;
  bool understood = part(d);
  d->at = after;
  return understood;
}

static bool rust_nested(demangler_t *d) {
  const char *name;
  size_t length;
  char space = peek(d);
  if (!space) return false;
  d->at++;
  if (!rust_path(d) || !rust_identifier(d, &name, &length)) return false;
  if (space >= 'a' && space <= 'z') return !length || (emit_text(d, "::") && emit(d, name, length));
  if (space < 'A' || space > 'Z') return false;
  char other[] = {space, 0};
  if (!emit_text(d, "::{") || !emit_text(d, space == 'C' ? "closure" : space == 'S' ? "shim" : other)) return false;
  return (!length || (emit_text(d, ":") && emit(d, name, length))) && emit_text(d, "}");
}

static bool rust_generic_argument(demangler_t *d) {
  if (peek(d) == 'L') return skip_number(d, 'L');
  return eat(d, 'K') ? rust_const(d) : rust_type(d);
}

static bool rust_path_here(demangler_t *d) {
  const char *name;
  size_t length;
  char kind = peek(d);
  if (!kind) return false;
  d->at++;
  switch (kind) {
    case 'B': return rust_repeat(d, rust_path);
    case 'C': return rust_identifier(d, &name, &length) && emit(d, name, length);
    case 'N': return rust_nested(d);
    case 'I':
      if (!rust_path(d)) return false;
      while (!eat(d, 'E'))
        if (!quietly(d, rust_generic_argument)) return false;
      return emit_text(d, "<...>");
    case 'M':
    case 'X':  // where the implementation stands, then what it is for
      if (!skip_number(d, 's') || !quietly(d, rust_path)) return false;
      [[fallthrough]];
    case 'Y':
      if (!emit_text(d, "<") || !rust_type(d)) return false;
      return (kind == 'M' || (emit_text(d, " as ") && rust_path(d))) && emit_text(d, ">");
    default: return false;
  }
}

static bool rust_path(demangler_t *d) { return deeper(d, rust_path_here); }

static bool rust_function_type(demangler_t *d) {
  const char *name;
  size_t length;
  if (!skip_number(d, 'G')) return false;
  eat(d, 'U');
  if (eat(d, 'K') && !eat(d, 'C') && !rust_identifier(d, &name, &length)) return false;
  while (!eat(d, 'E'))
    if (!rust_type(d)) return false;
  return rust_type(d);
}

static bool rust_binding(demangler_t *d) {
  const char *name;
  size_t length;
  return rust_identifier(d, &name, &length) && rust_type(d);
}

static bool rust_dynamic_type(demangler_t *d) {
  if (!emit_text(d, "dyn ") || !skip_number(d, 'G')) return false;
  for (size_t i = 0; !eat(d, 'E'); i++) {
    if ((i && !emit_text(d, " + ")) || !rust_path(d)) return false;
    while (eat(d, 'p'))
      if (!quietly(d, rust_binding)) return false;
  }
  return peek(d) == 'L' && skip_number(d, 'L');
}

static bool rust_tuple(demangler_t *d) {
  if (!emit_text(d, "(")) return false;
  for (size_t i = 0; !eat(d, 'E'); i++)
    if ((i && !emit_text(d, ", ")) || !rust_type(d)) return false;
  return emit_text(d, ")");
}

static bool rust_type_here(demangler_t *d) {
  static const char *const basic[] = {
      "i8", "bool", "char", "f64", "str", "f32", NULL, "u8", "isize", "usize", NULL, "i32", "u32",
      "i128", "u128", "_", NULL, NULL, "i16", "u16", "()", "...", NULL, "i64", "u64", "!"};
  char c = peek(d);
  if (one_of(c, "CMXYNI")) return rust_path(d);
  if (!c) return false;
  d->at++;
  if (c >= 'a' && c <= 'z') return basic[c - 'a'] && emit_text(d, basic[c - 'a']);
  switch (c) {
    case 'A': return emit_text(d, "[") && rust_type(d) && quietly(d, rust_const) && emit_text(d, "; ...]");
    case 'B': return rust_repeat(d, rust_type);
    case 'D': return rust_dynamic_type(d);
    case 'F': return quietly(d, rust_function_type) && emit_text(d, "fn(...)");
    case 'O': return emit_text(d, "*mut ") && rust_type(d);
    case 'P': return emit_text(d, "*const ") && rust_type(d);
    case 'Q': return skip_number(d, 'L') && emit_text(d, "&mut ") && rust_type(d);
    case 'R': return skip_number(d, 'L') && emit_text(d, "&") && rust_type(d);
    case 'S': return emit_text(d, "[") && rust_type(d) && emit_text(d, "]");
    case 'T': return rust_tuple(d);
    default: return false;
  }
}

static bool rust_type(demangler_t *d) { return deeper(d, rust_type_here); }

// Constants are always read quietly.
static bool rust_const_here(demangler_t *d) {
  char c = peek(d);
  if (!c) return false;
  d->at++;
  if (c == 'p') return true;
  if (c == 'B') return rust_repeat(d, rust_const);
  if (c == 'Q' || c == 'R') return rust_const(d);
  if (c == 'A' || c == 'T') {
    while (!eat(d, 'E'))
      if (!rust_const(d)) return false;
    return true;
  }
  if (c < 'a' || c > 'z') return false;
  eat(d, 'n');
  while (digit(peek(d)) || (peek(d) >= 'a' && peek(d) <= 'f')) d->at++;
  return eat(d, '_');
}

static bool rust_const(demangler_t *d) { return deeper(d, rust_const_here); }

static bool rust_name(demangler_t *d) {
  if (!rust_path(d)) return false;
  // The crate for which generic code of another one was compiled, then additions of the linker.
  if (peek(d) >= 'A' && peek(d) <= 'Z' && !quietly(d, rust_path)) return false;
  return d->at == d->end || one_of(peek(d), ".$");
}

// ---- both ----

char *demangle(const char *name) {
  size_t length = strnlen(name, LONGEST_MANGLED + 1);
  if (length > LONGEST_MANGLED || length < 3 || name[0] != '_') return NULL;
  demangler_t d = {.start = name + 2, .at = name + 2, .end = name + length};
  if (name[1] == 'R') return rust_name(&d) ? strdup(d.out) : NULL;
  if (name[1] != 'Z' || !cpp_name(&d)) return NULL;
  return !d.rust || unescape_rust(d.out) ? strdup(d.out) : NULL;
}
