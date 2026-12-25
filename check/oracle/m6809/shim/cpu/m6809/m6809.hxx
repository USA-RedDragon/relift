#define dummy_vma(c) (g_rl_kind = 1, dummy_vma(c), g_rl_kind = 0)
#define dummy_read_opcode_arg(d) (g_rl_kind = 1, dummy_read_opcode_arg(d), g_rl_kind = 0)
#define eat(c) (g_rl_idle(c), eat(c))
#define eat_remaining() (g_rl_halt(m_icount), eat_remaining())
#include "m6809-gen.hxx"
#undef dummy_vma
#undef dummy_read_opcode_arg
#undef eat
#undef eat_remaining
