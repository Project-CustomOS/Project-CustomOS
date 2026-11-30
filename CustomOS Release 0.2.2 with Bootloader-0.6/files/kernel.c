// ============================================================================
// kernel.c - the CustomOS core.
//
// The core is small on purpose. It starts the system, loads the kernel modules
// from \System\Kernel, reads a line, splits it into words, finds the command
// (in the core table or in a module) and runs it. It also keeps the commands
// that must always work: help, version, about, clear, reboot, shutdown, modules.
//
// Everything else is in a module: mod_files.c, mod_shell.c, mod_system.c and
// mod_tools.c. Shared helpers are in lib.h.
// ============================================================================

#include "lib.h"

// --- Multi-Slot Command History Buffer ---
#define MAX_HISTORY 10
static unsigned short commandHistory[MAX_HISTORY][256];
static int historyCount = 0;
static int historyNavIndex = -1; // -1 means currently typing a new command

// ============================================================================
// 1. SHARED TEXT HELPERS: see lib.h
// ============================================================================

// ============================================================================
// 2. KERNEL MODULES
//    Most commands live in modules: flat binaries in \System\Kernel that are
//    linked for a fixed address (see module.ld and shell.h). The core reads
//    each one into its window, checks its header and adds its commands.
//    If a module is missing or damaged the core still starts, so there is
//    always a shell left to repair things with.
// ============================================================================

typedef struct {
    const CHAR16        *file;      // file name inside MODULE_DIR
    UINT64               base;      // address the module is linked for
    const MODULE_HEADER *hdr;       // NULL unless loaded
    UINT64               size;      // size of the file in bytes
    const CHAR16        *error;     // why it did not load, NULL when it did
} MODULE_SLOT;

static MODULE_SLOT modules[] = {
    { L"files.mod",  MODULE_FILES_BASE,  0, 0, 0 },
    { L"shell.mod",  MODULE_SHELL_BASE,  0, 0, 0 },
    { L"system.mod", MODULE_SYSTEM_BASE, 0, 0, 0 },
    { L"tools.mod",  MODULE_TOOLS_BASE,  0, 0, 0 }
};
#define MODULE_SLOTS ((int)(sizeof(modules) / sizeof(modules[0])))

// Core commands (the table is at the end of section 3).
static void cmd_clear(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest);
static void cmd_help(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest);
static void cmd_version(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest);
static void cmd_reboot(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest);
static void cmd_shutdown(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest);
static void cmd_about(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest);
static void cmd_modules(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest);

static const CMD coreCommands[] = {
    { L"clear",      L"clear", CAT_SHELL,
      L"Clears the screen.",
      cmd_clear, 0, 0 },
    { L"help",       L"help [command or group]", CAT_SHELL,
      L"Lists the commands by group. help followed by a command name gives details;\r\nhelp followed by a group name (files, shell, system, tools) lists that group.",
      cmd_help, 0, 1 },
    { L"version",    L"version", CAT_SHELL,
      L"Shows the CustomOS version, build date and the firmware version.",
      cmd_version, 0, 0 },
    { L"reboot",     L"reboot", CAT_SHELL,
      L"Restarts the computer.",
      cmd_reboot, 0, 0 },
    { L"shutdown",   L"shutdown", CAT_SHELL,
      L"Turns the computer off.",
      cmd_shutdown, 0, 0 },
    { L"about",      L"about", CAT_SHELL,
      L"Shows the CustomOS version and build date.",
      cmd_about, 0, 0 },
    { L"modules",    L"modules", CAT_SHELL,
      L"Lists the kernel modules in \\System\\Kernel: where each one is loaded, its size, and whether it loaded.",
      cmd_modules, 0, 0 }
};
#define coreCommandCount ((int)(sizeof(coreCommands) / sizeof(coreCommands[0])))

// ---- the command registry: core commands first, then every loaded module ----

static int command_total(void) {
    int n = coreCommandCount;
    for (int m = 0; m < MODULE_SLOTS; m++) if (modules[m].hdr) n += (int)modules[m].hdr->count;
    return n;
}

static const CMD *command_at(int index) {
    if (index < coreCommandCount) return &coreCommands[index];
    index -= coreCommandCount;
    for (int m = 0; m < MODULE_SLOTS; m++) {
        if (!modules[m].hdr) continue;
        if (index < (int)modules[m].hdr->count) return &modules[m].hdr->commands[index];
        index -= (int)modules[m].hdr->count;
    }
    return 0;
}

const CMD *find_command(const CHAR16 *name) {
    int total = command_total();
    for (int i = 0; i < total; i++) {
        const CMD *c = command_at(i);
        if (scstrcmp(name, c->name) == 0) return c;
    }
    return 0;
}

// ---- checking a module image -------------------------------------------------

static BOOLEAN ptr_in(const void *p, UINT64 base, UINT64 end, UINT64 bytes) {
    UINT64 a = (UINT64)(UINTN)p;
    return a >= base && a < end && bytes <= end - a;
}

// A non-empty, terminated string that lies completely inside the image.
static BOOLEAN str_in(const CHAR16 *s, UINT64 base, UINT64 end) {
    UINT64 a = (UINT64)(UINTN)s;
    if (!ptr_in(s, base, end, 2) || (a & 1)) return FALSE;
    for (UINT64 p = a; p + 2 <= end; p += 2) {
        if (*(const CHAR16 *)(UINTN)p == 0) return p > a;
    }
    return FALSE;
}

#define MODULE_PAD_SLACK 4096ULL

// Last byte (exclusive) the module occupies: its declared end, or the end of the
// file when padding made the file a little longer.
static UINT64 image_end(const MODULE_HEADER *h, UINT64 base, UINT64 fileSize) {
    UINT64 end = (UINT64)(UINTN)h->imageEnd;
    return (end - base < fileSize) ? base + fileSize : end;
}

// Checks a header read from disk, before anything is allocated.
static const CHAR16 *check_header_file(const MODULE_HEADER *h, UINT64 base, UINT64 fileSize) {
    if (h->magic != MODULE_MAGIC)                  return L"not a CustomOS module (bad signature)";
    if (h->abi != MODULE_ABI)                      return L"built for a different kernel interface version";
    if (h->cmdSize != sizeof(CMD) || h->shellSize != sizeof(SHELL)) return L"built for a different kernel interface version";
    if ((UINT64)(UINTN)h->base != base)            return L"linked for a different address";
    UINT64 end = (UINT64)(UINTN)h->imageEnd;
    if (end <= base || end - base > MODULE_WINDOW) return L"larger than its memory window";
    // Some linkers pad the last section of the file up to a multiple of 512 bytes,
    // so the file may run slightly past the declared end. More than that is damage.
    if (end - base + MODULE_PAD_SLACK < fileSize)  return L"damaged (image smaller than the file)";
    return 0;
}

// Checks the loaded image: every pointer must lie inside it, so a damaged
// module can never make the core touch memory that is not the module's own.
static const CHAR16 *check_image(const MODULE_HEADER *h, UINT64 base, UINT64 end) {
    if (!str_in(h->name, base, end) || !str_in(h->version, base, end)) return L"damaged (bad name or version)";
    if (scstrcmp(h->version, OS_VERSION) != 0)     return L"belongs to a different CustomOS version";
    if (h->count == 0 || h->count > MODULE_MAX_COMMANDS) return L"damaged (bad command count)";
    if (!ptr_in(h->commands, base, end, (UINT64)h->count * sizeof(CMD)) || ((UINT64)(UINTN)h->commands & 7)) return L"damaged (bad command table)";
    for (UINT32 i = 0; i < h->count; i++) {
        const CMD *c = &h->commands[i];
        if (!str_in(c->name, base, end) || !str_in(c->label, base, end) ||
            !str_in(c->category, base, end) || !str_in(c->details, base, end) ||
            !ptr_in((const void *)c->handler, base, end, 1)) return L"damaged (bad command entry)";
        if (c->minArgs < 0 || c->maxArgs < -1)     return L"damaged (bad argument limits)";
        if (find_command(c->name))                 return L"has a command name that is already in use";
        for (UINT32 j = 0; j < i; j++) {
            if (scstrcmp(c->name, h->commands[j].name) == 0) return L"lists the same command twice";
        }
    }
    return 0;
}

// Loads one module. Returns NULL on success, otherwise the reason it failed.
static const CHAR16 *load_module(SHELL *sh, MODULE_SLOT *m) {
    EFI_BOOT_SERVICES *bs = sh->st->BootServices;
    EFI_FILE_PROTOCOL *root = 0, *f = 0;
    CHAR16 path[96];
    MODULE_HEADER h;
    UINT64 infoBuf[128];
    UINTN infoSize = sizeof(infoBuf);
    EFI_GUID infoGuid = EFI_FILE_INFO_GUID;
    const CHAR16 *err = 0;

    str_set(path, 96, MODULE_DIR);
    str_cat(path, 96, L"\\");
    str_cat(path, 96, m->file);

    if (!open_volume(sh->device, sh->st, &root)) return L"the disk could not be opened";
    if (root->Open(root, &f, path, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) {
        root->Close(root);
        return L"file not found";
    }

    UINT64 fileSize = 0;
    if (f->GetInfo(f, &infoGuid, &infoSize, infoBuf) != EFI_SUCCESS) { err = L"file information unavailable"; goto done; }
    fileSize = ((EFI_FILE_INFO *)infoBuf)->FileSize;
    if (fileSize < sizeof(MODULE_HEADER)) { err = L"too small to be a module"; goto done; }
    if (fileSize > MODULE_WINDOW)         { err = L"larger than its memory window"; goto done; }

    UINTN got = sizeof(h);
    if (f->Read(f, &got, &h) != EFI_SUCCESS || got != sizeof(h)) { err = L"the file could not be read"; goto done; }
    err = check_header_file(&h, m->base, fileSize);
    if (err) goto done;

    UINT64 imageBytes = image_end(&h, m->base, fileSize) - m->base;
    EFI_PHYSICAL_ADDRESS addr = m->base;
    UINTN pages = (UINTN)((imageBytes + 4095) / 4096);
    if (bs->AllocatePages(AllocateAddress, EfiLoaderCode, pages, &addr) != EFI_SUCCESS) {
        err = L"its memory is not available on this computer";
        goto done;
    }

    got = (UINTN)fileSize;
    if (f->SetPosition(f, 0) != EFI_SUCCESS || f->Read(f, &got, (void *)(UINTN)m->base) != EFI_SUCCESS || got != (UINTN)fileSize) {
        bs->FreePages(addr, pages);
        err = L"the file could not be read";
        goto done;
    }
    memset((void *)(UINTN)(m->base + fileSize), 0, (UINTN)(imageBytes - fileSize));

    const MODULE_HEADER *hdr = (const MODULE_HEADER *)(UINTN)m->base;
    err = check_header_file(hdr, m->base, fileSize);
    if (!err) err = check_image(hdr, m->base, image_end(hdr, m->base, fileSize));
    if (err) {
        bs->FreePages(addr, pages);
        goto done;
    }
    m->hdr = hdr;
    m->size = fileSize;

done:
    f->Close(f);
    root->Close(root);
    return err;
}

// Loads every module; returns how many failed. Failures are reported on screen.
static int load_all_modules(SHELL *sh) {
    int failed = 0;
    for (int i = 0; i < MODULE_SLOTS; i++) {
        modules[i].error = load_module(sh, &modules[i]);
        if (modules[i].error) {
            if (!failed) put(sh, L"\r\n");
            scprint(sh->st, L"[!] Module ", 0x0E);
            scprint(sh->st, modules[i].file, 0x0E);
            scprint(sh->st, L" was not loaded: ", 0x0E);
            scprint(sh->st, modules[i].error, 0x0C);
            scprint(sh->st, L"\r\n", 0x0E);
            failed++;
        }
    }
    if (failed) {
        scprint(sh->st, L"[!] Some commands are missing. Type 'modules' for details, 'help' for what is available.\r\n\r\n", 0x0E);
    }
    return failed;
}

// ---- the modules command ---------------------------------------------------

static void cmd_modules(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    put(sh, L"\r\nKernel modules (loaded from " MODULE_DIR L"):\r\n\r\n");
    put(sh, L"  Module    File        Address   Size       Commands  Status\r\n");
    put(sh, L"  --------  ----------  --------  ---------  --------  ------\r\n");
    for (int i = 0; i < MODULE_SLOTS; i++) {
        const MODULE_SLOT *m = &modules[i];
        put(sh, L"  ");
        put_pad(sh, m->hdr ? m->hdr->name : L"-", 10);
        put_pad(sh, m->file, 12);
        CHAR16 hex[24];
        hex_str(m->base, 6, hex);
        put(sh, L"0x");
        put_pad(sh, hex, 8);
        put(sh, L"  ");
        if (m->hdr) put_size_pad(sh, m->size, 9); else put_pad(sh, L"-", 9);
        put(sh, L"  ");
        if (m->hdr) { CHAR16 n[24]; scitoa(m->hdr->count, n); put_pad(sh, n, 8); } else put_pad(sh, L"-", 8);
        put(sh, L"  ");
        if (m->hdr) put(sh, L"loaded\r\n");
        else { put_err(sh, L"not loaded: "); put_err(sh, m->error ? m->error : L"unknown"); put(sh, L"\r\n"); }
    }
    put(sh, L"\r\nCore commands: ");
    put_num(sh, (UINT64)coreCommandCount);
    put(sh, L"   All commands: ");
    put_num(sh, (UINT64)command_total());
    put(sh, L"\r\n");
}

// ============================================================================
// 2b. SCREEN LAYER, TOP BAR AND CLOCK
//    The firmware console scrolls the whole screen, so a bar at the top would
//    scroll away. The core therefore puts a thin layer between everything that
//    prints and the firmware console ("shimOut"; the SystemTable handed to the
//    shell and to the modules points at it). The layer
//      - keeps the first two rows for the top bar and its separator line,
//      - wraps lines one column early (never touching the last cell of the last
//        row, where the firmware would scroll on its own),
//      - lets the firmware do the scrolling and repaints the bar afterwards,
//      - redraws the clock whenever the second changes.
//    Because the layer sits behind the same protocol the firmware offers, the
//    commands and modules need no changes to use it.
// ============================================================================

#define BAR_ROWS 2
#define BAR_ATTR 0x70        // black on light grey
#define RULE_ATTR 0x08       // dark grey

static EFI_SYSTEM_TABLE            *fwST;        // the firmware's system table
static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *fwOut;   // the firmware's console
static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL shimOut;  // what everything else prints to
static EFI_SYSTEM_TABLE            coreST;       // copy of the system table that uses shimOut
static SHELL                       shellState;   // the one shell
static int     scrCols = 80, scrRows = 25;       // size of the console
static int     scrTop = 0;                       // rows reserved at the top; 0 = no bar
static int     scrRow = 0, scrCol = 0;           // where the next character goes
static UINTN   scrAttr = 0x0F;                   // colour set by the last SetAttribute
static CHAR16  ruleChar = L'-';
static CHAR16  clockShown[40];                   // what the bar currently shows
static EFI_EVENT g_timer = NULL;                 // 500 ms timer (blink and clock)
static BOOLEAN   g_haveTimer = FALSE;

static void screen_query(void) {
    UINTN c = 80, r = 25;
    if (fwOut->Mode && fwOut->QueryMode(fwOut, (UINTN)fwOut->Mode->Mode, &c, &r) != EFI_SUCCESS) { c = 80; r = 25; }
    scrCols = (int)c;
    scrRows = (int)r;
    scrTop = (scrRows >= 8 && scrCols >= 40) ? BAR_ROWS : 0;
}

// Appends a decimal number (at least `width` digits) to buf.
static void buf_num(CHAR16 *buf, int *n, unsigned v, int width) {
    CHAR16 tmp[12];
    int len = 0;
    do { tmp[len++] = (CHAR16)(L'0' + v % 10); v /= 10; } while (v);
    while (len < width) tmp[len++] = L'0';
    while (len) buf[(*n)++] = tmp[--len];
}

static void buf_text(CHAR16 *buf, int *n, const CHAR16 *s) {
    while (*s) buf[(*n)++] = *s++;
}

// "11/29/2026 4:38:05 PM" in the user's time zone. Empty if the clock is unavailable.
static void format_clock(CHAR16 *out) {
    EFI_TIME t;
    int n = 0;
    if (fwST->RuntimeServices->GetTime(&t, NULL) != EFI_SUCCESS) { out[0] = 0; return; }
    if (shellState.tzMinutes) time_shift(&t, shellState.tzMinutes);
    int h = t.Hour % 12;
    if (h == 0) h = 12;
    buf_num(out, &n, t.Month, 1); out[n++] = L'/';
    buf_num(out, &n, t.Day, 1);   out[n++] = L'/';
    buf_num(out, &n, t.Year, 1);  out[n++] = L' ';
    buf_num(out, &n, (unsigned)h, 1);      out[n++] = L':';
    buf_num(out, &n, t.Minute, 2);         out[n++] = L':';
    buf_num(out, &n, t.Second, 2);         out[n++] = L' ';
    out[n++] = (t.Hour >= 12) ? L'P' : L'A';
    out[n++] = L'M';
    out[n] = 0;
}

// Draws the first row of the bar. The caller puts the cursor and colour back.
static void bar_row0(void) {
    CHAR16 line[200];
    int cols = scrCols < 199 ? scrCols : 199;
    int n = 0;
    CHAR16 clk[40];
    format_clock(clk);
    for (int i = 0; i < cols; i++) line[i] = L' ';
    line[cols] = 0;
    n = 1;
    buf_text(line, &n, L"CustomOS " OS_VERSION);
    int clen = str_len(clk);
    if (clen > 0 && cols > n + clen + 2) {
        int at = cols - clen - 1;
        for (int i = 0; i < clen; i++) line[at + i] = clk[i];
    }
    line[cols] = 0;
    fwOut->SetAttribute(fwOut, BAR_ATTR);
    fwOut->SetCursorPosition(fwOut, 0, 0);
    fwOut->OutputString(fwOut, line);
    int i = 0;
    while (clk[i] && i < 39) { clockShown[i] = clk[i]; i++; }
    clockShown[i] = 0;
}

static void bar_row1(void) {
    CHAR16 line[200];
    int cols = scrCols < 199 ? scrCols : 199;
    for (int i = 0; i < cols; i++) line[i] = ruleChar;
    line[cols] = 0;
    fwOut->SetAttribute(fwOut, RULE_ATTR);
    fwOut->SetCursorPosition(fwOut, 0, 1);
    fwOut->OutputString(fwOut, line);
}

static void bar_restore(void) {
    fwOut->SetAttribute(fwOut, scrAttr);
    fwOut->SetCursorPosition(fwOut, (UINTN)scrCol, (UINTN)scrRow);
}

static void screen_draw_bar(void) {
    if (!scrTop) return;
    bar_row0();
    bar_row1();
    bar_restore();
}

// Refreshes the clock when the second has changed.
static void screen_tick(void) {
    if (!scrTop) return;
    CHAR16 now[40];
    format_clock(now);
    if (scstrcmp(now, clockShown) == 0) return;
    bar_row0();
    bar_restore();
}

// ---- the shim: the console protocol the rest of the system prints to ----

// Test hook: when set, receives every string that is printed (before wrapping).
static void (*screen_trace)(const CHAR16 *s) = 0;

static EFI_STATUS EFIAPI shim_output(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *t, CHAR16 *s) {
    (void)t;
    if (screen_trace) screen_trace(s);
    CHAR16 buf[132];
    int n = 0;
    BOOLEAN scrolled = FALSE;
    int width = scrCols - 1;               // never use the last column
    if (width < 1) width = 1;

    for (; *s; s++) {
        CHAR16 c = *s;
        if (n > 124) { buf[n] = 0; fwOut->OutputString(fwOut, buf); n = 0; }
        if (c == L'\r') {
            buf[n++] = c;
            scrCol = 0;
        } else if (c == L'\n') {
            buf[n++] = c;
            if (scrRow >= scrRows - 1) scrolled = TRUE; else scrRow++;
        } else if (c == L'\b') {
            if (scrCol > 0) {
                buf[n++] = c;
                scrCol--;
            } else if (scrRow > scrTop) {   // back up onto the end of the line above
                if (n) { buf[n] = 0; fwOut->OutputString(fwOut, buf); n = 0; }
                scrRow--;
                scrCol = width - 1;
                fwOut->SetCursorPosition(fwOut, (UINTN)scrCol, (UINTN)scrRow);
            }
        } else if (c < 0x20) {
            // other control characters print nothing
        } else {
            if (scrCol >= width) {          // wrap one column early
                buf[n++] = L'\r';
                buf[n++] = L'\n';
                scrCol = 0;
                if (scrRow >= scrRows - 1) scrolled = TRUE; else scrRow++;
            }
            buf[n++] = c;
            scrCol++;
        }
    }
    if (n) { buf[n] = 0; fwOut->OutputString(fwOut, buf); }
    if (scrolled) screen_draw_bar();       // the firmware scrolled the bar away: draw it again
    return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI shim_test_string(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *t, CHAR16 *s) { (void)t; return fwOut->TestString(fwOut, s); }
static EFI_STATUS EFIAPI shim_query_mode(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *t, UINTN m, UINTN *c, UINTN *r) { (void)t; return fwOut->QueryMode(fwOut, m, c, r); }
static EFI_STATUS EFIAPI shim_enable_cursor(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *t, BOOLEAN v) { (void)t; return fwOut->EnableCursor(fwOut, v); }

static EFI_STATUS EFIAPI shim_set_attribute(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *t, UINTN a) {
    (void)t;
    scrAttr = a;
    return fwOut->SetAttribute(fwOut, a);
}

static EFI_STATUS EFIAPI shim_set_cursor(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *t, UINTN col, UINTN row) {
    (void)t;
    EFI_STATUS st = fwOut->SetCursorPosition(fwOut, col, row);
    if (st == EFI_SUCCESS) { scrCol = (int)col; scrRow = (int)row; }
    return st;
}

static EFI_STATUS EFIAPI shim_clear(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *t) {
    (void)t;
    EFI_STATUS st = fwOut->ClearScreen(fwOut);
    scrRow = scrTop;
    scrCol = 0;
    screen_draw_bar();
    if (!scrTop) fwOut->SetCursorPosition(fwOut, 0, 0);
    return st;
}

static EFI_STATUS EFIAPI shim_set_mode(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *t, UINTN m) {
    (void)t;
    EFI_STATUS st = fwOut->SetMode(fwOut, m);
    screen_query();
    scrRow = scrTop;
    scrCol = 0;
    screen_draw_bar();
    return st;
}

static EFI_STATUS EFIAPI shim_reset(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *t, BOOLEAN ext) {
    EFI_STATUS st = fwOut->Reset(fwOut, ext);
    shim_set_mode(t, (UINTN)(fwOut->Mode ? fwOut->Mode->Mode : 0));
    return st;
}

// Takes over the console: from now on `coreST` is the system table to use.
static void screen_init(EFI_SYSTEM_TABLE *real) {
    fwST = real;
    fwOut = real->ConOut;
    shimOut = *fwOut;
    shimOut.Reset = shim_reset;
    shimOut.OutputString = shim_output;
    shimOut.TestString = shim_test_string;
    shimOut.QueryMode = shim_query_mode;
    shimOut.SetMode = shim_set_mode;
    shimOut.SetAttribute = shim_set_attribute;
    shimOut.ClearScreen = shim_clear;
    shimOut.SetCursorPosition = shim_set_cursor;
    shimOut.EnableCursor = shim_enable_cursor;
    coreST = *real;
    coreST.ConOut = &shimOut;

    screen_query();
    CHAR16 probe[2] = { 0x2500, 0 };           // a thin horizontal line, if the font has it
    ruleChar = (fwOut->TestString(fwOut, probe) == EFI_SUCCESS) ? 0x2500 : L'-';
    scrAttr = 0x07;
    fwOut->SetAttribute(fwOut, scrAttr);
    clockShown[0] = 0;
    shim_clear(&shimOut);
}

// ============================================================================
// 2c. SETTINGS AND PROGRAM LOOKUP
//    \System\Settings\shell.cfg is a small text file, one "name=value" per
//    line: color (hex), prompt (text) and timezone (minutes from UTC). The
//    shell commands call settings_save whenever one of them changes. Lines it
//    does not understand are ignored, so the file can be edited by hand.
// ============================================================================

#define SETTINGS_DIR   L"\\System\\Settings"
#define SETTINGS_FILE  L"\\System\\Settings\\shell.cfg"

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int memcmp_c(const char *a, const char *b, UINTN n) {
    for (UINTN i = 0; i < n; i++) if (a[i] != b[i]) return 1;
    return 0;
}

static void settings_save(SHELL *sh) {
    char text[400];
    int n = 0;
    const char *head = "# CustomOS shell settings (written by the system)\r\ncolor=";
    while (*head) text[n++] = *head++;
    unsigned long long col = *sh->color & 0x0F;
    text[n++] = "0123456789ABCDEF"[(col >> 4) & 15];
    text[n++] = "0123456789ABCDEF"[col & 15];
    const char *mid = "\r\nprompt=";
    while (*mid) text[n++] = *mid++;
    for (int i = 0; sh->prompt[i] && i < PROMPT_MAX - 1; i++) text[n++] = (sh->prompt[i] >= 32 && sh->prompt[i] < 127) ? (char)sh->prompt[i] : '?';
    const char *tz = "\r\ntimezone=";
    while (*tz) text[n++] = *tz++;
    int v = sh->tzMinutes;
    if (v < 0) { text[n++] = '-'; v = -v; }
    char digits[8]; int dl = 0;
    do { digits[dl++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (dl) text[n++] = digits[--dl];
    text[n++] = '\r'; text[n++] = '\n';

    EFI_FILE_PROTOCOL *root = 0, *f = 0;
    if (!open_volume(sh->device, fwST, &root)) return;
    fs_make_dir(root, L"\\System");
    fs_make_dir(root, SETTINGS_DIR);
    fs_delete(root, SETTINGS_FILE);
    if (root->Open(root, &f, SETTINGS_FILE, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0) == EFI_SUCCESS) {
        UINTN len = (UINTN)n;
        f->Write(f, &len, text);
        f->Close(f);
    }
    root->Close(root);
}

static void settings_load(SHELL *sh) {
    EFI_FILE_PROTOCOL *root = 0, *f = 0;
    char buf[1025];
    UINTN got = 0;
    if (!open_volume(sh->device, fwST, &root)) return;
    if (root->Open(root, &f, SETTINGS_FILE, EFI_FILE_MODE_READ, 0) == EFI_SUCCESS) {
        got = 1024;
        if (f->Read(f, &got, buf) != EFI_SUCCESS) got = 0;
        f->Close(f);
    }
    root->Close(root);
    buf[got] = 0;

    for (UINTN i = 0; i < got; ) {
        UINTN e = i;
        while (e < got && buf[e] != '\n') e++;
        UINTN end = e;
        if (end > i && buf[end - 1] == '\r') end--;
        const char *line = buf + i;
        UINTN len = end - i;
        if (len > 6 && !memcmp_c(line, "color=", 6)) {
            int hi = hex_digit(line[6]), lo = (len > 7) ? hex_digit(line[7]) : -1;
            int v = (len == 7) ? hi : (hi >= 0 && lo >= 0 ? hi * 16 + lo : -1);
            if (v >= 1 && v <= 15) *sh->color = (unsigned long long)v;
        } else if (len > 7 && !memcmp_c(line, "prompt=", 7)) {
            UINTN pl = len - 7;
            BOOLEAN ok = pl >= 1 && pl < PROMPT_MAX;
            for (UINTN k = 0; ok && k < pl; k++) if (line[7 + k] < 32 || line[7 + k] > 126) ok = FALSE;
            if (ok) { for (UINTN k = 0; k < pl; k++) sh->prompt[k] = (CHAR16)line[7 + k]; sh->prompt[pl] = 0; }
        } else if (len > 9 && !memcmp_c(line, "timezone=", 9)) {
            UINTN k = 9;
            BOOLEAN neg = FALSE, ok = TRUE;
            int v = 0;
            if (line[k] == '-') { neg = TRUE; k++; } else if (line[k] == '+') k++;
            if (k >= len) ok = FALSE;
            for (; k < len && ok; k++) {
                if (line[k] < '0' || line[k] > '9' || v > 5000) ok = FALSE; else v = v * 10 + (line[k] - '0');
            }
            if (neg) v = -v;
            if (ok && v >= -720 && v <= 840 && v % 15 == 0) sh->tzMinutes = v;
        }
        i = e + 1;
    }
}

// ---- programs (.cpx): where the shell looks for them -------------------------
//    1. the current folder  2. \Programs\<name>\<name>.cpx
//    3. \System\System Programs\<name>\<name>.cpx
//    Commands built into the shell and its modules always win for now. Running
//    programs arrives with the program loader (0.3.0).

static BOOLEAN program_exists(SHELL *sh, const CHAR16 *path, CHAR16 *shown) {
    ITEM_INFO info;
    if (query_item(sh->device, sh->st, path, &info) && !info.isDir) {
        str_set(shown, 256, path);
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN find_program(SHELL *sh, const CHAR16 *line, CHAR16 *shown) {
    CHAR16 word[128], base[128], cand[256], full[256];
    int n = 0;
    while (line[n] && line[n] != L' ' && n < 127) { word[n] = line[n]; n++; }
    word[n] = 0;
    if (n == 0) return FALSE;
    str_set(base, 128, word);
    int bl = str_len(base);
    if (bl > 4 && str_cmp_nocase(base + bl - 4, L".cpx") == 0) base[bl - 4] = 0;

    // 1. the current folder (and an absolute or relative path)
    if (normalize_path(sh->cwd, word, full, 256) && program_exists(sh, full, shown)) {
        int fl = str_len(full);
        if (fl > 4 && str_cmp_nocase(full + fl - 4, L".cpx") == 0) return TRUE;
    }
    str_set(cand, 256, word);
    str_cat(cand, 256, L".cpx");
    if (normalize_path(sh->cwd, cand, full, 256) && program_exists(sh, full, shown)) return TRUE;

    // 2. and 3. folders that hold programs: one folder per program, named like it
    BOOLEAN plain = TRUE;
    for (int i = 0; base[i]; i++) if (base[i] == L'\\' || base[i] == L'/' || base[i] == L':') plain = FALSE;
    if (!plain || base[0] == 0) return FALSE;
    static const CHAR16 *const roots[2] = { L"\\Programs\\", L"\\System\\System Programs\\" };
    for (int r = 0; r < 2; r++) {
        str_set(cand, 256, roots[r]);
        str_cat(cand, 256, base);
        str_cat(cand, 256, L"\\");
        str_cat(cand, 256, base);
        str_cat(cand, 256, L".cpx");
        if (program_exists(sh, cand, shown)) return TRUE;
    }
    return FALSE;
}

// ============================================================================
// 3. CORE COMMANDS
//    Always available, even when no module could be loaded.
// ============================================================================

static void cmd_clear(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    sh->st->ConOut->ClearScreen(sh->st->ConOut);
}


static void cmd_reboot(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    scprint(sh->st, L"\r\n[!] Restarting system hardware canvas channels...", 0x0E);
    // Ask the firmware to reset. Poking port 0x64 only works on machines with
    // a legacy keyboard controller, which many UEFI systems don't have.
    sh->st->RuntimeServices->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);
}

static void cmd_shutdown(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    scprint(sh->st, L"\r\nShutting down CustomOS...\r\n", 0x0C);
    sh->st->RuntimeServices->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, NULL);
}


static void cmd_about(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    put(sh, L"\r\nCustomOS " OS_VERSION L" - Compiled on " OS_BUILD L"\r\n");
}


static void cmd_version(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    UINT32 rev = sh->st->Hdr.Revision;
    put(sh, L"\r\nCustomOS version " OS_VERSION L"\r\n");
    put(sh, L"Built on " OS_BUILD L" for x86_64 UEFI\r\n");
    put(sh, L"UEFI firmware: ");
    put(sh, sh->st->FirmwareVendor);
    put(sh, L", UEFI specification ");
    put_num(sh, rev >> 16);
    put(sh, L".");
    put_num(sh, (rev & 0xFFFF) / 10);
    if ((rev & 0xFFFF) % 10) { put(sh, L"."); put_num(sh, (rev & 0xFFFF) % 10); }
    put(sh, L"\r\n");
}


// ---- Anything that is not a command ----------------------------------------

void command_not_found(SHELL *sh, const CHAR16 *line) {
    CHAR16 programPath[256];
    if (find_program(sh, line, programPath)) {
        put(sh, L"\r\n");
        put_err(sh, L"Found the program ");
        put_err(sh, programPath);
        put_err(sh, L", but programs cannot be run yet.\r\nThe program loader arrives with CustomOS 0.3.0.\r\n");
        return;
    }
    BOOLEAN itemExists = FALSE;
    BOOLEAN isDirectory = FALSE;
    CHAR16 fullPath[256];
    ITEM_INFO info;

    if (normalize_path(sh->cwd, line, fullPath, 256) &&
        query_item(sh->device, sh->st, fullPath, &info)) {
        itemExists = TRUE;
        isDirectory = info.isDir;
    }

    if (itemExists) {
        if (isDirectory) {
            put_err(sh, L"\r\nUse the cd command to navigate to folders.\r\n");
        } else {
            put_err(sh, L"\r\nNo program to open this type of file.\r\n");
        }
    } else {
        put(sh, L"\r\n'");
        put_err(sh, line);
        put(sh, L"' is not recognized as a command, program, or file. Type 'help' for the list of commands.\r\n");
    }
}

// ---- help ------------------------------------------------------------------

static const CHAR16 *const category_order[] = { CAT_FILES, CAT_SHELL, CAT_SYSTEM, CAT_TOOLS };
#define CATEGORY_COUNT (sizeof(category_order) / sizeof(category_order[0]))

// Prints the first line of `details` (the summary) padded after the name.
static void help_summary_line(CHAR16 *out, int max, const CMD *c) {
    int n = 0;
    for (; c->name[n] && n < max - 1; n++) out[n] = c->name[n];
    while (n < 12 && n < max - 1) out[n++] = L' ';
    for (int i = 0; c->details[i] && c->details[i] != L'\r' && c->details[i] != L'\n' && n < max - 1; i++) out[n++] = c->details[i];
    out[n] = 0;
}

static void cmd_help(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;

    if (argc == 1) {
        put(sh, L"\r\nAvailable commands:\r\n");
        for (UINTN c = 0; c < CATEGORY_COUNT; c++) {
            BOOLEAN anyHere = FALSE;
            for (int i = 0; i < command_total(); i++) if (scstrcmp(command_at(i)->category, category_order[c]) == 0) anyHere = TRUE;
            if (!anyHere) continue;
            // Group name, then the command names word-wrapped at 78 columns.
            CHAR16 line[96];
            str_set(line, 96, L"  ");
            str_cat(line, 96, category_order[c]);
            str_cat(line, 96, L":");
            while (str_len(line) < 10) str_cat(line, 96, L" ");
            BOOLEAN first = TRUE;
            for (int i = 0; i < command_total(); i++) {
                if (scstrcmp(command_at(i)->category, category_order[c]) != 0) continue;
                int need = str_len(command_at(i)->name) + (first ? 0 : 2);
                if (!first && str_len(line) + need > 78) {
                    str_cat(line, 96, L",");
                    put(sh, line);
                    put(sh, L"\r\n");
                    str_set(line, 96, L"          ");
                    first = TRUE;
                }
                if (!first) str_cat(line, 96, L", ");
                str_cat(line, 96, command_at(i)->name);
                first = FALSE;
            }
            put(sh, line);
            put(sh, L"\r\n");
        }
        put(sh, L"\r\nhelp [command] shows details, help [group] lists a whole group with summaries.\r\n");
        return;
    }

    const CMD *cmd = find_command(argv[1]);
    if (cmd) {
        put(sh, L"\r\nUsage: ");
        put(sh, cmd->label);
        put(sh, L"\r\n");
        put(sh, cmd->details);
        put(sh, L"\r\n");
        return;
    }

    for (UINTN c = 0; c < CATEGORY_COUNT; c++) {
        if (str_cmp_nocase(argv[1], category_order[c]) != 0) continue;
        PAGER pg;
        pager_init(&pg, sh);
        put(sh, L"\r\n");
        for (int i = 0; i < command_total(); i++) {
            if (scstrcmp(command_at(i)->category, category_order[c]) != 0) continue;
            CHAR16 line[200];
            help_summary_line(line, 200, command_at(i));
            if (!pager_line(&pg, line)) break;
        }
        return;
    }

    put_err(sh, L"\r\n[X] No help available. Unknown command: ");
    put(sh, argv[1]);
    put(sh, L"\r\n");
}


// ============================================================================
// 4. ARGUMENT PARSER AND COMMAND DISPATCH
// ============================================================================

#define MAX_ARGS 16

// Splits `line` into words. Words may be wrapped in double quotes to include
// spaces ("my file.txt"); the quotes themselves are removed. The words are
// copied into `buf`, which must hold at least str_len(line) + 2 characters.
static int tokenize(const CHAR16 *line, CHAR16 *buf, CHAR16 **argv, int maxArgs) {
    int argc = 0;
    int b = 0;
    const CHAR16 *p = line;

    while (*p) {
        while (*p == L' ') p++;
        if (!*p) break;

        CHAR16 *word = &buf[b];
        BOOLEAN inQuotes = FALSE;

        while (*p && (inQuotes || *p != L' ')) {
            if (*p == L'"') {
                inQuotes = !inQuotes;
                p++;
                continue;
            }
            buf[b++] = *p++;
        }
        buf[b++] = 0;

        if (argc < maxArgs) argv[argc] = word;
        argc++;
    }
    return (argc > maxArgs) ? maxArgs : argc;
}


void execute_command(SHELL *sh, unsigned short *cmdBuffer) {
    strip_whitespace(cmdBuffer);
    if (cmdBuffer[0] == 0) return;

    CHAR16 argBuf[264];
    CHAR16 *argv[MAX_ARGS];
    int argc = tokenize(cmdBuffer, argBuf, argv, MAX_ARGS);

    const CMD *cmd = find_command(argv[0]);
    if (!cmd) {
        command_not_found(sh, cmdBuffer);
        return;
    }

    // The raw text after the command name, for commands that want it as typed.
    const CHAR16 *rest = cmdBuffer;
    while (*rest == L' ') rest++;
    while (*rest && *rest != L' ') rest++;
    while (*rest == L' ') rest++;

    int nargs = argc - 1;
    if (nargs < cmd->minArgs || (cmd->maxArgs >= 0 && nargs > cmd->maxArgs)) {
        scprint(sh->st, L"\r\nUsage: ", *sh->color);
        scprint(sh->st, cmd->label, *sh->color);
        scprint(sh->st, L"\r\n", *sh->color);
        if (cmd->maxArgs > 0 && nargs > cmd->maxArgs) {
            scprint(sh->st, L"Names that contain spaces must be wrapped in quotes.\r\n", *sh->color);
        }
        return;
    }

    cmd->handler(sh, argc, argv, rest);
}

void print_prompt(SHELL *sh) {
    unsigned long long color = *sh->color;
    scprint(sh->st, sh->prompt, color);
    scprint(sh->st, sh->cwd, color);
    if (sh->cwd[0] != L'\\' || sh->cwd[1] != 0) {
        scprint(sh->st, L"\\", color);
    }
    scprint(sh->st, L"> ", color);
}

// ============================================================================
// 5. COMMAND HISTORY
// ============================================================================

static void copy_cmd(unsigned short *dst, const unsigned short *src) {
    int i = 0;
    while (src[i] && i < 255) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static void history_push(const unsigned short *cmd) {
    if (historyCount >= MAX_HISTORY) {
        for (int i = 0; i < MAX_HISTORY - 1; i++) {
            copy_cmd(commandHistory[i], commandHistory[i + 1]);
        }
        historyCount = MAX_HISTORY - 1;
    }
    copy_cmd(commandHistory[historyCount], cmd);
    historyCount++;
}

static int shell_history_count(void) { return historyCount; }
static const unsigned short *shell_history_get(int index) {
    return (index >= 0 && index < historyCount) ? commandHistory[index] : (const unsigned short *)L"";
}
static void shell_history_clear(void) { historyCount = 0; historyNavIndex = -1; }

// ---- services the core offers to modules ----------------------------------

static void svc_port_out8(UINT16 port, UINT8 v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port)); }
static UINT8 svc_port_in8(UINT16 port) { UINT8 v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static void svc_port_out32(UINT16 port, UINT32 v) { __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(port)); }
static UINT32 svc_port_in32(UINT16 port) { UINT32 v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static UINT32 svc_pci_read32(int bus, int dev, int fn, int off) {
    svc_port_out32(0xCF8, 0x80000000u | ((UINT32)bus << 16) | ((UINT32)dev << 11) | ((UINT32)fn << 8) | ((UINT32)off & 0xFC));
    return svc_port_in32(0xCFC);
}

static void svc_text_size(int *cols, int *rows) {
    *cols = scrCols > 1 ? scrCols - 1 : 1;     // one column is kept free, see shim_output
    *rows = scrRows - scrTop;
}

// Sleeps until a key arrives, waking every 500 ms to keep the clock running.
static void svc_wait_key(EFI_INPUT_KEY *key) {
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in = fwST->ConIn;
    for (;;) {
        if (in->ReadKeyStroke(in, key) == EFI_SUCCESS) return;
        screen_tick();
        if (g_haveTimer) {
            EFI_EVENT list[2];
            UINTN idx;
            list[0] = in->WaitForKey;
            list[1] = g_timer;
            fwST->BootServices->WaitForEvent(2, list, &idx);
        } else {
            fwST->BootServices->Stall(10000);
        }
    }
}

static const SERVICES coreServices = {
    svc_port_out8, svc_port_in8, svc_pci_read32,
    shell_history_count, shell_history_get, shell_history_clear,
    svc_text_size, svc_wait_key, screen_tick, settings_save
};

// ============================================================================
// 6. SERVICES, KERNEL ENTRY AND MAIN LOOP
// ============================================================================

EFI_STATUS EFIAPI kernel_main(EFI_HANDLE DeviceHandle, EFI_SYSTEM_TABLE *SystemTable) {
    EFI_BOOT_SERVICES *bs = SystemTable->BootServices;

    // Firmware arms a 5 minute watchdog before starting a boot image; if it is
    // left running the machine resets itself. 0 disables it.
    bs->SetWatchdogTimer(0, 0, 0, NULL);

    // Take over the console (top bar, clock); from here on use the core's copy of the table.
    screen_init(SystemTable);
    SystemTable = &coreST;
    SystemTable->ConOut->EnableCursor(SystemTable->ConOut, TRUE);

    // Flush any lingering keystrokes from the bootloader menu
    EFI_INPUT_KEY dummyKey;
    while (SystemTable->ConIn->ReadKeyStroke(SystemTable->ConIn, &dummyKey) == EFI_SUCCESS) {
        // Drain buffer
    }

    unsigned long long activeColor = 0x0F;

    CHAR16 currentDir[256];
    currentDir[0] = L'\\';
    currentDir[1] = 0;

    memset(&shellState, 0, sizeof(shellState));
    shellState.device = DeviceHandle;
    shellState.st     = SystemTable;
    shellState.color  = &activeColor;
    shellState.cwd    = currentDir;
    shellState.svc    = &coreServices;
    {
        const CHAR16 *p = L"CustomOS:";
        int i = 0;
        while (p[i]) { shellState.prompt[i] = p[i]; i++; }
        shellState.prompt[i] = 0;
    }
    if (SystemTable->RuntimeServices->GetTime(&shellState.startTime, NULL) == EFI_SUCCESS) shellState.haveStartTime = TRUE;

    settings_load(&shellState);      // colour, prompt and time zone from \System\Settings\shell.cfg
    screen_tick();           // the time zone may have changed what the bar shows
    scprint(SystemTable, L"CustomOS (Version " OS_VERSION L") Command Line\r\n\r\n", activeColor);

    unsigned short cmdBuffer[256];
    memset(cmdBuffer, 0, sizeof(cmdBuffer));
    int cmdLength = 0;

    EFI_INPUT_KEY key;
    unsigned short echoBuffer[2];
    memset(echoBuffer, 0, sizeof(echoBuffer));

    load_all_modules(&shellState);

    // Sleep until a key arrives or the 500 ms blink timer fires, instead of
    // spinning the CPU at 100%. If the timer can't be created we fall back to
    // short sleeps with a counter.
    if (bs->CreateEvent(EVT_TIMER, TPL_APPLICATION, NULL, NULL, &g_timer) == EFI_SUCCESS) {
        if (bs->SetTimer(g_timer, TimerPeriodic, 5000000ULL) == EFI_SUCCESS) {   // 500 ms in 100 ns units
            g_haveTimer = TRUE;
        }
    }
    BOOLEAN haveTimer = g_haveTimer;
    EFI_EVENT timerEvent = g_timer;
    EFI_EVENT waitList[2];
    waitList[0] = SystemTable->ConIn->WaitForKey;
    waitList[1] = timerEvent;

    unsigned int tickCounter = 0;
    int cursorVisible = 1;

    print_prompt(&shellState);

    while (1) {
        UINTN fired = 0;
        if (haveTimer) {
            bs->WaitForEvent(2, waitList, &fired);
        } else {
            bs->Stall(10000);   // 10 ms
        }

        if (SystemTable->ConIn->ReadKeyStroke(SystemTable->ConIn, &key) == EFI_SUCCESS) {
            if (!cursorVisible) {
                SystemTable->ConOut->EnableCursor(SystemTable->ConOut, TRUE);
                cursorVisible = 1;
            }

            // 1. Process Enter (Execute Command & Cache History)
            if (key.UnicodeChar == L'\r' || key.UnicodeChar == L'\n') {
                cmdBuffer[cmdLength] = 0;

                if (cmdLength > 0) {
                    history_push(cmdBuffer);
                }
                historyNavIndex = -1;

                execute_command(&shellState, cmdBuffer);

                int wasClear = (scstrcmp(cmdBuffer, L"clear") == 0);
                cmdLength = 0;
                memset(cmdBuffer, 0, sizeof(cmdBuffer));

                if (!wasClear) scprint(SystemTable, L"\r\n", activeColor);
                print_prompt(&shellState);
            }
            // 2. Process Backspace
            else if (key.UnicodeChar == 8) {
                if (cmdLength > 0) {
                    cmdLength--;
                    cmdBuffer[cmdLength] = 0;
                    scprint(SystemTable, L"\b \b", activeColor);
                }
            }
            // 3. Process Up Arrow Key
            else if (key.ScanCode == SCAN_UP) {
                if (historyCount > 0) {
                    if (historyNavIndex == -1) {
                        historyNavIndex = historyCount - 1;
                    } else if (historyNavIndex > 0) {
                        historyNavIndex--;
                    }

                    for (int i = 0; i < cmdLength; i++) {
                        scprint(SystemTable, L"\b \b", activeColor);
                    }

                    copy_cmd(cmdBuffer, commandHistory[historyNavIndex]);
                    cmdLength = 0;
                    while (cmdBuffer[cmdLength]) cmdLength++;

                    scprint(SystemTable, cmdBuffer, activeColor);
                }
            }
            // 4. Process Down Arrow Key
            else if (key.ScanCode == SCAN_DOWN) {
                if (historyNavIndex != -1) {
                    for (int i = 0; i < cmdLength; i++) {
                        scprint(SystemTable, L"\b \b", activeColor);
                    }

                    historyNavIndex++;
                    if (historyNavIndex >= historyCount) {
                        historyNavIndex = -1;
                        cmdLength = 0;
                        memset(cmdBuffer, 0, sizeof(cmdBuffer));
                    } else {
                        copy_cmd(cmdBuffer, commandHistory[historyNavIndex]);
                        cmdLength = 0;
                        while (cmdBuffer[cmdLength]) cmdLength++;
                        scprint(SystemTable, cmdBuffer, activeColor);
                    }
                }
            }
            // 5. Process Printable Characters
            else if (key.UnicodeChar >= 32 && key.UnicodeChar <= 126) {
                if (cmdLength < 255) {
                    cmdBuffer[cmdLength] = key.UnicodeChar;
                    cmdLength++;
                    cmdBuffer[cmdLength] = 0;
                    echoBuffer[0] = key.UnicodeChar;
                    scprint(SystemTable, echoBuffer, activeColor);
                }
            }
        } else {
            screen_tick();      // the clock in the top bar
            BOOLEAN blink = haveTimer ? (fired == 1) : (++tickCounter >= 50);   // 50 x 10 ms = 500 ms
            if (blink) {
                tickCounter = 0;
                if (cursorVisible) {
                    SystemTable->ConOut->EnableCursor(SystemTable->ConOut, FALSE);
                    cursorVisible = 0;
                } else {
                    SystemTable->ConOut->EnableCursor(SystemTable->ConOut, TRUE);
                    cursorVisible = 1;
                }
            }
        }
    }

    return EFI_SUCCESS;
}
