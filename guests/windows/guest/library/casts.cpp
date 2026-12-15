/* Test real MSVC x64 RTTI, without linking a C++ runtime. The compiler
 * references type_info's vtable but never calls a type_info method. */
extern "C" void *type_vtable asm("??_7type_info@@6B@");
void *type_vtable;
struct Left { virtual int left() { return 1; } };
struct Right { virtual int right() { return 2; } };
struct Both : Left, Right {};
struct Other : Left {};
struct A : virtual Left { int left() override { return 3; } };
struct B : virtual Left { int left() override { return 4; } };
struct Diamond : A, B { int left() override { return 5; } };
__declspec(noinline) static int shared(Left *p, B *second)
{
    return dynamic_cast<B *>(p) == second && dynamic_cast<Diamond *>(p) && !dynamic_cast<Other *>(p);
}
__declspec(noinline) static int probe(Right *p, Both *expected)
{
    return dynamic_cast<Both *>(p) == expected && dynamic_cast<Left *>(p) == static_cast<Left *>(expected) &&
           !dynamic_cast<Other *>(p);
}
extern "C" __declspec(dllexport) unsigned long long casts()
{
    Both both;
    Right right;
    Diamond diamond;
    return shared(&diamond, &diamond) && probe(&both, &both) && probe(&right, nullptr) && probe(nullptr, nullptr);
}
