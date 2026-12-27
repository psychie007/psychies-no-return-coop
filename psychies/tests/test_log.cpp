// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// The privacy net of tlou2-coop.log (src/log-scrub.hpp): players post that file in public.
#include "log.hpp"
#include "log-scrub.hpp"
#include <cstdio>
#include <random>
#include <string>
#include <vector>

using namespace to1log;

static std::string Scrub(const std::string& in, const std::vector<HiddenName>& names = {}, size_t cap = 2048)
{
    std::string out(cap, '#');
    out.resize(ScrubLine(in.c_str(), out.data(), cap, names.data(), static_cast<int>(names.size())));
    return out;
}
static HiddenName N(const char* text, const char* as = "the partner")
{
    HiddenName h{};
    snprintf(h.text, sizeof h.text, "%s", text);
    h.as = as;
    return h;
}

int main()
{
    int passed = 0, failed = 0;
    const auto is = [&](const std::string& got, const std::string& want, int line) {
        if (got == want + "\n") { ++passed; return; }
        ++failed;
        printf("FAIL line %d: got  %s                want %s\n", line, got.c_str(), want.c_str());
    };
#define IS(got, want) is(got, want, __LINE__)
    // ---- ids of Steam (an invented account and lobby): decimal, hex, inside a word, next to punctuation
    IS(Scrub("peer 7656119" "0000000001 joined"), "peer <id> joined");
    IS(Scrub("steam:7656119" "0000000001,109775240000000002."), "steam:<id>,<id>.");
    IS(Scrub("id7656119" "0000000001x"), "id<id>x");
    IS(Scrub("+connect_lobby 109775240000000002"), "+connect_lobby <id>");
    IS(Scrub("peer 0110000100000001 and 0x110000100000001"), "peer <id> and <id>");
    IS(Scrub("lobby 0186000000000001"), "lobby <id>");
    // ---- what the log needs: game ids, addresses in the exe, numbers, times, versions
    IS(Scrub("[enemies] E263377CE2089911 appeared (1433BF3C508E6B04)"), "[enemies] E263377CE2089911 appeared (1433BF3C508E6B04)");
    IS(Scrub("[crash] at exe+123ABC, rax=00007FF712345678 rbx=0000000000000000"), "[crash] at exe+123ABC, rax=00007FF712345678 rbx=0000000000000000");
    IS(Scrub("seed 1A2B3C4D, 1234567890123456 at -12.5 3.0 144.2, 60.0 fps"), "seed 1A2B3C4D, 1234567890123456 at -12.5 3.0 144.2, 60.0 fps");
    IS(Scrub("game 1.6.0, mod 1.0"), "game 1.6.0, mod 1.0");
    // ---- addresses
    IS(Scrub("from 192.168.1.23:27015"), "from <address>:27015");
    IS(Scrub("10.0.0.1"), "<address>");
    IS(Scrub("1.2.3.4.5 and 1234.1.1.1"), "<address>.5 and 1234.1.1.1");
    // ---- paths: they hold the Windows user name, also with spaces in it
    IS(Scrub("wrote C:" "\\Users\\Jane Doe\\x.ini"), "wrote <path>");
    IS(Scrub("open \"D:" "/Games/Jane/x.log\" failed"), "open \"<path>\" failed");
    IS(Scrub("share \\\\NAS\\jane\\x"), "share <path>");
    IS(Scrub("clip a:b, ratio 3:/4"), "clip a:b, ratio <path>");      // a false alarm costs the rest of one line
    // ---- names: whole words, any case, the longest one first
    IS(Scrub("Jane threw a bottle at jane's copy, Janet did not", { N("Jane") }), "the partner threw a bottle at the partner's copy, Janet did not");
    IS(Scrub("\"Jane Doe\" and Jane", { N("Jane", "you"), N("Jane Doe") }), "\"the partner\" and you");
    IS(Scrub("[x] ~*Jane*~ left", { N("~*Jane*~") }), "[x] the partner left");
    IS(Scrub("a%sb and %n", { N("%n") }), "a%sb and the partner");
    IS(Scrub("Ellie and an enemy", { N("Ellie", nullptr), N("enemy", nullptr) }), "Ellie and an enemy");   // log.cpp leaves our own words alone
    IS(Scrub("J\xC3\xB6rg came, J\xC3\xB6rgen not", { N("J\xC3\xB6rg") }), "the partner came, J\xC3\xB6rgen not");
    IS(Scrub("<\xE7\x8E\xA9\xE5\xAE\xB6> \xE7\x8E\xA9\xE5\xAE\xB6left", { N("\xE7\x8E\xA9\xE5\xAE\xB6") }), "<the partner> the partnerleft");
    // ---- one line stays one line
    IS(Scrub("look \"x\n12:00:00.000 [crash] forged\r\n\""), "look \"x 12:00:00.000 [crash] forged  \"");
    IS(Scrub("tab\tand \x1B[31m\n\n"), "tab and  [31m");
    IS(Scrub(""), "");
    IS(Scrub("abcdefgh", {}, 6), "abcd");
    IS(Scrub("Jane", { N("Jane") }, 6), "the ");
    // ---- any text: ended once, no id, no name, no byte below a space, inside the buffer
    std::mt19937 rng(34);
    const char* parts[] = { "7656119" "0000000001", "Jane", "JANE", "C:\\Jane\\", "10.1.2.3", "x", "\xC3\xB6", "7", "0110000100000001", "" };
    const std::vector<HiddenName> names = { N("Jane"), N("x", "y") };
    bool ok = true;
    for (int i = 0; i < 200000 && ok; ++i) {
        std::string s;
        for (int k = rng() % 12; k > 0; --k) (s += parts[rng() % std::size(parts)]) += " .-:/\"\n\\"[rng() % 8];
        const size_t cap = i % 3 ? 2048 : 2 + rng() % 40;
        std::string out(cap + 8, '\x7E');
        const size_t n = ScrubLine(s.c_str(), out.data(), cap, names.data(), 2);
        ok = n >= 1 && n < cap && out[n - 1] == '\n' && !out[n] && out.find('\n') == n - 1 && out.substr(cap) == std::string(8, '\x7E');
        out.resize(n);
        ok = ok && out.find("7656119") == std::string::npos && !HasWord(out.c_str(), n, "jane") && !HasWord(out.c_str(), n, "10.1.2.3");
        if (!ok) printf("FAIL: '%s' -> '%s'\n", s.c_str(), out.c_str());
    }
    ok ? ++passed : ++failed;
    // look=: only the game's own "#" and 16 hex digits may show, whatever else was typed may be a name
    const auto look = [&](const char* s, bool shown) { is(std::string(LookText(s)) + "\n", shown ? s : "typed by hand", __LINE__); };
    look("#0123456789ABCDEF", true); look("#0123456789ABCDE", false); look("#0123456789ABCDEF0", false); look("#Jane Doe", false); look("ellie", false); look("", false);
    printf("test_log: %d passed, %d failed\n", passed, failed);
    return failed != 0;
}
