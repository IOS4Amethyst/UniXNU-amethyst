// Built by check-load-member-function-pointer.sh. Each function's code is checked there.
struct Base { virtual int a(); virtual int changed(int); int plain(int); virtual ~Base(); };
struct Own : Base { int changed(int) override; };
typedef void (*fn)(void);
#define CAST(t, self, f) ((t)__builtin_load_member_function_pointer(*(self), f))
extern "C" {
bool overridden(Base *root, Base *driver) { return CAST(fn, root, &Base::changed) != CAST(fn, driver, &Base::changed); }
const void *opaque(Base *b) { return CAST(const void *, b, &Base::changed); }
int call(Base *b, int x) { return CAST(int (*)(Base *, int), b, &Base::changed)(b, x); }
const void *fallback(Base *); const void *with_fallback(Base *b) { return CAST(const void *, b, &Base::changed) ?: fallback(b); }
const void *plain_fallback(Base *b) { return CAST(const void *, b, &Base::plain) ?: fallback(b); }
const void *direct(Base *b) { return CAST(const void *, b, &Base::plain); }
}
#ifdef BAD1
const void *bad(Base *b, int (Base::*f)(int)) { return __builtin_load_member_function_pointer(*b, f); }
#endif
#ifdef BAD2
const void *bad(int *b) { return __builtin_load_member_function_pointer(*b, &Base::changed); }
#endif
