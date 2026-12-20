#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ui/syntax_highlighter.h"

static int failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);     \
            ++failures;                                                 \
        }                                                               \
    } while (0)

namespace syn = hanabi::syntax;

static syn::Tok tok_at(const std::vector<syn::Run>& runs, std::size_t at) {
    for (const auto& r : runs)
        if (at >= r.off && at < r.off + r.len) return r.tok;
    return syn::Tok::Plain;
}

int main() {
    std::printf("=== test_syntax ===\n");
    {
        // The moving part of a shell command doesn't hide in its string.
        syn::State st;
        const std::string line = "./count --field \"$field\" --cutoff noon";
        const auto runs = syn::scan(syn::Lang::Shell, line, st);
        CHECK(tok_at(runs, line.find('$')) == syn::Tok::Property);
        CHECK(tok_at(runs, line.find('"')) == syn::Tok::String);
        syn::State bare;
        const std::string plain = "echo $total ${late} '$literal'";
        const auto r2 = syn::scan(syn::Lang::Shell, plain, bare);
        CHECK(tok_at(r2, plain.find("$total")) == syn::Tok::Property);
        // Single quotes expand nothing, so they keep the string whole.
        CHECK(tok_at(r2, plain.find("$literal")) == syn::Tok::String);
    }
    {
        syn::State st;
        const std::string line = "  \"include_late\": true,";
        const auto runs = syn::scan(syn::Lang::Json, line, st);
        CHECK(tok_at(runs, line.find("true")) == syn::Tok::Keyword);
        CHECK(tok_at(runs, line.find('"')) == syn::Tok::String);
    }
    if (failures == 0) std::printf("OK\n");
    return failures == 0 ? 0 : 1;
}
