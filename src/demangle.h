// Turns the names that compilers of C++ and Rust give to functions into the names in the source,
// without parameters and with <...> for the arguments of templates.
#ifndef HEISENBOX_DEMANGLE_H
#define HEISENBOX_DEMANGLE_H

// To be freed by the caller. Null if there is nothing to translate, or if the name is not fully
// understood.
char *demangle(const char *name);

#endif
