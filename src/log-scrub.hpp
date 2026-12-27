// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

// The privacy net of tlou2-coop.log: players post that file in public. No log call prints a name, an id, an address or a
// path; ScrubLine replaces one that slips into a line anyway. No allocation and no lock, so the crash handler can use it.
namespace to1log {

    struct HiddenName { char text[128]; const char* as; };   // as = what the log shows instead, null = left alone

    inline bool WordByte(char c)
    {
        const unsigned char u = static_cast<unsigned char>(c);
        return u >= 0x80 || (u >= '0' && u <= '9') || ((u | 32) >= 'a' && (u | 32) <= 'z');
    }
    inline bool Digit(char c) { return c >= '0' && c <= '9'; }
    inline char Lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

    // `name` stands at s[i] as a whole word, any case. An edge outside ASCII letters / digits needs no word border.
    inline bool WordAt(const char* s, size_t n, size_t i, const char* name, size_t len)
    {
        if (!len || len > n - i) return false;
        const auto ascii = [](char c) { return WordByte(c) && static_cast<unsigned char>(c) < 0x80; };
        if (i && ascii(name[0]) && WordByte(s[i - 1])) return false;
        if (i + len < n && ascii(name[len - 1]) && WordByte(s[i + len])) return false;
        for (size_t k = 0; k < len; ++k) if (Lower(s[i + k]) != Lower(name[k])) return false;
        return true;
    }
    inline bool HasWord(const char* s, size_t n, const char* name)
    {
        const size_t len = strlen(name);
        for (size_t i = 0; i + len <= n; ++i) if (WordAt(s, n, i, name, len)) return true;
        return false;
    }

    // Length of the private number at s (0 = none): 17+ digits (a Steam or lobby id), the same id in hex, an IPv4 address.
    inline size_t PrivateNumber(const char* s, const char** as)
    {
        size_t d = 0;
        while (Digit(s[d])) ++d;
        *as = "<id>";
        if (d >= 17) return d;
        const size_t x = s[0] == '0' && Lower(s[1]) == 'x' ? 2 : 0;
        size_t h = x;
        while (Digit(s[h]) || (Lower(s[h]) >= 'a' && Lower(s[h]) <= 'f')) ++h;
        if (h - x >= 15 && h - x <= 16 && !WordByte(s[h])) {
            const uint64_t top = strtoull(s + x, nullptr, 16) >> 32;
            if (top == 0x01100001u || top == 0x01860000u) return h;   // public user account / lobby
        }
        *as = "<address>";
        size_t i = 0;
        for (int part = 0; part < 4; ++part) {
            size_t k = 0;
            while (Digit(s[i + k])) ++k;
            if (k < 1 || k > 3) return 0;
            i += k;
            if (part < 3 && s[i++] != '.') return 0;
        }
        return i;
    }

    // One line, always ended by its only line break: text from the other PC cannot forge a second line. Returns the length.
    inline size_t ScrubLine(const char* in, char* out, size_t cap, const HiddenName* names, int count)
    {
        size_t n = strlen(in), o = 0;
        while (n && (in[n - 1] == '\n' || in[n - 1] == '\r')) --n;
        const auto put = [&](const char* s, size_t len) { while (len-- && o + 2 < cap) out[o++] = *s++; };
        for (size_t i = 0; i < n;) {
            const bool start = !i || !WordByte(in[i - 1]);
            size_t len = 0;
            const char* as = nullptr;
            for (int k = 0; k < count; ++k) {                         // the longest name that stands here
                const size_t l = names[k].as ? strlen(names[k].text) : 0;
                if (l > len && WordAt(in, n, i, names[k].text, l)) { len = l; as = names[k].as; }
            }
            if (!len && (start || (Digit(in[i]) && !Digit(in[i - 1])))) len = PrivateNumber(in + i, &as);
            if (!len && start && i + 2 < n && ((WordByte(in[i]) && in[i + 1] == ':' && (in[i + 2] == '\\' || in[i + 2] == '/'))
                    || (in[i] == '\\' && in[i + 1] == '\\'))) {
                while (i + len < n && in[i + len] != '"') ++len;      // a path may hold spaces: up to the closing quote or the end
                as = "<path>";
            }
            if (len) { put(as, strlen(as)); i += len; continue; }
            const char c = static_cast<unsigned char>(in[i]) < 0x20 ? ' ' : in[i];
            put(&c, 1);
            ++i;
        }
        if (cap >= 2) { out[o++] = '\n'; out[o] = 0; }
        return o;
    }
}
