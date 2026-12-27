#include <cstdio>
#include "disassembler.cpp"

int main() {
    using D = Teakra::Disassembler::Disassembler;
    const auto forms = GetDecodeTable<D>();
    for (unsigned i = 0; i <= 0xffff; ++i) {
        auto decoded = Decode<D>(i);
        auto found = std::find_if(forms.begin(), forms.end(), [i](auto &form) { return form.Matches(i); });
        std::printf("%04x %zu %s %d\n", i, static_cast<size_t>(found - forms.begin()), decoded.GetName(), 1 + decoded.NeedExpansion());
    }
}
