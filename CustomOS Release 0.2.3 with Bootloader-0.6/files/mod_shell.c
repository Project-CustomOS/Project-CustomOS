// ============================================================================
// mod_shell.c - kernel module "shell": shell features: color, echo, date, time, timezone, pause, sleep, prompt, history
//
// Built as a flat binary (\System\Kernel\shell.mod) linked at a fixed
// address by module.ld. The core loads it at start-up and adds its commands.
// ============================================================================

#include "lib.h"

static void cmd_echo(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv;
    if (*rest == 0) {
        put(sh, L"\r\nNothing to echo!\r\n");
    } else {
        put(sh, L"\r\n");
        put(sh, rest);
        put(sh, L"\r\n");
    }
}


static void cmd_color(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv;
    if (scstrcmp(rest, L"green") == 0) {
        *sh->color = 0x0A;
        sh->svc->settings_save(sh);
        put(sh, L"\r\nTheme updated to Neon Green.\r\n");
    } else if (scstrcmp(rest, L"cyan") == 0) {
        *sh->color = 0x0B;
        sh->svc->settings_save(sh);
        put(sh, L"\r\nTheme updated to Bright Cyan.\r\n");
    } else if (scstrcmp(rest, L"red") == 0) {
        *sh->color = 0x0C;
        sh->svc->settings_save(sh);
        put(sh, L"\r\nTheme updated to Warning Red.\r\n");
    } else if (scstrcmp(rest, L"white") == 0) {
        *sh->color = 0x0F;
        sh->svc->settings_save(sh);
        put(sh, L"\r\nTheme updated to Standard White.\r\n");
    } else {
        put(sh, L"\r\n[X] Unknown color theme. Try: green, cyan, red, white\r\n");
    }
}


static void cmd_date(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    EFI_TIME t;
    if (!get_clock(sh, &t)) return;

    if (argc == 2) {
        UINT64 v[3];
        if (parse_parts(argv[1], v, 3) != 3 || v[0] < 1980 || v[0] > 2099 || v[1] < 1 || v[1] > 12 ||
            v[2] < 1 || (int)v[2] > days_in_month((int)v[0], (int)v[1])) {
            put_err(sh, L"\r\n[X] That is not a valid date. Use year-month-day, for example 2026-11-23.\r\n");
            return;
        }
        t.Year = (UINT16)v[0]; t.Month = (UINT8)v[1]; t.Day = (UINT8)v[2];
        if (!set_clock(sh, &t)) {
            put_err(sh, L"\r\n[X] The clock could not be changed.\r\n");
            return;
        }
        put(sh, L"\r\nDate set.\r\n");
    }
    put(sh, L"\r\n");
    put(sh, day_names[weekday_of(t.Year, t.Month, t.Day)]);
    put(sh, L", ");
    put_num(sh, t.Day);
    put(sh, L" ");
    put(sh, month_names[(t.Month >= 1 && t.Month <= 12) ? t.Month - 1 : 0]);
    put(sh, L" ");
    put_num(sh, t.Year);
    put(sh, L"  (");
    put_num(sh, t.Year); put(sh, L"-"); put_2d(sh, t.Month); put(sh, L"-"); put_2d(sh, t.Day);
    put(sh, L")\r\n");
}

static void cmd_time(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    EFI_TIME t;
    if (!get_clock(sh, &t)) return;

    if (argc == 2) {
        UINT64 v[3] = { 0, 0, 0 };
        int n = parse_parts(argv[1], v, 3);
        if (n < 2 || v[0] > 23 || v[1] > 59 || v[2] > 59) {
            put_err(sh, L"\r\n[X] That is not a valid time. Use hours:minutes or hours:minutes:seconds, for example 14:30.\r\n");
            return;
        }
        t.Hour = (UINT8)v[0]; t.Minute = (UINT8)v[1]; t.Second = (UINT8)v[2]; t.Nanosecond = 0;
        if (!set_clock(sh, &t)) {
            put_err(sh, L"\r\n[X] The clock could not be changed.\r\n");
            return;
        }
        put(sh, L"\r\nTime set.\r\n");
    }
    put(sh, L"\r\n");
    put_2d(sh, t.Hour); put(sh, L":"); put_2d(sh, t.Minute); put(sh, L":"); put_2d(sh, t.Second);
    put(sh, L"\r\n");
}

static void cmd_pause(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argv;
    EFI_INPUT_KEY key;
    put(sh, L"\r\n");
    put(sh, argc > 1 ? rest : L"Press any key to continue...");
    drain_keys(sh);
    wait_key(sh, &key);
    put(sh, L"\r\n");
}

static void cmd_sleep(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)rest;
    UINT64 secs;
    if (!parse_u64(argv[1], &secs) || secs == 0 || secs > 3600) {
        put_err(sh, L"\r\n[X] Give a number of seconds from 1 to 3600.\r\n");
        return;
    }
    put(sh, L"\r\nWaiting ");
    put_count(sh, secs, L"second", L"seconds");
    put(sh, L"... (Esc cancels)\r\n");
    drain_keys(sh);
    for (UINT64 i = 0; i < secs * 10; i++) {
        EFI_INPUT_KEY key;
        sh->st->BootServices->Stall(100000);   // 100 ms
        if ((i % 5) == 4) sh->svc->tick();      // keep the clock in the top bar running
        if (sh->st->ConIn->ReadKeyStroke(sh->st->ConIn, &key) == EFI_SUCCESS && key.ScanCode == SCAN_ESC) {
            put(sh, L"Cancelled.\r\n");
            return;
        }
    }
}

static void cmd_prompt(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argv;
    if (argc == 1) {
        put(sh, L"\r\nThe prompt text is: ");
        put(sh, sh->prompt);
        put(sh, L"\r\n");
        return;
    }
    if (str_cmp_nocase(rest, L"reset") == 0) {
        str_set(sh->prompt, PROMPT_MAX, L"CustomOS:");
        sh->svc->settings_save(sh);
        put(sh, L"\r\nPrompt restored.\r\n");
        return;
    }
    if (str_len(rest) >= PROMPT_MAX) {
        put_err(sh, L"\r\n[X] The prompt text can be at most 39 characters long.\r\n");
        return;
    }
    str_set(sh->prompt, PROMPT_MAX, rest);
    sh->svc->settings_save(sh);
    put(sh, L"\r\nPrompt changed.\r\n");
}

// ---- time zone: an offset from UTC, kept in the settings file ----------------

static void put_zone(SHELL *sh, int minutes) {
    put(sh, L"UTC");
    if (minutes < 0) { put(sh, L"-"); minutes = -minutes; } else put(sh, L"+");
    put_2d(sh, (UINT64)(minutes / 60)); put(sh, L":"); put_2d(sh, (UINT64)(minutes % 60));
}

// "utc", "-5", "+5:30", "-05:00" ... from -12:00 to +14:00 in steps of 15 minutes.
static BOOLEAN parse_zone(const CHAR16 *s, int *out) {
    if (str_cmp_nocase(s, L"utc") == 0) { *out = 0; return TRUE; }
    BOOLEAN neg = FALSE;
    if (*s == L'-') { neg = TRUE; s++; } else if (*s == L'+') s++;
    if (*s < L'0' || *s > L'9') return FALSE;
    int h = 0, digits = 0;
    while (*s >= L'0' && *s <= L'9') { h = h * 10 + (*s - L'0'); s++; if (++digits > 2) return FALSE; }
    int m = 0;
    if (*s == L':') {
        s++;
        digits = 0;
        if (*s < L'0' || *s > L'9') return FALSE;
        while (*s >= L'0' && *s <= L'9') { m = m * 10 + (*s - L'0'); s++; if (++digits > 2) return FALSE; }
    }
    if (*s || (m != 0 && m != 15 && m != 30 && m != 45)) return FALSE;
    int v = h * 60 + m;
    if (neg) v = -v;
    if (v < -720 || v > 840) return FALSE;
    *out = v;
    return TRUE;
}

static void cmd_timezone(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    if (argc == 1) {
        put(sh, L"\r\nThe time zone is ");
        put_zone(sh, sh->tzMinutes);
        put(sh, L". Example: timezone -5\r\n");
        return;
    }
    int v;
    if (!parse_zone(argv[1], &v)) {
        put_err(sh, L"\r\n[X] Give the offset from UTC, from -12 to +14, for example -5 or +5:30 (or utc).\r\n");
        return;
    }
    sh->tzMinutes = v;
    sh->svc->settings_save(sh);
    sh->svc->tick();
    put(sh, L"\r\nTime zone set to ");
    put_zone(sh, v);
    put(sh, L".\r\n");
}

static void cmd_history(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    if (argc == 2) {
        if (str_cmp_nocase(argv[1], L"clear") != 0) {
            put_err(sh, L"\r\n[X] The only option is: clear\r\n");
            return;
        }
        sh->svc->history_clear();
        put(sh, L"\r\nHistory cleared.\r\n");
        return;
    }
    int n = sh->svc->history_count();
    put(sh, L"\r\n");
    if (n == 0) { put(sh, L"No commands in the history yet.\r\n"); return; }
    for (int i = 0; i < n; i++) {
        put_numr(sh, (UINT64)(i + 1), 3);
        put(sh, L"  ");
        put(sh, (const CHAR16 *)sh->svc->history_get(i));
        put(sh, L"\r\n");
    }
}


// ============================================================================
// COMMAND TABLE AND MODULE HEADER
//    To add a command: write a cmd_xxx function above and add one line here.
//    `label` is what a wrong call prints as Usage. The first line of `details`
//    is the one-line summary that "help <group>" shows.
//    minArgs/maxArgs count the arguments after the command name (-1 = no limit).
// ============================================================================

static const CMD commands[] = {
    { L"color",      L"color [theme]", CAT_SHELL,
      L"Changes the text colour. Themes: green, cyan, red, white.",
      cmd_color, 1, -1 },
    { L"echo",       L"echo [text]", CAT_SHELL,
      L"Prints the text you give it.",
      cmd_echo, 0, -1 },
    { L"date",       L"date [year-month-day]", CAT_SHELL,
      L"Shows today's date. Give a date such as 2026-11-23 to set the clock.",
      cmd_date, 0, 1 },
    { L"time",       L"time [hours:minutes[:seconds]]", CAT_SHELL,
      L"Shows the time. Give a time such as 14:30 to set the clock.",
      cmd_time, 0, 1 },
    { L"timezone",   L"timezone [offset]", CAT_SHELL,
      L"Shows or sets the time zone as an offset from UTC, for example timezone -5 (New York in winter)\r\nor timezone +5:30. The clock in the top bar, date and time use it. There is no automatic\r\ndaylight saving: change the offset yourself when the clocks change.",
      cmd_timezone, 0, 1 },
    { L"pause",      L"pause [message]", CAT_SHELL,
      L"Waits until a key is pressed, showing the message (or Press any key to continue...).",
      cmd_pause, 0, -1 },
    { L"sleep",      L"sleep [seconds]", CAT_SHELL,
      L"Waits for 1 to 3600 seconds. Esc cancels.",
      cmd_sleep, 1, 1 },
    { L"prompt",     L"prompt [text | reset]", CAT_SHELL,
      L"Changes the text shown at the start of the prompt (up to 39 characters).\r\nWith no text it shows the current one; prompt reset restores the default.\r\nExample: prompt MyPC:",
      cmd_prompt, 0, -1 },
    { L"history",    L"history [clear]", CAT_SHELL,
      L"Lists the commands you typed recently (the up arrow recalls them). history clear forgets them.",
      cmd_history, 0, 1 }
};

// module.ld defines these two symbols at the first and last byte of the image.
extern char __module_base[];
extern char __module_end[];

// Must be the very first thing in the file: the core reads it before loading.
__attribute__((section(".modhdr"), used))
const MODULE_HEADER module_header = {
    MODULE_MAGIC, MODULE_ABI, sizeof(CMD), sizeof(SHELL),
    __module_base, __module_end,
    L"shell", OS_VERSION,
    commands, sizeof(commands) / sizeof(commands[0]), 0
};
