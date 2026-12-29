#include <relift/format_f64.h>
#include <limits.h>
#include <stdatomic.h>

typedef struct format_state {
    const char *name;
    rl_orbis_call *call;
    guest_string format;
    uint64_t cursor, dst, capacity, used, spilled;
    unsigned gp, fp;
} format_state;

typedef struct format_spec {
    bool left, plus, space, alternate, zero;
    int width, precision;
    unsigned bits;
    char letter;
} format_spec;

static _Noreturn void format_unsupported(const format_state *f, char letter)
{
    rl_orbis_stop("orbis-libc", "%s: unsupported conversion %c", f->name,
                  letter >= '!' && letter <= '~' ? letter : '?');
}

static uint64_t format_stack(format_state *f)
{
    uint64_t sp = f->call->c ? f->call->c->r[RL_X64_RSP] : 0;
    uint8_t bytes[8];
    if (!sp || f->spilled > UINT64_MAX - sp || sp + f->spilled > UINT64_MAX - 8 ||
        (!f->spilled ? !rl_orbis_import_stack_read(f->call, bytes, 8) :
         (!rl_orbis_guest_accessible(sp + f->spilled, 8, RL_VM_R) || !rl_orbis_read(sp + f->spilled, bytes, 8))))
        rl_orbis_stop("orbis-libc", "%s: inaccessible argument stack", f->name);
    f->spilled += 8;
    return rl_ld64(bytes, 0);
}

static uint64_t format_word(format_state *f)
{
    return f->gp < 6 ? f->call->a[f->gp++] : format_stack(f);
}

static char format_peek(format_state *f)
{
    if (f->cursor >= INT_MAX)
        rl_orbis_stop("orbis-libc", "%s: format length overflow", f->name);
    return (char)char_at(f->name, &f->format, f->cursor, INT_MAX);
}

static int format_number(format_state *f)
{
    if (format_peek(f) == '*') {
        ++f->cursor;
        return (int32_t)format_word(f);
    }
    int result = 0;
    for (;;) {
        int digit = format_peek(f) - '0';
        if (digit < 0 || digit > 9)
            return result;
        if (result > (INT_MAX - digit) / 10)
            rl_orbis_stop("orbis-libc", "%s: field size overflow", f->name);
        result = result * 10 + digit;
        ++f->cursor;
    }
}

static format_spec format_parse(format_state *f)
{
    format_spec s = { .precision = -1, .bits = 32 };
    for (;;) {
        char c = format_peek(f);
        if (c == '-') s.left = true;
        else if (c == '+') s.plus = true;
        else if (c == ' ') s.space = true;
        else if (c == '#') s.alternate = true;
        else if (c == '0') s.zero = true;
        else break;
        ++f->cursor;
    }
    s.width = format_number(f);
    if (s.width == INT_MIN)
        rl_orbis_stop("orbis-libc", "%s: field size overflow", f->name);
    if (s.width < 0) {
        s.left = true;
        s.width = -s.width;
    }
    if (format_peek(f) == '.') {
        ++f->cursor;
        s.precision = format_number(f);
        if (s.precision < 0)
            s.precision = -1;
    }
    char modifier = format_peek(f);
    if (modifier && strchr("hlzjtL", modifier)) {
        ++f->cursor;
        s.bits = modifier == 'h' ? 16 : 64;
        if ((modifier == 'h' || modifier == 'l') && format_peek(f) == modifier) {
            ++f->cursor;
            if (modifier == 'h')
                s.bits = 8;
            else
                modifier = 'q';
        }
    } else {
        modifier = 0;
    }
    s.letter = format_peek(f);
    ++f->cursor;
    if (!s.letter || modifier == 'L' || (modifier && !strchr("diuoxX", s.letter) &&
        !(modifier == 'l' && strchr("fFeEgGaA", s.letter))))
        format_unsupported(f, s.letter);
    return s;
}

static void format_emit(format_state *f, const char *bytes, uint64_t guest, char pad, uint64_t n)
{
    if (n > INT_MAX - f->used)
        rl_orbis_stop("orbis-libc", "%s: result length overflow", f->name);
    uint64_t count = f->used < f->capacity ? f->capacity - 1 - f->used : 0;
    if (count > n)
        count = n;
    if (count) {
        uint64_t at = f->dst + f->used;
        require_range(f->name, at, count, RL_VM_W);
        if (bytes)
            write_bytes(f->name, at, bytes, (size_t)count);
        else if (guest)
            copy_bytes(f->name, at, guest, count, false);
        else
            fill_bytes(f->name, at, (uint8_t)pad, count, false);
    }
    f->used += n;
}

static void format_field(format_state *f, format_spec s, const char *prefix, const char *bytes,
                         uint64_t guest, uint64_t n, uint64_t zeroes)
{
    size_t lead = strlen(prefix);
    uint64_t total = lead + n + zeroes;
    uint64_t pad = (uint64_t)s.width > total ? (uint64_t)s.width - total : 0;
    if (!s.left && !s.zero)
        format_emit(f, NULL, 0, ' ', pad);
    format_emit(f, prefix, 0, 0, lead);
    format_emit(f, NULL, 0, '0', zeroes + (!s.left && s.zero ? pad : 0));
    format_emit(f, bytes, guest, 0, n);
    if (s.left)
        format_emit(f, NULL, 0, ' ', pad);
}

static void format_integer(format_state *f, format_spec s)
{
    const char c = s.letter;
    bool sign = c == 'd' || c == 'i';
    unsigned base = c == 'o' ? 8 : (c == 'x' || c == 'X' || c == 'p') ? 16 : 10;
    if (c == 'p')
        s.bits = 64;
    uint64_t mask = UINT64_MAX >> (64 - s.bits);
    uint64_t value = format_word(f) & mask;
    bool negative = sign && (value >> (s.bits - 1));
    const char *prefix = "";
    if (negative) {
        value = (0 - value) & mask;
        prefix = "-";
    } else if (sign && (s.plus || s.space)) {
        prefix = s.plus ? "+" : " ";
    } else if (c == 'p' || (base == 16 && value && s.alternate)) {
        prefix = c == 'X' ? "0X" : "0x";
    }
    const char *alphabet = c == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
    char digits[24];
    size_t n = 0;
    if (value || s.precision != 0 || c == 'p') {
        do {
            digits[sizeof digits - ++n] = alphabet[value % base];
            value /= base;
        } while (value);
    }
    if (s.precision >= 0)
        s.zero = false;
    uint64_t zeroes = s.precision > (int)n ? (size_t)s.precision - n : 0;
    if (base == 8 && s.alternate && !zeroes && (!n || digits[sizeof digits - n] != '0'))
        zeroes = 1;
    format_field(f, s, prefix, digits + sizeof digits - n, 0, n, zeroes);
}

static void format_binary64(format_state *f, format_spec s)
{
    rl_ctx *c = f->call->c;
    unsigned count = c ? (uint8_t)c->r[RL_X64_RAX] : 0;
    if (count > 8 || (f->fp < 8 && f->fp >= count))
        rl_orbis_stop("orbis-libc", "%s: invalid vector argument count", f->name);
    uint64_t bits = f->fp < 8 ? (uint64_t)c->xmm[f->fp++] : format_stack(f);
    char text[RL_FORMAT_F64_CAPACITY], prefix[4] = {0};
    int n = rl_format_f64(text, sizeof text, bits, s.letter, s.precision, s.alternate);
    if (n < 0 || (size_t)n >= sizeof text)
        rl_orbis_stop("orbis-libc", "%s: unsupported floating precision", f->name);
    unsigned skip = text[0] == '-', lead = 0;
    if (skip || s.plus || s.space)
        prefix[lead++] = skip ? '-' : s.plus ? '+' : ' ';
    if (text[skip] == '0' && (text[skip + 1] == 'x' || text[skip + 1] == 'X')) {
        prefix[lead++] = text[skip++];
        prefix[lead] = text[skip++];
    }
    if (((bits >> 52) & 2047) == 2047)
        s.zero = false;
    format_field(f, s, prefix, text + skip, 0, (size_t)n - skip, 0);
}

static uint64_t format_run(rl_orbis_call *k, bool console)
{
    format_state f = { .name = console ? "printf" : "snprintf", .call = k, .gp = console ? 1 : 3,
                       .format = { .base = k->a[console ? 0 : 2] }, .dst = console ? 0 : k->a[0],
                       .capacity = console ? 0 : k->a[1] };
    if (f.capacity && (!f.dst || f.capacity - 1 > UINT64_MAX - f.dst))
        rl_orbis_stop("orbis-libc", "%s: invalid destination", f.name);
    while (format_peek(&f)) {
        char c = format_peek(&f);
        ++f.cursor;
        if (c != '%' || format_peek(&f) == '%') {
            if (c == '%')
                ++f.cursor;
            format_emit(&f, &c, 0, 0, 1);
            continue;
        }
        format_spec s = format_parse(&f);
        if (strchr("diuoxXp", s.letter)) {
            format_integer(&f, s);
        } else if (strchr("fFeEgGaA", s.letter)) {
            format_binary64(&f, s);
        } else if (s.letter == 's') {
            uint64_t address = format_word(&f);
            uint64_t n = length(f.name, address, s.precision < 0 ? (uint64_t)INT_MAX + 1 : (uint64_t)s.precision);
            s.zero = false;
            format_field(&f, s, "", NULL, address, n, 0);
        } else if (s.letter == 'c') {
            char ch = (char)format_word(&f);
            s.zero = false;
            format_field(&f, s, "", &ch, 0, 1, 0);
        } else {
            format_unsupported(&f, s.letter);
        }
    }
    if (f.capacity) {
        uint64_t end = f.dst + (f.used < f.capacity ? f.used : f.capacity - 1);
        require_range(f.name, end, 1, RL_VM_W);
        write_bytes(f.name, end, "", 1);
    }
    if (console) {
        static atomic_bool logged;
        if (!atomic_exchange(&logged, true))
            rl_log(RL_LOG_WARN, "orbis-libc", "printf output discarded");
    }
    return f.used;
}

uint64_t h_snprintf(rl_orbis_call *k)
{
    return format_run(k, false);
}

uint64_t h_printf(rl_orbis_call *k)
{
    return format_run(k, true);
}
