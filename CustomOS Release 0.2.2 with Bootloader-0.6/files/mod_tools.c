// ============================================================================
// mod_tools.c - kernel module "tools": small tools: calc, calendar, random, banner, beep and text helpers
//
// Built as a flat binary (\System\Kernel\tools.mod) linked at a fixed
// address by module.ld. The core loads it at start-up and adds its commands.
// ============================================================================

#include "lib.h"

// ============================================================================
// TOOLS
// ============================================================================

// ---- calc ------------------------------------------------------------------
// Whole-number arithmetic: + - * / % ( ) and the bit operators | ^ & << >> ~,
// with the usual precedence. Numbers are decimal or 0x hex; results are 64-bit.

typedef struct {
    const CHAR16 *p;
    const CHAR16 *err;        // first error found (the rest of the parse is abandoned)
    const CHAR16 *errAt;
    int           depth;
} CALC;

static void calc_fail(CALC *c, const CHAR16 *msg) {
    if (!c->err) { c->err = msg; c->errAt = c->p; }
}

static void calc_skip(CALC *c) { while (*c->p == L' ') c->p++; }

static long long calc_binary(CALC *c, int level);

static long long calc_unary(CALC *c) {
    calc_skip(c);
    if (c->err) return 0;
    CHAR16 ch = *c->p;
    if (ch == L'-') {
        c->p++;
        long long v = calc_unary(c);
        if (v == (long long)(1ULL << 63)) { calc_fail(c, L"The result is too large for 64 bits."); return 0; }
        return -v;
    }
    if (ch == L'+') { c->p++; return calc_unary(c); }
    if (ch == L'~') { c->p++; return ~calc_unary(c); }
    if (ch == L'(') {
        if (++c->depth > 32) { calc_fail(c, L"Too many nested parentheses."); return 0; }
        c->p++;
        long long v = calc_binary(c, 0);
        calc_skip(c);
        if (c->err) return 0;
        if (*c->p != L')') { calc_fail(c, L"Missing closing parenthesis at:"); return 0; }
        c->p++;
        c->depth--;
        return v;
    }
    if (ch >= L'0' && ch <= L'9') {
        UINT64 v = 0;
        if (ch == L'0' && (c->p[1] == L'x' || c->p[1] == L'X')) {
            const CHAR16 *start = c->p;
            c->p += 2;
            int digits = 0;
            for (;;) {
                CHAR16 d = *c->p;
                int n;
                if (d >= L'0' && d <= L'9') n = d - L'0';
                else if (d >= L'a' && d <= L'f') n = d - L'a' + 10;
                else if (d >= L'A' && d <= L'F') n = d - L'A' + 10;
                else break;
                if (++digits > 16) { c->p = start; calc_fail(c, L"That number is too large for 64 bits:"); return 0; }
                v = (v << 4) | (UINT64)n;
                c->p++;
            }
            if (digits == 0) { c->p = start; calc_fail(c, L"Not a number:"); return 0; }
            return (long long)v;
        }
        const CHAR16 *start = c->p;
        while (*c->p >= L'0' && *c->p <= L'9') {
            UINT64 d = (UINT64)(*c->p - L'0');
            if (v > (0x7FFFFFFFFFFFFFFFULL - d) / 10) { c->p = start; calc_fail(c, L"That number is too large for 64 bits:"); return 0; }
            v = v * 10 + d;
            c->p++;
        }
        return (long long)v;
    }
    calc_fail(c, *c->p ? L"Expected a number or ( at:" : L"The expression ended too early.");
    return 0;
}

// Reads the operator of this precedence level at c->p. Returns its code or 0.
static int calc_op(CALC *c, int level) {
    calc_skip(c);
    CHAR16 a = c->p[0], b = c->p[1];
    switch (level) {
        case 0: if (a == L'|') { c->p += 1; return '|'; } break;
        case 1: if (a == L'^') { c->p += 1; return '^'; } break;
        case 2: if (a == L'&') { c->p += 1; return '&'; } break;
        case 3: if (a == L'<' && b == L'<') { c->p += 2; return 'l'; }
                if (a == L'>' && b == L'>') { c->p += 2; return 'r'; } break;
        case 4: if (a == L'+') { c->p += 1; return '+'; }
                if (a == L'-') { c->p += 1; return '-'; } break;
        case 5: if (a == L'*') { c->p += 1; return '*'; }
                if (a == L'/') { c->p += 1; return '/'; }
                if (a == L'%') { c->p += 1; return '%'; } break;
    }
    return 0;
}

static long long calc_binary(CALC *c, int level) {
    if (level > 5) return calc_unary(c);
    long long v = calc_binary(c, level + 1);
    int op;
    while (!c->err && (op = calc_op(c, level)) != 0) {
        const CHAR16 *opAt = c->p;
        long long w = calc_binary(c, level + 1);
        if (c->err) return 0;
        long long r = 0;
        switch (op) {
            case '|': r = v | w; break;
            case '^': r = v ^ w; break;
            case '&': r = v & w; break;
            case 'l': case 'r':
                if (w < 0 || w > 63) { c->p = opAt; calc_fail(c, L"Shift by 0 to 63 places only."); return 0; }
                r = (op == 'l') ? (long long)((UINT64)v << w) : (v >> w);
                break;
            case '+': if (__builtin_add_overflow(v, w, &r)) { calc_fail(c, L"The result is too large for 64 bits."); return 0; } break;
            case '-': if (__builtin_sub_overflow(v, w, &r)) { calc_fail(c, L"The result is too large for 64 bits."); return 0; } break;
            case '*': if (__builtin_mul_overflow(v, w, &r)) { calc_fail(c, L"The result is too large for 64 bits."); return 0; } break;
            case '/':
            case '%':
                if (w == 0) { c->p = opAt; calc_fail(c, L"Division by zero."); return 0; }
                if (w == -1) {
                    if (op == '/') { if (v == (long long)(1ULL << 63)) { calc_fail(c, L"The result is too large for 64 bits."); return 0; } r = -v; }
                    else r = 0;
                } else {
                    r = (op == '/') ? v / w : v % w;
                }
                break;
        }
        v = r;
    }
    return v;
}

static void cmd_calc(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv;
    CALC c;
    c.p = rest; c.err = 0; c.errAt = rest; c.depth = 0;
    long long v = calc_binary(&c, 0);
    if (!c.err) {
        calc_skip(&c);
        if (*c.p) calc_fail(&c, L"Not understood at:");
    }
    if (c.err) {
        put_err(sh, L"\r\n[X] ");
        put(sh, c.err);
        if (c.errAt && *c.errAt) { put(sh, L" "); put(sh, c.errAt); }
        put(sh, L"\r\n");
        return;
    }
    put(sh, L"\r\n= ");
    if (v < 0) { put(sh, L"-"); put_num(sh, 0 - (UINT64)v); } else put_num(sh, (UINT64)v);
    CHAR16 hex[20];
    hex_str((UINT64)v, 16, hex);
    const CHAR16 *h = hex;
    while (h[0] == L'0' && h[1]) h++;
    put(sh, L"   (0x"); put(sh, h); put(sh, L")\r\n");
}

// ---- calendar --------------------------------------------------------------

static void cmd_calendar(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    UINT64 month, year;
    if (argc == 1 || argc == 2) {
        EFI_TIME now;
        if (!get_clock(sh, &now)) return;
        year = now.Year;
        month = now.Month;
        if (argc == 2 && !parse_u64(argv[1], &month)) month = 0;
    } else {
        if (!parse_u64(argv[1], &month)) month = 0;
        if (!parse_u64(argv[2], &year)) year = 0;
    }
    if (month < 1 || month > 12 || year < 1 || year > 9999) {
        put_err(sh, L"\r\n[X] Give a month from 1 to 12 and, if you like, a year from 1 to 9999. Example: calendar 12 2026\r\n");
        return;
    }
    int m = (int)month, y = (int)year;
    CHAR16 title[40];
    str_set(title, 40, month_names[m - 1]);
    str_cat(title, 40, L" ");
    CHAR16 yb[16];
    scitoa(year, yb);
    str_cat(title, 40, yb);
    put(sh, L"\r\n");
    for (int i = 0; i < (20 - str_len(title)) / 2; i++) put(sh, L" ");
    put(sh, title);
    put(sh, L"\r\nSu Mo Tu We Th Fr Sa\r\n");
    int first = weekday_of(y, m, 1), days = days_in_month(y, m);
    for (int i = 0; i < first; i++) put(sh, L"   ");
    for (int d = 1; d <= days; d++) {
        put_numr(sh, (UINT64)d, 2);
        if ((first + d) % 7 == 0 || d == days) put(sh, L"\r\n"); else put(sh, L" ");
    }
}

// ---- random ----------------------------------------------------------------

static UINT64 rng_state;

static UINT64 rng_next(void) {
    if (rng_state == 0) {
        unsigned int lo, hi;
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        rng_state = (((UINT64)hi << 32) | lo) ^ 0x9E3779B97F4A7C15ULL;
        if (rng_state == 0) rng_state = 0x9E3779B97F4A7C15ULL;
    }
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 0x2545F4914F6CDD1DULL;
}

static void cmd_random(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    UINT64 lo = 1, hi = 100;
    BOOLEAN ok = TRUE;
    if (argc == 2) ok = parse_u64(argv[1], &hi) && hi >= 1;
    else if (argc == 3) ok = parse_u64(argv[1], &lo) && parse_u64(argv[2], &hi) && lo <= hi;
    if (!ok) {
        put_err(sh, L"\r\n[X] Give one whole number of 1 or more, or two numbers with the lowest first: random [lowest] [highest]\r\n");
        return;
    }
    UINT64 span = hi - lo + 1, r = rng_next();
    if (span != 0) {
        UINT64 threshold = (0 - span) % span;       // throw away the biased part of the range
        while (r < threshold) r = rng_next();
        r = r % span;
    }
    put(sh, L"\r\n");
    put_num(sh, lo + r);
    put(sh, L"\r\n");
}

// ---- banner ----------------------------------------------------------------

static const struct { CHAR16 ch; UINT8 row[5]; } banner_font[] = {
    { L'A', { 0x0E, 0x11, 0x1F, 0x11, 0x11 } }, { L'B', { 0x1E, 0x11, 0x1E, 0x11, 0x1E } },
    { L'C', { 0x0F, 0x10, 0x10, 0x10, 0x0F } }, { L'D', { 0x1E, 0x11, 0x11, 0x11, 0x1E } },
    { L'E', { 0x1F, 0x10, 0x1E, 0x10, 0x1F } }, { L'F', { 0x1F, 0x10, 0x1E, 0x10, 0x10 } },
    { L'G', { 0x0F, 0x10, 0x13, 0x11, 0x0F } }, { L'H', { 0x11, 0x11, 0x1F, 0x11, 0x11 } },
    { L'I', { 0x1F, 0x04, 0x04, 0x04, 0x1F } }, { L'J', { 0x07, 0x02, 0x02, 0x12, 0x0C } },
    { L'K', { 0x11, 0x12, 0x1C, 0x12, 0x11 } }, { L'L', { 0x10, 0x10, 0x10, 0x10, 0x1F } },
    { L'M', { 0x11, 0x1B, 0x15, 0x11, 0x11 } }, { L'N', { 0x11, 0x19, 0x15, 0x13, 0x11 } },
    { L'O', { 0x0E, 0x11, 0x11, 0x11, 0x0E } }, { L'P', { 0x1E, 0x11, 0x1E, 0x10, 0x10 } },
    { L'Q', { 0x0E, 0x11, 0x15, 0x12, 0x0D } }, { L'R', { 0x1E, 0x11, 0x1E, 0x12, 0x11 } },
    { L'S', { 0x0F, 0x10, 0x0E, 0x01, 0x1E } }, { L'T', { 0x1F, 0x04, 0x04, 0x04, 0x04 } },
    { L'U', { 0x11, 0x11, 0x11, 0x11, 0x0E } }, { L'V', { 0x11, 0x11, 0x11, 0x0A, 0x04 } },
    { L'W', { 0x11, 0x11, 0x15, 0x1B, 0x11 } }, { L'X', { 0x11, 0x0A, 0x04, 0x0A, 0x11 } },
    { L'Y', { 0x11, 0x0A, 0x04, 0x04, 0x04 } }, { L'Z', { 0x1F, 0x02, 0x04, 0x08, 0x1F } },
    { L'0', { 0x0E, 0x13, 0x15, 0x19, 0x0E } }, { L'1', { 0x04, 0x0C, 0x04, 0x04, 0x0E } },
    { L'2', { 0x0E, 0x11, 0x06, 0x08, 0x1F } }, { L'3', { 0x1E, 0x01, 0x0E, 0x01, 0x1E } },
    { L'4', { 0x12, 0x12, 0x1F, 0x02, 0x02 } }, { L'5', { 0x1F, 0x10, 0x1E, 0x01, 0x1E } },
    { L'6', { 0x0E, 0x10, 0x1E, 0x11, 0x0E } }, { L'7', { 0x1F, 0x01, 0x02, 0x04, 0x04 } },
    { L'8', { 0x0E, 0x11, 0x0E, 0x11, 0x0E } }, { L'9', { 0x0E, 0x11, 0x0F, 0x01, 0x0E } },
    { L' ', { 0x00, 0x00, 0x00, 0x00, 0x00 } }, { L'!', { 0x04, 0x04, 0x04, 0x00, 0x04 } },
    { L'?', { 0x0E, 0x11, 0x06, 0x00, 0x04 } }, { L'.', { 0x00, 0x00, 0x00, 0x00, 0x04 } },
    { L'-', { 0x00, 0x00, 0x1F, 0x00, 0x00 } }, { L':', { 0x00, 0x04, 0x00, 0x04, 0x00 } } };

static const UINT8 *banner_glyph(CHAR16 ch) {
    ch = fold_case(ch);
    for (UINTN i = 0; i < sizeof(banner_font) / sizeof(banner_font[0]); i++) {
        if (banner_font[i].ch == ch) return banner_font[i].row;
    }
    return banner_glyph(L'?');
}

static void cmd_banner(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv;
    UINTN cols = 80, rows = 25;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out = sh->st->ConOut;
    if (out->Mode && out->QueryMode(out, (UINTN)out->Mode->Mode, &cols, &rows) != EFI_SUCCESS) cols = 80;
    int len = str_len(rest);
    int maxChars = (int)((cols + 1) / 6);
    if (len > maxChars) {
        put_err(sh, L"\r\n[X] That text is too long for the screen. At most ");
        put_num(sh, (UINT64)maxChars);
        put(sh, L" characters fit.\r\n");
        return;
    }
    put(sh, L"\r\n");
    for (int r = 0; r < 5; r++) {
        CHAR16 line[100];
        int n = 0;
        for (int i = 0; i < len; i++) {
            UINT8 bits = banner_glyph(rest[i])[r];
            for (int b = 4; b >= 0; b--) line[n++] = (bits >> b) & 1 ? L'#' : L' ';
            line[n++] = L' ';
        }
        while (n > 0 && line[n - 1] == L' ') n--;
        line[n] = 0;
        put(sh, line);
        put(sh, L"\r\n");
    }
}

// ---- beep ------------------------------------------------------------------

// The core provides port access through the services table.
#define port_out8(port, value) (sh->svc->port_out8((port), (value)))
#define port_in8(port)         (sh->svc->port_in8((port)))

static void cmd_beep(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    UINT64 freq = 880, ms = 200;
    if ((argc >= 2 && !parse_u64(argv[1], &freq)) || (argc >= 3 && !parse_u64(argv[2], &ms)) ||
        freq < 37 || freq > 20000 || ms < 1 || ms > 5000) {
        put_err(sh, L"\r\n[X] The pitch must be 37 to 20000 Hz and the length 1 to 5000 milliseconds.\r\n");
        return;
    }
    UINT32 divisor = 1193182u / (UINT32)freq;
    port_out8(0x43, 0xB6);                       // timer channel 2, square wave
    port_out8(0x42, (UINT8)(divisor & 0xFF));
    port_out8(0x42, (UINT8)(divisor >> 8));
    UINT8 old = port_in8(0x61);
    port_out8(0x61, (UINT8)(old | 3));           // speaker on
    sh->st->BootServices->Stall((UINTN)ms * 1000);
    port_out8(0x61, (UINT8)(old & 0xFC));        // speaker off
    put(sh, L"\r\nBeep.\r\n");
}

// ---- upper, lower, reverse, length -----------------------------------------

static void cmd_upper(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv;
    CHAR16 b[260];
    int n = 0;
    for (; rest[n] && n < 259; n++) b[n] = (rest[n] >= L'a' && rest[n] <= L'z') ? (CHAR16)(rest[n] - 32) : rest[n];
    b[n] = 0;
    put(sh, L"\r\n"); put(sh, b); put(sh, L"\r\n");
}

static void cmd_lower(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv;
    CHAR16 b[260];
    int n = 0;
    for (; rest[n] && n < 259; n++) b[n] = (rest[n] >= L'A' && rest[n] <= L'Z') ? (CHAR16)(rest[n] + 32) : rest[n];
    b[n] = 0;
    put(sh, L"\r\n"); put(sh, b); put(sh, L"\r\n");
}

static void cmd_reverse(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv;
    CHAR16 b[260];
    int len = str_len(rest);
    if (len > 259) len = 259;
    for (int i = 0; i < len; i++) b[i] = rest[len - 1 - i];
    b[len] = 0;
    put(sh, L"\r\n"); put(sh, b); put(sh, L"\r\n");
}

static void cmd_length(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv;
    put(sh, L"\r\n");
    put_count(sh, (UINT64)str_len(rest), L"character", L"characters");
    put(sh, L"\r\n");
}

// ============================================================================
// COMMAND TABLE AND MODULE HEADER
//    To add a command: write a cmd_xxx function above and add one line here.
//    `label` is what a wrong call prints as Usage. The first line of `details`
//    is the one-line summary that "help <group>" shows.
//    minArgs/maxArgs count the arguments after the command name (-1 = no limit).
// ============================================================================

static const CMD commands[] = {
    { L"calc",       L"calc [expression]", CAT_TOOLS,
      L"Calculates with whole numbers: + - * / % ( ) and the bit operators | ^ & << >> ~.\r\nNumbers can be decimal or hex (0x1F). Example: calc (2 + 3) * 0x10",
      cmd_calc, 1, -1 },
    { L"calendar",   L"calendar [month] [year]", CAT_TOOLS,
      L"Shows a calendar for a month. With no numbers it shows the current month.\r\nExample: calendar 12 2026",
      cmd_calendar, 0, 2 },
    { L"random",     L"random [highest]  or  random [lowest] [highest]", CAT_TOOLS,
      L"Picks a random whole number: 1 to 100 by default, or within the range you give.",
      cmd_random, 0, 2 },
    { L"banner",     L"banner [text]", CAT_TOOLS,
      L"Writes the text in big letters (letters, digits, and ! ? . - : only).",
      cmd_banner, 1, -1 },
    { L"beep",       L"beep [pitch in Hz] [milliseconds]", CAT_TOOLS,
      L"Plays a tone on the PC speaker (880 Hz for 200 ms by default). Some machines and\r\nvirtual machines have no speaker.",
      cmd_beep, 0, 2 },
    { L"upper",      L"upper [text]", CAT_TOOLS,
      L"Prints the text in capital letters.",
      cmd_upper, 1, -1 },
    { L"lower",      L"lower [text]", CAT_TOOLS,
      L"Prints the text in small letters.",
      cmd_lower, 1, -1 },
    { L"reverse",    L"reverse [text]", CAT_TOOLS,
      L"Prints the text backwards.",
      cmd_reverse, 1, -1 },
    { L"length",     L"length [text]", CAT_TOOLS,
      L"Counts the characters in the text.",
      cmd_length, 1, -1 }
};

// module.ld defines these two symbols at the first and last byte of the image.
extern char __module_base[];
extern char __module_end[];

// Must be the very first thing in the file: the core reads it before loading.
__attribute__((section(".modhdr"), used))
const MODULE_HEADER module_header = {
    MODULE_MAGIC, MODULE_ABI, sizeof(CMD), sizeof(SHELL),
    __module_base, __module_end,
    L"tools", OS_VERSION,
    commands, sizeof(commands) / sizeof(commands[0]), 0
};
