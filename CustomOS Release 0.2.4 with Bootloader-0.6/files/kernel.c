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
static void cmd_hibernate(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest);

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
    { L"hibernate",  L"hibernate", CAT_SHELL,
      L"Saves the session (current folder, command history and the text on the screen) and turns the computer off.\r\nThe next start offers to resume it.",
      cmd_hibernate, 0, 0 },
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
#define BAR_TITLE L"CustomOS (Version " OS_VERSION L") Command Line"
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

// "12/1/2026 4:38 PM" for a time that is already in the user's time zone.
static void format_stamp(const EFI_TIME *t, CHAR16 *out) {
    int n = 0;
    int h = t->Hour % 12;
    if (h == 0) h = 12;
    buf_num(out, &n, t->Month, 1); out[n++] = L'/';
    buf_num(out, &n, t->Day, 1);   out[n++] = L'/';
    buf_num(out, &n, t->Year, 1);  out[n++] = L' ';
    buf_num(out, &n, (unsigned)h, 1);   out[n++] = L':';
    buf_num(out, &n, t->Minute, 2);     out[n++] = L' ';
    out[n++] = (t->Hour >= 12) ? L'P' : L'A';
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
    buf_text(line, &n, BAR_TITLE);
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

// ---- the text log: what is on the screen, kept so a session can be saved ----
//    Every character that goes through the layer is mirrored into a ring of
//    SB_LINES lines (character and colour per cell). The log follows the
//    cursor, so moving the cursor and overwriting text (the line editor does
//    that) keeps it correct. ClearScreen empties it.

#define SB_LINES 200
#define SB_COLS  160
static UINT16 sbCh[SB_LINES][SB_COLS];
static UINT8  sbAt[SB_LINES][SB_COLS];
static UINT16 sbLen[SB_LINES];
static int    sbCount = 1;      // lines in use
static int    sbTail = 0;       // ring index of the last line
static int    sbBack = 0;       // how many lines above the last one the cursor is
static int    sbCol = 0;        // cursor column in the log

static int sb_idx(int back) { return ((sbTail - back) % SB_LINES + SB_LINES) % SB_LINES; }

static void sb_reset(void) { sbCount = 1; sbTail = 0; sbBack = 0; sbCol = 0; sbLen[0] = 0; }

static void sb_append_line(void) {
    sbTail = (sbTail + 1) % SB_LINES;
    sbLen[sbTail] = 0;
    if (sbCount < SB_LINES) sbCount++;
}

static void sb_newline(void) {
    if (sbBack > 0) sbBack--; else sb_append_line();
}

static void sb_put(CHAR16 c) {
    if (sbCol >= 0 && sbCol < SB_COLS) {
        int i = sb_idx(sbBack);
        while (sbLen[i] < sbCol) { sbCh[i][sbLen[i]] = L' '; sbAt[i][sbLen[i]] = (UINT8)scrAttr; sbLen[i]++; }
        sbCh[i][sbCol] = c;
        sbAt[i][sbCol] = (UINT8)scrAttr;
        if (sbLen[i] <= sbCol) sbLen[i] = (UINT16)(sbCol + 1);
    }
    sbCol++;
}

// The cursor moved `up` rows up (negative: down).
static void sb_move_rows(int up) {
    int nb = sbBack + up;
    if (nb < 0) {
        while (nb < 0 && nb > -SB_LINES) { sb_append_line(); nb++; }
        nb = 0;
    }
    if (nb > sbCount - 1) nb = sbCount - 1;
    sbBack = nb;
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
            sbCol = 0;
        } else if (c == L'\n') {
            buf[n++] = c;
            sb_newline();
            if (scrRow >= scrRows - 1) scrolled = TRUE; else scrRow++;
        } else if (c == L'\b') {
            if (scrCol > 0) {
                buf[n++] = c;
                scrCol--;
                if (sbCol > 0) sbCol--;
            } else if (scrRow > scrTop) {   // back up onto the end of the line above
                if (n) { buf[n] = 0; fwOut->OutputString(fwOut, buf); n = 0; }
                scrRow--;
                scrCol = width - 1;
                sb_move_rows(1);
                sbCol = scrCol;
                fwOut->SetCursorPosition(fwOut, (UINTN)scrCol, (UINTN)scrRow);
            }
        } else if (c < 0x20) {
            // other control characters print nothing
        } else {
            if (scrCol >= width) {          // wrap one column early
                buf[n++] = L'\r';
                buf[n++] = L'\n';
                scrCol = 0;
                sbCol = 0;
                sb_newline();
                if (scrRow >= scrRows - 1) scrolled = TRUE; else scrRow++;
            }
            buf[n++] = c;
            scrCol++;
            sb_put(c);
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
    if (st == EFI_SUCCESS) { sb_move_rows(scrRow - (int)row); sbCol = (int)col; scrCol = (int)col; scrRow = (int)row; }
    return st;
}

static EFI_STATUS EFIAPI shim_clear(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *t) {
    (void)t;
    EFI_STATUS st = fwOut->ClearScreen(fwOut);
    sb_reset();
    scrRow = scrTop;
    scrCol = 0;
    screen_draw_bar();
    if (!scrTop) fwOut->SetCursorPosition(fwOut, 0, 0);
    return st;
}

static EFI_STATUS EFIAPI shim_set_mode(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *t, UINTN m) {
    (void)t;
    EFI_STATUS st = fwOut->SetMode(fwOut, m);
    sb_reset();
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

// ============================================================================
// 5b. LINE EDITOR
//    Reads the command line key by key. The text being edited is in `ed.buf`;
//    `ed.promptRow/promptCol` is the screen cell where its first character is
//    drawn. Every cell of the line is derived from that (the line wraps one
//    column early, like all output) so the cursor can be moved anywhere in a
//    line that spans several rows. If drawing makes the screen scroll, the
//    start row moves up with it.
//      Left/Right, Home/End (Ctrl+A/Ctrl+E), Delete, Backspace, Insert (toggles
//      overwrite), Up/Down (history, the line being typed is kept), Tab
//      (completes command names and file/folder names), Ctrl+C (cancels the
//      line), Ctrl+L (clears the screen), Enter.
// ============================================================================

#define ED_MAX 255

typedef struct {
    unsigned short buf[ED_MAX + 1];
    int len, cur;
    BOOLEAN overwrite;
    int promptRow, promptCol;
    unsigned short saved[ED_MAX + 1];    // the line being typed while history is browsed
} LINEED;

static LINEED ed;

#define TAB_MAX 128
#define TAB_NAME 128
static CHAR16  tabNames[TAB_MAX][TAB_NAME];
static BOOLEAN tabDirs[TAB_MAX];

static int ed_width(void) { int w = scrCols - 1; return w < 1 ? 1 : w; }
static void ed_out(const CHAR16 *s) { scprint(&coreST, s, *shellState.color); }

// Screen position of the cursor when it is at index i. At the very end of a
// line that exactly fills a row the cursor sits on the unused last column.
static void ed_pos(int i, int *row, int *col) {
    int w = ed_width();
    int tot = ed.promptCol + i;
    if (i == ed.len && tot > 0 && tot % w == 0) { *row = ed.promptRow + tot / w - 1; *col = w; }
    else { *row = ed.promptRow + tot / w; *col = tot % w; }
}

static void ed_goto(int i) {
    int r, c;
    ed_pos(i, &r, &c);
    if (r >= scrRows) r = scrRows - 1;
    coreST.ConOut->SetCursorPosition(coreST.ConOut, (UINTN)c, (UINTN)r);
}

// The screen cell that holds the character at index i (for i < old length).
static void ed_goto_cell(int i) {
    int w = ed_width();
    int tot = ed.promptCol + i;
    int r = ed.promptRow + tot / w;
    if (r >= scrRows) r = scrRows - 1;
    coreST.ConOut->SetCursorPosition(coreST.ConOut, (UINTN)(tot % w), (UINTN)r);
}

// Starts a new line: call right after the prompt has been printed.
static void ed_begin(void) {
    ed.len = 0;
    ed.cur = 0;
    ed.buf[0] = 0;
    ed.saved[0] = 0;
    ed.promptRow = scrRow;
    ed.promptCol = scrCol;
    historyNavIndex = -1;
}

// Redraws the text from index `from` to the end. `oldLen` is the length the
// screen still shows. Leaves the cursor at ed.cur.
static void ed_redraw(int from, int oldLen) {
    if (from < oldLen) ed_goto_cell(from);
    if (from < ed.len) {
        ed.buf[ed.len] = 0;
        ed_out(&ed.buf[from]);
        int r, c;
        ed_pos(ed.len, &r, &c);
        if (scrRow < r) ed.promptRow -= (r - scrRow);   // the screen scrolled
    }
    if (oldLen > ed.len) {
        CHAR16 sp[2] = { L' ', 0 };
        for (int k = ed.len; k < oldLen; k++) ed_out(sp);
    }
    ed_goto(ed.cur);
}

static void ed_set_text(const unsigned short *text) {
    int oldLen = ed.len;
    int n = 0;
    while (text[n] && n < ED_MAX) { ed.buf[n] = text[n]; n++; }
    ed.buf[n] = 0;
    ed.len = n;
    ed.cur = n;
    ed_redraw(0, oldLen);
}

static void ed_insert(unsigned short c) {
    int oldLen = ed.len;
    if (ed.overwrite && ed.cur < ed.len) {
        ed.buf[ed.cur] = c;
    } else {
        if (ed.len >= ED_MAX) return;
        for (int i = ed.len; i > ed.cur; i--) ed.buf[i] = ed.buf[i - 1];
        ed.buf[ed.cur] = c;
        ed.len++;
    }
    int from = ed.cur;
    ed.cur++;
    ed.buf[ed.len] = 0;
    ed_redraw(from, oldLen);
}

static void ed_remove(int at) {      // deletes the character at index `at`
    int oldLen = ed.len;
    for (int i = at; i < ed.len; i++) ed.buf[i] = ed.buf[i + 1];
    ed.len--;
    ed.buf[ed.len] = 0;
    ed_redraw(at, oldLen);
}

// Replaces buf[from..to) with `text`; the cursor ends up after the new text.
static BOOLEAN ed_replace(int from, int to, const CHAR16 *text) {
    int tl = str_len(text);
    int oldLen = ed.len;
    int newLen = oldLen - (to - from) + tl;
    if (newLen > ED_MAX) return FALSE;
    unsigned short tail[ED_MAX + 1];
    int tn = 0;
    for (int i = to; i < oldLen; i++) tail[tn++] = ed.buf[i];
    int n = from;
    for (int i = 0; i < tl; i++) ed.buf[n++] = text[i];
    ed.cur = n;
    for (int i = 0; i < tn; i++) ed.buf[n++] = tail[i];
    ed.len = n;
    ed.buf[n] = 0;
    ed_redraw(from, oldLen);
    return TRUE;
}

// Prints the prompt and the text again from the cursor's current row (after a
// listing or a screen clear).
static void ed_reprint(void) {
    print_prompt(&shellState);
    ed.promptRow = scrRow;
    ed.promptCol = scrCol;
    ed.buf[ed.len] = 0;
    if (ed.len > 0) {
        ed_out(ed.buf);
        int r, c;
        ed_pos(ed.len, &r, &c);
        if (scrRow < r) ed.promptRow -= (r - scrRow);
    }
    ed_goto(ed.cur);
}

// ---- Tab completion -----------------------------------------------------------

static BOOLEAN prefix_nocase(const CHAR16 *s, const CHAR16 *prefix) {
    while (*prefix) { if (fold_case(*s) != fold_case(*prefix)) return FALSE; s++; prefix++; }
    return TRUE;
}

static int tab_add(int n, const CHAR16 *name, BOOLEAN dir) {
    if (n >= TAB_MAX || str_len(name) >= TAB_NAME) return n;
    str_set(tabNames[n], TAB_NAME, name);
    tabDirs[n] = dir;
    return n + 1;
}

static void tab_sort(int n) {
    for (int i = 1; i < n; i++) {
        CHAR16 name[TAB_NAME];
        BOOLEAN d = tabDirs[i];
        str_set(name, TAB_NAME, tabNames[i]);
        int j = i - 1;
        while (j >= 0 && str_cmp_nocase(tabNames[j], name) > 0) {
            str_set(tabNames[j + 1], TAB_NAME, tabNames[j]);
            tabDirs[j + 1] = tabDirs[j];
            j--;
        }
        str_set(tabNames[j + 1], TAB_NAME, name);
        tabDirs[j + 1] = d;
    }
}

// Names (files and folders) in the folder `dirPath` that start with `prefix`.
static int tab_collect_files(const CHAR16 *dirPath, const CHAR16 *prefix) {
    EFI_FILE_PROTOCOL *root = 0, *dir = 0;
    UINT64 buf[256];
    int n = 0;
    if (!open_volume(shellState.device, fwST, &root)) return 0;
    if (root->Open(root, &dir, (CHAR16 *)dirPath, EFI_FILE_MODE_READ, 0) == EFI_SUCCESS) {
        EFI_FILE_INFO *fi;
        while ((fi = dir_next(dir, buf, sizeof(buf))) != 0) {
            if (prefix_nocase(fi->FileName, prefix))
                n = tab_add(n, fi->FileName, (fi->Attribute & EFI_FILE_DIRECTORY) ? TRUE : FALSE);
        }
        dir->Close(dir);
    }
    root->Close(root);
    tab_sort(n);
    return n;
}

static void ed_tab(void) {
    // Find the word the cursor is in. Quotes only group; they are not part of the name.
    int ws = ed.cur, widx = 0;
    BOOLEAN inword = FALSE, q = FALSE, hadQuote = FALSE;
    CHAR16 typed[ED_MAX + 1];
    int tn = 0;
    for (int i = 0; i < ed.cur; i++) {
        CHAR16 c = ed.buf[i];
        if (!inword) {
            if (c == L' ') continue;
            inword = TRUE; ws = i; tn = 0; q = FALSE; hadQuote = FALSE;
        } else if (c == L' ' && !q) {
            inword = FALSE; widx++;
            continue;
        }
        if (c == L'"') { q = !q; hadQuote = TRUE; }
        else typed[tn++] = c;
    }
    if (!inword) { ws = ed.cur; tn = 0; hadQuote = FALSE; }
    typed[tn] = 0;

    int n = 0;
    CHAR16 dirPart[ED_MAX + 1];
    dirPart[0] = 0;
    BOOLEAN isCommand = (widx == 0);
    int typedLen = tn;

    if (isCommand) {
        for (int i = 0; i < command_total(); i++) {
            const CMD *c = command_at(i);
            if (prefix_nocase(c->name, typed)) n = tab_add(n, c->name, FALSE);
        }
        tab_sort(n);
    } else {
        int k = -1;
        for (int i = 0; typed[i]; i++) if (typed[i] == L'\\' || typed[i] == L'/') k = i;
        CHAR16 namePart[ED_MAX + 1], dirPath[256], target[ED_MAX + 2];
        for (int i = 0; i <= k; i++) dirPart[i] = typed[i];
        dirPart[k + 1] = 0;
        str_set(namePart, ED_MAX + 1, typed + k + 1);
        typedLen = str_len(namePart);
        str_set(target, ED_MAX + 2, dirPart);
        if (!normalize_path(shellState.cwd, target, dirPath, 256)) return;
        n = tab_collect_files(dirPath, namePart);
    }
    if (n == 0) return;

    // The longest start that all matches share.
    int cp = str_len(tabNames[0]);
    for (int i = 1; i < n; i++) {
        int k = 0;
        while (k < cp && tabNames[i][k] && fold_case(tabNames[i][k]) == fold_case(tabNames[0][k])) k++;
        cp = k;
    }
    CHAR16 comp[TAB_NAME + 1];
    for (int i = 0; i < cp; i++) comp[i] = tabNames[0][i];
    comp[cp] = 0;

    // Build the new text of the word.
    CHAR16 word[ED_MAX + 8];
    int wn = 0;
    BOOLEAN needQuote = hadQuote;
    for (int i = 0; dirPart[i]; i++) if (dirPart[i] == L' ') needQuote = TRUE;
    for (int i = 0; comp[i]; i++) if (comp[i] == L' ') needQuote = TRUE;
    if (needQuote) word[wn++] = L'"';
    for (int i = 0; dirPart[i] && wn < ED_MAX; i++) word[wn++] = dirPart[i];
    for (int i = 0; comp[i] && wn < ED_MAX; i++) word[wn++] = comp[i];
    if (n == 1) {
        if (!isCommand && tabDirs[0]) word[wn++] = L'\\';
        else {
            if (needQuote) word[wn++] = L'"';
            word[wn++] = L' ';
        }
    }
    word[wn] = 0;

    // One match, or the matches share more than what was typed: put it in.
    if (n == 1 || cp > typedLen) { ed_replace(ws, ed.cur, word); return; }

    // Nothing more to add and several matches: list them below the line.
    ed_goto(ed.len);
    ed_out(L"\r\n");
    int maxLen = 0;
    for (int i = 0; i < n; i++) { int l = str_len(tabNames[i]) + (tabDirs[i] ? 1 : 0); if (l > maxLen) maxLen = l; }
    int colw = maxLen + 2;
    int perRow = ed_width() / colw;
    if (perRow < 1) perRow = 1;
    for (int i = 0; i < n; i++) {
        CHAR16 cell[TAB_NAME + 4];
        str_set(cell, TAB_NAME + 4, tabNames[i]);
        if (tabDirs[i]) str_cat(cell, TAB_NAME + 4, L"\\");
        if (((i + 1) % perRow) != 0 && i != n - 1) while (str_len(cell) < colw) str_cat(cell, TAB_NAME + 4, L" ");
        ed_out(cell);
        if (((i + 1) % perRow) == 0 || i == n - 1) ed_out(L"\r\n");
    }
    ed_reprint();
}

// ---- keys ------------------------------------------------------------------------

static void ed_history(BOOLEAN up) {
    if (up) {
        if (historyCount == 0) return;
        if (historyNavIndex == -1) {
            copy_cmd(ed.saved, ed.buf);
            historyNavIndex = historyCount - 1;
        } else if (historyNavIndex > 0) {
            historyNavIndex--;
        }
        ed_set_text(commandHistory[historyNavIndex]);
    } else {
        if (historyNavIndex == -1) return;
        historyNavIndex++;
        if (historyNavIndex >= historyCount) {
            historyNavIndex = -1;
            ed_set_text(ed.saved);
        } else {
            ed_set_text(commandHistory[historyNavIndex]);
        }
    }
}

// Handles one key press. Enter runs the line and prints the next prompt.
static void ed_key(const EFI_INPUT_KEY *key) {
    SHELL *sh = &shellState;
    CHAR16 ch = key->UnicodeChar;

    if (ch == L'\r' || ch == L'\n') {
        ed_goto(ed.len);
        ed.buf[ed.len] = 0;
        if (ed.len > 0) history_push(ed.buf);
        historyNavIndex = -1;
        unsigned short line[ED_MAX + 1];
        copy_cmd(line, ed.buf);
        execute_command(sh, line);
        BOOLEAN wasClear = (scstrcmp(line, L"clear") == 0);
        if (!wasClear) ed_out(L"\r\n");
        print_prompt(sh);
        ed_begin();
    } else if (ch == 8) {
        if (ed.cur > 0) { ed.cur--; ed_remove(ed.cur); }
    } else if (ch == 9) {
        ed_tab();
    } else if (ch == 1 || key->ScanCode == SCAN_HOME) {
        ed.cur = 0; ed_goto(ed.cur);
    } else if (ch == 5 || key->ScanCode == SCAN_END) {
        ed.cur = ed.len; ed_goto(ed.cur);
    } else if (ch == 3) {
        ed_goto(ed.len);
        ed_out(L"^C\r\n");
        print_prompt(sh);
        ed_begin();
    } else if (ch == 12) {
        coreST.ConOut->ClearScreen(coreST.ConOut);
        ed_reprint();
    } else if (key->ScanCode == SCAN_LEFT) {
        if (ed.cur > 0) { ed.cur--; ed_goto(ed.cur); }
    } else if (key->ScanCode == SCAN_RIGHT) {
        if (ed.cur < ed.len) { ed.cur++; ed_goto(ed.cur); }
    } else if (key->ScanCode == SCAN_DELETE) {
        if (ed.cur < ed.len) ed_remove(ed.cur);
    } else if (key->ScanCode == SCAN_INSERT) {
        ed.overwrite = !ed.overwrite;
    } else if (key->ScanCode == SCAN_UP) {
        ed_history(TRUE);
    } else if (key->ScanCode == SCAN_DOWN) {
        ed_history(FALSE);
    } else if (ch >= 32 && ch <= 126) {
        ed_insert(ch);
    }
}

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
// 5c. SESSIONS (hibernate)
//    `hibernate` writes \System\Settings\session.dat and turns the computer
//    off; the next start offers to resume. The file holds the current folder,
//    the command history and the text on the screen with its colours (from the
//    log in the screen layer). A header with a format number and a checksum
//    lets damage be detected: a file that does not check out is never used.
//    The file is checked again right after it is written, and it is removed
//    as soon as the question at the next start has been answered, so a bad
//    file can never be offered twice.
//      header (16 bytes): 'CSES', format, payload size, CRC-32 of the payload
//      payload: time saved (UTC), current folder, history, screen lines
// ============================================================================

#define SESSION_FILE    L"\\System\\Settings\\session.dat"
#define SESSION_MAGIC   0x53455343u
#define SESSION_FORMAT  1u
#define SESSION_HEAD    16u
#define SESSION_CAP     (SESSION_HEAD + 16 + 2 + 2 * 256 + 2 + MAX_HISTORY * (2 + 2 * 256) + 2 + SB_LINES * (2 + SB_COLS * 3))

typedef struct { UINT8 *p; UINTN n, cap; BOOLEAN bad; } SWRITER;
static void sw_u8(SWRITER *w, UINT8 v) { if (w->n < w->cap) w->p[w->n++] = v; else w->bad = TRUE; }
static void sw_u16(SWRITER *w, UINT16 v) { sw_u8(w, (UINT8)(v & 0xFF)); sw_u8(w, (UINT8)(v >> 8)); }
static void sw_u32(SWRITER *w, UINT32 v) { sw_u16(w, (UINT16)(v & 0xFFFF)); sw_u16(w, (UINT16)(v >> 16)); }

typedef struct { const UINT8 *p; UINTN n, at; BOOLEAN bad; } SREADER;
static UINT32 sr_u8(SREADER *r) { if (r->at < r->n) return r->p[r->at++]; r->bad = TRUE; return 0; }
static UINT32 sr_u16(SREADER *r) { UINT32 lo = sr_u8(r); UINT32 hi = sr_u8(r); return lo | (hi << 8); }
static UINT32 sr_u32(SREADER *r) { UINT32 lo = sr_u16(r); UINT32 hi = sr_u16(r); return lo | (hi << 16); }

static unsigned short sessHist[MAX_HISTORY][256];

static void session_build(SWRITER *w, SHELL *sh) {
    EFI_TIME t;
    if (fwST->RuntimeServices->GetTime(&t, NULL) != EFI_SUCCESS) { t.Year = 2000; t.Month = 1; t.Day = 1; t.Hour = 0; t.Minute = 0; t.Second = 0; }
    sw_u32(w, SESSION_MAGIC);
    sw_u32(w, SESSION_FORMAT);
    sw_u32(w, 0);                       // payload size, filled in below
    sw_u32(w, 0);                       // checksum, filled in below
    UINTN start = w->n;

    sw_u16(w, t.Year); sw_u8(w, t.Month); sw_u8(w, t.Day);
    sw_u8(w, t.Hour); sw_u8(w, t.Minute); sw_u8(w, t.Second); sw_u8(w, 0);

    int cl = str_len(sh->cwd);
    if (cl > 255) cl = 255;
    sw_u16(w, (UINT16)cl);
    for (int i = 0; i < cl; i++) sw_u16(w, sh->cwd[i]);

    sw_u16(w, (UINT16)historyCount);
    for (int h = 0; h < historyCount; h++) {
        int l = 0;
        while (commandHistory[h][l] && l < 255) l++;
        sw_u16(w, (UINT16)l);
        for (int i = 0; i < l; i++) sw_u16(w, commandHistory[h][i]);
    }

    sw_u16(w, (UINT16)sbCount);
    for (int k = sbCount - 1; k >= 0; k--) {
        int li = sb_idx(k);
        int l = sbLen[li];
        while (l > 0 && sbCh[li][l - 1] == L' ') l--;
        sw_u16(w, (UINT16)l);
        for (int i = 0; i < l; i++) { sw_u16(w, sbCh[li][i]); sw_u8(w, sbAt[li][i]); }
    }
    if (w->bad) return;
    UINT32 size = (UINT32)(w->n - start);
    UINT32 crc = crc32_bytes(w->p + start, size);
    w->p[8]  = (UINT8)size;  w->p[9]  = (UINT8)(size >> 8);  w->p[10] = (UINT8)(size >> 16);  w->p[11] = (UINT8)(size >> 24);
    w->p[12] = (UINT8)crc;   w->p[13] = (UINT8)(crc >> 8);   w->p[14] = (UINT8)(crc >> 16);   w->p[15] = (UINT8)(crc >> 24);
}

// Checks a session file (and, with `apply`, restores it). The file is checked
// completely before anything is changed: call it with apply = FALSE first.
static BOOLEAN session_parse(SHELL *sh, const UINT8 *buf, UINTN size, BOOLEAN apply, EFI_TIME *when) {
    if (size < SESSION_HEAD) return FALSE;
    SREADER h = { buf, SESSION_HEAD, 0, FALSE };
    if (sr_u32(&h) != SESSION_MAGIC) return FALSE;
    if (sr_u32(&h) != SESSION_FORMAT) return FALSE;
    UINT32 psize = sr_u32(&h);
    UINT32 crc = sr_u32(&h);
    if (psize != size - SESSION_HEAD) return FALSE;
    if (crc32_bytes(buf + SESSION_HEAD, psize) != crc) return FALSE;

    SREADER r = { buf + SESSION_HEAD, psize, 0, FALSE };
    EFI_TIME t;
    memset(&t, 0, sizeof t);
    t.Year = (UINT16)sr_u16(&r); t.Month = (UINT8)sr_u8(&r); t.Day = (UINT8)sr_u8(&r);
    t.Hour = (UINT8)sr_u8(&r); t.Minute = (UINT8)sr_u8(&r); t.Second = (UINT8)sr_u8(&r); sr_u8(&r);
    if (r.bad || t.Month < 1 || t.Month > 12 || t.Day < 1 || t.Day > 31 || t.Hour > 23 || t.Minute > 59 || t.Second > 59) return FALSE;

    CHAR16 cwd[256];
    UINT32 cl = sr_u16(&r);
    if (cl < 1 || cl > 255) return FALSE;
    for (UINT32 i = 0; i < cl; i++) cwd[i] = (CHAR16)sr_u16(&r);
    cwd[cl] = 0;
    if (r.bad || cwd[0] != L'\\') return FALSE;
    for (UINT32 i = 0; i < cl; i++) if (cwd[i] < 0x20) return FALSE;

    UINT32 hc = sr_u16(&r);
    if (hc > MAX_HISTORY) return FALSE;
    for (UINT32 k = 0; k < hc; k++) {
        UINT32 l = sr_u16(&r);
        if (l > 255) return FALSE;
        for (UINT32 i = 0; i < l; i++) {
            UINT32 c = sr_u16(&r);
            if (c < 0x20 || c > 0x7E) return FALSE;
            if (apply) sessHist[k][i] = (unsigned short)c;
        }
        if (apply) sessHist[k][l] = 0;
    }
    if (r.bad) return FALSE;

    UINT32 lc = sr_u16(&r);
    if (lc < 1 || lc > SB_LINES) return FALSE;
    UINTN linesAt = r.at;

    // first pass over the screen lines: only check them
    for (UINT32 k = 0; k < lc; k++) {
        UINT32 l = sr_u16(&r);
        if (l > SB_COLS) return FALSE;
        for (UINT32 i = 0; i < l; i++) { UINT32 c = sr_u16(&r); sr_u8(&r); if (c < 0x20) return FALSE; }
        if (r.bad) return FALSE;
    }
    if (r.bad || r.at != r.n) return FALSE;
    if (when) *when = t;
    if (!apply) return TRUE;

    // restore: folder, history, screen
    ITEM_INFO info;
    if (query_item(sh->device, sh->st, cwd, &info) && info.isDir) str_set(sh->cwd, 256, cwd);
    else { sh->cwd[0] = L'\\'; sh->cwd[1] = 0; }
    shell_history_clear();
    for (UINT32 k = 0; k < hc; k++) history_push(sessHist[k]);

    r.at = linesAt;
    coreST.ConOut->ClearScreen(coreST.ConOut);
    for (UINT32 k = 0; k < lc; k++) {
        UINT32 l = sr_u16(&r);
        CHAR16 text[SB_COLS + 1];
        UINT8 at[SB_COLS];
        for (UINT32 i = 0; i < l; i++) { text[i] = (CHAR16)sr_u16(&r); at[i] = (UINT8)sr_u8(&r); }
        UINT32 i = 0;
        while (i < l) {
            UINT32 j = i, n = 0;
            CHAR16 run[SB_COLS + 1];
            while (j < l && at[j] == at[i]) run[n++] = text[j++];
            run[n] = 0;
            scprint(&coreST, run, at[i]);
            i = j;
        }
        if (k + 1 < lc) scprint(&coreST, L"\r\n", 0x07);
    }
    return TRUE;
}

static BOOLEAN session_write_file(SHELL *sh, const UINT8 *data, UINTN n) {
    EFI_FILE_PROTOCOL *root = 0, *f = 0;
    BOOLEAN ok = FALSE;
    if (!open_volume(sh->device, fwST, &root)) return FALSE;
    fs_make_dir(root, L"\\System");
    fs_make_dir(root, SETTINGS_DIR);
    fs_delete(root, SESSION_FILE);
    if (root->Open(root, &f, SESSION_FILE, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0) == EFI_SUCCESS) {
        UINTN len = n;
        ok = (f->Write(f, &len, (VOID *)data) == EFI_SUCCESS && len == n);
        if (f->Flush) f->Flush(f);
        f->Close(f);
    }
    if (!ok) fs_delete(root, SESSION_FILE);
    root->Close(root);
    return ok;
}

// Reads the session file (at most `max` bytes). The buffer comes from the pool.
static BOOLEAN session_read_file(SHELL *sh, UINT8 **out, UINTN *got, UINTN max) {
    EFI_FILE_PROTOCOL *root = 0, *f = 0;
    UINT8 *buf = 0;
    BOOLEAN ok = FALSE;
    if (fwST->BootServices->AllocatePool(EfiLoaderData, max + 1, (void **)&buf) != EFI_SUCCESS) return FALSE;
    if (open_volume(sh->device, fwST, &root)) {
        if (root->Open(root, &f, SESSION_FILE, EFI_FILE_MODE_READ, 0) == EFI_SUCCESS) {
            UINTN total = 0;
            ok = TRUE;
            while (total < max + 1) {
                UINTN chunk = max + 1 - total;
                if (chunk > COPY_BUF_SIZE) chunk = COPY_BUF_SIZE;
                if (f->Read(f, &chunk, buf + total) != EFI_SUCCESS) { ok = FALSE; break; }
                if (chunk == 0) break;
                total += chunk;
            }
            *got = total;
            f->Close(f);
        }
        root->Close(root);
    }
    if (!ok || *got > max) { fwST->BootServices->FreePool(buf); return FALSE; }
    *out = buf;
    return TRUE;
}

static void session_delete(SHELL *sh) {
    EFI_FILE_PROTOCOL *root = 0;
    if (!open_volume(sh->device, fwST, &root)) return;
    fs_delete(root, SESSION_FILE);
    root->Close(root);
}

// Writes the session and reads it back to make sure it is good.
static BOOLEAN session_save(SHELL *sh) {
    UINT8 *buf = 0, *back = 0;
    UINTN backLen = 0;
    BOOLEAN ok = FALSE;
    if (fwST->BootServices->AllocatePool(EfiLoaderData, SESSION_CAP, (void **)&buf) != EFI_SUCCESS) return FALSE;
    SWRITER w = { buf, 0, SESSION_CAP, FALSE };
    session_build(&w, sh);
    if (!w.bad && session_write_file(sh, buf, w.n) && session_read_file(sh, &back, &backLen, SESSION_CAP)) {
        ok = (backLen == w.n && session_parse(sh, back, backLen, FALSE, 0));
        fwST->BootServices->FreePool(back);
        if (!ok) session_delete(sh);
    }
    fwST->BootServices->FreePool(buf);
    return ok;
}

static void cmd_hibernate(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    if (!session_save(sh)) {
        put_err(sh, L"\r\n[X] The session could not be saved (is the disk read-only?). The computer was not turned off.\r\n");
        return;
    }
    scprint(sh->st, L"\r\nSession saved. It can be resumed the next time CustomOS starts.\r\nTurning the computer off...\r\n", 0x0B);
    sh->st->RuntimeServices->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, NULL);
}

// At start: if there is a saved session, ask whether to resume it.
static void session_offer(SHELL *sh) {
    ITEM_INFO info;
    if (!query_item(sh->device, sh->st, SESSION_FILE, &info)) return;

    UINT8 *buf = 0;
    UINTN got = 0;
    EFI_TIME when;
    BOOLEAN ok = !info.isDir && info.size >= SESSION_HEAD && info.size <= SESSION_CAP;
    if (ok) ok = session_read_file(sh, &buf, &got, SESSION_CAP);
    if (ok) ok = session_parse(sh, buf, got, FALSE, &when);
    if (!ok) {
        if (buf) fwST->BootServices->FreePool(buf);
        session_delete(sh);
        put_err(sh, L"The saved session was damaged and could not be restored. Starting normally.\r\n\r\n");
        return;
    }

    CHAR16 stamp[40];
    if (sh->tzMinutes) time_shift(&when, sh->tzMinutes);
    format_stamp(&when, stamp);
    put(sh, L"Resume the last session (saved ");
    put(sh, stamp);
    put(sh, L")? (Y/N, Enter = Yes) ");

    BOOLEAN yes = FALSE;
    for (;;) {
        EFI_INPUT_KEY k;
        wait_key(sh, &k);
        if (k.UnicodeChar == L'\r' || k.UnicodeChar == L'\n' || k.UnicodeChar == L'y' || k.UnicodeChar == L'Y') { yes = TRUE; break; }
        if (k.UnicodeChar == L'n' || k.UnicodeChar == L'N' || k.ScanCode == SCAN_ESC) break;
    }
    session_delete(sh);                       // used up, whatever the answer
    if (yes) {
        session_parse(sh, buf, got, TRUE, 0);
        scprint(sh->st, L"\r\n[Session resumed - saved ", 0x0B);
        scprint(sh->st, stamp, 0x0B);
        scprint(sh->st, L"]\r\n", 0x0B);
    } else {
        sh->st->ConOut->ClearScreen(sh->st->ConOut);
    }
    fwST->BootServices->FreePool(buf);
}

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

    EFI_INPUT_KEY key;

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

    session_offer(&shellState);      // a saved session (hibernate)? ask whether to resume it

    print_prompt(&shellState);
    ed_begin();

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

            ed_key(&key);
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
