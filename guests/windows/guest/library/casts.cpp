/* Test real MSVC x64 RTTI, without linking a C++ runtime. The compiler
 * references type_info's vtable but never calls a type_info method. */
extern "C" void *type_vtable asm("??_7type_info@@6B@");
void *type_vtable;
struct Left { virtual int left() { return 1; } };
struct Right { virtual int right() { return 2; } };
struct Both : Left, Right {};
struct Other : Left {};
__declspec(noinline) static int probe(Right *p, Both *expected)
{
    return dynamic_cast<Both *>(p) == expected && dynamic_cast<Left *>(p) == static_cast<Left *>(expected) &&
           !dynamic_cast<Other *>(p);
}
extern "C" __declspec(dllexport) unsigned long long casts()
{
    Both both;
    Right right;
    return probe(&both, &both) && probe(&right, nullptr) && probe(nullptr, nullptr);
}
